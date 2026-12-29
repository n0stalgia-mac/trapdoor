/* Toolbox commands. The session core calls this; it does not own the socket. */
#include "td_cmds.h"

#include "td_app.h"
#include "td_input.h"
#include "td_keys.h"
#include "td_shot.h"

#include <string.h>

#include <Events.h>
#include <Files.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Processes.h>
#include <Quickdraw.h>
#include <Windows.h>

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

static void cmd_apps(TdReply *rep)
{
    ProcessSerialNumber psn;
    ProcessSerialNumber front;
    int n = 0;
    int count = 0;
    int guard = 0;
    char num[16];
    int have_front;
    psn.highLongOfPSN = 0;
    psn.lowLongOfPSN = kNoProcess;
    have_front = GetFrontProcess(&front) == noErr;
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
    err = GetFrontProcess(&psn);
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

static void cmd_windows(TdReply *rep)
{
    WindowPeek w;
    GrafPtr save;
    int n = 0;
    int count = 0;
    int guard = 0;
    char num[16];
    GetPort(&save);
    w = LMGetWindowList();
    while (w && guard++ < 64) {
        if (w->visible) {
            Rect r;
            Point tl;
            Point br;
            unsigned char title[256];
            char line[80];
            title[0] = 0;
            if (w->titleHandle && *w->titleHandle) {
                unsigned char *ps;
                HLock((Handle)w->titleHandle);
                ps = *w->titleHandle;
                if (ps[0] < 255) memcpy(title, ps, (size_t)ps[0] + 1);
                HUnlock((Handle)w->titleHandle);
            }
            SetPort((GrafPtr)w);
            r = w->port.portRect;
            tl.v = r.top;
            tl.h = r.left;
            br.v = r.bottom;
            br.h = r.right;
            LocalToGlobal(&tl);
            LocalToGlobal(&br);
            if (n < 0 || n + (int)title[0] + 48 >= kListCap) break;
            if (title[0]) n = copy_pname(g_body, kListCap, n, title);
            else n = append_str(g_body, kListCap, n, "?");
            n = append_str(g_body, kListCap, n, " ");
            td_fmt_i(tl.h, line, (int)sizeof line);
            n = append_str(g_body, kListCap, n, line);
            n = append_str(g_body, kListCap, n, " ");
            td_fmt_i(tl.v, line, (int)sizeof line);
            n = append_str(g_body, kListCap, n, line);
            n = append_str(g_body, kListCap, n, " ");
            td_fmt_i(br.h, line, (int)sizeof line);
            n = append_str(g_body, kListCap, n, line);
            n = append_str(g_body, kListCap, n, " ");
            td_fmt_i(br.v, line, (int)sizeof line);
            n = append_str(g_body, kListCap, n, line);
            n = append_str(g_body, kListCap, n, "\r");
            count++;
        }
        w = w->nextWindow;
    }
    SetPort(save);
    if (n < 0) n = 0;
    g_body[n] = 0;
    td_reply_ok(rep, "windows");
    td_fmt_i(count, num, (int)sizeof num);
    td_reply_key(rep, "COUNT", num);
    rep->body = g_body;
    rep->body_len = n;
}

static int need_input(TdReply *rep, int slots)
{
    if (!td_input_ready()) {
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no input");
        return -1;
    }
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

static void cmd_click(const Td1View *req, TdReply *rep)
{
    int x, y, n, i;
    long when;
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
    if (need_input(rep, n * 2)) return;
    when = (long)TickCount();
    for (i = 0; i < n; i++) {
        td_input_post(mouseDown, 0, when, y, x, 0);
        td_input_post(mouseUp, 0, when, y, x, TD_MOD_BTN);
    }
    td_reply_ok(rep, "click");
}

static void cmd_move(const Td1View *req, TdReply *rep)
{
    int x, y;
    if (req->nargs != 2 || parse_int(req->args[0], &x) || parse_int(req->args[1], &y)) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "move");
        return;
    }
    if (need_input(rep, 1)) return;
    td_input_post(TD_EV_MOVE, 0, (long)TickCount(), y, x, TD_MOD_BTN);
    td_reply_ok(rep, "move");
}

static void cmd_key(const Td1View *req, TdReply *rep)
{
    unsigned char code = 0;
    unsigned char ch = 0;
    int mods = 0;
    long msg;
    long when;
    if (req->nargs != 1 || td_key_name(req->args[0], &code, &ch, &mods) != 0) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "key");
        return;
    }
    if (need_input(rep, 2)) return;
    msg = key_message(code, ch);
    when = (long)TickCount();
    td_input_post(keyDown, msg, when, 0, 0, mods);
    td_input_post(keyUp, msg, when, 0, 0, mods);
    td_reply_ok(rep, "key");
}

static void cmd_type(const Td1View *req, TdReply *rep)
{
    const char *text;
    int n;
    int i;
    unsigned char code[kTypeMax];
    unsigned char ch[kTypeMax];
    int mods[kTypeMax];
    long when;
    if (req->nargs != 1) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "type");
        return;
    }
    text = req->args[0];
    n = (int)strlen(text);
    if (n > kTypeMax) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "type");
        return;
    }
    for (i = 0; i < n; i++) {
        if (td_key_char((unsigned char)text[i], &code[i], &ch[i], &mods[i]) != 0) {
            td_reply_err(rep, TD1_ERR_UNAVAIL, "type");
            return;
        }
    }
    if (need_input(rep, n * 2)) return;
    when = (long)TickCount();
    for (i = 0; i < n; i++) {
        long msg = key_message(code[i], ch[i]);
        td_input_post(keyDown, msg, when, 0, 0, mods[i]);
        td_input_post(keyUp, msg, when, 0, 0, mods[i]);
    }
    td_reply_ok(rep, "type");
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
    else if (td_eq(req->cmd, "click")) cmd_click(req, rep);
    else if (td_eq(req->cmd, "move")) cmd_move(req, rep);
    else if (td_eq(req->cmd, "key")) cmd_key(req, rep);
    else if (td_eq(req->cmd, "type")) cmd_type(req, rep);
    else if (td_eq(req->cmd, "screenshot")) {
        int raw = 0;
        const char *fmt = td_view_key(req, "FMT");
        if (fmt && td_eq(fmt, "raw")) raw = 1;
        if (req->nargs == 0) td_capture(0, 0, 0, 0, 1, raw, rep);
        else if (req->nargs == 4) {
            int x, y, w, h;
            if (parse_int(req->args[0], &x) || parse_int(req->args[1], &y) ||
                parse_int(req->args[2], &w) || parse_int(req->args[3], &h))
                td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            else td_capture(x, y, w, h, 0, raw, rep);
        } else td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
    } else if (td_eq(req->cmd, "bye")) td_reply_ok(rep, "bye");
    else td_reply_err(rep, TD1_ERR_UNKNOWN, "unknown");
    return 0;
}
