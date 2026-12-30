/* File, resource, and menu-state commands.
   Sprout portions Copyright (c) 2026 George Böhnisch, MIT License.
   read and write follow guest/files.c: one fork, a bounded run of bytes.
   Search uses the one-star match from native/secure/file_tools.c.
   A same-volume move is PBCatMove. A cross-volume move copies both
   forks, restores the resource-fork prefix the File Manager stamps at
   close, and deletes the source only after that copy has succeeded.
   Resource lists are the map. One resource is confirmed read-only, and
   CurResFile is restored. */
#include "td_cmds.h"
#include "td_app.h"

#include "nillib/nl_hfs.h"
#include "nillib/nl_match.h"
#include "nillib/nl_mbin.h"
#include "nillib/nl_res.h"
#include "nillib/nl_rmap.h"
#include "nillib/nl_ui.h"

#include <string.h>

#include <Files.h>
#include <OSUtils.h>
#include <Resources.h>
#include <TextUtils.h>

enum { kChunk = 4096, kBody = 16384, kKeep = 256, kScanCap = 512, kDepthCap = 32 };

#define kAlias 0x8000U

static uint8_t g_chunk[kChunk];
static uint8_t g_body[kBody];
static char g_path[256];
static NlResHit g_hits[NL_RMAP_ROWS];
static NlUiMenuState g_mstate;

static const char *k_read[] = { "OFFSET", "LENGTH", 0 };
static const char *k_write[] = { "APPEND", "OVERWRITE", "CREATOR", 0 };
static const char *k_search[] = {
    "NAME", "PATTERN", "EXT", "TYPE", "CREATOR", "LIMIT", "DEPTH", 0
};
static const char *k_none[] = { 0 };
static const char *k_list[] = { "TYPE", "OFFSET", "LIMIT", 0 };
static const char *k_get[] = { "TYPE", "ID", "OFFSET", "LENGTH", 0 };
static const char *k_menu[] = { "MENU", "ITEM", 0 };

static void yield_cb(void *ctx)
{
    (void)ctx;
    td_app_yield();
}

static void reply_os(TdReply *rep, int err, const char *text)
{
    if (err == 0) td_reply_ok(rep, text);
    else td_reply_err(rep, err, text);
}

static int no_body(const Td1View *req)
{
    return req->body == 0 && req->body_len <= 0;
}

static int keys_ok(const Td1View *req, const char *const *names)
{
    int i;
    for (i = 0; i < req->nkeys; i++) {
        int j;
        int found = 0;
        for (j = 0; names[j]; j++) {
            if (td_eq(req->keys[i], names[j])) {
                found = 1;
                break;
            }
        }
        if (!found) return -1;
    }
    return 0;
}

static void fmt_u32(unsigned long v, char *dst, int cap)
{
    char tmp[16];
    int t = 0;
    int n = 0;
    if (!dst || cap < 2) {
        if (dst && cap > 0) dst[0] = 0;
        return;
    }
    if (v == 0) {
        dst[0] = '0';
        dst[1] = 0;
        return;
    }
    while (v && t < (int)sizeof tmp) {
        tmp[t++] = (char)('0' + (int)(v % 10UL));
        v /= 10UL;
    }
    while (t > 0 && n + 1 < cap) dst[n++] = tmp[--t];
    dst[n] = 0;
}

static void key_u32(TdReply *rep, const char *key, unsigned long v)
{
    char b[16];
    fmt_u32(v, b, (int)sizeof b);
    td_reply_key(rep, key, b);
}

static void key_i(TdReply *rep, const char *key, int v)
{
    char b[16];
    td_fmt_i(v, b, (int)sizeof b);
    td_reply_key(rep, key, b);
}

static int parse_u32(const char *s, unsigned long *out)
{
    unsigned long n = 0;
    if (!s || !s[0] || !out) return -1;
    while (*s) {
        unsigned int d;
        if (*s < '0' || *s > '9') return -1;
        d = (unsigned int)(*s - '0');
        if (n > 429496729UL) return -1;
        if (n == 429496729UL && d > 5U) return -1;
        n = n * 10UL + (unsigned long)d;
        s++;
    }
    *out = n;
    return 0;
}

static int key_u32_opt(const Td1View *req, const char *key, unsigned long *out, int *have)
{
    const char *s = td_view_key(req, key);
    if (have) *have = s != 0;
    if (!s) {
        *out = 0;
        return 0;
    }
    return parse_u32(s, out);
}

static int flag01(const Td1View *req, const char *key, int *out)
{
    const char *s = td_view_key(req, key);
    if (!s) {
        *out = 0;
        return 0;
    }
    if (s[0] == '0' && s[1] == 0) {
        *out = 0;
        return 0;
    }
    if (s[0] == '1' && s[1] == 0) {
        *out = 1;
        return 0;
    }
    return -1;
}

static int parse_i16(const char *s, int *out)
{
    int sign = 1;
    long n = 0;
    if (!s || !s[0] || !out) return -1;
    if (*s == '-') {
        sign = -1;
        s++;
        if (!*s) return -1;
    }
    while (*s) {
        if (*s < '0' || *s > '9') return -1;
        n = n * 10 + (long)(*s - '0');
        if (n > 32768L) return -1;
        s++;
    }
    if (sign < 0) n = -n;
    if (n < -32768L || n > 32767L) return -1;
    *out = (int)n;
    return 0;
}

static int append_str(uint8_t *dst, int cap, int n, const char *s)
{
    if (!s) s = "";
    while (*s) {
        if (n < 0 || n + 1 >= cap) return -1;
        dst[n++] = (uint8_t)*s++;
    }
    if (n >= 0 && n < cap) dst[n] = 0;
    return n;
}

