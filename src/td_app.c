/* Trapdoor M1 application. The session and commands do the work; this
   file is the System 7 shell that stays alive in the background. */
#include "td_app.h"
#include "td_cmds.h"
#include "td_input.h"
#include "td_session.h"
#include "td_shot.h"
#include "nillib/nl_ae.h"
#include "nillib/nl_crsr.h"
#include "nillib/nl_front.h"
#include "nillib/nl_ui.h"

#include <string.h>

#include <Dialogs.h>
#include <Events.h>
#include <Fonts.h>
#include <Memory.h>
#include <Menus.h>
#include <OSUtils.h>
#include <Quickdraw.h>
#include <Resources.h>
#include <TextEdit.h>
#include <Windows.h>

static TdApp g_app;
static TdSession g_sess;
/* 4096 is also the upload chunk cap in td_files.c. A larger body is 1006. */
static uint8_t g_parse[4096];
static uint8_t g_in[2048];
static int g_in_len;
static int g_was_open;
static WindowPtr g_win;
static char g_status[512];
static char g_shown[512];
static int g_quit;

static void add_s(char *dst, int cap, int *n, const char *s)
{
    if (!s) return;
    while (*s && *n + 1 < cap) dst[(*n)++] = *s++;
    if (*n < cap) dst[*n] = 0;
}

static const char *state_name(int st)
{
    if (st == NL_SRV_LISTEN) return "listen";
    if (st == NL_SRV_CONNECTING) return "connecting";
    if (st == NL_SRV_OPEN) return "open";
    if (st == NL_SRV_WAIT) return "wait";
    return "nodrv";
}

void td_app_format_status(char *dst, int cap)
{
    int st = g_app.srv ? nl_mtcp_srv_state(g_app.srv) : NL_SRV_NODRV;
    int n = 0;
    char port[16];
    char ip[32];
    const char *last;
    if (!dst || cap < 2) return;
    dst[0] = 0;
    add_s(dst, cap, &n, st == NL_SRV_NODRV ? "MacTCP missing\r" : "MacTCP ok\r");
    if (g_app.reverse) {
        add_s(dst, cap, &n, "mode reverse ");
        add_s(dst, cap, &n, g_app.rev_host);
        add_s(dst, cap, &n, ":");
        td_fmt_i(g_app.rev_port, port, (int)sizeof port);
        add_s(dst, cap, &n, port);
    } else {
        add_s(dst, cap, &n, "mode listen ");
        td_fmt_i(g_app.listen_port, port, (int)sizeof port);
        add_s(dst, cap, &n, port);
    }
    add_s(dst, cap, &n, "\rstate ");
    add_s(dst, cap, &n, state_name(st));
    add_s(dst, cap, &n, "\rpeer ");
    if (st == NL_SRV_OPEN && g_app.srv &&
        nl_mtcp_srv_peer_ip(g_app.srv, ip, (int)sizeof ip) == 0) {
        add_s(dst, cap, &n, ip);
        add_s(dst, cap, &n, ":");
        td_fmt_i(nl_mtcp_srv_peer_port(g_app.srv), port, (int)sizeof port);
        add_s(dst, cap, &n, port);
    } else {
        add_s(dst, cap, &n, "-");
    }
    add_s(dst, cap, &n, "\rlocal ");
    if (g_app.srv && nl_mtcp_srv_local_ip(g_app.srv, ip, (int)sizeof ip) == 0) {
        add_s(dst, cap, &n, ip);
        add_s(dst, cap, &n, ":");
        td_fmt_i(nl_mtcp_srv_local_port(g_app.srv), port, (int)sizeof port);
        add_s(dst, cap, &n, port);
    } else {
        add_s(dst, cap, &n, "-");
    }
    last = td_session_last_cmd(&g_sess);
    add_s(dst, cap, &n, "\rlast ");
    add_s(dst, cap, &n, (last && last[0]) ? last : "-");
    add_s(dst, cap, &n, "\r");
}

static int dec_port(const char *s, int def)
{
    int n = 0;
    if (!s || !s[0]) return def;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (*s - '0');
        if (n > 65535) return def;
        s++;
    }
    if (*s != 0) return def;
    return n > 0 ? n : def;
}

static void copy_p(const unsigned char *ps, char *dst, int cap)
{
    int n = ps[0];
    int i;
    if (n >= cap) n = cap - 1;
    for (i = 0; i < n; i++) dst[i] = (char)ps[1 + i];
    dst[n] = 0;
}

