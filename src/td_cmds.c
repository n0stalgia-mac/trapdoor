/* Toolbox commands. The session core calls this; it does not own the socket. */
#include "td_cmds.h"

#include "td_app.h"
#include "td_input.h"
#include "td_keys.h"
#include "td_shot.h"
#include "nillib/nl_ae.h"
#include "nillib/nl_crsr.h"
#include "nillib/nl_info.h"
#include "nillib/nl_osa.h"
#include "nillib/nl_front.h"
#include "nillib/nl_scrap.h"
#include "nillib/nl_ui.h"

#include <string.h>

#include <Events.h>
#include <Files.h>
#include <LowMem.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Processes.h>
#include <Quickdraw.h>
#include <TextUtils.h>

#if TARGET_CPU_68K
/*
 * Selector 0x39 is GetProcessFromLayer. Apple's glue pushes a layer of -1,
 * meaning the front process, then the selector (Processes.a _GetFrontProcess).
 * The trap pops that long with the PSN pointer. A bare selector leaves the
 * layer as the PSN pointer, so the call returns procNotFound and pops four
 * bytes the caller did not push.
 * 0x2F3C 0xFFFF 0xFFFF is move.l #-1,-(sp).
 */
pascal OSErr GetFrontProcess(ProcessSerialNumber *psn)
    M68K_INLINE(0x2F3C, 0xFFFF, 0xFFFF, 0x3F3C, 0x0039, 0xA88F);
#else
pascal OSErr GetFrontProcess(ProcessSerialNumber *psn);
#endif

enum { kRoot = 2, kCompMax = 48, kListCap = 16384, kTypeMax = 100 };

static uint8_t g_body[kListCap];
static NlFrontList g_wins;
static union {
    NlUiBar bar;
    NlUiItems items;
    NlUiRows rows;
} g_ui;
static int g_dirty;
static int g_posted;
static int g_have_before;
static ProcessSerialNumber g_before;
static unsigned long g_told;

/* Who owned the topmost window at the last click, sampled before it.
   Unset means the last input was not a click, so a hilited window may
   still be adopted. Anything else must not call SetFrontProcess unless
   the sample says the point belongs to Trapdoor. */
enum {
    kHitUnset = 0,
    kHitSelf = 1,
    kHitFrontOther = 2,
    kHitBack = 3,
    kHitDesk = 4,
    kHitUnknown = 5
};
static int g_hit;

static int front_is(ProcessSerialNumber *psn);
static int wait_front(ProcessSerialNumber *psn);
static void after_point(int x, int y);
static void note_posted(void);
static int classify_point(int x, int y);
static int append_raw(uint8_t *dst, int cap, int n, const char *s);

typedef struct Comp {
    unsigned char len;
    unsigned char b[32];
} Comp;

static int parse_int(const char *s, int *out)
{
    int sign = 1;
    long n = 0;
    if (!s || !s[0] || !out) return -1;
    if (*s == '+') s++;
    else if (*s == '-') {
        sign = -1;
        s++;
    }
    if (!*s) return -1;
    while (*s) {
        if (*s < '0' || *s > '9') return -1;
        n = n * 10 + (*s - '0');
        if (n > 32767) return -1;
        s++;
    }
    *out = (int)(sign * n);
    return 0;
}

static int append_bytes(uint8_t *dst, int cap, int n, const void *src, int len)
{
    const unsigned char *p = (const unsigned char *)src;
    int i;
    if (n < 0 || len < 0 || n + len >= cap) return -1;
    for (i = 0; i < len; i++) dst[n++] = p[i];
    dst[n] = 0;
    return n;
}

static int append_str(uint8_t *dst, int cap, int n, const char *s)
{
    return append_bytes(dst, cap, n, s, (int)strlen(s));
}

