/* Fork-preserving file commands.
   Sprout portions Copyright (c) 2026 George Böhnisch, MIT License.
   Download reads one slice of the MacBinary II stream, the same idea as
   Sprout native/kit/transfer.c: header, data fork, pad, resource fork.
   Upload writes that stream into a temporary file and publishes it only
   when every byte has arrived. A chunk is at most kChunk bytes, which is
   the TD1 parse buffer in td_app.c, so a large file is never held whole.
   Copy moves one fork at a time through the same buffer.
   Closing a changed resource fork of at least 128 bytes makes the File
   Manager copy the catalog record onto offset 0x30. The bytes to put
   back are read before that close. They are written after the file has
   its final name and Finder info. The lock is applied after that write. */
#include "td_cmds.h"
#include "td_app.h"
#include "nillib/nl_hfs.h"
#include "nillib/nl_mbin.h"

#include <string.h>

#include <Files.h>
#include <OSUtils.h>
#include <TextUtils.h>

enum { kChunk = 4096, kRsrcKeep = 256 };

/* 0x8000 does not fit in a 16-bit signed enum. */
#define kAlias 0x8000U

static uint8_t g_chunk[kChunk];
static const char *g_why;

typedef struct Up {
    int active;
    short vref;
    long parent;
    unsigned char dest[64];
    unsigned char temp[64];
    int overwrite;
    int dest_existed;
    int have_total;
    int header_done;
    uint32_t total;
    uint32_t got;
    uint8_t hdr[NL_MBIN_HDR];
    NlMbinInfo info;
    NlMbinLayout lay;
    short data_ref;
    short rsrc_ref;
    uint32_t data_got;
    uint32_t rsrc_got;
} Up;

static Up g_up;

static void xfer_clear(void)
{
    if (g_up.data_ref) {
        nl_hfs_close(g_up.data_ref);
        g_up.data_ref = 0;
    }
    if (g_up.rsrc_ref) {
        nl_hfs_close(g_up.rsrc_ref);
        g_up.rsrc_ref = 0;
    }
    if (g_up.temp[0]) {
        /* set_file may have locked the temp. Delete leaves a lock in place. */
        nl_hfs_unlock(g_up.vref, g_up.parent, g_up.temp);
        nl_hfs_delete(g_up.vref, g_up.parent, g_up.temp);
        g_up.temp[0] = 0;
    }
    memset(&g_up, 0, sizeof g_up);
}

void td_files_reset(void)
{
    xfer_clear();
}