static int append_field(uint8_t *dst, int cap, int n, const char *s)
{
    int any = 0;
    if (!s || !s[0]) return append_str(dst, cap, n, "?");
    while (*s) {
        char c = *s++;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        if (n < 0 || n + 1 >= cap) return -1;
        dst[n++] = (uint8_t)c;
        any = 1;
    }
    if (!any) return append_str(dst, cap, n, "?");
    return n;
}

static int append_raw(uint8_t *dst, int cap, int n, const char *s)
{
    if (!s) s = "";
    while (*s) {
        char c = *s++;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        if (n < 0 || n + 1 >= cap) return -1;
        dst[n++] = (uint8_t)c;
    }
    return n;
}

static void four_text(const unsigned char *p, char *dst)
{
    int i;
    for (i = 0; i < 4; i++) {
        unsigned char c = p[i];
        if (c < 32 || c == 127) c = '?';
        dst[i] = (char)c;
    }
    dst[4] = 0;
}

static void put4(unsigned char *p, unsigned long t)
{
    p[0] = (unsigned char)(t >> 24);
    p[1] = (unsigned char)(t >> 16);
    p[2] = (unsigned char)(t >> 8);
    p[3] = (unsigned char)t;
}

static int leaf_ok(const char *s, unsigned char pname[64])
{
    int n = 0;
    int i;
    if (!s) return -1;
    while (s[n]) {
        unsigned char c = (unsigned char)s[n];
        if (c < 32 || c == ':') return -1;
        n++;
        if (n > 31) return -1;
    }
    if (n < 1) return -1;
    pname[0] = (unsigned char)n;
    for (i = 0; i < n; i++) pname[1 + i] = (unsigned char)s[i];
    return 0;
}

static int raw_same(const unsigned char *a, const unsigned char *b)
{
    int n;
    int i;
    if (a[0] != b[0]) return 0;
    n = a[0];
    for (i = 1; i <= n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static int same_name(const unsigned char *a, const unsigned char *b)
{
    return EqualString(a, b, 0, 1) ? 1 : 0;
}

static void key_name(TdReply *rep, const char *key, const unsigned char *pname)
{
    char b[40];
    int n;
    int i;
    n = pname ? pname[0] : 0;
    if (n > 31) n = 31;
    for (i = 0; i < n; i++) {
        unsigned char c = pname[1 + i];
        if (c < 32 || c == 127) c = ' ';
        b[i] = (char)c;
    }
    b[n] = 0;
    td_reply_key(rep, key, b);
}

static void take_range(unsigned long offset, unsigned long total, unsigned long want,
                       int have_len, uint32_t *length, int *bad_len, int *bad_off, int *at_end)
{
    uint32_t remain;
    *bad_len = 0;
    *bad_off = 0;
    *at_end = 0;
    *length = 0;
    if (have_len && want == 0) {
        *bad_len = 1;
        return;
    }
    if (offset > total) {
        *bad_off = 1;
        return;
    }
    if (offset == total) {
        *at_end = 1;
        return;
    }
    remain = (uint32_t)(total - offset);
    *length = have_len ? (uint32_t)want : (uint32_t)kChunk;
    if (*length > (uint32_t)kChunk) *length = (uint32_t)kChunk;
    if (*length > remain) *length = remain;
}

static void cmd_read(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    int is_dir = 0;
    unsigned char name[64];
    NlHfsStat st;
    unsigned long offset = 0;
    unsigned long want = 0;
    int have_len = 0;
    uint32_t length = 0;
    int bad_len = 0;
    int bad_off = 0;
    int at_end = 0;
    short ref = 0;
    int err;
    if (req->nargs != 1 || keys_ok(req, k_read) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "read_text");
        return;
    }
    if (key_u32_opt(req, "OFFSET", &offset, 0) ||
        key_u32_opt(req, "LENGTH", &want, &have_len)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "read_text");
        return;
    }
    err = td_resolve(req->args[0], &vref, &parent, &is_dir, name);
    if (err) {
        reply_os(rep, err, "read_text");
        return;
    }
    if (is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    err = nl_hfs_stat(vref, parent, name, &st);
    if (err) {
        reply_os(rep, err, "read_text");
        return;
    }
    take_range(offset, st.data_len, want, have_len, &length, &bad_len, &bad_off, &at_end);
    if (bad_len) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "length");
        return;
    }
    if (bad_off) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "offset");
        return;
    }
    if (!at_end && length > 0) {
        err = nl_hfs_open(vref, parent, name, 0, fsRdPerm, &ref);
        if (!err) err = nl_hfs_read_at(ref, (uint32_t)offset, g_chunk, length);
        if (ref) nl_hfs_close(ref);
        if (err) {
            reply_os(rep, err, "read_text");
            return;
        }
    }
    td_reply_ok(rep, "read_text");
    key_u32(rep, "OFFSET", offset);
    key_u32(rep, "BYTES", length);
    key_u32(rep, "TOTAL", st.data_len);
    td_reply_key(rep, "EOF", (at_end || (uint32_t)offset + length == st.data_len) ? "1" : "0");
    if (length > 0) {
        rep->body = g_chunk;
        rep->body_len = (int)length;
    }
}

static int stamp_new(short vref, long parent, const unsigned char *name,
                     const unsigned char creator[4])
{
    NlHfsStat st;
    int err;
    err = nl_hfs_stat(vref, parent, name, &st);
    if (err) return err;
    put4(st.type, 0x54455854UL);
    memcpy(st.creator, creator, 4);
    st.locked = 0;
    return nl_hfs_set_file(vref, parent, name, &st);
}