static int p_eq(const unsigned char *ps, const Comp *c)
{
    int i;
    int n = ps[0];
    if (n != (int)c->len) return 0;
    for (i = 0; i < n; i++) {
        unsigned char a = ps[1 + i];
        unsigned char b = c->b[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
        if (a != b) return 0;
    }
    return 1;
}

static int split_path(const char *path, Comp *c, int maxc, int *nout, int *abs, int *want_dir)
{
    const unsigned char *p = (const unsigned char *)path;
    int n = 0;
    if (!p || !p[0]) return -1;
    if (p[0] == ':' && p[1] == 0) {
        *nout = 0;
        *abs = 0;
        *want_dir = 1;
        return 0;
    }
    *abs = (p[0] != ':' && strchr(path, ':') != NULL);
    *want_dir = 0;
    if (*p == ':') p++;
    while (*p) {
        int L = 0;
        if (n >= maxc) return -1;
        if (*p == ':') {
            c[n].len = 0;
            n++;
            p++;
            if (*p == 0) *want_dir = 1;
            continue;
        }
        while (p[L] && p[L] != ':') {
            if (L >= 31) return -1;
            c[n].b[L] = p[L];
            L++;
        }
        c[n].len = (unsigned char)L;
        n++;
        p += L;
        if (*p == ':') {
            p++;
            if (*p == 0) *want_dir = 1;
        }
    }
    *nout = n;
    return n > 0 ? 0 : -1;
}

static int cur_dir(short *vref, long *dir)
{
    WDPBRec wd;
    OSErr err;
    memset(&wd, 0, sizeof wd);
    err = PBHGetVolSync(&wd);
    if (err != noErr) return err;
    *vref = wd.ioVRefNum;
    *dir = wd.ioWDDirID;
    if (*dir < kRoot) *dir = kRoot;
    return 0;
}

static int find_vol(const Comp *c, short *vref)
{
    int idx;
    for (idx = 1; idx < 64; idx++) {
        HParamBlockRec pb;
        Str255 name;
        OSErr err;
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = (short)idx;
        err = PBHGetVInfoSync(&pb);
        if (err == nsvErr) return nsvErr;
        if (err != noErr) return err;
        if (p_eq(name, c)) {
            *vref = pb.volumeParam.ioVRefNum;
            return 0;
        }
    }
    return nsvErr;
}

static int lookup_name(short vref, long dir, const Comp *c, int *is_dir, long *newdir)
{
    CInfoPBRec pb;
    Str255 name;
    OSErr err;
    if (!c || c->len == 0 || c->len > 31) return TD1_ERR_SYNTAX;
    name[0] = c->len;
    memcpy(name + 1, c->b, c->len);
    memset(&pb, 0, sizeof pb);
    pb.hFileInfo.ioNamePtr = name;
    pb.hFileInfo.ioVRefNum = vref;
    pb.hFileInfo.ioFDirIndex = 0;
    pb.hFileInfo.ioDirID = dir;
    err = PBGetCatInfoSync(&pb);
    if (err != noErr) return err;
    if (pb.hFileInfo.ioFlAttrib & 0x10) {
        *is_dir = 1;
        *newdir = pb.dirInfo.ioDrDirID;
    } else {
        *is_dir = 0;
        *newdir = dir;
    }
    return 0;
}

static int parent_dir(short vref, long *dir)
{
    CInfoPBRec pb;
    Str255 name;
    OSErr err;
    if (*dir <= kRoot) {
        *dir = kRoot;
        return 0;
    }
    memset(&pb, 0, sizeof pb);
    pb.hFileInfo.ioNamePtr = name;
    pb.hFileInfo.ioVRefNum = vref;
    pb.hFileInfo.ioFDirIndex = -1;
    pb.hFileInfo.ioDirID = *dir;
    err = PBGetCatInfoSync(&pb);
    if (err != noErr) return err;
    if (pb.dirInfo.ioDrParID >= kRoot) *dir = pb.dirInfo.ioDrParID;
    else *dir = kRoot;
    return 0;
}

/* file_name is a Pascal string when the path names a file. dir is the
   directory, or the file's parent. */
static int resolve(const char *path, short *vref, long *dir, int *is_dir, Str63 file_name)
{
    Comp comp[kCompMax];
    int n = 0;
    int abs = 0;
    int want_dir = 0;
    int i;
    int i0;
    int err;
    if (split_path(path, comp, kCompMax, &n, &abs, &want_dir) != 0) return TD1_ERR_SYNTAX;
    if (abs) {
        if (n < 1) return TD1_ERR_SYNTAX;
        err = find_vol(&comp[0], vref);
        if (err) return err;
        *dir = kRoot;
        i0 = 1;
    } else {
        err = cur_dir(vref, dir);
        if (err) return err;
        i0 = 0;
    }
    *is_dir = 1;
    file_name[0] = 0;
    for (i = i0; i < n; i++) {
        long parent = *dir;
        long neu = *dir;
        int item_dir = 1;
        if (comp[i].len == 0) {
            err = parent_dir(*vref, dir);
            if (err) return err;
            *is_dir = 1;
            continue;
        }
        err = lookup_name(*vref, parent, &comp[i], &item_dir, &neu);
        if (err) return err;
        if (item_dir) {
            *dir = neu;
            *is_dir = 1;
        } else {
            if (i != n - 1 || want_dir) return fnfErr;
            file_name[0] = comp[i].len;
            memcpy(file_name + 1, comp[i].b, comp[i].len);
            *dir = parent;
            *is_dir = 0;
        }
    }
    return 0;
}

int td_resolve(const char *path, short *vref, long *dir, int *is_dir, unsigned char file_name[64])
{
    return resolve(path, vref, dir, is_dir, file_name);
}

/* Parent of the last component, which may be absent. A volume by itself
   has no leaf. *dir stays the parent when the leaf is a directory. */
int td_resolve_leaf(const char *path, short *vref, long *dir,
                    unsigned char leaf[64], int *exists, int *is_dir)
{
    Comp comp[kCompMax];
    int n = 0;
    int abs = 0;
    int want_dir = 0;
    int i;
    int i0;
    int last;
    int err;
    if (!vref || !dir || !leaf || !exists || !is_dir) return TD1_ERR_SYNTAX;
    *exists = 0;
    *is_dir = 0;
    leaf[0] = 0;
    if (split_path(path, comp, kCompMax, &n, &abs, &want_dir) != 0) return TD1_ERR_SYNTAX;
    last = -1;
    for (i = 0; i < n; i++) {
        if (comp[i].len) last = i;
    }
    if (abs) {
        if (n < 1) return TD1_ERR_SYNTAX;
        err = find_vol(&comp[0], vref);
        if (err) return err;
        *dir = kRoot;
        i0 = 1;
    } else {
        err = cur_dir(vref, dir);
        if (err) return err;
        i0 = 0;
    }
    if (last < i0) return TD1_ERR_SYNTAX;
    for (i = i0; i < last; i++) {
        long neu = *dir;
        int item_dir = 1;
        if (comp[i].len == 0) {
            err = parent_dir(*vref, dir);
            if (err) return err;
            continue;
        }
        err = lookup_name(*vref, *dir, &comp[i], &item_dir, &neu);
        if (err) return err;
        if (!item_dir) return fnfErr;
        *dir = neu;
    }
    leaf[0] = comp[last].len;
    memcpy(leaf + 1, comp[last].b, comp[last].len);
    {
        long neu = *dir;
        int item_dir = 0;
        err = lookup_name(*vref, *dir, &comp[last], &item_dir, &neu);
        if (err == fnfErr) return 0;
        if (err) return err;
        *exists = 1;
        *is_dir = item_dir;
    }
    (void)want_dir;
    return 0;
}

static void reply_os(TdReply *rep, int err, const char *text)
{
    if (err == 0) td_reply_ok(rep, text);
    else td_reply_err(rep, err, text);
}

static void cmd_ls(const char *path, TdReply *rep)
{
    short vref = 0;
    long dir = kRoot;
    int is_dir = 1;
    Str63 file;
    int err;
    int n = 0;
    int count = 0;
    int trunc = 0;
    char num[16];
    err = resolve(path, &vref, &dir, &is_dir, file);
    if (err) {
        reply_os(rep, err, "ls");
        return;
    }
    if (!is_dir) {
        n = append_str(g_body, kListCap, 0, "f ");
        if (n < 0) n = 0;
        n = append_bytes(g_body, kListCap, n, file + 1, file[0]);
        if (n < 0) {
            td_reply_err(rep, TD1_ERR_TOOBIG, "ls");
            return;
        }
        n = append_str(g_body, kListCap, n, "\r");
        count = 1;
    } else {
        int idx;
        for (idx = 1; idx < 500; idx++) {
            CInfoPBRec pb;
            Str255 name;
            OSErr e;
            int isd;
            memset(&pb, 0, sizeof pb);
            pb.hFileInfo.ioNamePtr = name;
            pb.hFileInfo.ioVRefNum = vref;
            pb.hFileInfo.ioFDirIndex = (short)idx;
            pb.hFileInfo.ioDirID = dir;
            e = PBGetCatInfoSync(&pb);
            if (e == fnfErr) break;
            if (e != noErr) {
                reply_os(rep, e, "ls");
                return;
            }
            isd = (pb.hFileInfo.ioFlAttrib & 0x10) != 0;
            if (n + (int)name[0] + 4 >= kListCap) {
                trunc = 1;
                break;
            }
            g_body[n++] = (uint8_t)(isd ? 'd' : 'f');
            g_body[n++] = ' ';
            memcpy(g_body + n, name + 1, name[0]);
            n += name[0];
            g_body[n++] = '\r';
            count++;
        }
        g_body[n] = 0;
    }
    if (n < 0) n = 0;
    td_reply_ok(rep, "ls");
    td_fmt_i(count, num, (int)sizeof num);
    td_reply_key(rep, "COUNT", num);
    if (trunc) td_reply_key(rep, "TRUNC", "1");
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_vols(TdReply *rep)
{
    int idx;
    int n = 0;
    int count = 0;
    char num[16];
    for (idx = 1; idx < 64; idx++) {
        HParamBlockRec pb;
        Str255 name;
        OSErr err;
        long kb;
        char kbtext[16];
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = (short)idx;
        err = PBHGetVInfoSync(&pb);
        if (err == nsvErr) break;
        if (err != noErr) {
            reply_os(rep, err, "vols");
            return;
        }
        if (pb.volumeParam.ioVAlBlkSiz >= 1024)
            kb = (long)pb.volumeParam.ioVFrBlk * (long)(pb.volumeParam.ioVAlBlkSiz / 1024);
        else
            kb = ((long)pb.volumeParam.ioVFrBlk * (long)pb.volumeParam.ioVAlBlkSiz) / 1024;
        td_fmt_i((int)kb, kbtext, (int)sizeof kbtext);
        if (n + (int)name[0] + (int)strlen(kbtext) + 6 >= kListCap) break;
        n = append_str(g_body, kListCap, n, "v ");
        n = append_bytes(g_body, kListCap, n, name + 1, name[0]);
        n = append_str(g_body, kListCap, n, " ");
        n = append_str(g_body, kListCap, n, kbtext);
        n = append_str(g_body, kListCap, n, "\r");
        count++;
    }
    if (n < 0) n = 0;
    td_reply_ok(rep, "vols");
    td_fmt_i(count, num, (int)sizeof num);
    td_reply_key(rep, "COUNT", num);
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_launch(const char *path, TdReply *rep)
{
    short vref = 0;
    long dir = kRoot;
    int is_dir = 1;
    Str63 file;
    FSSpec spec;
    LaunchParamBlockRec pb;
    OSErr err;
    int rerr = resolve(path, &vref, &dir, &is_dir, file);
    if (rerr) {
        reply_os(rep, rerr, "launch");
        return;
    }
    if (is_dir || file[0] == 0) {
        td_reply_err(rep, fnfErr, "launch");
        return;
    }
    memset(&spec, 0, sizeof spec);
    spec.vRefNum = vref;
    spec.parID = dir;
    memcpy(spec.name, file, (size_t)file[0] + 1);
    memset(&pb, 0, sizeof pb);
    pb.launchBlockID = extendedBlock;
    pb.launchEPBLength = extendedBlockLen;
    pb.launchControlFlags = launchContinue;
    pb.launchAppSpec = &spec;
    err = LaunchApplication(&pb);
    if (err != noErr) reply_os(rep, err, "launch");
    else td_reply_ok(rep, "launch");
}

static int copy_pname(uint8_t *dst, int cap, int n, const unsigned char *ps)
{
    if (!ps) return append_str(dst, cap, n, "?");
    return append_bytes(dst, cap, n, ps + 1, ps[0]);
}

static void prep_pinfo(ProcessInfoRec *info, Str255 name, FSSpec *spec)
{
    memset(info, 0, sizeof *info);
    memset(spec, 0, sizeof *spec);
    info->processInfoLength = sizeof *info;
    info->processName = name;
    /* Nil is documented, but System 7.5 still follows this pointer. */
    info->processAppSpec = spec;
    name[0] = 0;
}

static void yield_cb(void *ctx)
{
    (void)ctx;
    td_app_yield();
}

static void note_input(void)
{
    g_dirty = 1;
    g_posted = 0;
    g_hit = kHitUnset;
    g_have_before = 0;
    if (nl_process_mgr() && GetFrontProcess(&g_before) == noErr)
        g_have_before = 1;
}

/* 1 when this click may call SetFrontProcess on Trapdoor. A covering
   window, a background window, or the desktop must not. */
static int may_take_front(void)
{
    return g_hit == kHitUnset || g_hit == kHitSelf;
}

static void note_posted(void)
{
    g_posted = 1;
}

static int psn_eq(const ProcessSerialNumber *a, const ProcessSerialNumber *b)
{
    return a->highLongOfPSN == b->highLongOfPSN &&
           a->lowLongOfPSN == b->lowLongOfPSN;
}

/* After a click or key, the front process can change a few ticks later.
   A posted key settles once the queue has been empty for about a second.
   A cursor click never posts, so an empty queue is not settled. Adopt
   Trapdoor only when the click's topmost window was ours, or when this
   was not a click and our window is hilited. A covering window must not
   call SetFrontProcess. Hard stop at 120 ticks. */
static OSErr read_front(ProcessSerialNumber *psn)
{
    unsigned long start;
    unsigned long stable = 0;
    int spins = 0;
    int empty = 0;
    int hi0;
    int we_were_front = 0;
    int saw_hi;
    OSErr err = procNotFound;
    ProcessSerialNumber self;
    if (!g_dirty) return GetFrontProcess(psn);
    hi0 = td_app_hilited();
    saw_hi = hi0;
    if (g_have_before && GetCurrentProcess(&self) == noErr && psn_eq(&g_before, &self))
        we_were_front = 1;
    if (may_take_front() && hi0 && !we_were_front && GetCurrentProcess(psn) == noErr) {
        if (!front_is(psn) && SetFrontProcess(psn) == noErr)
            (void)wait_front(psn);
        g_dirty = 0;
        return noErr;
    }
    td_app_yield();
    start = TickCount();
    while (spins++ < 200) {
        ProcessSerialNumber now;
        unsigned long t = TickCount();
        err = GetFrontProcess(&now);
        if (err == noErr) {
            *psn = now;
            if (g_have_before && !psn_eq(&now, &g_before)) {
                g_dirty = 0;
                return noErr;
            }
        }
        if (may_take_front() && !we_were_front && td_app_hilited() &&
            GetCurrentProcess(psn) == noErr) {
            if (!front_is(psn) && SetFrontProcess(psn) == noErr)
                (void)wait_front(psn);
            g_dirty = 0;
            return noErr;
        }
        if (saw_hi && !td_app_hilited()) {
            empty = 0;
            saw_hi = 0;
        } else if (g_posted && td_input_pending() == 0) {
            if (!empty) {
                empty = 1;
                stable = t;
            } else if ((long)(t - stable) >= 60) {
                g_dirty = 0;
                return err;
            }
        } else {
            empty = 0;
        }
        if ((long)(t - start) >= 120) {
            g_dirty = 0;
            return err;
        }
        td_app_yield();
    }
    g_dirty = 0;
    return err;
}

static void cur_ap_name(unsigned char *dst)
{
    const unsigned char *cur = LMGetCurApName();
    int n = cur[0];
    int i;
    if (n > 31) n = 31;
    dst[0] = (unsigned char)n;
    for (i = 0; i < n; i++) dst[1 + i] = cur[1 + i];
}

/* td_reply_ok and td_reply_err clear keys, so call this after them. */
static void report_drops(TdReply *rep)
{
    unsigned long d = td_input_drops();
    unsigned long n;
    char b[16];
    if (d <= g_told) return;
    n = d - g_told;
    g_told = d;
    if (n > 32767UL) n = 32767UL;
    td_fmt_i((int)n, b, (int)sizeof b);
    td_reply_key(rep, "DROPPED", b);
}

/* Yield until the queue is empty, or until about two seconds have passed.
   A drop while waiting is a failed delivery, not a success. */
static int wait_posted(TdReply *rep)
{
    unsigned long mark = td_input_drops();
    unsigned long start = TickCount();
    int spins = 0;
    while (spins++ < 180) {
        if (td_input_pending() == 0 && td_input_drops() == mark) return 0;
        if ((long)(TickCount() - start) >= 120) break;
        td_app_yield();
        if (td_input_drops() != mark) {
            td_reply_err(rep, TD1_ERR_TIMEOUT, "dropped");
            report_drops(rep);
            return -1;
        }
        if (td_input_pending() == 0) return 0;
    }
    if (td_input_pending() > 0) td_input_drop_all();
    td_reply_err(rep, TD1_ERR_TIMEOUT, "dropped");
    report_drops(rep);
    return -1;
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
    if (n >= 0 && n < cap) dst[n] = 0;
    if (!any) return append_str(dst, cap, n, "?");
    return n;
}

static void cmd_apps(TdReply *rep)
{
    ProcessSerialNumber psn;
    ProcessSerialNumber front;
    int n = 0;
    int count = 0;
    int guard = 0;
    char num[16];
    int have_front = 0;
    OSErr err;
    if (!nl_process_mgr()) {
        unsigned char name[32];
        cur_ap_name(name);
        n = append_str(g_body, kListCap, 0, "* ");
        n = copy_pname(g_body, kListCap, n, name);
        n = append_str(g_body, kListCap, n, "\r");
        if (n < 0) n = 0;
        td_reply_ok(rep, "apps");
        td_reply_key(rep, "COUNT", "1");
        rep->body = g_body;
        rep->body_len = n;
        return;
    }
    err = read_front(&front);
    have_front = err == noErr;
    psn.highLongOfPSN = 0;
    psn.lowLongOfPSN = kNoProcess;
    while (guard++ < 64 && GetNextProcess(&psn) == noErr) {
        ProcessInfoRec info;
        Str255 name;
        FSSpec spec;
        Boolean same = 0;
        prep_pinfo(&info, name, &spec);
        if (GetProcessInformation(&psn, &info) != noErr) continue;
        if (have_front) SameProcess(&psn, &front, &same);
        if (n + (int)name[0] + 4 >= kListCap) break;
        n = append_str(g_body, kListCap, n, same ? "* " : "  ");
        n = copy_pname(g_body, kListCap, n, name);
        n = append_str(g_body, kListCap, n, "\r");
        count++;
    }
    if (n < 0) n = 0;
    td_reply_ok(rep, "apps");
    td_fmt_i(count, num, (int)sizeof num);
    td_reply_key(rep, "COUNT", num);
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_front(TdReply *rep)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    Str255 name;
    FSSpec spec;
    OSErr err;
    int n = 0;
    if (!nl_process_mgr()) {
        unsigned char cur[32];
        cur_ap_name(cur);
        n = copy_pname(g_body, kListCap, 0, cur);
        if (n < 0) n = 0;
        td_reply_ok(rep, "front");
        td_copy(rep->text, TD1_TEXT_LEN, (char *)g_body);
        rep->body = g_body;
        rep->body_len = n;
        return;
    }
    err = read_front(&psn);
    if (err != noErr) {
        reply_os(rep, err, "front");
        return;
    }
    prep_pinfo(&info, name, &spec);
    err = GetProcessInformation(&psn, &info);
    if (err != noErr) {
        reply_os(rep, err, "front");
        return;
    }
    n = copy_pname(g_body, kListCap, 0, name);
    if (n < 0) n = 0;
    td_reply_ok(rep, "front");
    td_copy(rep->text, TD1_TEXT_LEN, (char *)g_body);
    rep->body = g_body;
    rep->body_len = n;
}

static void fill_window_keys(TdReply *rep)
{
    char num[16];
    td_fmt_i(g_wins.count, num, (int)sizeof num);
    td_reply_key(rep, "COUNT", num);
    td_reply_key(rep, "SCOPE", g_wins.scope == NL_FRONT_ALL ? "all" : "front");
    td_reply_key(rep, "FRONT", g_wins.front_app);
    if (g_wins.partial) td_reply_key(rep, "PARTIAL", "1");
    if (g_wins.trunc) td_reply_key(rep, "TRUNC", "1");
}

static void cmd_windows(TdReply *rep)
{
    ProcessSerialNumber ignored;
    int i;
    int n = 0;
    char line[16];
    if (nl_process_mgr()) (void)read_front(&ignored);
    if (nl_front_windows(&g_wins, yield_cb, NULL) != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "windows");
        return;
    }
    for (i = 0; i < g_wins.count; i++) {
        NlFrontWin *w = &g_wins.win[i];
        n = append_field(g_body, kListCap, n, w->app);
        n = append_str(g_body, kListCap, n, "\t");
        n = append_raw(g_body, kListCap, n, w->title);
        n = append_str(g_body, kListCap, n, "\t");
        td_fmt_i(w->left, line, (int)sizeof line);
        n = append_str(g_body, kListCap, n, line);
        n = append_str(g_body, kListCap, n, " ");
        td_fmt_i(w->top, line, (int)sizeof line);
        n = append_str(g_body, kListCap, n, line);
        n = append_str(g_body, kListCap, n, " ");
        td_fmt_i(w->right, line, (int)sizeof line);
        n = append_str(g_body, kListCap, n, line);
        n = append_str(g_body, kListCap, n, " ");
        td_fmt_i(w->bottom, line, (int)sizeof line);
        n = append_str(g_body, kListCap, n, line);
        n = append_str(g_body, kListCap, n, "\r");
        if (n < 0) break;
    }
    if (n < 0) n = 0;
    g_body[n] = 0;
    td_reply_ok(rep, "windows");
    fill_window_keys(rep);
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_front_window(TdReply *rep)
{
    ProcessSerialNumber ignored;
    char num[16];
    NlFrontWin *w;
    if (nl_process_mgr()) (void)read_front(&ignored);
    if (nl_front_windows(&g_wins, yield_cb, NULL) != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "front_window");
        return;
    }
    td_reply_ok(rep, g_wins.front_app);
    td_reply_key(rep, "APP", g_wins.front_app);
    if (g_wins.front_window < 0 || g_wins.front_window >= g_wins.count) {
        td_reply_key(rep, "NONE", "1");
        return;
    }
    w = &g_wins.win[g_wins.front_window];
    {
        char title[128];
        int ti = 0;
        const char *s = w->title;
        while (*s && ti + 1 < (int)sizeof title) {
            char c = *s++;
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
            title[ti++] = c;
        }
        title[ti] = 0;
        td_reply_key(rep, "TITLE", title);
    }
    td_fmt_i(w->left, num, (int)sizeof num);
    td_reply_key(rep, "LEFT", num);
    td_fmt_i(w->top, num, (int)sizeof num);
    td_reply_key(rep, "TOP", num);
    td_fmt_i(w->right, num, (int)sizeof num);
    td_reply_key(rep, "RIGHT", num);
    td_fmt_i(w->bottom, num, (int)sizeof num);
    td_reply_key(rep, "BOTTOM", num);
}

static int need_input(TdReply *rep, int slots)
{
    if (!td_input_ready()) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no input");
        return -1;
    }
    td_input_pump();
    if (td_input_pending() > 0) {
        td_reply_err(rep, TD1_ERR_BUSY, "busy");
        return -1;
    }
    if (slots > td_input_space()) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return -1;
    }
    return 0;
}