static int fail_why(int err, const char *why)
{
    g_why = why;
    return err;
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

static void key_four(TdReply *rep, const char *key, const unsigned char *p)
{
    char b[5];
    int i;
    for (i = 0; i < 4; i++) {
        unsigned char c = p[i];
        if (c < 32 || c == 127) c = '?';
        b[i] = (char)c;
    }
    b[4] = 0;
    td_reply_key(rep, key, b);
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

static void keys_stat(TdReply *rep, const NlHfsStat *st)
{
    key_four(rep, "TYPE", st->type);
    key_four(rep, "CREATOR", st->creator);
    key_u32(rep, "FLAGS", st->flags);
    key_u32(rep, "DATA", st->data_len);
    key_u32(rep, "RSRC", st->rsrc_len);
    key_u32(rep, "CREATED", st->created);
    key_u32(rep, "MODIFIED", st->modified);
    td_reply_key(rep, "FOLDER", st->is_dir ? "1" : "0");
    td_reply_key(rep, "LOCKED", st->locked ? "1" : "0");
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
    if (have) *have = s != NULL;
    if (!s) {
        *out = 0;
        return 0;
    }
    return parse_u32(s, out);
}

static int only_keys(const Td1View *req, const char *a, const char *b, const char *c)
{
    int i;
    for (i = 0; i < req->nkeys; i++) {
        const char *k = req->keys[i];
        if (a && td_eq(k, a)) continue;
        if (b && td_eq(k, b)) continue;
        if (c && td_eq(k, c)) continue;
        return -1;
    }
    return 0;
}

static int no_body(const Td1View *req)
{
    return !req->body || req->body_len == 0;
}

static int same_name(const unsigned char *a, const unsigned char *b)
{
    return EqualString(a, b, 0, 1) ? 1 : 0;
}

static void pset(unsigned char *dst, const unsigned char *src)
{
    int n = src[0];
    if (n > 31) n = 31;
    dst[0] = (unsigned char)n;
    if (n > 0) memcpy(dst + 1, src + 1, (size_t)n);
}

static void hex_name(unsigned char *dst, unsigned long n, int backup)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;
    dst[1] = 'T';
    dst[2] = 'D';
    dst[3] = backup ? 'o' : 'm';
    dst[4] = 'b';
    for (i = 0; i < 8; i++)
        dst[5 + i] = (unsigned char)hex[(n >> (28 - 4 * i)) & 15UL];
    dst[0] = 12;
}

static int fork_limit(uint32_t data_len, uint32_t rsrc_len)
{
    if (nl_mbin_total(data_len, rsrc_len) == 0) return TD1_ERR_TOOBIG;
    return 0;
}

static void reply_os(TdReply *rep, int err, const char *text)
{
    if (err == 0) td_reply_ok(rep, text);
    else td_reply_err(rep, err, text);
}

static int stat_path(const char *path, short *vref, long *parent, int *is_dir,
                     unsigned char name[64], NlHfsStat *st)
{
    int err = td_resolve(path, vref, parent, is_dir, name);
    if (err) return err;
    if (*is_dir) return nl_hfs_stat_dir(*vref, *parent, st);
    return nl_hfs_stat(*vref, *parent, name, st);
}

static void cmd_info(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    int is_dir = 0;
    unsigned char name[64];
    NlHfsStat st;
    int err;
    if (req->nargs != 1 || only_keys(req, NULL, NULL, NULL) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_file_info");
        return;
    }
    err = stat_path(req->args[0], &vref, &parent, &is_dir, name, &st);
    if (err) {
        reply_os(rep, err, "get_file_info");
        return;
    }
    td_reply_ok(rep, "get_file_info");
    keys_stat(rep, &st);
}

static int fill_span(short vref, long parent, const unsigned char *name, int resource,
                     uint32_t region_at, uint32_t region_end, uint32_t a, uint32_t b)
{
    uint32_t lo;
    uint32_t hi;
    short ref = 0;
    int err;
    lo = a > region_at ? a : region_at;
    hi = b < region_end ? b : region_end;
    if (hi <= lo) return 0;
    err = nl_hfs_open(vref, parent, name, resource, fsRdPerm, &ref);
    if (err) return err;
    err = nl_hfs_read_at(ref, lo - region_at, g_chunk + (lo - a), hi - lo);
    nl_hfs_close(ref);
    return err;
}

static void cmd_download(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    int is_dir = 0;
    unsigned char name[64];
    NlHfsStat st;
    NlMbinInfo info;
    NlMbinLayout lay;
    unsigned long offset = 0;
    unsigned long want = 0;
    int have_off = 0;
    int have_len = 0;
    uint32_t total;
    uint32_t length;
    uint32_t remain;
    int err;
    if (req->nargs != 1 || only_keys(req, "OFFSET", "LENGTH", NULL) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "download_file");
        return;
    }
    if (key_u32_opt(req, "OFFSET", &offset, &have_off) ||
        key_u32_opt(req, "LENGTH", &want, &have_len)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "download_file");
        return;
    }
    if (have_len && want == 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "length");
        return;
    }
    err = stat_path(req->args[0], &vref, &parent, &is_dir, name, &st);
    if (err) {
        reply_os(rep, err, "download_file");
        return;
    }
    if (is_dir || st.is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    if (fork_limit(st.data_len, st.rsrc_len)) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    memset(&info, 0, sizeof info);
    info.name_len = st.name[0];
    if (info.name_len < 1 || info.name_len > 31) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "name");
        return;
    }
    memcpy(info.name, st.name + 1, (size_t)info.name_len);
    memcpy(info.type, st.type, 4);
    memcpy(info.creator, st.creator, 4);
    info.flags = st.flags;
    info.vpos = st.vpos;
    info.hpos = st.hpos;
    info.fldr = st.fldr;
    info.locked = st.locked;
    info.data_len = st.data_len;
    info.rsrc_len = st.rsrc_len;
    info.created = st.created;
    info.modified = st.modified;
    nl_mbin_layout(info.data_len, info.rsrc_len, &lay);
    total = lay.total;
    if (offset > (unsigned long)total) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "offset");
        return;
    }
    remain = total - (uint32_t)offset;
    length = have_len ? (uint32_t)want : (uint32_t)kChunk;
    if (length > (uint32_t)kChunk) length = (uint32_t)kChunk;
    if (length > remain) length = remain;
    if (length > 0) {
        uint8_t hdr[NL_MBIN_HDR];
        uint32_t a = (uint32_t)offset;
        uint32_t b = a + length;
        memset(g_chunk, 0, (size_t)length);
        if (a < (uint32_t)NL_MBIN_HDR) {
            uint32_t hi = b < (uint32_t)NL_MBIN_HDR ? b : (uint32_t)NL_MBIN_HDR;
            if (nl_mbin_header(hdr, &info) != 0) {
                td_reply_err(rep, TD1_ERR_SYNTAX, "macbinary");
                return;
            }
            memcpy(g_chunk, hdr + a, (size_t)(hi - a));
        }
        err = fill_span(vref, parent, name, 0, lay.data_at, lay.data_end, a, b);
        if (!err)
            err = fill_span(vref, parent, name, 1, lay.rsrc_at, lay.rsrc_end, a, b);
        if (err) {
            reply_os(rep, err, "download_file");
            return;
        }
    }
    td_reply_ok(rep, "download_file");
    key_u32(rep, "TOTAL", total);
    key_u32(rep, "OFFSET", offset);
    key_u32(rep, "BYTES", length);
    td_reply_key(rep, "EOF", (uint32_t)offset + length == total ? "1" : "0");
    if (length > 0) {
        rep->body = g_chunk;
        rep->body_len = (int)length;
    }
}