static void load_settings(void)
{
    Handle h;
    int saw_host = 0;
    td_copy(g_app.token, (int)sizeof g_app.token, "trapdoor");
    td_copy(g_app.rev_host, (int)sizeof g_app.rev_host, "10.0.0.1");
    g_app.listen_port = 7177;
    g_app.rev_port = 7177;
    g_app.reverse = 1;
    h = GetResource('STR#', 128);
    if (h) {
        long sz = GetHandleSize(h);
        unsigned char *p;
        int count;
        int off;
        int i;
        HLock(h);
        p = (unsigned char *)*h;
        if (sz >= 2) {
            count = (p[0] << 8) | p[1];
            off = 2;
            for (i = 0; i < count && i < 4; i++) {
                int nlen;
                if (off >= sz) break;
                nlen = p[off];
                if (off + 1 + nlen > sz) break;
                if (i == 0 && nlen > 0) copy_p(p + off, g_app.token, (int)sizeof g_app.token);
                if (i == 1) {
                    char tmp[16];
                    copy_p(p + off, tmp, (int)sizeof tmp);
                    g_app.listen_port = dec_port(tmp, 7177);
                }
                if (i == 2) {
                    copy_p(p + off, g_app.rev_host, (int)sizeof g_app.rev_host);
                    saw_host = 1;
                }
                if (i == 3) {
                    char tmp[16];
                    copy_p(p + off, tmp, (int)sizeof tmp);
                    g_app.rev_port = dec_port(tmp, 7177);
                }
                off += 1 + nlen;
            }
        }
        HUnlock(h);
    }
    if (!g_app.token[0]) td_copy(g_app.token, (int)sizeof g_app.token, "trapdoor");
    if (saw_host && !g_app.rev_host[0]) g_app.reverse = 0;
    if (!g_app.reverse && (g_app.listen_port <= 0 || g_app.listen_port > 65535))
        g_app.listen_port = 7177;
}

static void draw_status(void)
{
    Rect r;
    const char *p;
    int y;
    if (!g_win) return;
    SetPort(g_win);
    r = g_win->portRect;
    EraseRect(&r);
    TextFont(1);
    TextSize(9);
    y = 14;
    p = g_status[0] ? g_status : g_shown;
    while (*p && y < r.bottom - 2) {
        unsigned char ps[128];
        int n = 0;
        while (*p && *p != '\r' && n < 120) {
            ps[1 + n] = (unsigned char)*p++;
            n++;
        }
        if (*p == '\r') p++;
        ps[0] = (unsigned char)n;
        MoveTo(8, y);
        DrawString(ps);
        y += 12;
    }
}

static void refresh_window(void)
{
    if (!g_win) return;
    td_app_format_status(g_status, (int)sizeof g_status);
    if (strcmp(g_status, g_shown) == 0) return;
    td_copy(g_shown, (int)sizeof g_shown, g_status);
    SetPort(g_win);
    InvalRect(&g_win->portRect);
}

int td_app_hilited(void)
{
    WindowPeek w = (WindowPeek)g_win;
    return w && w->visible && w->hilited;
}

int td_app_owns_point(int x, int y)
{
    Point pt;
    WindowPtr which = NULL;
    short part;
    if (!g_win) return 0;
    pt.h = (short)x;
    pt.v = (short)y;
    part = FindWindow(pt, &which);
    if (which != g_win) return 0;
    return part == inContent || part == inDrag || part == inGrow ||
           part == inGoAway || part == inZoomIn || part == inZoomOut;
}

static void quit_app(void)
{
    g_quit = 1;
    nl_front_cancel();
    nl_ui_cancel();
    nl_crsr_cancel();
    td_input_shutdown();
    if (g_app.srv) nl_mtcp_srv_shutdown(g_app.srv);
    g_app.srv = NULL;
    td_shot_shutdown();
    ExitToShell();
}

static void do_menu(long result)
{
    short id = (short)(result >> 16);
    short item = (short)(result & 0xFFFF);
    if (item == 0) return;
    if (id == 128) {
        Str255 name;
        GetMenuItemText(GetMenuHandle(128), item, name);
        OpenDeskAcc(name);
    } else if (id == 129 && item == 1) {
        quit_app();
    } else if (id == 130 && item == 1) {
        NoteAlert(128, (ModalFilterUPP)0);
    }
    HiliteMenu(0);
}

/* The handler must not call ExitToShell. The main loop does that. */
static void request_quit(void)
{
    g_quit = 1;
}

static void handle_event(EventRecord *ev)
{
    WindowPtr which;
    short part;
    if (!ev) return;
    switch (ev->what) {
    case mouseDown:
        part = FindWindow(ev->where, &which);
        if (part == inMenuBar) do_menu(MenuSelect(ev->where));
        else if (part == inSysWindow) SystemClick(ev, which);
        else if (part == inDrag) DragWindow(which, ev->where, &qd.screenBits.bounds);
        else if (part == inContent && which != FrontWindow()) SelectWindow(which);
        break;
    case keyDown:
    case autoKey:
        if (ev->modifiers & cmdKey)
            do_menu(MenuKey((CharParameter)(ev->message & charCodeMask)));
        break;
    case updateEvt:
        if ((WindowPtr)ev->message == g_win) {
            SetPort(g_win);
            BeginUpdate(g_win);
            draw_status();
            EndUpdate(g_win);
        }
        break;
    case osEvt:
        if (((ev->message >> 24) & 0xFF) == 1)
            g_app.in_back = (ev->message & 1) == 0;
        break;
    case kHighLevelEvent:
        nl_ae_handle(ev);
        break;
    default:
        break;
    }
}