static long key_message(unsigned char code, unsigned char ch)
{
    return ((long)code << 8) | (long)ch;
}

static int click_at(TdReply *rep, int x, int y, int n, const char *what)
{
    long when;
    int i;
    td_input_pump();
    if (td_input_pending() > 0) {
        td_reply_err(rep, TD1_ERR_BUSY, "busy");
        return -1;
    }
    if (nl_crsr_present()) {
        int err;
        note_input();
        g_hit = classify_point(x, y);
        err = nl_crsr_click(x, y, n, yield_cb, NULL);
        if (err == 0) {
            after_point(x, y);
            td_reply_ok(rep, what);
            report_drops(rep);
            return 0;
        }
        if (err != -1) {
            reply_os(rep, err, what);
            report_drops(rep);
            return -1;
        }
        g_dirty = 0;
    }
    if (need_input(rep, n * 2)) return -1;
    note_input();
    g_hit = classify_point(x, y);
    note_posted();
    when = (long)TickCount();
    for (i = 0; i < n; i++) {
        td_input_post(mouseDown, 0, when, y, x, 0, TD_TO_FRONT);
        td_input_post(mouseUp, 0, when, y, x, TD_MOD_BTN, TD_TO_FRONT);
    }
    if (wait_posted(rep)) return -1;
    after_point(x, y);
    td_reply_ok(rep, what);
    report_drops(rep);
    return 0;
}

static void cmd_click(const Td1View *req, TdReply *rep)
{
    int x, y, n;
    if (req->nargs != 2 && req->nargs != 3) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "click");
        return;
    }
    if (parse_int(req->args[0], &x) || parse_int(req->args[1], &y)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "click");
        return;
    }
    n = 1;
    if (req->nargs == 3 && parse_int(req->args[2], &n)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "click");
        return;
    }
    if (n < 1 || n > 16) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "click");
        return;
    }
    click_at(rep, x, y, n, "click");
}

static void cmd_move(const Td1View *req, TdReply *rep)
{
    int x, y;
    if (req->nargs != 2 || parse_int(req->args[0], &x) || parse_int(req->args[1], &y)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "move");
        return;
    }
    td_input_pump();
    if (td_input_pending() > 0) {
        td_reply_err(rep, TD1_ERR_BUSY, "busy");
        return;
    }
    if (nl_crsr_present()) {
        int err = nl_crsr_move(x, y);
        if (err == 0) {
            td_reply_ok(rep, "move");
            report_drops(rep);
            return;
        }
        if (err != -1) {
            reply_os(rep, err, "move");
            report_drops(rep);
            return;
        }
    }
    if (need_input(rep, 1)) return;
    td_input_post(TD_EV_MOVE, 0, (long)TickCount(), y, x, TD_MOD_BTN, TD_TO_ANY);
    if (wait_posted(rep)) return;
    td_reply_ok(rep, "move");
    report_drops(rep);
}

static int parse_mods(const Td1View *req, int from, int *extra)
{
    int i;
    if (!extra) return -1;
    *extra = 0;
    if (!req || from < 0) return -1;
    for (i = from; i < req->nargs; i++) {
        int bit = 0;
        if (td_mod_bit(req->args[i], &bit) != 0) return -1;
        *extra |= bit;
    }
    return 0;
}

static void cmd_key(const Td1View *req, TdReply *rep)
{
    unsigned char code = 0;
    unsigned char ch = 0;
    int mods = 0;
    int extra = 0;
    long msg;
    long when;
    if (!req || req->nargs < 1 || req->nargs > 6 ||
        td_key_name(req->args[0], &code, &ch, &mods) != 0 ||
        parse_mods(req, 1, &extra) != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "key");
        return;
    }
    td_key_extra(&ch, &mods, extra);
    if (need_input(rep, 2)) return;
    note_input();
    note_posted();
    msg = key_message(code, ch);
    when = (long)TickCount();
    td_input_post(keyDown, msg, when, 0, 0, mods, TD_TO_FRONT);
    td_input_post(keyUp, msg, when, 0, 0, mods, TD_TO_FRONT);
    if (wait_posted(rep)) return;
    td_reply_ok(rep, "key");
    report_drops(rep);
}

static void cmd_type(const Td1View *req, TdReply *rep, const char *what)
{
    const char *text;
    int extra = 0;
    int n;
    int i;
    unsigned char code[kTypeMax];
    unsigned char ch[kTypeMax];
    int mods[kTypeMax];
    long when;
    if (!what) what = "type";
    if (!req || req->nargs < 1 || req->nargs > 6 || parse_mods(req, 1, &extra) != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, what);
        return;
    }
    text = req->args[0];
    n = (int)strlen(text);
    if (n > kTypeMax) {
        td_reply_err(rep, TD1_ERR_TOOBIG, what);
        return;
    }
    for (i = 0; i < n; i++) {
        if (td_key_char((unsigned char)text[i], &code[i], &ch[i], &mods[i]) != 0) {
            td_reply_err(rep, TD1_ERR_UNAVAIL, what);
            return;
        }
        td_key_extra(&ch[i], &mods[i], extra);
    }
    if (need_input(rep, n * 2)) return;
    note_input();
    note_posted();
    when = (long)TickCount();
    for (i = 0; i < n; i++) {
        long msg = key_message(code[i], ch[i]);
        td_input_post(keyDown, msg, when, 0, 0, mods[i], TD_TO_FRONT);
        td_input_post(keyUp, msg, when, 0, 0, mods[i], TD_TO_FRONT);
    }
    if (wait_posted(rep)) return;
    td_reply_ok(rep, what);
    report_drops(rep);
}

static void one_line(char *dst, int cap, const char *src)
{
    int n = 0;
    if (!dst || cap < 1) return;
    if (!src) src = "";
    while (*src && n + 1 < cap) {
        char c = *src++;
        if (c == '\r' || c == '\n') c = ' ';
        dst[n++] = c;
    }
    dst[n] = 0;
}

static void cmd_status(TdReply *rep)
{
    int n;
    td_app_format_status((char *)g_body, kListCap);
    n = (int)strlen((char *)g_body);
    td_reply_ok(rep, "status");
    one_line(rep->text, TD1_TEXT_LEN, (char *)g_body);
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_about(void *ctx, TdReply *rep)
{
    td_reply_ok(rep, "Trapdoor 1.0");
    td_hello_fill(ctx, rep);
}

static void key_i(TdReply *rep, const char *key, int v)
{
    char b[16];
    td_fmt_i(v, b, (int)sizeof b);
    td_reply_key(rep, key, b);
}

static int norm_sig(const char *s, char out[9])
{
    int i;
    if (!s || !out) return -1;
    for (i = 0; i < 8; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') out[i] = c;
        else if (c >= 'a' && c <= 'f') out[i] = c;
        else if (c >= 'A' && c <= 'F') out[i] = (char)(c - 'A' + 'a');
        else return -1;
    }
    if (s[8] != 0) return -1;
    out[8] = 0;
    return 0;
}

static int shot_keys(const Td1View *req, TdShotIn *in, TdReply *rep)
{
    const char *step = td_view_key(req, "STEP");
    const char *maxw = td_view_key(req, "MAXW");
    const char *mono = td_view_key(req, "MONO");
    const char *indexed = td_view_key(req, "INDEXED");
    const char *fmt = td_view_key(req, "FMT");
    int v;
    in->raw = (fmt && td_eq(fmt, "raw")) ? 1 : 0;
    in->step = 1;
    in->maxw = 0;
    in->mono = 0;
    in->indexed = 0;
    if (step) {
        if (parse_int(step, &v) || (v != 1 && v != 2 && v != 4)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            return -1;
        }
        in->step = v;
    }
    if (maxw) {
        if (parse_int(maxw, &v) || v < 1 || v > 4096) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            return -1;
        }
        in->maxw = v;
    }
    if (mono) {
        if (parse_int(mono, &v) || (v != 0 && v != 1)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            return -1;
        }
        in->mono = v;
    }
    if (indexed) {
        if (parse_int(indexed, &v) || (v != 0 && v != 1)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            return -1;
        }
        in->indexed = v;
    }
    if (in->mono && in->indexed) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
        return -1;
    }
    return 0;
}

static void sig_keys(TdReply *rep, const char *sig, int w, int h, int depth, int step)
{
    td_reply_key(rep, "SIG", sig);
    key_i(rep, "W", w);
    key_i(rep, "H", h);
    key_i(rep, "DEPTH", depth);
    key_i(rep, "STEP", step);
}

static void cmd_screen_sig(TdReply *rep)
{
    char sig[9];
    int w = 0;
    int h = 0;
    int depth = 0;
    int step = 0;
    if (td_screen_sample(0, sig, &w, &h, &depth, &step) != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no screen");
        return;
    }
    td_reply_ok(rep, "screen_sig");
    sig_keys(rep, sig, w, h, depth, step);
}

/* CaretTime is about 30 ticks. A value under 8 is the unset low-memory
   word, so use 30. A longer blink is clamped so a small edit is not
   held for more than a second and a half. */
static long caret_limit(void)
{
    long t = LMGetCaretTime();
    if (t < 8) return 30;
    if (t > 90) return 90;
    return t;
}

/* Slot 0 is the reference grid and slot 1 is the sample just taken.
   1 when that pair is a real change. A small difference that keeps a
   new signature for one caret period is an edit. A moving cursor
   changes the signature and the timer starts again. Without a reference
   grid the hash difference is not known caret noise, so it is real. */
static int noise_changed(int have_base, int *pending, char *pending_sig,
                         unsigned long *pending_at, const char *now)
{
    int kind;
    if (!have_base) return 1;
    kind = td_screen_kind(0, 1);
    if (kind < 0 || kind == 2) return 1;
    if (kind == 0) {
        *pending = 0;
        return 0;
    }
    if (!*pending || strcmp(now, pending_sig) != 0) {
        memcpy(pending_sig, now, 9);
        *pending = 1;
        *pending_at = TickCount();
        return 0;
    }
    if ((long)(TickCount() - *pending_at) >= caret_limit()) return 1;
    return 0;
}

/* Samples, then yields, until the signature differs or the tick budget ends.
   td_app_yield polls MacTCP and delivers queued input between samples.
   NOISE 1, the default, ignores a change that fits in a 16-by-32
   source-pixel box until it holds still for one caret period. NOISE 0
   reports the first hash change. A supplied SIG uses the grid kept by
   screen_sig or by the previous wait. If that grid is gone and the hash
   differs, the change is reported at once. */
static void cmd_wait_screen(const Td1View *req, TdReply *rep)
{
    const char *tkey = td_view_key(req, "TIMEOUT");
    const char *skey = td_view_key(req, "SIG");
    const char *nkey = td_view_key(req, "NOISE");
    const char *sig = NULL;
    char norm[9];
    char base[9];
    char now[9];
    char pending_sig[9];
    int timeout = 5;
    int noise = 1;
    int given = 0;
    int have_base = 0;
    int pending = 0;
    int changed = 0;
    int spins = 0;
    int w = 0;
    int h = 0;
    int depth = 0;
    int step = 0;
    unsigned long start;
    unsigned long pending_at = 0;
    long limit;
    if (!req) return;
    if (req->nargs > 2) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_screen_change");
        return;
    }
    if (req->nargs >= 1 && parse_int(req->args[0], &timeout)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_screen_change");
        return;
    }
    if (req->nargs >= 2) sig = req->args[1];
    if (tkey && parse_int(tkey, &timeout)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_screen_change");
        return;
    }
    if (skey) sig = skey;
    if (nkey && (parse_int(nkey, &noise) || (noise != 0 && noise != 1))) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_screen_change");
        return;
    }
    if (timeout < 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_screen_change");
        return;
    }
    if (timeout > 60) timeout = 60;
    if (sig) {
        if (norm_sig(sig, norm)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_screen_change");
            return;
        }
        memcpy(base, norm, 9);
        given = 1;
    }
    start = TickCount();
    limit = (long)timeout * 60L;
    now[0] = 0;
    pending_sig[0] = 0;
    if (noise && !given) {
        td_screen_forget(0);
        td_screen_forget(1);
    } else if (noise && given) {
        int slot = td_screen_match(base);
        if (slot == 1) (void)td_screen_copy(0, 1);
        if (slot < 0) td_screen_forget(0);
        td_screen_forget(1);
        if (td_screen_match(base) == 0) have_base = 1;
    }
    if (!given) {
        int rc = noise ? td_screen_sample(0, base, &w, &h, &depth, &step)
                       : td_screen_sig(base, &w, &h, &depth, &step);
        if (rc != 0) {
            td_reply_err(rep, TD1_ERR_UNAVAIL, "no screen");
            return;
        }
        have_base = 1;
        memcpy(now, base, 9);
        if (timeout == 0) {
            td_reply_ok(rep, "wait_for_screen_change");
            key_i(rep, "CHANGED", 0);
            sig_keys(rep, base, w, h, depth, step);
            key_i(rep, "TIMEOUT", timeout);
            key_i(rep, "NOISE", noise);
            return;
        }
    }
    while (spins++ < 8000) {
        if (given) {
            int rc = noise ? td_screen_sample(1, now, &w, &h, &depth, &step)
                           : td_screen_sig(now, &w, &h, &depth, &step);
            if (rc != 0) {
                td_reply_err(rep, TD1_ERR_UNAVAIL, "no screen");
                return;
            }
            if (strcmp(now, base) == 0) {
                pending = 0;
                if (noise) {
                    (void)td_screen_copy(0, 1);
                    have_base = 1;
                }
            } else if (!noise ||
                       noise_changed(have_base, &pending, pending_sig, &pending_at, now)) {
                changed = 1;
                break;
            }
        }
        if ((long)(TickCount() - start) >= limit) break;
        td_app_yield();
        given = 1;
    }
    if (!now[0]) memcpy(now, base, 9);
    td_reply_ok(rep, "wait_for_screen_change");
    key_i(rep, "CHANGED", changed);
    sig_keys(rep, now, w, h, depth, step);
    key_i(rep, "TIMEOUT", timeout);
    key_i(rep, "NOISE", noise);
}