static int open_stage(void)
{
    uint32_t data_len;
    uint32_t rsrc_len;
    uint32_t canon;
    NlMbinInfo info;
    unsigned long tick;
    int i;
    int err;
    int made = 0;
    data_len = ((uint32_t)g_up.hdr[83] << 24) | ((uint32_t)g_up.hdr[84] << 16) |
               ((uint32_t)g_up.hdr[85] << 8) | (uint32_t)g_up.hdr[86];
    rsrc_len = ((uint32_t)g_up.hdr[87] << 24) | ((uint32_t)g_up.hdr[88] << 16) |
               ((uint32_t)g_up.hdr[89] << 8) | (uint32_t)g_up.hdr[90];
    canon = nl_mbin_total(data_len, rsrc_len);
    if (canon == 0) return fail_why(TD1_ERR_TOOBIG, "too big");
    if (g_up.have_total) {
        if (nl_mbin_parse(g_up.hdr, g_up.total, &info) != 0) {
            if (nl_mbin_parse(g_up.hdr, canon, &info) != 0)
                return fail_why(TD1_ERR_SYNTAX, "macbinary");
            return fail_why(TD1_ERR_SYNTAX, "size");
        }
    } else {
        if (nl_mbin_parse(g_up.hdr, canon, &info) != 0)
            return fail_why(TD1_ERR_SYNTAX, "macbinary");
        g_up.total = canon;
        g_up.have_total = 1;
    }
    g_up.info = info;
    nl_mbin_layout(info.data_len, info.rsrc_len, &g_up.lay);
    tick = TickCount();
    for (i = 0; i < 8; i++) {
        hex_name(g_up.temp, tick + (unsigned long)i, 0);
        if (same_name(g_up.temp, g_up.dest)) continue;
        err = nl_hfs_create(g_up.vref, g_up.parent, g_up.temp);
        if (err == dupFNErr) continue;
        if (err) {
            g_up.temp[0] = 0;
            return fail_why(err, "upload_file");
        }
        made = 1;
        break;
    }
    if (!made) {
        g_up.temp[0] = 0;
        return fail_why(dupFNErr, "upload_file");
    }
    if (info.data_len > 0) {
        err = nl_hfs_open(g_up.vref, g_up.parent, g_up.temp, 0, fsRdWrPerm, &g_up.data_ref);
        if (err) return fail_why(err, "upload_file");
    }
    if (info.rsrc_len > 0) {
        err = nl_hfs_open(g_up.vref, g_up.parent, g_up.temp, 1, fsRdWrPerm, &g_up.rsrc_ref);
        if (err) return fail_why(err, "upload_file");
    }
    g_up.header_done = 1;
    return 0;
}