static void cmd_write(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    unsigned char leaf[64];
    unsigned char creator[4];
    int exists = 0;
    int is_dir = 0;
    int append = 0;
    int overwrite = 0;
    int created = 0;
    int has_body;
    const uint8_t *src;
    uint32_t nsrc;
    uint32_t n = 0;
    uint32_t eof = 0;
    uint32_t neu = 0;
    NlHfsStat st;
    short ref = 0;
    int err = 0;
    const char *cr;
    has_body = req->body != 0;
    if (req->nargs < 1 || req->nargs > 2 || keys_ok(req, k_write)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "write_text");
        return;
    }
    if ((req->nargs == 2 && has_body) || req->nargs > 2) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "write_text");
        return;
    }
    if (flag01(req, "APPEND", &append) || flag01(req, "OVERWRITE", &overwrite)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "write_text");
        return;
    }
    if (append && overwrite) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "write_text");
        return;
    }
    put4(creator, 0x74747874UL);
    cr = td_view_key(req, "CREATOR");
    if (cr) {
        if (cr[0] == 0 || cr[1] == 0 || cr[2] == 0 || cr[3] == 0 || cr[4] != 0) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "creator");
            return;
        }
        memcpy(creator, cr, 4);
    }
    if (req->nargs == 2) {
        src = (const uint8_t *)req->args[1];
        nsrc = 0;
        while (req->args[1][nsrc]) nsrc++;
    } else if (has_body) {
        src = req->body;
        nsrc = req->body_len > 0 ? (uint32_t)req->body_len : 0;
    } else {
        src = 0;
        nsrc = 0;
    }
    if (nsrc > (uint32_t)kChunk) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    if (nsrc > 0 && nl_match_lf_to_cr(src, nsrc, g_chunk, (uint32_t)kChunk, &n) != 0) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    err = td_resolve_leaf(req->args[0], &vref, &parent, leaf, &exists, &is_dir);
    if (err) {
        reply_os(rep, err, "write_text");
        return;
    }
    if (exists && is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    if (exists) {
        err = nl_hfs_stat(vref, parent, leaf, &st);
        if (err) {
            reply_os(rep, err, "write_text");
            return;
        }
        if (st.flags & kAlias) {
            td_reply_err(rep, TD1_ERR_DENIED, "alias");
            return;
        }
        if (st.locked) {
            td_reply_err(rep, fLckdErr, "locked");
            return;
        }
        if (!append && !overwrite) {
            td_reply_err(rep, dupFNErr, "exists");
            return;
        }
        eof = st.data_len;
    }
    if (!exists) {
        err = nl_hfs_create(vref, parent, leaf);
        if (err) {
            reply_os(rep, err, "write_text");
            return;
        }
        created = 1;
        err = stamp_new(vref, parent, leaf, creator);
        if (err) goto fail;
        eof = 0;
    }
    if (append && exists && n == 0) {
        td_reply_ok(rep, "write_text");
        key_u32(rep, "BYTES", 0);
        key_u32(rep, "TOTAL", eof);
        td_reply_key(rep, "APPEND", "1");
        td_reply_key(rep, "NEW", "0");
        return;
    }
    if (n == 0 && !append) {
        if (exists && eof > 0) {
            err = nl_hfs_open(vref, parent, leaf, 0, fsRdWrPerm, &ref);
            if (err) goto fail;
            err = nl_hfs_set_eof(ref, 0);
            nl_hfs_close(ref);
            ref = 0;
            if (err) goto fail;
        }
        neu = 0;
        goto done;
    }
    if (append) {
        if (n > 0x7FFFFFFFUL - eof) {
            err = TD1_ERR_TOOBIG;
            goto fail;
        }
        neu = eof + n;
    } else {
        neu = n;
    }
    err = nl_hfs_open(vref, parent, leaf, 0, fsRdWrPerm, &ref);
    if (err) goto fail;
    if (append) {
        err = nl_hfs_set_eof(ref, neu);
        if (!err) err = nl_hfs_write_at(ref, eof, g_chunk, n);
        if (err) nl_hfs_set_eof(ref, eof);
    } else if (n > eof) {
        err = nl_hfs_set_eof(ref, n);
        if (!err) err = nl_hfs_write_at(ref, 0, g_chunk, n);
        if (err) nl_hfs_set_eof(ref, eof);
    } else {
        err = nl_hfs_write_at(ref, 0, g_chunk, n);
        if (!err && n < eof) err = nl_hfs_set_eof(ref, n);
    }
    nl_hfs_close(ref);
    ref = 0;
    if (err) goto fail;
done:
    nl_hfs_flush(vref);
    td_reply_ok(rep, "write_text");
    key_u32(rep, "BYTES", n);
    key_u32(rep, "TOTAL", neu);
    td_reply_key(rep, "APPEND", append ? "1" : "0");
    td_reply_key(rep, "NEW", created ? "1" : "0");
    return;
fail:
    if (ref) nl_hfs_close(ref);
    if (created) nl_hfs_delete(vref, parent, leaf);
    if (err == TD1_ERR_TOOBIG) td_reply_err(rep, err, "too big");
    else reply_os(rep, err ? err : ioErr, "write_text");
}

typedef struct Scan {
    short vref;
    int depth;
    int limit;
    int has_name;
    int has_pat;
    int has_ext;
    int has_type;
    int has_creator;
    char name[80];
    char pattern[80];
    char ext[40];
    unsigned char type[4];
    unsigned char creator[4];
    int found;
    int scanned;
    int trunc;
    int stop;
    int err;
    unsigned long start;
    int n;
} Scan;

static int path_add(int plen, const unsigned char *pname)
{
    int n = pname[0];
    int i;
    int at = plen;
    if (n < 1 || n > 31) return -1;
    if (at > 0 && g_path[at - 1] != ':') {
        if (at + 1 > 255) return -1;
        g_path[at++] = ':';
    }
    if (at + n > 255) return -1;
    for (i = 0; i < n; i++) g_path[at++] = (char)pname[1 + i];
    g_path[at] = 0;
    return at;
}

static const char *ext_of(const char *name)
{
    const char *dot = 0;
    while (*name) {
        if (*name == '.') dot = name;
        name++;
    }
    if (!dot || dot[1] == 0) return 0;
    return dot + 1;
}