static void fill_machine(TdReply *rep)
{
    long arch = 0;
    long proc = 0;
    long native = 0;
    long sys = 0;
    char b[32];
    int w = 0;
    int h = 0;
    int depth = 0;
    if (Gestalt(gestaltSysArchitecture, &arch) == noErr && arch == gestaltPowerPC) {
        if (Gestalt(gestaltNativeCPUtype, &native) == noErr) {
            td_copy(b, (int)sizeof b, "PPC-");
            td_fmt_i((int)native, b + 4, (int)sizeof b - 4);
        } else {
            td_copy(b, (int)sizeof b, "PPC");
        }
    } else {
        const char *name = "68k";
        if (Gestalt(gestaltProcessorType, &proc) == noErr) {
            if (proc == 1) name = "68000";
            else if (proc == 2) name = "68010";
            else if (proc == 3) name = "68020";
            else if (proc == 4) name = "68030";
            else if (proc == 5) name = "68040";
            else {
                td_copy(b, (int)sizeof b, "68k-");
                td_fmt_i((int)proc, b + 4, (int)sizeof b - 4);
                name = NULL;
            }
        }
        if (name) td_copy(b, (int)sizeof b, name);
    }
    td_reply_key(rep, "CPU", b);
    if (Gestalt(gestaltSystemVersion, &sys) == noErr) {
        int major = (int)((sys >> 8) & 0xff);
        int minor = (int)((sys >> 4) & 0xf);
        int bug = (int)(sys & 0xf);
        char *p = b;
        td_fmt_i(major, p, 8);
        p += (int)strlen(p);
        *p++ = '.';
        td_fmt_i(minor, p, 8);
        p += (int)strlen(p);
        *p++ = '.';
        td_fmt_i(bug, p, 8);
    } else {
        td_copy(b, (int)sizeof b, "?");
    }
    td_reply_key(rep, "SYS", b);
    td_fmt_i((int)FreeMem(), b, (int)sizeof b);
    td_reply_key(rep, "RAM", b);
    td_screen_info(&w, &h, &depth);
    td_fmt_i(depth, b, (int)sizeof b);
    td_reply_key(rep, "DEPTH", b);
    td_fmt_i(w, b, (int)sizeof b);
    td_reply_key(rep, "W", b);
    td_fmt_i(h, b, (int)sizeof b);
    td_reply_key(rep, "H", b);
}

static char fold_c(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static int fold_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (fold_c(*a) != fold_c(*b)) return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int pure_int(const char *s, int *out)
{
    const char *p;
    if (!s || !s[0]) return -1;
    for (p = s; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
    }
    return parse_int(s, out);
}

/* Join args[from..] with spaces. -1 if there is no text or it does not fit. */
static int join_args(const Td1View *req, int from, char *dst, int cap)
{
    int i;
    int n = 0;
    if (!dst || cap < 1) return -1;
    dst[0] = 0;
    if (!req || from < 0 || from >= req->nargs) return -1;
    for (i = from; i < req->nargs; i++) {
        const char *s = req->args[i];
        if (!s) s = "";
        if (i > from) {
            if (n + 1 >= cap) return -1;
            dst[n++] = ' ';
        }
        while (*s) {
            if (n + 1 >= cap) return -1;
            dst[n++] = *s++;
        }
    }
    dst[n] = 0;
    if (!dst[0]) return -1;
    return 0;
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
    if (n >= 0 && n < cap) dst[n] = 0;
    return n;
}

static int append_box(uint8_t *dst, int cap, int n, int l, int t, int r, int b)
{
    char line[16];
    td_fmt_i(l, line, (int)sizeof line);
    n = append_str(dst, cap, n, line);
    n = append_str(dst, cap, n, " ");
    td_fmt_i(t, line, (int)sizeof line);
    n = append_str(dst, cap, n, line);
    n = append_str(dst, cap, n, " ");
    td_fmt_i(r, line, (int)sizeof line);
    n = append_str(dst, cap, n, line);
    n = append_str(dst, cap, n, " ");
    td_fmt_i(b, line, (int)sizeof line);
    n = append_str(dst, cap, n, line);
    return n;
}

static void key_text(TdReply *rep, const char *key, const char *s)
{
    char buf[TD1_VAL_LEN];
    int i = 0;
    if (!s) s = "";
    while (*s && i + 1 < (int)sizeof buf) {
        char c = *s++;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        buf[i++] = c;
    }
    buf[i] = 0;
    td_reply_key(rep, key, buf[0] ? buf : "?");
}

/* An alert has no title. An empty title stays empty. */
static void key_title(TdReply *rep, const char *s)
{
    char buf[TD1_VAL_LEN];
    int i = 0;
    if (!s) s = "";
    while (*s && i + 1 < (int)sizeof buf) {
        char c = *s++;
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        buf[i++] = c;
    }
    buf[i] = 0;
    td_reply_key(rep, "TITLE", buf);
}

static void mark_text(char mark, int submenu, char *dst, int cap)
{
    unsigned char m;
    dst[0] = 0;
    if (submenu || cap < 2) return;
    m = (unsigned char)mark;
    if (m >= 32 && m <= 126) {
        dst[0] = (char)m;
        dst[1] = 0;
    } else if (m != 0) {
        td_fmt_i((int)m, dst, cap);
    }
}

static void cmd_out(char cmd, char *dst, int cap)
{
    unsigned char c;
    dst[0] = 0;
    if (cap < 2) return;
    c = (unsigned char)cmd;
    if (c >= 32 && c <= 126) {
        dst[0] = (char)c;
        dst[1] = 0;
    }
}

static void cmd_front_state(TdReply *rep)
{
    ProcessSerialNumber ignored;
    NlUiState st;
    int rc;
    if (nl_process_mgr()) (void)read_front(&ignored);
    rc = nl_ui_state(&st, yield_cb, NULL);
    if (rc != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
        return;
    }
    td_reply_ok(rep, st.app[0] ? st.app : "?");
    td_reply_key(rep, "APP", st.app[0] ? st.app : "?");
    if (!st.has_window) {
        td_reply_key(rep, "NONE", "1");
        return;
    }
    key_title(rep, st.title);
    key_i(rep, "LEFT", st.left);
    key_i(rep, "TOP", st.top);
    key_i(rep, "RIGHT", st.right);
    key_i(rep, "BOTTOM", st.bottom);
    key_i(rep, "KIND", st.kind);
    key_i(rep, "DIALOG", st.dialog);
    key_i(rep, "ALERT", st.alert);
    key_i(rep, "MODAL", st.modal);
    key_i(rep, "VARIANT", st.variant);
}

static void cmd_menus(TdReply *rep)
{
    int rc;
    int i;
    int n = 0;
    char num[16];
    rc = nl_ui_menus(&g_ui.bar, yield_cb, NULL);
    if (rc != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
        return;
    }
    for (i = 0; i < g_ui.bar.count && i < NL_UI_MENUS; i++) {
        NlUiMenu *m = &g_ui.bar.menu[i];
        td_fmt_i(m->id, num, (int)sizeof num);
        n = append_str(g_body, kListCap, n, num);
        n = append_str(g_body, kListCap, n, "\t");
        n = append_field(g_body, kListCap, n, m->title);
        n = append_str(g_body, kListCap, n, "\t");
        n = append_str(g_body, kListCap, n, m->enabled ? "1" : "0");
        n = append_str(g_body, kListCap, n, "\r");
        if (n < 0) break;
    }
    if (n < 0) n = 0;
    g_body[n] = 0;
    td_reply_ok(rep, "menus");
    key_i(rep, "COUNT", g_ui.bar.count);
    td_reply_key(rep, "APP", g_ui.bar.app[0] ? g_ui.bar.app : "?");
    key_i(rep, "TRUNC", g_ui.bar.trunc ? 1 : 0);
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_menu_items(const Td1View *req, TdReply *rep)
{
    char name[TD1_ARG_LEN];
    char extra[16];
    int rc;
    int i;
    int n = 0;
    if (!req || req->nargs < 1 || join_args(req, 0, name, (int)sizeof name)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "menu_items");
        return;
    }
    rc = nl_ui_items(name, &g_ui.items, yield_cb, NULL);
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
    for (i = 0; i < g_ui.items.count && i < NL_UI_ITEMS; i++) {
        NlUiItem *it = &g_ui.items.item[i];
        td_fmt_i(it->index, extra, (int)sizeof extra);
        n = append_str(g_body, kListCap, n, extra);
        n = append_str(g_body, kListCap, n, "\t");
        n = append_field(g_body, kListCap, n, it->text);
        n = append_str(g_body, kListCap, n, "\t");
        n = append_str(g_body, kListCap, n, it->enabled ? "1" : "0");
        n = append_str(g_body, kListCap, n, "\t");
        mark_text(it->mark, it->submenu, extra, (int)sizeof extra);
        n = append_raw(g_body, kListCap, n, extra);
        n = append_str(g_body, kListCap, n, "\t");
        cmd_out(it->cmd, extra, (int)sizeof extra);
        n = append_raw(g_body, kListCap, n, extra);
        n = append_str(g_body, kListCap, n, "\t");
        n = append_str(g_body, kListCap, n, it->submenu ? "1" : "0");
        n = append_str(g_body, kListCap, n, "\r");
        if (n < 0) break;
    }
    if (n < 0) n = 0;
    g_body[n] = 0;
    td_reply_ok(rep, "menu_items");
    key_i(rep, "COUNT", g_ui.items.count);
    td_reply_key(rep, "APP", g_ui.items.app[0] ? g_ui.items.app : "?");
    key_text(rep, "MENU", g_ui.items.title);
    key_i(rep, "ID", g_ui.items.id);
    key_i(rep, "TRUNC", g_ui.items.trunc ? 1 : 0);
    rep->body = g_body;
    rep->body_len = n;
}

static int find_item(const NlUiItems *it, const char *name, int *slot)
{
    int i;
    int nmatch = 0;
    int found = -1;
    int as_i = 0;
    for (i = 0; i < it->count && i < NL_UI_ITEMS; i++) {
        if (fold_eq(it->item[i].text, name)) {
            nmatch++;
            found = i;
        }
    }
    if (nmatch > 1) return 2;
    if (nmatch == 1) {
        *slot = found;
        return 0;
    }
    if (pure_int(name, &as_i) == 0) {
        for (i = 0; i < it->count && i < NL_UI_ITEMS; i++) {
            if ((int)it->item[i].index == as_i) {
                *slot = i;
                return 0;
            }
        }
    }
    return 1;
}

static int find_row(const NlUiRows *rows, const char *name, int *slot)
{
    int i;
    int nmatch = 0;
    int found = -1;
    int as_i = 0;
    for (i = 0; i < rows->count && i < NL_UI_ROWS; i++) {
        if (fold_eq(rows->row[i].text, name)) {
            nmatch++;
            found = i;
        }
    }
    if (nmatch > 1) return 2;
    if (nmatch == 1) {
        *slot = found;
        return 0;
    }
    if (pure_int(name, &as_i) == 0) {
        for (i = 0; i < rows->count && i < NL_UI_ROWS; i++) {
            if ((int)rows->row[i].num == as_i) {
                *slot = i;
                return 0;
            }
        }
    }
    return 1;
}

static int menu_points(const NlUiItems *it, int index, int *mx, int *my, int *ix, int *iy)
{
    int ih;
    int n;
    if (!it || it->right <= it->left || it->mbar_h < 1 || index < 1) return -1;
    *mx = ((int)it->left + (int)it->right) / 2;
    *my = (int)it->mbar_h / 2;
    if (*my < 1) *my = 1;
    n = it->count;
    if (n < 1) n = 1;
    ih = (int)it->height / n;
    if (ih < 10 || ih > 40) ih = 16;
    *ix = (int)it->left + 10;
    *iy = (int)it->mbar_h + (index - 1) * ih + ih / 2;
    return 0;
}

/* 0 posted, -1 not a typeable equivalent, -2 the reply is already set. */
static int post_shortcut(TdReply *rep, unsigned char cmd)
{
    unsigned char code = 0;
    unsigned char ch = 0;
    int mods = 0;
    long msg;
    long when;
    if (cmd >= 'A' && cmd <= 'Z') cmd = (unsigned char)(cmd - 'A' + 'a');
    if (cmd < 32 || cmd > 126) return -1;
    if (td_key_char(cmd, &code, &ch, &mods) != 0) return -1;
    mods |= TD_MOD_CMD;
    if (need_input(rep, 2)) return -2;
    note_input();
    note_posted();
    msg = key_message(code, ch);
    when = (long)TickCount();
    td_input_post(keyDown, msg, when, 0, 0, mods, TD_TO_FRONT);
    td_input_post(keyUp, msg, when, 0, 0, mods, TD_TO_FRONT);
    if (wait_posted(rep)) return -2;
    td_reply_ok(rep, "menu_select");
    td_reply_key(rep, "VIA", "key");
    report_drops(rep);
    return 0;
}

static void select_mouse(TdReply *rep, int mx, int my, int ix, int iy)
{
    int err;
    if (nl_crsr_present()) {
        note_input();
        err = nl_crsr_drag(mx, my, ix, iy, yield_cb, NULL);
        if (err == 0) {
            td_reply_ok(rep, "menu_select");
            td_reply_key(rep, "VIA", "mouse");
            report_drops(rep);
            return;
        }
        if (err != -1) {
            reply_os(rep, err, "menu_select");
            report_drops(rep);
            return;
        }
        g_dirty = 0;
    }
    if (nl_ui_track_begin(mx, my, ix, iy) != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no shortcut");
        return;
    }
    if (need_input(rep, 1)) {
        nl_ui_cancel();
        return;
    }
    note_input();
    note_posted();
    td_input_post(mouseDown, 0, (long)TickCount(), my, mx, 0, TD_TO_FRONT | TD_HOLD);
    if (wait_posted(rep)) {
        nl_ui_track_finish(yield_cb, NULL);
        return;
    }
    nl_ui_track_item();
    nl_ui_track_finish(yield_cb, NULL);
    td_reply_ok(rep, "menu_select");
    td_reply_key(rep, "VIA", "mouse");
    report_drops(rep);
}

static void cmd_menu_select(const Td1View *req, TdReply *rep)
{
    char item[TD1_ARG_LEN];
    int rc;
    int slot = 0;
    int which;
    int mx, my, ix, iy;
    int posted;
    NlUiItem *it;
    if (!req || req->nargs < 2 || join_args(req, 1, item, (int)sizeof item)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "menu_select");
        return;
    }
    rc = nl_ui_items(req->args[0], &g_ui.items, yield_cb, NULL);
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
    which = find_item(&g_ui.items, item, &slot);
    if (which == 2) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "ambiguous");
        return;
    }
    if (which != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "not found");
        return;
    }
    it = &g_ui.items.item[slot];
    if (!g_ui.items.enabled || !it->enabled) {
        td_reply_err(rep, TD1_ERR_DENIED, "disabled");
        return;
    }
    if (it->submenu) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "submenu");
        return;
    }
    if (it->cmd) {
        posted = post_shortcut(rep, (unsigned char)it->cmd);
        if (posted == 0 || posted == -2) return;
    }
    if (menu_points(&g_ui.items, it->index, &mx, &my, &ix, &iy) != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no shortcut");
        return;
    }
    select_mouse(rep, mx, my, ix, iy);
}