static int take_bytes(const uint8_t *p, uint32_t n)
{
    uint32_t i = 0;
    while (i < n) {
        if (!g_up.header_done) {
            uint32_t room = (uint32_t)NL_MBIN_HDR - g_up.got;
            uint32_t m = n - i;
            int err;
            if (g_up.got >= (uint32_t)NL_MBIN_HDR)
                return fail_why(TD1_ERR_SYNTAX, "macbinary");
            if (m > room) m = room;
            memcpy(g_up.hdr + g_up.got, p + i, (size_t)m);
            g_up.got += m;
            i += m;
            if (g_up.got < (uint32_t)NL_MBIN_HDR) return 0;
            err = open_stage();
            if (err) return err;
            continue;
        }
        if (g_up.got >= g_up.total)
            return fail_why(TD1_ERR_SYNTAX, "size");
        {
            uint32_t off = g_up.got;
            uint32_t limit;
            uint32_t m;
            int kind;
            int err = 0;
            if (off < g_up.lay.data_end) {
                kind = 0;
                limit = g_up.lay.data_end;
            } else if (off < g_up.lay.rsrc_at) {
                kind = 1;
                limit = g_up.lay.rsrc_at;
            } else if (off < g_up.lay.rsrc_end) {
                kind = 2;
                limit = g_up.lay.rsrc_end;
            } else {
                kind = 3;
                limit = g_up.total;
            }
            if (limit > g_up.total) limit = g_up.total;
            m = limit - off;
            if (m > n - i) m = n - i;
            if (m == 0) return fail_why(TD1_ERR_SYNTAX, "size");
            if (kind == 0) {
                if (!g_up.data_ref) return fail_why(ioErr, "upload_file");
                err = nl_hfs_write_at(g_up.data_ref, g_up.data_got, p + i, m);
                if (err) return fail_why(err, "upload_file");
                g_up.data_got += m;
            } else if (kind == 2) {
                if (!g_up.rsrc_ref) return fail_why(ioErr, "upload_file");
                err = nl_hfs_write_at(g_up.rsrc_ref, g_up.rsrc_got, p + i, m);
                if (err) return fail_why(err, "upload_file");
                g_up.rsrc_got += m;
            }
            g_up.got += m;
            i += m;
        }
    }
    return 0;
}

static int seal_published(const uint8_t *head, uint32_t head_n, int want_lock)
{
    int err;
    if (head_n > 0) {
        err = nl_hfs_restore_rsrc(g_up.vref, g_up.parent, g_up.dest, head, head_n);
        if (err) return fail_why(err, "upload_file");
    }
    if (want_lock) {
        err = nl_hfs_lock(g_up.vref, g_up.parent, g_up.dest);
        if (err) return fail_why(err, "upload_file");
    }
    return 0;
}