static int file_match(const Scan *sc, const char *leaf, const NlHfsStat *st)
{
    const char *ext;
    if (sc->has_name && !nl_match_eq(sc->name, leaf)) return 0;
    if (sc->has_pat && !nl_match_glob(sc->pattern, leaf)) return 0;
    if (sc->has_ext) {
        ext = ext_of(leaf);
        if (!ext || !nl_match_eq(sc->ext, ext)) return 0;
    }
    if (sc->has_type && memcmp(st->type, sc->type, 4) != 0) return 0;
    if (sc->has_creator && memcmp(st->creator, sc->creator, 4) != 0) return 0;
    return 1;
}

static int emit_hit(Scan *sc, int plen, const NlHfsStat *st)
{
    char type[8];
    char creator[8];
    char num[16];
    int n = sc->n;
    four_text(st->type, type);
    four_text(st->creator, creator);
    n = append_str(g_body, kBody, n, "f\t");
    n = append_raw(g_body, kBody, n, g_path);
    n = append_str(g_body, kBody, n, "\t");
    n = append_str(g_body, kBody, n, type);
    n = append_str(g_body, kBody, n, "\t");
    n = append_str(g_body, kBody, n, creator);
    n = append_str(g_body, kBody, n, "\t");
    fmt_u32(st->data_len, num, (int)sizeof num);
    n = append_str(g_body, kBody, n, num);
    n = append_str(g_body, kBody, n, "\t");
    fmt_u32(st->rsrc_len, num, (int)sizeof num);
    n = append_str(g_body, kBody, n, num);
    n = append_str(g_body, kBody, n, "\r");
    if (n < 0) return -1;
    sc->n = n;
    (void)plen;
    return 0;
}

static void search_dir(Scan *sc, long dir, int plen, int depth)
{
    long index;
    if (sc->stop || sc->err) return;
    for (index = 1; index <= 32767L; index++) {
        NlHfsStat st;
        char leaf[32];
        int err;
        int i;
        int added;
        int zero = 0;
        if (sc->stop || sc->err) return;
        if (sc->scanned >= kScanCap ||
            (unsigned long)TickCount() - sc->start >= 180UL) {
            sc->trunc = 1;
            sc->stop = 1;
            return;
        }
        if ((sc->scanned & 7) == 0) td_app_yield();
        err = nl_hfs_catalog(sc->vref, dir, (int)index, &st);
        if (err == fnfErr) return;
        if (err) {
            sc->err = err;
            return;
        }
        sc->scanned++;
        if (st.name[0] < 1 || st.name[0] > 31) {
            sc->trunc = 1;
            continue;
        }
        for (i = 1; i <= st.name[0]; i++) {
            if (st.name[i] == 0) zero = 1;
        }
        if (zero) {
            sc->trunc = 1;
            continue;
        }
        for (i = 0; i < st.name[0]; i++) leaf[i] = (char)st.name[1 + i];
        leaf[st.name[0]] = 0;
        added = path_add(plen, st.name);
        if (added < 0) {
            sc->trunc = 1;
            continue;
        }
        if (!st.is_dir) {
            if (file_match(sc, leaf, &st)) {
                if (sc->found >= sc->limit) {
                    sc->trunc = 1;
                    sc->stop = 1;
                    return;
                }
                if (emit_hit(sc, added, &st) != 0) {
                    sc->trunc = 1;
                    sc->stop = 1;
                    return;
                }
                sc->found++;
            }
        } else if (depth > 0 && (st.flags & kAlias) == 0) {
            search_dir(sc, st.dir_id, added, depth - 1);
        }
    }
    sc->trunc = 1;
}

static int copy_text(char *dst, int cap, const char *src)
{
    int n = 0;
    if (!src) return -1;
    while (src[n]) {
        if (n + 1 >= cap) return -1;
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
    return n;
}

static void cmd_search(const Td1View *req, TdReply *rep)
{
    Scan sc;
    short vref = 0;
    long dir = 0;
    int is_dir = 0;
    unsigned char name[64];
    const char *nm;
    const char *pat;
    const char *ext;
    const char *type;
    const char *creator;
    unsigned long limit = 32;
    unsigned long depth = 16;
    int have_limit = 0;
    int have_depth = 0;
    int plen = 0;
    int err;
    memset(&sc, 0, sizeof sc);
    if (req->nargs < 1 || req->nargs > 2 || keys_ok(req, k_search) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "search_files");
        return;
    }
    if (key_u32_opt(req, "LIMIT", &limit, &have_limit) ||
        key_u32_opt(req, "DEPTH", &depth, &have_depth)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "search_files");
        return;
    }
    if (!have_limit) limit = 32;
    if (!have_depth) depth = 16;
    if (limit < 1 || limit > 64 || depth > 32) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "search_files");
        return;
    }
    nm = req->nargs == 2 ? req->args[1] : td_view_key(req, "NAME");
    if (req->nargs == 2 && td_view_key(req, "NAME")) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "name");
        return;
    }
    pat = td_view_key(req, "PATTERN");
    ext = td_view_key(req, "EXT");
    type = td_view_key(req, "TYPE");
    creator = td_view_key(req, "CREATOR");
    if (nm && pat) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "name");
        return;
    }
    if (!nm && !pat && !ext && !type && !creator) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "name");
        return;
    }
    if (nm) {
        int nlen = copy_text(sc.name, (int)sizeof sc.name, nm);
        if (nlen < 1 || nlen > 64) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "name");
            return;
        }
        sc.has_name = 1;
    }
    if (pat) {
        int nlen = copy_text(sc.pattern, (int)sizeof sc.pattern, pat);
        if (nlen < 1 || nlen > 64) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "name");
            return;
        }
        sc.has_pat = 1;
    }
    if (ext) {
        int i;
        int nlen = copy_text(sc.ext, (int)sizeof sc.ext, ext);
        if (nlen < 1 || nlen > 31) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "name");
            return;
        }
        for (i = 0; sc.ext[i]; i++) {
            if (sc.ext[i] == '.') {
                td_reply_err(rep, TD1_ERR_SYNTAX, "name");
                return;
            }
        }
        sc.has_ext = 1;
    }
    if (type) {
        if (type[0] == 0 || type[1] == 0 || type[2] == 0 || type[3] == 0 || type[4] != 0) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "name");
            return;
        }
        memcpy(sc.type, type, 4);
        sc.has_type = 1;
    }
    if (creator) {
        if (creator[0] == 0 || creator[1] == 0 || creator[2] == 0 || creator[3] == 0 ||
            creator[4] != 0) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "name");
            return;
        }
        memcpy(sc.creator, creator, 4);
        sc.has_creator = 1;
    }
    err = td_resolve(req->args[0], &vref, &dir, &is_dir, name);
    if (err) {
        reply_os(rep, err, "search_files");
        return;
    }
    if (!is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    while (req->args[0][plen] && plen < 255) {
        g_path[plen] = req->args[0][plen];
        plen++;
    }
    if (req->args[0][plen]) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "name");
        return;
    }
    g_path[plen] = 0;
    if (plen > 0 && g_path[plen - 1] != ':') {
        if (plen + 1 > 255) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "name");
            return;
        }
        g_path[plen++] = ':';
        g_path[plen] = 0;
    }
    sc.vref = vref;
    sc.depth = (int)depth;
    sc.limit = (int)limit;
    sc.start = (unsigned long)TickCount();
    g_body[0] = 0;
    search_dir(&sc, dir, plen, sc.depth);
    if (sc.err) {
        reply_os(rep, sc.err, "search_files");
        return;
    }
    td_reply_ok(rep, "search_files");
    key_i(rep, "COUNT", sc.found);
    key_i(rep, "SCANNED", sc.scanned);
    key_i(rep, "TRUNC", sc.trunc ? 1 : 0);
    if (sc.n > 0) {
        rep->body = g_body;
        rep->body_len = sc.n;
    }
}