static void rows_body(TdReply *rep, const char *what, int dialog)
{
    int i;
    int n = 0;
    char num[16];
    for (i = 0; i < g_ui.rows.count && i < NL_UI_ROWS; i++) {
        NlUiRow *row = &g_ui.rows.row[i];
        td_fmt_i(row->num, num, (int)sizeof num);
        n = append_str(g_body, kListCap, n, num);
        n = append_str(g_body, kListCap, n, "\t");
        if (dialog) {
            n = append_str(g_body, kListCap, n, row->kind[0] ? row->kind : "static");
            n = append_str(g_body, kListCap, n, "\t");
            n = append_str(g_body, kListCap, n, row->enabled ? "1" : "0");
            n = append_str(g_body, kListCap, n, "\t");
            n = append_field(g_body, kListCap, n, row->text);
        } else {
            n = append_field(g_body, kListCap, n, row->text);
            n = append_str(g_body, kListCap, n, "\t");
            n = append_str(g_body, kListCap, n, row->kind[0] ? row->kind : "control");
            n = append_str(g_body, kListCap, n, "\t");
            td_fmt_i(row->value, num, (int)sizeof num);
            n = append_str(g_body, kListCap, n, num);
            n = append_str(g_body, kListCap, n, "\t");
            n = append_str(g_body, kListCap, n, row->enabled ? "1" : "0");
        }
        n = append_str(g_body, kListCap, n, "\t");
        n = append_box(g_body, kListCap, n, row->left, row->top, row->right, row->bottom);
        n = append_str(g_body, kListCap, n, "\r");
        if (n < 0) break;
    }
    if (n < 0) n = 0;
    g_body[n] = 0;
    td_reply_ok(rep, what);
    key_i(rep, "COUNT", g_ui.rows.count);
    td_reply_key(rep, "APP", g_ui.rows.app[0] ? g_ui.rows.app : "?");
    key_title(rep, g_ui.rows.title);
    key_i(rep, "TRUNC", g_ui.rows.trunc ? 1 : 0);
    rep->body = g_body;
    rep->body_len = n;
}

static void cmd_dialog_text(TdReply *rep)
{
    int rc;
    rc = nl_ui_dialog(&g_ui.rows, yield_cb, NULL);
    if (rc < 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
        return;
    }
    if (rc == 1) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no dialog");
        return;
    }
    rows_body(rep, "dialog_text", 1);
}

static void cmd_controls(const Td1View *req, TdReply *rep)
{
    char name[TD1_ARG_LEN];
    int rc;
    const char *which = 0;
    if (req && req->nargs > 0) {
        if (join_args(req, 0, name, (int)sizeof name)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "controls");
            return;
        }
        which = name;
    }
    rc = nl_ui_controls(which, &g_ui.rows, yield_cb, NULL);
    if (rc < 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
        return;
    }
    if (rc == 1) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no window");
        return;
    }
    rows_body(rep, "controls", 0);
}

static void cmd_click_control(const Td1View *req, TdReply *rep)
{
    char name[TD1_ARG_LEN];
    int rc;
    int slot = 0;
    int which;
    int x;
    int y;
    NlUiRow *row;
    if (!req || req->nargs < 1 || join_args(req, 0, name, (int)sizeof name)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "click_control");
        return;
    }
    rc = nl_ui_controls(0, &g_ui.rows, yield_cb, NULL);
    if (rc < 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
        return;
    }
    if (rc == 1) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no window");
        return;
    }
    which = find_row(&g_ui.rows, name, &slot);
    if (which == 2) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "ambiguous");
        return;
    }
    if (which != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "not found");
        return;
    }
    row = &g_ui.rows.row[slot];
    if (!row->enabled) {
        td_reply_err(rep, TD1_ERR_DENIED, "disabled");
        return;
    }
    if (!row->visible || row->right <= row->left || row->bottom <= row->top) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "not found");
        return;
    }
    x = ((int)row->left + (int)row->right) / 2;
    y = ((int)row->top + (int)row->bottom) / 2;
    click_at(rep, x, y, 1, "click_control");
}

static void cmd_wait_dialog(const Td1View *req, TdReply *rep)
{
    const char *tkey;
    int timeout = 5;
    int found = 0;
    int spins = 0;
    unsigned long start;
    long limit;
    NlUiState st;
    if (!req || req->nargs > 1) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_dialog");
        return;
    }
    if (req->nargs == 1 && parse_int(req->args[0], &timeout)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_dialog");
        return;
    }
    tkey = td_view_key(req, "TIMEOUT");
    if (tkey && parse_int(tkey, &timeout)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_dialog");
        return;
    }
    if (timeout < 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_dialog");
        return;
    }
    if (timeout > 60) timeout = 60;
    start = TickCount();
    limit = (long)timeout * 60L;
    for (;;) {
        if (nl_ui_state(&st, yield_cb, NULL) == 0 && st.has_window && st.dialog) {
            found = 1;
            break;
        }
        if (timeout == 0) break;
        if ((long)(TickCount() - start) >= limit) break;
        if (spins++ > 8000) break;
        td_app_yield();
    }
    td_reply_ok(rep, "wait_for_dialog");
    key_i(rep, "FOUND", found);
    key_i(rep, "CHANGED", found);
    key_i(rep, "TIMEOUT", timeout);
    if (found) {
        td_reply_key(rep, "APP", st.app[0] ? st.app : "?");
        key_title(rep, st.title);
        key_i(rep, "KIND", st.kind);
    }
}

static void cmd_mouse_drag(const Td1View *req, TdReply *rep)
{
    int x1;
    int y1;
    int x2;
    int y2;
    int steps = 12;
    int err;
    int rc;
    if (!req || (req->nargs != 4 && req->nargs != 5)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "mouse_drag");
        return;
    }
    if (parse_int(req->args[0], &x1) || parse_int(req->args[1], &y1) ||
        parse_int(req->args[2], &x2) || parse_int(req->args[3], &y2)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "mouse_drag");
        return;
    }
    if (req->nargs == 5 && parse_int(req->args[4], &steps)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "mouse_drag");
        return;
    }
    if (steps < 1 || steps > 32) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "mouse_drag");
        return;
    }
    td_input_pump();
    if (td_input_pending() > 0) {
        td_reply_err(rep, TD1_ERR_BUSY, "busy");
        return;
    }
    if (nl_crsr_present()) {
        note_input();
        g_hit = classify_point(x1, y1);
        err = nl_crsr_drag_steps(x1, y1, x2, y2, steps, yield_cb, NULL);
        if (err == 0) {
            after_point(x1, y1);
            td_reply_ok(rep, "mouse_drag");
            td_reply_key(rep, "VIA", "crsr");
            key_i(rep, "STEPS", steps);
            report_drops(rep);
            return;
        }
        if (err != -1) {
            reply_os(rep, err, "mouse_drag");
            report_drops(rep);
            return;
        }
        g_dirty = 0;
    }
    if (need_input(rep, 2)) return;
    rc = nl_ui_drag_begin(x1, y1, x2, y2, steps);
    if (rc == -2) {
        td_reply_err(rep, TD1_ERR_BUSY, "busy");
        return;
    }
    if (rc != 0) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no drag");
        return;
    }
    note_input();
    g_hit = classify_point(x1, y1);
    note_posted();
    if (td_input_post(mouseDown, 0, (long)TickCount(), y1, x1, 0, TD_TO_FRONT | TD_HOLD) != 0) {
        nl_ui_drag_finish(yield_cb, NULL);
        td_reply_err(rep, TD1_ERR_TOOBIG, "mouse_drag");
        return;
    }
    /* TextEdit tracks inside the mouse-down and does not yield. go has
       to be set first, or the pointer stays put until that loop returns. */
    nl_ui_drag_go();
    if (wait_posted(rep)) {
        nl_ui_drag_finish(yield_cb, NULL);
        return;
    }
    if (nl_ui_drag_finish(yield_cb, NULL) != 0) {
        td_reply_err(rep, TD1_ERR_TIMEOUT, "dropped");
        report_drops(rep);
        return;
    }
    if (td_input_post(mouseUp, 0, (long)TickCount(), y2, x2, TD_MOD_BTN, TD_TO_FRONT) != 0) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "mouse_drag");
        return;
    }
    if (wait_posted(rep)) return;
    after_point(x1, y1);
    td_reply_ok(rep, "mouse_drag");
    td_reply_key(rep, "VIA", "filter");
    key_i(rep, "STEPS", steps);
    report_drops(rep);
}

/* On System 7 the front application keeps a private scrap until it is
   suspended. Bring Trapdoor forward so that application writes the desk
   scrap, then restore it. System 6 has one application and no switch. */
static int scrap_begin(ProcessSerialNumber *prev, int *switched)
{
    ProcessSerialNumber me;
    int i;
    *switched = 0;
    if (!nl_process_mgr()) return 0;
    if (GetFrontProcess(prev) != noErr || GetCurrentProcess(&me) != noErr)
        return -1;
    if (psn_eq(prev, &me)) return 0;
    if (SetFrontProcess(&me) != noErr) return -1;
    *switched = 1;
    for (i = 0; i < 45; i++) {
        ProcessSerialNumber now;
        td_app_yield();
        if (GetFrontProcess(&now) == noErr && psn_eq(&now, &me)) {
            td_app_yield();
            td_app_yield();
            return 0;
        }
    }
    return -1;
}

static void scrap_end(ProcessSerialNumber *prev, int switched)
{
    int i;
    if (!switched || !prev) return;
    if (SetFrontProcess(prev) != noErr) return;
    for (i = 0; i < 45; i++) {
        ProcessSerialNumber now;
        td_app_yield();
        if (GetFrontProcess(&now) == noErr && psn_eq(&now, prev)) {
            td_app_yield();
            return;
        }
    }
}