static int publish(int *stranded, unsigned char stranded_name[64])
{
    NlHfsStat st;
    NlHfsStat got;
    unsigned char backup[64];
    uint8_t head[kRsrcKeep];
    uint32_t head_n = 0;
    unsigned long tick;
    int i;
    int err;
    int made = 0;
    int want_lock;
    *stranded = 0;
    stranded_name[0] = 0;
    want_lock = g_up.info.locked ? 1 : 0;
    /* The close below is what writes the catalog copy. Read first. */
    if (g_up.info.rsrc_len > 0) {
        if (!g_up.rsrc_ref) return fail_why(ioErr, "upload_file");
        head_n = g_up.info.rsrc_len < (uint32_t)kRsrcKeep
                     ? g_up.info.rsrc_len : (uint32_t)kRsrcKeep;
        err = nl_hfs_read_at(g_up.rsrc_ref, 0, head, head_n);
        if (err) return fail_why(err, "upload_file");
    }
    if (g_up.data_ref) {
        nl_hfs_close(g_up.data_ref);
        g_up.data_ref = 0;
    }
    if (g_up.rsrc_ref) {
        nl_hfs_close(g_up.rsrc_ref);
        g_up.rsrc_ref = 0;
    }
    if (g_up.data_got != g_up.info.data_len || g_up.rsrc_got != g_up.info.rsrc_len)
        return fail_why(ioErr, "upload_file");
    err = nl_hfs_stat(g_up.vref, g_up.parent, g_up.temp, &got);
    if (err) return fail_why(err, "upload_file");
    if (got.data_len != g_up.info.data_len || got.rsrc_len != g_up.info.rsrc_len)
        return fail_why(ioErr, "upload_file");
    memset(&st, 0, sizeof st);
    memcpy(st.type, g_up.info.type, 4);
    memcpy(st.creator, g_up.info.creator, 4);
    st.flags = g_up.info.flags;
    st.vpos = g_up.info.vpos;
    st.hpos = g_up.info.hpos;
    st.fldr = g_up.info.fldr;
    /* Dates, including a non-zero pair, come from the MacBinary header.
       The lock waits until the resource fork has been repaired.
       PBHRename rejects a locked file. */
    st.locked = 0;
    st.created = g_up.info.created;
    st.modified = g_up.info.modified;
    err = nl_hfs_set_file(g_up.vref, g_up.parent, g_up.temp, &st);
    if (err) return fail_why(err, "upload_file");
    if (!g_up.dest_existed) {
        err = nl_hfs_rename(g_up.vref, g_up.parent, g_up.temp, g_up.dest);
        if (err) return fail_why(err, "upload_file");
        g_up.temp[0] = 0;
        err = seal_published(head, head_n, want_lock);
        if (err) return err;
        nl_hfs_flush(g_up.vref);
        return 0;
    }
    tick = TickCount();
    for (i = 0; i < 8; i++) {
        hex_name(backup, tick + (unsigned long)i + 16UL, 1);
        if (same_name(backup, g_up.dest) || same_name(backup, g_up.temp)) continue;
        err = nl_hfs_rename(g_up.vref, g_up.parent, g_up.dest, backup);
        if (err == dupFNErr) continue;
        if (err) return fail_why(err, "upload_file");
        made = 1;
        break;
    }
    if (!made) return fail_why(dupFNErr, "upload_file");
    err = nl_hfs_rename(g_up.vref, g_up.parent, g_up.temp, g_up.dest);
    if (err) {
        int back = nl_hfs_rename(g_up.vref, g_up.parent, backup, g_up.dest);
        if (back != 0) {
            pset(stranded_name, backup);
            *stranded = 1;
        }
        return fail_why(err, "rename");
    }
    g_up.temp[0] = 0;
    err = seal_published(head, head_n, want_lock);
    if (err) {
        pset(stranded_name, backup);
        *stranded = 1;
        return err;
    }
    nl_hfs_unlock(g_up.vref, g_up.parent, backup);
    err = nl_hfs_delete(g_up.vref, g_up.parent, backup);
    nl_hfs_flush(g_up.vref);
    if (err) {
        pset(stranded_name, backup);
        *stranded = 1;
    }
    return 0;
}

static void reply_upload(TdReply *rep, int done, int stranded, const unsigned char *left)
{
    td_reply_ok(rep, "upload_file");
    key_u32(rep, "OFFSET", g_up.got);
    if (g_up.have_total) key_u32(rep, "TOTAL", g_up.total);
    td_reply_key(rep, "EOF", done ? "1" : "0");
    if (done) {
        key_u32(rep, "DATA", g_up.info.data_len);
        key_u32(rep, "RSRC", g_up.info.rsrc_len);
        key_four(rep, "TYPE", g_up.info.type);
        key_four(rep, "CREATOR", g_up.info.creator);
        key_u32(rep, "FLAGS", g_up.info.flags);
        if (stranded && left && left[0]) key_name(rep, "LEFT", left);
    }
}