static void cmd_rename(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    unsigned char leaf[64];
    unsigned char neu[64];
    int exists = 0;
    int is_dir = 0;
    NlHfsStat st;
    int err;
    if (req->nargs != 2 || keys_ok(req, k_none) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "rename_file");
        return;
    }
    if (leaf_ok(req->args[1], neu) != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "name");
        return;
    }
    err = td_resolve_leaf(req->args[0], &vref, &parent, leaf, &exists, &is_dir);
    if (err) {
        reply_os(rep, err, "rename_file");
        return;
    }
    if (!exists) {
        td_reply_err(rep, fnfErr, "rename_file");
        return;
    }
    err = nl_hfs_stat(vref, parent, neu, &st);
    if (err == fnfErr) {
        err = nl_hfs_rename(vref, parent, leaf, neu);
    } else if (err) {
        reply_os(rep, err, "rename_file");
        return;
    } else if (raw_same(leaf, neu)) {
        err = 0;
    } else if (same_name(leaf, neu)) {
        err = nl_hfs_rename(vref, parent, leaf, neu);
    } else {
        td_reply_err(rep, dupFNErr, "exists");
        return;
    }
    if (err) {
        reply_os(rep, err, "rename_file");
        return;
    }
    nl_hfs_flush(vref);
    td_reply_ok(rep, "rename_file");
    key_name(rep, "NAME", neu);
    (void)is_dir;
}

static int copy_fork(short sv, long sp, const unsigned char *sn,
                     short dv, long dp, const unsigned char *dn,
                     int resource, uint32_t nbytes)
{
    short in = 0;
    short out = 0;
    uint32_t off = 0;
    unsigned long spun = 0;
    int err = 0;
    if (nbytes == 0) return 0;
    err = nl_hfs_open(sv, sp, sn, resource, fsRdPerm, &in);
    if (err) return err;
    err = nl_hfs_open(dv, dp, dn, resource, fsRdWrPerm, &out);
    if (err) {
        nl_hfs_close(in);
        return err;
    }
    while (off < nbytes) {
        uint32_t n = nbytes - off;
        if (n > (uint32_t)kChunk) n = (uint32_t)kChunk;
        err = nl_hfs_read_at(in, off, g_chunk, n);
        if (!err) err = nl_hfs_write_at(out, off, g_chunk, n);
        if (err) break;
        off += n;
        spun += n;
        if (spun >= 32768UL) {
            td_app_yield();
            spun = 0;
        }
    }
    nl_hfs_close(out);
    nl_hfs_close(in);
    return err;
}

static int read_prefix(short vref, long parent, const unsigned char *name,
                       uint8_t *dst, uint32_t n)
{
    short ref = 0;
    int err;
    if (n == 0) return 0;
    err = nl_hfs_open(vref, parent, name, 1, fsRdPerm, &ref);
    if (err) return err;
    err = nl_hfs_read_at(ref, 0, dst, n);
    nl_hfs_close(ref);
    return err;
}