static const char *where_name(int where)
{
    if (where > 0) return "mem";
    if (where == 0) return "file";
    return "none";
}

static void cmd_get_clipboard(TdReply *rep)
{
    ProcessSerialNumber prev;
    int switched = 0;
    int where = -1;
    int text = 0;
    int n = 0;
    int err;
    if (scrap_begin(&prev, &switched) != 0) {
        scrap_end(&prev, switched);
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sync");
        return;
    }
    err = nl_scrap_get(g_body, kListCap - 1, &n, &where, &text);
    scrap_end(&prev, switched);
    if (err == 1) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "get_clipboard");
        return;
    }
    if (err < 0) {
        reply_os(rep, err, "get_clipboard");
        return;
    }
    td_reply_ok(rep, "get_clipboard");
    key_i(rep, "BYTES", n);
    td_reply_key(rep, "TYPE", text ? "TEXT" : "NONE");
    td_reply_key(rep, "WHERE", where_name(where));
    if (n > 0) {
        g_body[n] = 0;
        rep->body = g_body;
        rep->body_len = n;
    }
}

static void cmd_set_clipboard(const Td1View *req, TdReply *rep)
{
    ProcessSerialNumber prev;
    int switched = 0;
    int n;
    int err;
    const char *text;
    if (!req || req->nargs != 1) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "set_clipboard");
        return;
    }
    text = req->args[0];
    n = (int)strlen(text);
    if (scrap_begin(&prev, &switched) != 0) {
        scrap_end(&prev, switched);
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no sync");
        return;
    }
    err = nl_scrap_put(text, n);
    scrap_end(&prev, switched);
    if (err != 0) {
        reply_os(rep, err, "set_clipboard");
        return;
    }
    td_reply_ok(rep, "set_clipboard");
    key_i(rep, "BYTES", n);
    td_reply_key(rep, "TYPE", n > 0 ? "TEXT" : "NONE");
}

/* 0 on fit, -1 when the range is empty, -2 when it does not fit.
   A too-long name is cleared so the caller does not keep a prefix. */
static int join_range(const Td1View *req, int from, int end, char *dst, int cap)
{
    int i;
    int n = 0;
    if (!dst || cap < 1) return -1;
    dst[0] = 0;
    if (!req || from < 0 || from >= end || end > req->nargs) return -1;
    for (i = from; i < end; i++) {
        const char *s = req->args[i];
        int add = (int)strlen(s);
        if (i > from) add++;
        if (n + add >= cap) {
            dst[0] = 0;
            return -2;
        }
        if (i > from) dst[n++] = ' ';
        while (*s) dst[n++] = *s++;
    }
    dst[n] = 0;
    if (!dst[0]) return -1;
    return 0;
}

static unsigned long os_type(unsigned char a, unsigned char b,
                             unsigned char c, unsigned char d)
{
    return ((unsigned long)a << 24) | ((unsigned long)b << 16) |
           ((unsigned long)c << 8) | (unsigned long)d;
}

static int four_code(const char *s, unsigned long *out)
{
    int i;
    unsigned long v = 0;
    if (!s || !out) return -1;
    for (i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0) return -1;
        v = (v << 8) | (unsigned long)c;
    }
    if (s[4] != 0) return -1;
    *out = v;
    return 0;
}

/* Case-insensitive, diacritic-sensitive. An empty string matches nothing,
   so a title of "?" does not match a window whose title is empty. */
static int cstr_eq(const char *a, const char *b, int max)
{
    unsigned char pa[128];
    unsigned char pb[128];
    int i;
    if (!a || !b || max < 1 || max > 127) return 0;
    if (!a[0] || !b[0]) return 0;
    for (i = 0; a[i] && i < max; i++) pa[1 + i] = (unsigned char)a[i];
    if (a[i]) return 0;
    pa[0] = (unsigned char)i;
    for (i = 0; b[i] && i < max; i++) pb[1 + i] = (unsigned char)b[i];
    if (b[i]) return 0;
    pb[0] = (unsigned char)i;
    return EqualString(pa, pb, 0, 1) ? 1 : 0;
}

static void fail_ae(TdReply *rep, int err, const char *what)
{
    if (err == NL_AE_NO_PROCESS)
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no process");
    else if (err == NL_AE_NO_EVENTS)
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no events");
    else if (err == NL_AE_NO_ALIAS)
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no alias");
    else if (err == NL_AE_TOO_BIG)
        td_reply_err(rep, TD1_ERR_TOOBIG, what);
    else if (err == NL_AE_AMBIGUOUS)
        td_reply_err(rep, TD1_ERR_SYNTAX, "ambiguous");
    else if (err == procNotFound)
        td_reply_err(rep, procNotFound, "not running");
    else
        reply_os(rep, err, what);
}

static int spec_of(const char *path, FSSpec *spec)
{
    short vref = 0;
    long dir = kRoot;
    int is_dir = 1;
    Str63 file;
    int err = resolve(path, &vref, &dir, &is_dir, file);
    if (err) return err;
    if (is_dir || file[0] == 0) return fnfErr;
    memset(spec, 0, sizeof *spec);
    spec->vRefNum = vref;
    spec->parID = dir;
    memcpy(spec->name, file, (size_t)file[0] + 1);
    return 0;
}

static void spec_name(const FSSpec *spec, char *dst, int cap)
{
    int n;
    int i;
    if (!dst || cap < 1) return;
    dst[0] = 0;
    if (!spec) return;
    n = spec->name[0];
    if (n >= cap) n = cap - 1;
    for (i = 0; i < n; i++) dst[i] = (char)spec->name[1 + i];
    dst[n] = 0;
}

static int front_is(ProcessSerialNumber *psn)
{
    ProcessSerialNumber now;
    Boolean same = 0;
    if (!psn) return 0;
    if (GetFrontProcess(&now) != noErr) return 0;
    if (SameProcess(&now, psn, &same) != noErr) return 0;
    return same ? 1 : 0;
}

/* SetFrontProcess can return before the process is actually front. */
static int wait_front(ProcessSerialNumber *psn)
{
    unsigned long start = TickCount();
    int yields = 0;
    for (;;) {
        if (front_is(psn)) return 1;
        if (yields >= 80) return 0;
        if ((long)(TickCount() - start) >= 120L) return 0;
        td_app_yield();
        yields++;
    }
}

static void adopt_self(ProcessSerialNumber *self)
{
    if (!may_take_front()) {
        g_dirty = 0;
        return;
    }
    if (!front_is(self) && SetFrontProcess(self) == noErr)
        (void)wait_front(self);
    g_dirty = 0;
}

static int win_has(const NlFrontWin *w, int x, int y)
{
    return w && (long)x >= (long)w->left && (long)x < (long)w->right &&
           (long)y >= (long)w->top && (long)y < (long)w->bottom;
}

static int app_is(const char *app, const char *self)
{
    return app && self && app[0] && strcmp(app, self) == 0;
}

static int self_app(char *dst, int cap)
{
    ProcessSerialNumber self;
    ProcessInfoRec info;
    Str255 name;
    FSSpec spec;
    int n;
    int i;
    if (!dst || cap < 2) return -1;
    dst[0] = 0;
    if (GetCurrentProcess(&self) != noErr) return -1;
    prep_pinfo(&info, name, &spec);
    if (GetProcessInformation(&self, &info) != noErr) return -1;
    n = name[0];
    if (n <= 0) {
        dst[0] = '?';
        dst[1] = 0;
        return 0;
    }
    if (n >= cap) n = cap - 1;
    for (i = 0; i < n; i++) dst[i] = (char)name[1 + i];
    dst[n] = 0;
    return 0;
}

/* Recorded before the click. The front application's windows sit above
   every other process, and the first hit in that list is the top one.
   FindWindow cannot see a covering window, so it only decides between
   the desktop and "maybe ours" when the front layer misses the point. */
static int classify_point(int x, int y)
{
    char self[32];
    int i;
    int saw_self = 0;
    int saw_other = 0;
    if (!nl_process_mgr()) return kHitSelf;
    if (self_app(self, (int)sizeof self)) return kHitUnknown;
    if (nl_front_windows_scope(&g_wins, NL_FRONT_ONLY, yield_cb, NULL) != 0)
        return kHitUnknown;
    for (i = 0; i < g_wins.count; i++) {
        NlFrontWin *w = &g_wins.win[i];
        /* A front-only sample is that process, front window first. */
        if (g_wins.scope != NL_FRONT_ONLY && !app_is(w->app, g_wins.front_app))
            continue;
        if (!win_has(w, x, y)) continue;
        return app_is(w->app, self) ? kHitSelf : kHitFrontOther;
    }
    if (!td_app_owns_point(x, y)) return kHitDesk;
    if (nl_front_windows(&g_wins, yield_cb, NULL) != 0) return kHitUnknown;
    for (i = 0; i < g_wins.count; i++) {
        NlFrontWin *w = &g_wins.win[i];
        if (!win_has(w, x, y)) continue;
        if (app_is(w->app, self)) saw_self = 1;
        else saw_other = 1;
    }
    if (saw_other) return kHitBack;
    if (saw_self && !g_wins.partial) return kHitSelf;
    return kHitUnknown;
}

/* A cursor click does not post an event, and GetFrontProcess can keep
   the previous application after our own window has come forward. Wake
   that process so a real switch can win, then adopt Trapdoor only when
   the pre-click sample says the topmost window was ours. A click in
   another application's window or on the desktop never calls
   SetFrontProcess. */
static void after_point(int x, int y)
{
    ProcessSerialNumber self;
    ProcessSerialNumber now;
    unsigned long start;
    int yields = 0;
    int we_were_front = 0;
    (void)x;
    (void)y;
    if (!g_dirty || !nl_process_mgr()) return;
    if (GetCurrentProcess(&self) != noErr) return;
    if (g_have_before && psn_eq(&g_before, &self))
        we_were_front = 1;
    if (g_hit == kHitFrontOther) {
        g_dirty = 0;
        return;
    }
    start = TickCount();
    while (yields < 80 && (long)(TickCount() - start) < 90L) {
        if (g_have_before)
            (void)WakeUpProcess(&g_before);
        td_app_yield();
        yields++;
        if (g_have_before && GetFrontProcess(&now) == noErr && !psn_eq(&now, &g_before)) {
            g_dirty = 0;
            return;
        }
        if (g_hit != kHitSelf || we_were_front) continue;
        if (td_app_hilited()) {
            adopt_self(&self);
            return;
        }
        if ((long)(TickCount() - start) >= 20L) {
            adopt_self(&self);
            return;
        }
    }
    if (g_have_before && GetFrontProcess(&now) == noErr && !psn_eq(&now, &g_before)) {
        g_dirty = 0;
        return;
    }
    if (g_hit == kHitSelf && !we_were_front) {
        adopt_self(&self);
        return;
    }
    g_dirty = 0;
}

static int take_proc_name(const Td1View *req, char *dst, int cap)
{
    if (!req || req->nargs < 1) return -1;
    if (join_range(req, 0, req->nargs, dst, cap)) return -1;
    return 0;
}

static void cmd_activate_app(const Td1View *req, TdReply *rep)
{
    char want[32];
    char app[32];
    ProcessSerialNumber psn;
    int err;
    OSErr oerr;
    if (take_proc_name(req, want, (int)sizeof want)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "activate_app");
        return;
    }
    err = nl_proc_find_name(want, &psn, app, (int)sizeof app);
    if (err) {
        fail_ae(rep, err, "activate_app");
        return;
    }
    if (!front_is(&psn)) {
        oerr = SetFrontProcess(&psn);
        if (oerr != noErr) {
            reply_os(rep, oerr, "activate_app");
            return;
        }
        if (!wait_front(&psn)) {
            td_reply_err(rep, TD1_ERR_UNAVAIL, "no sync");
            return;
        }
    }
    g_dirty = 0;
    td_reply_ok(rep, "activate_app");
    key_text(rep, "APP", app);
}

static void open_ok(TdReply *rep, const char *via, const char *app)
{
    td_reply_ok(rep, "open_document");
    td_reply_key(rep, "VIA", via);
    key_text(rep, "APP", app);
}

static void cmd_open_document(const Td1View *req, TdReply *rep)
{
    FSSpec doc;
    FSSpec app;
    ProcessSerialNumber psn;
    FInfo info;
    char name[32];
    int err;
    OSErr oerr;
    if (!req || (req->nargs != 1 && req->nargs != 2)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "open_document");
        return;
    }
    err = spec_of(req->args[0], &doc);
    if (err) {
        reply_os(rep, err, "open_document");
        return;
    }
    if (req->nargs == 2) {
        err = spec_of(req->args[1], &app);
        if (err) {
            reply_os(rep, err, "open_document");
            return;
        }
    }
    if (!nl_process_mgr()) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no process");
        return;
    }
    if (!nl_ae_present()) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no events");
        return;
    }
    if (req->nargs == 1) {
        err = nl_proc_find(1, NULL, os_type('M', 'A', 'C', 'S'), &psn,
                           name, (int)sizeof name);
        if (err == procNotFound)
            err = nl_proc_find(0, "Finder", 0, &psn, name, (int)sizeof name);
        if (err == procNotFound) {
            td_reply_err(rep, TD1_ERR_UNAVAIL, "no finder");
            return;
        }
        if (err) {
            fail_ae(rep, err, "open_document");
            return;
        }
        err = nl_ae_open_doc(&psn, &doc);
        if (err) {
            fail_ae(rep, err, "open_document");
            return;
        }
        open_ok(rep, "event", name);
        return;
    }
    oerr = FSpGetFInfo(&app, &info);
    if (oerr != noErr) {
        reply_os(rep, oerr, "open_document");
        return;
    }
    if ((unsigned long)info.fdType != os_type('A', 'P', 'P', 'L')) {
        td_reply_err(rep, paramErr, "not app");
        return;
    }
    err = nl_proc_find_app(&app, &psn, name, (int)sizeof name);
    if (err == 0) {
        err = nl_ae_open_doc(&psn, &doc);
        if (err) {
            fail_ae(rep, err, "open_document");
            return;
        }
        open_ok(rep, "event", name);
        return;
    }
    if (err != procNotFound) {
        fail_ae(rep, err, "open_document");
        return;
    }
    err = nl_ae_launch_doc(&app, &doc, &psn);
    if (err == 0) {
        spec_name(&app, name, (int)sizeof name);
        open_ok(rep, "launch", name);
        return;
    }
    /* Already running, past the 64-process walk: the launch PSN still names it. */
    if (nl_proc_same_app(&psn, &app, name, (int)sizeof name) == 0 &&
        nl_ae_open_doc(&psn, &doc) == 0) {
        open_ok(rep, "event", name);
        return;
    }
    fail_ae(rep, err, "open_document");
}