static void cmd_upload(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    unsigned char leaf[64];
    int exists = 0;
    int is_dir = 0;
    unsigned long offset = 0;
    unsigned long total = 0;
    int have_off = 0;
    int have_total = 0;
    int overwrite = 0;
    uint32_t n;
    uint32_t cap;
    int err;
    int stranded = 0;
    unsigned char left[64];
    int fresh;
    g_why = 0;
    left[0] = 0;
    if (req->nargs != 1 || only_keys(req, "OFFSET", "TOTAL", "OVERWRITE")) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "upload_file");
        return;
    }
    if (key_u32_opt(req, "OFFSET", &offset, &have_off) ||
        key_u32_opt(req, "TOTAL", &total, &have_total)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "upload_file");
        return;
    }
    {
        const char *ow = td_view_key(req, "OVERWRITE");
        if (ow) {
            if (ow[0] == '1' && ow[1] == 0) overwrite = 1;
            else if (ow[0] == '0' && ow[1] == 0) overwrite = 0;
            else {
                td_reply_err(rep, TD1_ERR_SYNTAX, "overwrite");
                return;
            }
        }
    }
    if (!req->body || req->body_len <= 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "body");
        return;
    }
    if (req->body_len > kChunk) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    cap = 128U + (uint32_t)NL_MBIN_MAX + 254U;
    if (have_total && (total < 128UL || total > (unsigned long)cap)) {
        td_reply_err(rep, total < 128UL ? TD1_ERR_SYNTAX : TD1_ERR_TOOBIG,
                     total < 128UL ? "size" : "too big");
        return;
    }
    err = td_resolve_leaf(req->args[0], &vref, &parent, leaf, &exists, &is_dir);
    if (err) {
        reply_os(rep, err, "upload_file");
        return;
    }
    fresh = !g_up.active || offset == 0;
    if (!fresh) {
        if (vref != g_up.vref || parent != g_up.parent || !same_name(leaf, g_up.dest)) {
            td_reply_err(rep, TD1_ERR_BUSY, "busy");
            return;
        }
        if (overwrite != g_up.overwrite || (unsigned long)g_up.got != offset) {
            xfer_clear();
            td_reply_err(rep, TD1_ERR_SYNTAX, "offset");
            return;
        }
        if (have_total && g_up.have_total && (uint32_t)total != g_up.total) {
            xfer_clear();
            td_reply_err(rep, TD1_ERR_SYNTAX, "size");
            return;
        }
        if (have_total && !g_up.have_total) {
            g_up.have_total = 1;
            g_up.total = (uint32_t)total;
        }
    } else {
        NlHfsStat st;
        if (offset != 0) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "offset");
            return;
        }
        xfer_clear();
        if (exists && is_dir) {
            td_reply_err(rep, paramErr, "folder");
            return;
        }
        if (exists) {
            err = nl_hfs_stat(vref, parent, leaf, &st);
            if (err) {
                reply_os(rep, err, "upload_file");
                return;
            }
            if (st.flags & kAlias) {
                td_reply_err(rep, TD1_ERR_DENIED, "alias");
                return;
            }
            if (!overwrite) {
                td_reply_err(rep, dupFNErr, "exists");
                return;
            }
        }
        g_up.active = 1;
        g_up.vref = vref;
        g_up.parent = parent;
        pset(g_up.dest, leaf);
        g_up.overwrite = overwrite;
        g_up.dest_existed = exists;
        if (have_total) {
            g_up.have_total = 1;
            g_up.total = (uint32_t)total;
        }
    }
    n = (uint32_t)req->body_len;
    if (g_up.have_total && n > g_up.total - g_up.got) {
        xfer_clear();
        td_reply_err(rep, TD1_ERR_SYNTAX, "size");
        return;
    }
    err = take_bytes(req->body, n);
    if (err) {
        xfer_clear();
        td_reply_err(rep, err, g_why ? g_why : "upload_file");
        return;
    }
    if (g_up.header_done && g_up.got == g_up.total) {
        err = publish(&stranded, left);
        if (err) {
            int code = err;
            const char *why = g_why ? g_why : "upload_file";
            xfer_clear();
            td_reply_err(rep, code, why);
            if (stranded) key_name(rep, "LEFT", left);
            return;
        }
        reply_upload(rep, 1, stranded, left);
        xfer_clear();
        return;
    }
    reply_upload(rep, 0, 0, 0);
}

static void cmd_mkdir(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    unsigned char leaf[64];
    int exists = 0;
    int is_dir = 0;
    int err;
    if (req->nargs != 1 || only_keys(req, NULL, NULL, NULL) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "create_folder");
        return;
    }
    err = td_resolve_leaf(req->args[0], &vref, &parent, leaf, &exists, &is_dir);
    if (err) {
        reply_os(rep, err, "create_folder");
        return;
    }
    if (exists) {
        td_reply_err(rep, dupFNErr, "exists");
        return;
    }
    err = nl_hfs_mkdir(vref, parent, leaf);
    if (err) {
        reply_os(rep, err, "create_folder");
        return;
    }
    nl_hfs_flush(vref);
    td_reply_ok(rep, "create_folder");
    td_reply_key(rep, "FOLDER", "1");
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