static int copy_one(short sv, long sp, const unsigned char *sn,
                    short dv, long dp, const unsigned char *dn)
{
    NlHfsStat st;
    NlHfsStat info;
    uint8_t head[kKeep];
    uint32_t head_n = 0;
    int want_lock;
    int err;
    err = nl_hfs_stat(sv, sp, sn, &st);
    if (err) return err;
    if (st.is_dir) return paramErr;
    if (nl_mbin_total(st.data_len, st.rsrc_len) == 0) return TD1_ERR_TOOBIG;
    want_lock = st.locked ? 1 : 0;
    err = nl_hfs_create(dv, dp, dn);
    if (err) return err;
    err = copy_fork(sv, sp, sn, dv, dp, dn, 0, st.data_len);
    if (!err) err = copy_fork(sv, sp, sn, dv, dp, dn, 1, st.rsrc_len);
    if (!err) {
        info = st;
        info.locked = 0;
        err = nl_hfs_set_file(dv, dp, dn, &info);
    }
    if (!err && st.rsrc_len > 0) {
        head_n = st.rsrc_len < (uint32_t)kKeep ? st.rsrc_len : (uint32_t)kKeep;
        err = read_prefix(sv, sp, sn, head, head_n);
    }
    if (!err && head_n > 0) err = nl_hfs_restore_rsrc(dv, dp, dn, head, head_n);
    if (!err && want_lock) err = nl_hfs_lock(dv, dp, dn);
    if (err) {
        nl_hfs_unlock(dv, dp, dn);
        nl_hfs_delete(dv, dp, dn);
    }
    return err;
}

static int delete_tree(short vref, long parent, const unsigned char *name,
                       int is_dir, long dir_id, int depth, int unlock_files)
{
    int guard;
    if (!is_dir) {
        if (unlock_files) nl_hfs_unlock(vref, parent, name);
        return nl_hfs_delete(vref, parent, name);
    }
    if (depth >= kDepthCap) return TD1_ERR_TOOBIG;
    for (guard = 0; guard < 32767; guard++) {
        NlHfsStat st;
        int err;
        if ((guard & 7) == 0) td_app_yield();
        err = nl_hfs_catalog(vref, dir_id, 1, &st);
        if (err == fnfErr) break;
        if (err) return err;
        err = delete_tree(vref, dir_id, st.name, st.is_dir, st.dir_id, depth + 1,
                          unlock_files);
        if (err) return err;
    }
    if (guard >= 32767) return TD1_ERR_TOOBIG;
    return nl_hfs_rmdir(vref, parent, name);
}

static int scan_locked(short vref, long dir, int depth)
{
    long index;
    if (depth >= kDepthCap) return TD1_ERR_TOOBIG;
    for (index = 1; index <= 32767L; index++) {
        NlHfsStat st;
        int err;
        if ((index & 7L) == 0) td_app_yield();
        err = nl_hfs_catalog(vref, dir, (int)index, &st);
        if (err == fnfErr) return 0;
        if (err) return err;
        if (st.is_dir) {
            err = scan_locked(vref, st.dir_id, depth + 1);
            if (err) return err;
        } else if (st.locked) {
            return fLckdErr;
        } else if (nl_mbin_total(st.data_len, st.rsrc_len) == 0) {
            return TD1_ERR_TOOBIG;
        }
    }
    return TD1_ERR_TOOBIG;
}

static int copy_tree(short sv, long sdir, short dv, long dparent,
                     const unsigned char *dname, int depth)
{
    NlHfsStat made;
    long ddir;
    long index;
    int err;
    if (depth >= kDepthCap) return TD1_ERR_TOOBIG;
    err = nl_hfs_mkdir(dv, dparent, dname);
    if (err) return err;
    err = nl_hfs_stat(dv, dparent, dname, &made);
    if (err) return err;
    ddir = made.dir_id;
    for (index = 1; index <= 32767L; index++) {
        NlHfsStat st;
        if ((index & 7L) == 0) td_app_yield();
        err = nl_hfs_catalog(sv, sdir, (int)index, &st);
        if (err == fnfErr) return 0;
        if (err) break;
        if (st.is_dir)
            err = copy_tree(sv, st.dir_id, dv, ddir, st.name, depth + 1);
        else
            err = copy_one(sv, sdir, st.name, dv, ddir, st.name);
        if (err) break;
    }
    if (err == fnfErr) return 0;
    if (err) {
        int gone = delete_tree(dv, dparent, dname, 1, ddir, 0, 1);
        if (gone) return gone;
    }
    return err;
}

static void cmd_move(const Td1View *req, TdReply *rep)
{
    short sv = 0;
    short dv = 0;
    long sp = 0;
    long dd = 0;
    unsigned char leaf[64];
    unsigned char dname[64];
    int exists = 0;
    int is_dir = 0;
    int dest_dir = 0;
    NlHfsStat st;
    NlHfsStat there;
    int err;
    if (req->nargs != 2 || keys_ok(req, k_none) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "move_file");
        return;
    }
    err = td_resolve_leaf(req->args[0], &sv, &sp, leaf, &exists, &is_dir);
    if (err) {
        reply_os(rep, err, "move_file");
        return;
    }
    if (!exists) {
        td_reply_err(rep, fnfErr, "move_file");
        return;
    }
    err = nl_hfs_stat(sv, sp, leaf, &st);
    if (err) {
        reply_os(rep, err, "move_file");
        return;
    }
    err = td_resolve(req->args[1], &dv, &dd, &dest_dir, dname);
    if (err) {
        reply_os(rep, err, "move_file");
        return;
    }
    if (!dest_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    err = nl_hfs_stat(dv, dd, leaf, &there);
    if (err == 0) {
        td_reply_err(rep, dupFNErr, "exists");
        return;
    }
    if (err != fnfErr) {
        reply_os(rep, err, "move_file");
        return;
    }
    if (st.is_dir && sv == dv) {
        int inside = nl_hfs_under(sv, dd, st.dir_id);
        if (inside < 0) {
            reply_os(rep, inside, "move_file");
            return;
        }
        if (inside == 1) {
            td_reply_err(rep, badMovErr, "inside");
            return;
        }
    }
    err = nl_hfs_catmove(sv, sp, leaf, dd);
    if (err == 0) {
        nl_hfs_flush(dv);
        td_reply_ok(rep, "move_file");
        td_reply_key(rep, "FOLDER", st.is_dir ? "1" : "0");
        key_name(rep, "NAME", leaf);
        return;
    }
    if (err == badMovErr) {
        td_reply_err(rep, badMovErr, "inside");
        return;
    }
    if (err != diffVolErr) {
        if (err == fLckdErr) td_reply_err(rep, fLckdErr, "locked");
        else reply_os(rep, err, "move_file");
        return;
    }
    if (st.is_dir) {
        err = scan_locked(sv, st.dir_id, 0);
        if (err == fLckdErr) {
            td_reply_err(rep, fLckdErr, "locked");
            return;
        }
        if (err == TD1_ERR_TOOBIG) {
            td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
            return;
        }
        if (err) {
            reply_os(rep, err, "move_file");
            return;
        }
        err = copy_tree(sv, st.dir_id, dv, dd, leaf, 0);
    } else {
        if (st.locked) {
            td_reply_err(rep, fLckdErr, "locked");
            return;
        }
        if (nl_mbin_total(st.data_len, st.rsrc_len) == 0) {
            td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
            return;
        }
        err = copy_one(sv, sp, leaf, dv, dd, leaf);
    }
    if (err == TD1_ERR_TOOBIG) {
        td_reply_err(rep, err, "too big");
        return;
    }
    if (err) {
        reply_os(rep, err, "move_file");
        return;
    }
    if (st.is_dir)
        err = delete_tree(sv, sp, leaf, 1, st.dir_id, 0, 0);
    else
        err = nl_hfs_delete(sv, sp, leaf);
    if (err) {
        if (!st.is_dir) {
            nl_hfs_unlock(dv, dd, leaf);
            nl_hfs_delete(dv, dd, leaf);
        }
        reply_os(rep, err, "move_file");
        return;
    }
    nl_hfs_flush(sv);
    nl_hfs_flush(dv);
    td_reply_ok(rep, "move_file");
    td_reply_key(rep, "FOLDER", st.is_dir ? "1" : "0");
    key_name(rep, "NAME", leaf);
}