static void cmd_quit_app(const Td1View *req, TdReply *rep)
{
    char want[32];
    char app[32];
    ProcessSerialNumber psn;
    int err;
    if (take_proc_name(req, want, (int)sizeof want)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "quit_app");
        return;
    }
    err = nl_proc_find_name(want, &psn, app, (int)sizeof app);
    if (err) {
        fail_ae(rep, err, "quit_app");
        return;
    }
    err = nl_ae_send(&psn, os_type('a', 'e', 'v', 't'), os_type('q', 'u', 'i', 't'));
    if (err) {
        fail_ae(rep, err, "quit_app");
        return;
    }
    td_reply_ok(rep, "quit_app");
    key_text(rep, "APP", app);
}

static void cmd_send_appleevent(const Td1View *req, TdReply *rep)
{
    const char *sig;
    char want[32];
    char app[32];
    ProcessSerialNumber psn;
    unsigned long cls = 0;
    unsigned long id = 0;
    unsigned long signature = 0;
    int err;
    if (!req || req->nargs < 2 ||
        four_code(req->args[0], &cls) || four_code(req->args[1], &id)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "send_appleevent");
        return;
    }
    sig = td_view_key(req, "SIG");
    if (sig) {
        if (req->nargs != 2 || four_code(sig, &signature)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "send_appleevent");
            return;
        }
        err = nl_proc_find(1, NULL, signature, &psn, app, (int)sizeof app);
    } else {
        if (join_range(req, 2, req->nargs, want, (int)sizeof want)) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "send_appleevent");
            return;
        }
        err = nl_proc_find_name(want, &psn, app, (int)sizeof app);
    }
    if (err) {
        fail_ae(rep, err, "send_appleevent");
        return;
    }
    err = nl_ae_send(&psn, cls, id);
    if (err) {
        fail_ae(rep, err, "send_appleevent");
        return;
    }
    td_reply_ok(rep, "send_appleevent");
    key_text(rep, "CLASS", req->args[0]);
    key_text(rep, "ID", req->args[1]);
    key_text(rep, "APP", app);
}

/* The short text is the start of the message. Returns become spaces.
   The body keeps the original bytes, so this does not write a NUL there. */
static void script_text(const uint8_t *src, int n, char *dst, int cap)
{
    int i = 0;
    int o = 0;
    if (!dst || cap < 1) return;
    if (!src || n < 0) n = 0;
    while (i < n && o + 1 < cap) {
        char c = (char)src[i++];
        if (c == '\t' || c == '\r' || c == '\n' || c == 0) c = ' ';
        dst[o++] = c;
    }
    dst[o] = 0;
}

static void cmd_execute_applescript(const Td1View *req, TdReply *rep)
{
    NlOsaResult r;
    const void *src;
    char msg[TD1_TEXT_LEN];
    int n;
    if (!req || req->nkeys != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "execute_applescript");
        return;
    }
    if (req->body) {
        if (req->nargs != 0 || req->body_len < 0) {
            td_reply_err(rep, TD1_ERR_SYNTAX, "execute_applescript");
            return;
        }
        src = req->body;
        n = req->body_len;
    } else if (req->nargs == 1) {
        src = req->args[0];
        n = (int)strlen(req->args[0]);
    } else {
        td_reply_err(rep, TD1_ERR_SYNTAX, "execute_applescript");
        return;
    }
    nl_osa_run(src, n, g_body, NL_OSA_RESULT_MAX, td_app_yield, &r);
    if (r.kind == NL_OSA_OK || r.kind == NL_OSA_NONE) {
        td_reply_ok(rep, "execute_applescript");
        key_i(rep, "BYTES", r.kind == NL_OSA_NONE ? 0 : r.length);
        td_reply_key(rep, "RESULT", r.kind == NL_OSA_NONE ? "none" : "value");
        if (r.kind == NL_OSA_OK && r.length > 0) {
            rep->body = g_body;
            rep->body_len = r.length;
        }
        return;
    }
    if (r.kind == NL_OSA_NO_EVENTS) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no events");
        return;
    }
    if (r.kind == NL_OSA_NO_COMPONENTS) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no components");
        return;
    }
    if (r.kind == NL_OSA_NO_APPLESCRIPT) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no applescript");
        return;
    }
    if (r.kind == NL_OSA_EMPTY) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "empty");
        return;
    }
    if (r.kind == NL_OSA_BAD) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "bad");
        return;
    }
    if (r.kind == NL_OSA_TOO_BIG) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        if (r.stage[0]) td_reply_key(rep, "STAGE", r.stage);
        return;
    }
    if (r.kind == NL_OSA_OS) {
        td_reply_err(rep, r.number, r.stage[0] ? r.stage : "execute_applescript");
        return;
    }
    if (r.kind == NL_OSA_SCRIPT) {
        script_text(g_body, r.length, msg, (int)sizeof msg);
        if (!msg[0]) td_copy(msg, (int)sizeof msg, r.stage[0] ? r.stage : "execute_applescript");
        td_reply_err(rep, r.number, msg);
        if (r.stage[0]) td_reply_key(rep, "STAGE", r.stage);
        key_i(rep, "BYTES", r.length);
        if (r.length > 0) {
            rep->body = g_body;
            rep->body_len = r.length;
        }
        return;
    }
    td_reply_err(rep, TD1_ERR_UNAVAIL, "execute_applescript");
}

/* TIMEOUT= wins. Otherwise a trailing all-digit word is the timeout.
   Default 5 seconds, capped at 60. Zero polls once. */
static int take_timeout(const Td1View *req, int *nkeep, int *timeout)
{
    const char *tkey;
    int t = 5;
    int n;
    int keyed = 0;
    if (!req || !nkeep || !timeout) return -1;
    n = req->nargs;
    tkey = td_view_key(req, "TIMEOUT");
    if (tkey) {
        if (parse_int(tkey, &t)) return -1;
        keyed = 1;
    }
    if (!keyed && n >= 2 && pure_int(req->args[n - 1], &t) == 0) n--;
    if (t < 0) return -1;
    if (t > 60) t = 60;
    *nkeep = n;
    *timeout = t;
    return 0;
}

/* GONE 1, or STATE gone / exited, waits until no match remains.
   The two keys must agree. Default is to wait until it is running. */
static int take_gone(const Td1View *req, int *gone)
{
    const char *gk = td_view_key(req, "GONE");
    const char *sk = td_view_key(req, "STATE");
    int g = 0;
    int sg = 0;
    int have_g = 0;
    int have_s = 0;
    if (gk) {
        if (parse_int(gk, &g) || (g != 0 && g != 1)) return -1;
        have_g = 1;
    }
    if (sk) {
        if (fold_eq(sk, "running")) sg = 0;
        else if (fold_eq(sk, "gone") || fold_eq(sk, "exited")) sg = 1;
        else return -1;
        have_s = 1;
    }
    if (have_g && have_s && g != sg) return -1;
    if (have_g) *gone = g;
    else if (have_s) *gone = sg;
    else *gone = 0;
    return 0;
}

static int take_scope(const Td1View *req, int *front_only)
{
    const char *s = td_view_key(req, "SCOPE");
    if (!front_only) return -1;
    if (!s || fold_eq(s, "all")) {
        *front_only = 0;
        return 0;
    }
    if (fold_eq(s, "front")) {
        *front_only = 1;
        return 0;
    }
    return -1;
}

static int proc_running(const char *name, char *app, int app_cap, int *running)
{
    ProcessSerialNumber psn;
    int err = nl_proc_find_name(name, &psn, app, app_cap);
    if (err == 0) {
        *running = 1;
        return 0;
    }
    if (err == procNotFound) {
        *running = 0;
        if (app && app_cap > 0) app[0] = 0;
        return 0;
    }
    return err;
}

static void cmd_wait_process(const Td1View *req, TdReply *rep)
{
    char name[32];
    char app[32];
    int nkeep = 0;
    int timeout = 5;
    int gone = 0;
    int running = 0;
    int found = 0;
    int spins = 0;
    int err;
    unsigned long start;
    long limit;
    if (!req || take_timeout(req, &nkeep, &timeout) || take_gone(req, &gone) ||
        join_range(req, 0, nkeep, name, (int)sizeof name)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_process");
        return;
    }
    if (!nl_process_mgr()) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no process");
        return;
    }
    app[0] = 0;
    start = TickCount();
    limit = (long)timeout * 60L;
    for (;;) {
        err = proc_running(name, app, (int)sizeof app, &running);
        if (err) {
            fail_ae(rep, err, "wait_for_process");
            return;
        }
        if (gone ? !running : running) {
            found = 1;
            break;
        }
        if (timeout == 0) break;
        if ((long)(TickCount() - start) >= limit) break;
        if (spins++ > 8000) break;
        td_app_yield();
    }
    td_reply_ok(rep, "wait_for_process");
    key_i(rep, "FOUND", found);
    key_i(rep, "TIMEOUT", timeout);
    td_reply_key(rep, "STATE", running ? "running" : "gone");
    if (running) key_text(rep, "APP", app);
}

static int window_hit(const char *title, int front_only)
{
    int i;
    int n = g_wins.count;
    if (n > NL_FRONT_MAX) n = NL_FRONT_MAX;
    for (i = 0; i < n; i++) {
        NlFrontWin *w = &g_wins.win[i];
        if (front_only && !cstr_eq(w->app, g_wins.front_app, 31)) continue;
        if (cstr_eq(w->title, title, 127)) return i;
    }
    return -1;
}

static void cmd_wait_window(const Td1View *req, TdReply *rep)
{
    char title[128];
    int nkeep = 0;
    int timeout = 5;
    int front_only = 0;
    int found = 0;
    int hit = -1;
    int spins = 0;
    int rc;
    unsigned long start;
    long limit;
    if (!req || take_timeout(req, &nkeep, &timeout) || take_scope(req, &front_only)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_window");
        return;
    }
    rc = join_range(req, 0, nkeep, title, (int)sizeof title);
    if (rc == -2) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "wait_for_window");
        return;
    }
    if (rc) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "wait_for_window");
        return;
    }
    start = TickCount();
    limit = (long)timeout * 60L;
    for (;;) {
        rc = nl_front_windows_scope(&g_wins,
                                    front_only ? NL_FRONT_ONLY : NL_FRONT_ALL,
                                    yield_cb, NULL);
        if (rc != 0) {
            td_reply_err(rep, TD1_ERR_UNAVAIL, "no sample");
            return;
        }
        hit = window_hit(title, front_only);
        if (hit >= 0) {
            found = 1;
            break;
        }
        if (timeout == 0) break;
        if ((long)(TickCount() - start) >= limit) break;
        if (spins++ > 8000) break;
        td_app_yield();
    }
    td_reply_ok(rep, "wait_for_window");
    key_i(rep, "FOUND", found);
    key_i(rep, "TIMEOUT", timeout);
    td_reply_key(rep, "SCOPE", front_only ? "front" : "all");
    if (found) {
        NlFrontWin *w = &g_wins.win[hit];
        key_text(rep, "APP", w->app);
        key_title(rep, w->title);
        key_i(rep, "LEFT", w->left);
        key_i(rep, "TOP", w->top);
        key_i(rep, "RIGHT", w->right);
        key_i(rep, "BOTTOM", w->bottom);
    } else if (g_wins.partial) {
        td_reply_key(rep, "PARTIAL", "1");
    }
}

static void key_u(TdReply *rep, const char *key, unsigned long v)
{
    char b[16];
    char tmp[16];
    int t = 0;
    int n = 0;
    if (v == 0) tmp[t++] = '0';
    while (v && t < (int)sizeof tmp) {
        tmp[t++] = (char)('0' + (v % 10UL));
        v /= 10UL;
    }
    while (t > 0 && n + 1 < (int)sizeof b) b[n++] = tmp[--t];
    b[n] = 0;
    td_reply_key(rep, key, b);
}

static int bare_cmd(const Td1View *req)
{
    if (!req || req->nargs != 0 || req->nkeys != 0 || req->body_len != 0) return 0;
    if (req->body) return 0;
    return 1;
}