static int read_rsrc_prefix(short vref, long parent, const unsigned char *name,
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

static void cmd_copy(const Td1View *req, TdReply *rep)
{
    short sv = 0;
    short dv = 0;
    long sp = 0;
    long dp = 0;
    int sdir = 0;
    unsigned char sname[64];
    unsigned char dleaf[64];
    int exists = 0;
    int is_dir = 0;
    NlHfsStat st;
    NlHfsStat info;
    uint8_t head[kRsrcKeep];
    uint32_t head_n = 0;
    int want_lock;
    int err;
    if (req->nargs != 2 || only_keys(req, NULL, NULL, NULL) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "copy_file");
        return;
    }
    err = stat_path(req->args[0], &sv, &sp, &sdir, sname, &st);
    if (err) {
        reply_os(rep, err, "copy_file");
        return;
    }
    if (sdir || st.is_dir) {
        td_reply_err(rep, paramErr, "folder");
        return;
    }
    if (fork_limit(st.data_len, st.rsrc_len)) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    want_lock = st.locked ? 1 : 0;
    err = td_resolve_leaf(req->args[1], &dv, &dp, dleaf, &exists, &is_dir);
    if (err) {
        reply_os(rep, err, "copy_file");
        return;
    }
    if (exists) {
        td_reply_err(rep, dupFNErr, "exists");
        return;
    }
    err = nl_hfs_create(dv, dp, dleaf);
    if (err) {
        reply_os(rep, err, "copy_file");
        return;
    }
    err = copy_fork(sv, sp, sname, dv, dp, dleaf, 0, st.data_len);
    if (!err) err = copy_fork(sv, sp, sname, dv, dp, dleaf, 1, st.rsrc_len);
    if (!err) {
        info = st;
        info.locked = 0;
        err = nl_hfs_set_file(dv, dp, dleaf, &info);
    }
    if (!err && st.rsrc_len > 0) {
        head_n = st.rsrc_len < (uint32_t)kRsrcKeep
                     ? st.rsrc_len : (uint32_t)kRsrcKeep;
        err = read_rsrc_prefix(sv, sp, sname, head, head_n);
    }
    if (!err && head_n > 0)
        err = nl_hfs_restore_rsrc(dv, dp, dleaf, head, head_n);
    if (!err && want_lock) err = nl_hfs_lock(dv, dp, dleaf);
    if (err) {
        nl_hfs_unlock(dv, dp, dleaf);
        nl_hfs_delete(dv, dp, dleaf);
        reply_os(rep, err, "copy_file");
        return;
    }
    nl_hfs_flush(dv);
    td_reply_ok(rep, "copy_file");
    keys_stat(rep, &st);
}

static void cmd_delete(const Td1View *req, TdReply *rep)
{
    short vref = 0;
    long parent = 0;
    int is_dir = 0;
    unsigned char name[64];
    int err;
    if (req->nargs != 1 || only_keys(req, NULL, NULL, NULL) || !no_body(req)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "delete_file");
        return;
    }
    err = td_resolve(req->args[0], &vref, &parent, &is_dir, name);
    if (err) {
        reply_os(rep, err, "delete_file");
        return;
    }
    if (is_dir) {
        td_reply_err(rep, TD1_ERR_DENIED, "folder");
        return;
    }
    err = nl_hfs_delete(vref, parent, name);
    if (err == paramErr) {
        td_reply_err(rep, TD1_ERR_DENIED, "folder");
        return;
    }
    if (err) {
        reply_os(rep, err, "delete_file");
        return;
    }
    nl_hfs_flush(vref);
    td_reply_ok(rep, "delete_file");
}

int td_cmd_files(const Td1View *req, TdReply *rep)
{
    if (!req || !rep) return 0;
    if (td_eq(req->cmd, "get_file_info")) cmd_info(req, rep);
    else if (td_eq(req->cmd, "download_file")) cmd_download(req, rep);
    else if (td_eq(req->cmd, "upload_file")) cmd_upload(req, rep);
    else if (td_eq(req->cmd, "create_folder")) cmd_mkdir(req, rep);
    else if (td_eq(req->cmd, "copy_file")) cmd_copy(req, rep);
    else if (td_eq(req->cmd, "delete_file")) cmd_delete(req, rep);
    else return 0;
    return 1;
}