static void cmd_list_res(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    int is_dir = 0;
    unsigned char name[64];
    unsigned char typeb[4];
    const unsigned char *type = 0;
    const char *ts;
    unsigned long skip = 0;
    unsigned long limit = 32;
    int have_skip = 0;
    int have_limit = 0;
    uint32_t count = 0;
    uint32_t total = 0;
    uint32_t i;
    uint32_t lines = 0;
    int n = 0;
    int err;
    if (req->nargs != 1 || keys_ok(req, k_list) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "list_resources");
        return;
    }
    if (key_u32_opt(req, "OFFSET", &skip, &have_skip) ||
        key_u32_opt(req, "LIMIT", &limit, &have_limit)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "list_resources");
        return;
    }
    if (!have_limit) limit = 32;
    if (limit < 1 || limit > 32) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "list_resources");
        return;
    }
    ts = td_view_key(req, "TYPE");
    if (ts) {
        if (ts[0] == 0 || ts[1] == 0 || ts[2] == 0 || ts[3] == 0 || ts[4] != 0) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "list_resources");
            return;
        }
        memcpy(typeb, ts, 4);
        type = typeb;
    }
    err = td_resolve(req->args[0], &vref, &parent, &is_dir, name);
    if (err) {
        reply_os(rep, err, "list_resources");
        return;
    }
    if (is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    err = nl_res_list(vref, parent, name, type, (uint32_t)skip, (unsigned)limit,
                      g_hits, NL_RMAP_ROWS, &count, &total);
    if (err == mapReadErr) {
        td_reply_err(rep, mapReadErr, "bad map");
        return;
    }
    if (err == paramErr) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    if (err) {
        reply_os(rep, err, "list_resources");
        return;
    }
    for (i = 0; i < count; i++) {
        char type_s[8];
        char num[16];
        int at = n;
        four_text(g_hits[i].type, type_s);
        n = append_str(g_body, kBody, n, type_s);
        n = append_str(g_body, kBody, n, "\t");
        td_fmt_i(g_hits[i].id, num, (int)sizeof num);
        n = append_str(g_body, kBody, n, num);
        n = append_str(g_body, kBody, n, "\t");
        n = append_raw(g_body, kBody, n, g_hits[i].name);
        n = append_str(g_body, kBody, n, "\t");
        fmt_u32(g_hits[i].bytes, num, (int)sizeof num);
        n = append_str(g_body, kBody, n, num);
        n = append_str(g_body, kBody, n, "\r");
        if (n < 0) {
            n = at;
            break;
        }
        lines++;
    }
    td_reply_ok(rep, "list_resources");
    key_u32(rep, "COUNT", lines);
    key_u32(rep, "TOTAL", total);
    if ((uint32_t)skip + lines < total) {
        key_i(rep, "TRUNC", 1);
        key_u32(rep, "NEXT", (unsigned long)skip + lines);
    } else {
        key_i(rep, "TRUNC", 0);
    }
    if (n > 0) {
        rep->body = g_body;
        rep->body_len = n;
    }
}

static void res_err(TdReply *rep, int err, const char *cmd)
{
    if (err == NL_RES_DUP) td_reply_err(rep, TD1_ERR_SYNTAX, "duplicate");
    else if (err == NL_RES_UNAVAIL) td_reply_err(rep, TD1_ERR_UNAVAIL, "unavailable");
    else if (err == resNotFound) td_reply_err(rep, resNotFound, "not found");
    else if (err == mapReadErr) td_reply_err(rep, mapReadErr, "bad map");
    else if (err == paramErr) td_reply_err(rep, paramErr, "folder");
    else reply_os(rep, err, cmd);
}