static void info_fail(TdReply *rep, int err, const char *what)
{
    if (err == NL_INFO_NO_FOLDERS)
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no folders");
    else if (err == NL_INFO_NOT_FOUND)
        td_reply_err(rep, TD1_ERR_UNAVAIL, "not found");
    else if (err == NL_INFO_AMBIGUOUS)
        td_reply_err(rep, TD1_ERR_SYNTAX, "ambiguous");
    else if (err == NL_INFO_TOO_BIG)
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
    else
        reply_os(rep, err, what);
}

static void reply_body(TdReply *rep, int lines)
{
    if (lines <= 0) return;
    rep->body = g_body;
    rep->body_len = (int)strlen((char *)g_body);
}

static void cmd_get_system_info(TdReply *rep)
{
    int lines = 0;
    int trunc = 0;
    nl_info_system((char *)g_body, kListCap, &lines, &trunc);
    td_reply_ok(rep, "get_system_info");
    key_i(rep, "COUNT", lines);
    if (trunc) key_i(rep, "TRUNC", 1);
    reply_body(rep, lines);
}

static void cmd_get_network_info(TdReply *rep)
{
    int lines = 0;
    int trunc = 0;
    nl_info_network((char *)g_body, kListCap, &lines, &trunc);
    td_reply_ok(rep, "get_network_info");
    key_i(rep, "COUNT", lines);
    if (trunc) key_i(rep, "TRUNC", 1);
    reply_body(rep, lines);
}

static void cmd_list_folder(TdReply *rep, int kind, const char *cmd)
{
    int lines = 0;
    int trunc = 0;
    int err = nl_info_folder(kind, (char *)g_body, kListCap, &lines, &trunc);
    if (err) {
        info_fail(rep, err, cmd);
        return;
    }
    td_reply_ok(rep, cmd);
    key_i(rep, "COUNT", lines);
    key_i(rep, "TRUNC", trunc ? 1 : 0);
    reply_body(rep, lines);
}

static void cmd_list_fonts(TdReply *rep)
{
    int lines = 0;
    int trunc = 0;
    int err = nl_info_fonts((char *)g_body, kListCap, &lines, &trunc);
    if (err) {
        info_fail(rep, err, "list_fonts");
        return;
    }
    td_reply_ok(rep, "list_fonts");
    key_i(rep, "COUNT", lines);
    key_i(rep, "TRUNC", trunc ? 1 : 0);
    reply_body(rep, lines);
}

/* Sprout's snapshot. `status` stays the connection report. Keys are
   skipped when the fact was not read, so the set stays within 16. */
static void cmd_get_status(TdReply *rep)
{
    NlInfoStatus st;
    nl_info_status(&st);
    td_reply_ok(rep, "get_status");
    if (st.have_sys) td_reply_key(rep, "SYS", st.sys);
    if (st.have_machine && !st.environs) key_i(rep, "MACHINE", (int)st.machine);
    if (st.cpu[0]) td_reply_key(rep, "CPU", st.cpu);
    if (st.arch[0]) td_reply_key(rep, "ARCH", st.arch);
    if (st.front[0]) td_reply_key(rep, "FRONT", st.front);
    if (st.have_ram) key_u(rep, "RAM", st.ram);
    if (st.have_logical) key_u(rep, "LOGICAL", st.logical);
    if (st.have_free) key_u(rep, "FREE", st.free_mem);
    if (st.have_temp) key_u(rep, "TEMP", st.temp_mem);
    key_u(rep, "UPTIME", st.uptime);
    if (st.have_screen) {
        key_i(rep, "W", st.w);
        key_i(rep, "H", st.h);
        key_i(rep, "DEPTH", st.depth);
    }
    key_i(rep, "MX", st.mouse_h);
    key_i(rep, "MY", st.mouse_v);
    if (st.have_addr) td_reply_key(rep, "ADDR", st.addr32 ? "32" : "24");
}

static int path_fits_key(const char *path, int n)
{
    int i;
    if (!path || n < 0 || n >= TD1_VAL_LEN) return 0;
    for (i = 0; i < n; i++) {
        if (path[i] == '\r' || path[i] == '\n') return 0;
    }
    return 1;
}

static void reply_app(TdReply *rep, const NlInfoApp *app)
{
    td_reply_ok(rep, "get_application_info");
    if (app->have_path) {
        if (path_fits_key((char *)g_body, app->path_len))
            td_reply_key(rep, "PATH", (char *)g_body);
        else {
            key_i(rep, "BYTES", app->path_len);
            rep->body = g_body;
            rep->body_len = app->path_len;
        }
    }
    if (app->have_file) {
        td_reply_key(rep, "TYPE", app->type);
        td_reply_key(rep, "CREATOR", app->creator);
    }
    if (app->have_version) td_reply_key(rep, "VERSION", app->version);
    key_i(rep, "RUNNING", app->running ? 1 : 0);
}

static void cmd_get_application_info(const Td1View *req, TdReply *rep)
{
    char name[TD1_ARG_LEN];
    NlInfoApp app;
    int rc;
    int err;
    if (!req || req->nkeys != 0 || req->body_len != 0 || req->body) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_application_info");
        return;
    }
    rc = join_range(req, 0, req->nargs, name, (int)sizeof name);
    if (rc == -2) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "get_application_info");
        return;
    }
    if (rc != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "get_application_info");
        return;
    }
    if (strchr(name, ':')) {
        short vref = 0;
        long dir = kRoot;
        int is_dir = 0;
        Str63 file;
        err = resolve(name, &vref, &dir, &is_dir, file);
        if (err) {
            reply_os(rep, err, "get_application_info");
            return;
        }
        if (is_dir || file[0] == 0) {
            td_reply_err(rep, paramErr, "folder");
            return;
        }
        err = nl_info_app_file(vref, dir, file, (char *)g_body, kListCap, &app);
    } else {
        err = nl_info_app_name(name, (char *)g_body, kListCap, &app);
    }
    if (err) {
        if (err == paramErr) td_reply_err(rep, paramErr, "folder");
        else info_fail(rep, err, "get_application_info");
        return;
    }
    if (app.path_big) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    reply_app(rep, &app);
}

void td_hello_fill(void *ctx, TdReply *rep)
{
    TdApp *app = (TdApp *)ctx;
    char b[16];
    int mactcp = 0;
    fill_machine(rep);
    td_reply_key(rep, "AGENT", "Trapdoor");
    td_reply_key(rep, "FORM", "app");
    if (app) {
        td_fmt_i(app->reverse ? app->rev_port : app->listen_port, b, (int)sizeof b);
        td_reply_key(rep, "PORT", b);
        td_reply_key(rep, "MODE", app->reverse ? "reverse" : "listen");
        if (app->reverse) td_reply_key(rep, "REV", app->rev_host);
        if (app->srv && nl_mtcp_srv_state(app->srv) != NL_SRV_NODRV) mactcp = 1;
    }
    td_reply_key(rep, "MACTCP", mactcp ? "yes" : "no");
}

int td_dispatch(void *ctx, const Td1View *req, TdReply *rep)
{
    if (!req || !rep) return -1;
    if (td_eq(req->cmd, "ping")) td_reply_ok(rep, "pong");
    else if (td_eq(req->cmd, "caps") || td_eq(req->cmd, "about")) cmd_about(ctx, rep);
    else if (td_eq(req->cmd, "status")) cmd_status(rep);
    else if (td_eq(req->cmd, "get_status")) {
        if (!bare_cmd(req)) td_reply_err(rep, TD1_ERR_SYNTAX, "get_status");
        else cmd_get_status(rep);
    } else if (td_eq(req->cmd, "get_system_info")) {
        if (!bare_cmd(req)) td_reply_err(rep, TD1_ERR_SYNTAX, "get_system_info");
        else cmd_get_system_info(rep);
    } else if (td_eq(req->cmd, "get_network_info")) {
        if (!bare_cmd(req)) td_reply_err(rep, TD1_ERR_SYNTAX, "get_network_info");
        else cmd_get_network_info(rep);
    } else if (td_eq(req->cmd, "list_extensions")) {
        if (!bare_cmd(req)) td_reply_err(rep, TD1_ERR_SYNTAX, "list_extensions");
        else cmd_list_folder(rep, NL_INFO_EXTENSIONS, "list_extensions");
    } else if (td_eq(req->cmd, "list_control_panels")) {
        if (!bare_cmd(req)) td_reply_err(rep, TD1_ERR_SYNTAX, "list_control_panels");
        else cmd_list_folder(rep, NL_INFO_PANELS, "list_control_panels");
    } else if (td_eq(req->cmd, "list_fonts")) {
        if (!bare_cmd(req)) td_reply_err(rep, TD1_ERR_SYNTAX, "list_fonts");
        else cmd_list_fonts(rep);
    } else if (td_eq(req->cmd, "get_application_info")) cmd_get_application_info(req, rep);
    else if (td_eq(req->cmd, "ls")) {
        if (req->nargs != 1) td_reply_err(rep, TD1_ERR_SYNTAX, "ls");
        else cmd_ls(req->args[0], rep);
    } else if (td_eq(req->cmd, "vols")) cmd_vols(rep);
    else if (td_eq(req->cmd, "launch")) {
        if (req->nargs != 1) td_reply_err(rep, TD1_ERR_SYNTAX, "launch");
        else cmd_launch(req->args[0], rep);
    } else if (td_eq(req->cmd, "apps")) cmd_apps(rep);
    else if (td_eq(req->cmd, "front")) cmd_front(rep);
    else if (td_eq(req->cmd, "windows")) cmd_windows(rep);
    else if (td_eq(req->cmd, "front_window")) cmd_front_window(rep);
    else if (td_eq(req->cmd, "front_state")) {
        if (req->nargs != 0) td_reply_err(rep, TD1_ERR_SYNTAX, "front_state");
        else cmd_front_state(rep);
    } else if (td_eq(req->cmd, "menus")) {
        if (req->nargs != 0) td_reply_err(rep, TD1_ERR_SYNTAX, "menus");
        else cmd_menus(rep);
    } else if (td_eq(req->cmd, "menu_items")) cmd_menu_items(req, rep);
    else if (td_eq(req->cmd, "menu_select")) cmd_menu_select(req, rep);
    else if (td_eq(req->cmd, "dialog_text")) {
        if (req->nargs != 0) td_reply_err(rep, TD1_ERR_SYNTAX, "dialog_text");
        else cmd_dialog_text(rep);
    } else if (td_eq(req->cmd, "controls")) cmd_controls(req, rep);
    else if (td_eq(req->cmd, "click_control")) cmd_click_control(req, rep);
    else if (td_eq(req->cmd, "click")) cmd_click(req, rep);
    else if (td_eq(req->cmd, "move")) cmd_move(req, rep);
    else if (td_eq(req->cmd, "mouse_drag")) cmd_mouse_drag(req, rep);
    else if (td_eq(req->cmd, "key")) cmd_key(req, rep);
    else if (td_eq(req->cmd, "type")) cmd_type(req, rep, "type");
    else if (td_eq(req->cmd, "type_text")) cmd_type(req, rep, "type_text");
    else if (td_eq(req->cmd, "get_clipboard")) {
        if (req->nargs != 0) td_reply_err(rep, TD1_ERR_SYNTAX, "get_clipboard");
        else cmd_get_clipboard(rep);
    } else if (td_eq(req->cmd, "set_clipboard")) cmd_set_clipboard(req, rep);
    else if (td_eq(req->cmd, "screenshot")) {
        TdShotIn in;
        memset(&in, 0, sizeof in);
        if (shot_keys(req, &in, rep)) {
            /* shot_keys already replied. */
        } else if (req->nargs == 0) {
            in.full = 1;
            td_capture(&in, rep);
        } else if (req->nargs == 4) {
            if (parse_int(req->args[0], &in.x) || parse_int(req->args[1], &in.y) ||
                parse_int(req->args[2], &in.w) || parse_int(req->args[3], &in.h))
                td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            else td_capture(&in, rep);
        } else td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
    } else if (td_eq(req->cmd, "screen_sig")) {
        if (req->nargs != 0) td_reply_err(rep, TD1_ERR_SYNTAX, "screen_sig");
        else cmd_screen_sig(rep);
    } else if (td_eq(req->cmd, "wait_for_screen_change")) cmd_wait_screen(req, rep);
    else if (td_eq(req->cmd, "wait_for_dialog")) cmd_wait_dialog(req, rep);
    else if (td_eq(req->cmd, "activate_app")) cmd_activate_app(req, rep);
    else if (td_eq(req->cmd, "open_document")) cmd_open_document(req, rep);
    else if (td_eq(req->cmd, "quit_app")) cmd_quit_app(req, rep);
    else if (td_eq(req->cmd, "send_appleevent")) cmd_send_appleevent(req, rep);
    else if (td_eq(req->cmd, "execute_applescript")) cmd_execute_applescript(req, rep);
    else if (td_eq(req->cmd, "wait_for_process")) cmd_wait_process(req, rep);
    else if (td_eq(req->cmd, "wait_for_window")) cmd_wait_window(req, rep);
    else if (td_cmd_files(req, rep)) {
        /* get_file_info, download_file, upload_file, create_folder,
           copy_file, and delete_file fill the reply themselves. */
    } else if (td_cmd_extra(req, rep)) {
        /* read_text, write_text, search_files, rename_file, move_file,
           list_resources, get_resource, and get_menu_state. */
    } else if (td_eq(req->cmd, "bye")) {
        td_files_reset();
        td_reply_ok(rep, "bye");
    } else td_reply_err(rep, TD1_ERR_UNKNOWN, "unknown");
    return 0;
}