static void service(void)
{
    int st;
    if (!g_app.srv) return;
    st = nl_mtcp_srv_state(g_app.srv);
    if (st != NL_SRV_OPEN) {
        if (g_was_open) {
            td_files_reset();
            td_session_reset(&g_sess);
            g_in_len = 0;
            g_was_open = 0;
        }
        return;
    }
    if (!g_was_open) {
        td_files_reset();
        td_session_reset(&g_sess);
        g_in_len = 0;
        g_was_open = 1;
    }
    if (td_session_sending(&g_sess)) {
        const uint8_t *p;
        int n;
        int w;
        if (td_session_peek(&g_sess, &p, &n)) {
            w = nl_mtcp_srv_write(g_app.srv, p, n);
            if (w > 0) td_session_advance(&g_sess, w);
        }
    }
    if (!td_session_sending(&g_sess) && g_sess.close_after) {
        nl_mtcp_srv_close_conn(g_app.srv);
        td_files_reset();
        td_session_reset(&g_sess);
        g_in_len = 0;
        g_was_open = 0;
        return;
    }
    if (td_session_sending(&g_sess)) return;
    if (g_in_len < (int)sizeof g_in) {
        int r = nl_mtcp_srv_read(g_app.srv, g_in + g_in_len,
                                 (int)sizeof g_in - g_in_len);
        if (r > 0) g_in_len += r;
    }
    while (g_in_len > 0 && !td_session_sending(&g_sess)) {
        int used = td_session_input(&g_sess, g_in, g_in_len);
        if (used <= 0) break;
        memmove(g_in, g_in + used, (size_t)(g_in_len - used));
        g_in_len -= used;
    }
}

void td_app_yield(void)
{
    EventRecord ev;
    td_input_pump();
    if (g_app.srv) nl_mtcp_srv_poll(g_app.srv);
    WaitNextEvent(everyEvent, &ev, 1, NULL);
    handle_event(&ev);
    td_input_pump();
}

static void make_menus(void)
{
    static const unsigned char apple_title[] = {1, 0x14};
    static const unsigned char file_title[] = {4, 'F', 'i', 'l', 'e'};
    static const unsigned char trap_title[] = {8, 'T', 'r', 'a', 'p', 'd', 'o', 'o', 'r'};
    static const unsigned char quit_item[] = {6, 'Q', 'u', 'i', 't', '/', 'Q'};
    static const unsigned char about_item[] = {
        14, 'A', 'b', 'o', 'u', 't', ' ', 'T', 'r', 'a', 'p', 'd', 'o', 'o', 'r'};
    MenuHandle apple = NewMenu(128, apple_title);
    MenuHandle file = NewMenu(129, file_title);
    MenuHandle trap = NewMenu(130, trap_title);
    AppendResMenu(apple, 'DRVR');
    AppendMenu(file, quit_item);
    AppendMenu(trap, about_item);
    InsertMenu(apple, 0);
    InsertMenu(file, 0);
    InsertMenu(trap, 0);
    DrawMenuBar();
}

static void make_window(void)
{
    static const unsigned char title[] = {8, 'T', 'r', 'a', 'p', 'd', 'o', 'o', 'r'};
    Rect r;
    SetRect(&r, 8, 48, 420, 230);
    g_win = NewWindow(NULL, &r, title, 1, documentProc, (WindowPtr)(-1L), 0, 0);
}

int main(void)
{
    int i;
    MaxApplZone();
    for (i = 0; i < 8; i++) MoreMasters();
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(0);
    InitCursor();
    load_settings();
    make_menus();
    make_window();
    td_input_install();
    td_shot_init();
    (void)nl_ae_install(request_quit);
    g_app.srv = nl_mtcp_srv_open(g_app.reverse ? g_app.rev_host : NULL,
                                 g_app.rev_port, g_app.listen_port);
    td_session_init(&g_sess, g_parse, (int)sizeof g_parse, g_app.token,
                    td_dispatch, td_hello_fill, &g_app);
    td_app_format_status(g_status, (int)sizeof g_status);
    td_copy(g_shown, (int)sizeof g_shown, g_status);
    if (g_win) {
        SetPort(g_win);
        InvalRect(&g_win->portRect);
    }
    while (!g_quit) {
        EventRecord ev;
        int st = g_app.srv ? nl_mtcp_srv_state(g_app.srv) : NL_SRV_NODRV;
        long sleep = 8;
        td_input_pump();
        if (g_app.srv) nl_mtcp_srv_poll(g_app.srv);
        service();
        td_input_pump();
        refresh_window();
        st = g_app.srv ? nl_mtcp_srv_state(g_app.srv) : NL_SRV_NODRV;
        if (st == NL_SRV_OPEN || st == NL_SRV_CONNECTING || st == NL_SRV_LISTEN)
            sleep = 2;
        WaitNextEvent(everyEvent, &ev, sleep, NULL);
        handle_event(&ev);
    }
    quit_app();
    return 0;
}