static void cmd_get_res(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    int is_dir = 0;
    unsigned char name[64];
    unsigned char typeb[4];
    const char *ts;
    const char *ids;
    int id = 0;
    unsigned long offset = 0;
    unsigned long want = 0;
    int have_len = 0;
    uint32_t length = 0;
    int bad_len = 0;
    int bad_off = 0;
    int at_end = 0;
    NlResHit hit;
    int comp = 0;
    int err;
    char type_s[8];
    if (req->nargs != 1 || keys_ok(req, k_get) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_resource");
        return;
    }
    ts = td_view_key(req, "TYPE");
    ids = td_view_key(req, "ID");
    if (!ts || !ids || parse_i16(ids, &id)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_resource");
        return;
    }
    if (ts[0] == 0 || ts[1] == 0 || ts[2] == 0 || ts[3] == 0 || ts[4] != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_resource");
        return;
    }
    memcpy(typeb, ts, 4);
    if (key_u32_opt(req, "OFFSET", &offset, 0) ||
        key_u32_opt(req, "LENGTH", &want, &have_len)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_resource");
        return;
    }
    if (have_len && want == 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "length");
        return;
    }
    err = td_resolve(req->args[0], &vref, &parent, &is_dir, name);
    if (err) {
        reply_os(rep, err, "get_resource");
        return;
    }
    if (is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    err = nl_res_get(vref, parent, name, typeb, (short)id, 0, 0, 0, &hit, &comp);
    if (err) {
        res_err(rep, err, "get_resource");
        return;
    }
    take_range(offset, hit.bytes, want, have_len, &length, &bad_len, &bad_off, &at_end);
    if (bad_len) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "length");
        return;
    }
    if (bad_off) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "offset");
        return;
    }
    if (!at_end && length > 0) {
        err = nl_res_get(vref, parent, name, typeb, (short)id, (uint32_t)offset, length,
                         g_chunk, &hit, &comp);
        if (err) {
            res_err(rep, err, "get_resource");
            return;
        }
    }
    four_text(hit.type, type_s);
    td_reply_ok(rep, "get_resource");
    td_reply_key(rep, "TYPE", type_s);
    key_i(rep, "ID", hit.id);
    key_u32(rep, "BYTES", length);
    key_u32(rep, "TOTAL", hit.bytes);
    key_u32(rep, "OFFSET", offset);
    td_reply_key(rep, "EOF", (at_end || (uint32_t)offset + length == hit.bytes) ? "1" : "0");
    td_reply_key(rep, "COMP", comp ? "1" : "0");
    if (length > 0) {
        rep->body = g_chunk;
        rep->body_len = (int)length;
    }
}

static void cmd_menu(const Td1View *req, TdReply *rep)
{
    const char *menu;
    const char *item;
    int rc;
    int i;
    int n = 0;
    int lines = 0;
    int trunc;
    if (req->nargs != 0 || keys_ok(req, k_menu) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_menu_state");
        return;
    }
    menu = td_view_key(req, "MENU");
    item = td_view_key(req, "ITEM");
    if (item && !menu) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "item");
        return;
    }
    rc = nl_ui_menu_state(menu, item, &g_mstate, yield_cb, 0);
    if (rc < 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
        return;
    }
    if (rc == 2) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "ambiguous");
        return;
    }
    if (rc == 1) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "not found");
        return;
    }
    for (i = 0; i < g_mstate.count && i < NL_UI_STATE_ROWS; i++) {
        NlUiMenuRow *row = &g_mstate.row[i];
        char num[16];
        char cmd[2];
        int at = n;
        td_fmt_i(row->menu_id, num, (int)sizeof num);
        n = append_str(g_body, kBody, n, num);
        n = append_str(g_body, kBody, n, "\t");
        n = append_field(g_body, kBody, n, row->title);
        n = append_str(g_body, kBody, n, "\t");
        n = append_str(g_body, kBody, n, row->menu_en ? "1" : "0");
        n = append_str(g_body, kBody, n, "\t");
        td_fmt_i(row->item, num, (int)sizeof num);
        n = append_str(g_body, kBody, n, num);
        n = append_str(g_body, kBody, n, "\t");
        n = append_raw(g_body, kBody, n, row->text);
        n = append_str(g_body, kBody, n, "\t");
        n = append_str(g_body, kBody, n, row->enabled ? "1" : "0");
        n = append_str(g_body, kBody, n, "\t");
        n = append_str(g_body, kBody, n, row->checked ? "1" : "0");
        n = append_str(g_body, kBody, n, "\t");
        cmd[0] = row->cmd;
        cmd[1] = 0;
        if (row->cmd) n = append_raw(g_body, kBody, n, cmd);
        n = append_str(g_body, kBody, n, "\r");
        if (n < 0) {
            n = at;
            break;
        }
        lines++;
    }
    trunc = g_mstate.trunc || lines < g_mstate.count;
    td_reply_ok(rep, "get_menu_state");
    key_i(rep, "COUNT", lines);
    td_reply_key(rep, "APP", g_mstate.app[0] ? g_mstate.app : "?");
    key_i(rep, "TRUNC", trunc ? 1 : 0);
    if (menu && g_mstate.found) {
        td_reply_key(rep, "MENU", g_mstate.title[0] ? g_mstate.title : "?");
        key_i(rep, "ID", g_mstate.id);
    }
    if (n > 0) {
        rep->body = g_body;
        rep->body_len = n;
    }
}

int td_cmd_extra(const Td1View *req, TdReply *rep)
{
    if (!req || !rep) return 0;
    if (td_eq(req->cmd, "read_text")) cmd_read(req, rep);
    else if (td_eq(req->cmd, "write_text")) cmd_write(req, rep);
    else if (td_eq(req->cmd, "search_files")) cmd_search(req, rep);
    else if (td_eq(req->cmd, "rename_file")) cmd_rename(req, rep);
    else if (td_eq(req->cmd, "move_file")) cmd_move(req, rep);
    else if (td_eq(req->cmd, "list_resources")) cmd_list_res(req, rep);
    else if (td_eq(req->cmd, "get_resource")) cmd_get_res(req, rep);
    else if (td_eq(req->cmd, "get_menu_state")) cmd_menu(req, rep);
    else return 0;
    return 1;
}
