/* System-heap 68k jGNEFilter. The same blob is used on 68k and on a
   System 7.5 PowerPC, where GetNextEvent is still the 68k emulator.
   Completion-style code is not installed: the island is a JMP, and the
   filter itself chains the previous filter. */
#include "td_input.h"
#include "td_filt_code.h"
#include "nillib/nl_front.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <Events.h>
#include <Files.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Processes.h>
#include <Windows.h>

#if TARGET_CPU_68K
/* Same glue as td_cmds.c. A bare selector 0x39 is GetProcessFromLayer. */
pascal OSErr GetFrontProcess(ProcessSerialNumber *psn)
    M68K_INLINE(0x2F3C, 0xFFFF, 0xFFFF, 0x3F3C, 0x0039, 0xA88F);
#else
pascal OSErr GetFrontProcess(ProcessSerialNumber *psn);
#endif

enum {
    OFF_OLD = 0,
    OFF_BUSY = 4,
    OFF_COUNT = 6,
    OFF_HEAD = 8,
    OFF_TAIL = 10,
    OFF_EV = 12,
    OFF_DEST = 268,
    OFF_NAME = 284,
    OFF_MODE = 316,
    TD_JGNE = 0x029A,
    kPend = 256,
    kStallTicks = 120,
    MODE_UNKNOWN = 0,
    MODE_NAME = 1,
    MODE_ONLY = 2,
    MODE_SELF = 3
};

typedef char td_inj_ok[(TD_INJ_BYTES == 320 && OFF_NAME == 284 &&
                        OFF_MODE == 316 && OFF_MODE + 2 <= TD_INJ_BYTES &&
                        OFF_DEST + TD_INJ_SLOTS == OFF_NAME) ? 1 : -1];
typedef char td_ev_ok[(sizeof(EventRecord) == 16) ? 1 : -1];
typedef char td_win_vis[(offsetof(WindowRecord, visible) == 0x6E) ? 1 : -1];
typedef char td_win_hi[(offsetof(WindowRecord, hilited) == 0x6F) ? 1 : -1];
typedef char td_win_struc[(offsetof(WindowRecord, strucRgn) == 0x72) ? 1 : -1];
typedef char td_win_next[(offsetof(WindowRecord, nextWindow) == 0x90) ? 1 : -1];

typedef struct Pend {
    short what;
    long message;
    long when;
    short v;
    short h;
    short mods;
    unsigned char dest;
} Pend;

static unsigned char *g_block;
static unsigned char *g_island;
static int g_ok;
static Pend g_pend[kPend];
static int g_ph;
static int g_pn;
static int g_mode;
static unsigned char g_name[32];
static int g_watch;
static int g_seen;
static unsigned long g_born;
static unsigned long g_drops;

static unsigned char *at(unsigned long addr)
{
    return (unsigned char *)(uintptr_t)addr;
}

#if !TARGET_CPU_68K
/* The 68k trap is not an InterfaceLib import. Flush the bytes the emulator runs. */
pascal void FlushCodeCacheRange(void *address, unsigned long count);
#endif

static void flush_code(void)
{
#if TARGET_CPU_68K
    FlushCodeCache();
#else
    if (g_block)
        FlushCodeCacheRange(g_block, (unsigned long)(TD_INJ_BYTES + td_gne_code_len));
    if (g_island)
        FlushCodeCacheRange(g_island, 6);
#endif
}

static unsigned long rdlong(const unsigned char *p)
{
    return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) |
           ((unsigned long)p[2] << 8) | (unsigned long)p[3];
}

static void wrlong(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static int rds(const unsigned char *p)
{
    return (int)(short)(((unsigned)p[0] << 8) | p[1]);
}

static void wrs(unsigned char *p, int v)
{
    p[0] = (unsigned char)((v >> 8) & 255);
    p[1] = (unsigned char)(v & 255);
}

static int ring_count(void)
{
    if (!g_block) return 0;
    return rds(g_block + OFF_COUNT);
}

static void set_busy(int on)
{
    if (!g_block) return;
    wrs(g_block + OFF_BUSY, on ? 1 : 0);
}

int td_input_install(void)
{
    unsigned long old;
    unsigned long code;
    if (g_ok) return 0;
    g_block = (unsigned char *)NewPtrSysClear(TD_INJ_BYTES + td_gne_code_len);
    g_island = (unsigned char *)NewPtrSysClear(6);
    if (!g_block || !g_island) {
        if (g_block) DisposePtr((Ptr)g_block);
        if (g_island) DisposePtr((Ptr)g_island);
        g_block = NULL;
        g_island = NULL;
        return -1;
    }
    BlockMove(td_gne_code, g_block + TD_INJ_BYTES, (Size)td_gne_code_len);
    /* Patched A5. Dest 3 compares it when the mode word says Trapdoor is
       front. The block is cleared, so the mode starts unknown. See td_filt.s. */
    wrlong(g_block + TD_INJ_BYTES + TD_FILT_A5_OFF, rdlong(at(0x0904)));
    old = rdlong(at(TD_JGNE));
    wrlong(g_block + OFF_OLD, old);
    code = (unsigned long)(uintptr_t)(g_block + TD_INJ_BYTES);
    g_island[0] = 0x4E;
    g_island[1] = 0xF9;
    wrlong(g_island + 2, code);
    wrlong(at(TD_JGNE), (unsigned long)(uintptr_t)g_island);
    flush_code();
    g_ph = 0;
    g_pn = 0;
    g_ok = 1;
    return 0;
}

void td_input_shutdown(void)
{
    unsigned long cur;
    unsigned long old;
    if (!g_ok || !g_island || !g_block) return;
    wrs(g_block + OFF_COUNT, 0);
    old = rdlong(g_block + OFF_OLD);
    cur = rdlong(at(TD_JGNE));
    if (cur == (unsigned long)(uintptr_t)g_island) {
        if (old) wrlong(at(TD_JGNE), old);
        else {
            /* Nothing to chain. An absolute jump to 0 would crash. */
            g_island[0] = 0x4E;
            g_island[1] = 0x75;
        }
    } else if (old) {
        g_island[0] = 0x4E;
        g_island[1] = 0xF9;
        wrlong(g_island + 2, old);
    } else {
        g_island[0] = 0x4E;
        g_island[1] = 0x75;
    }
    flush_code();
    g_ok = 0;
    g_pn = 0;
}

int td_input_ready(void)
{
    return g_ok;
}

int td_input_pending(void)
{
    return g_pn + ring_count();
}

int td_input_space(void)
{
    if (!g_ok) return 0;
    return kPend - g_pn;
}

int td_input_post(int what, long message, long when, int v, int h, int mods, int dest)
{
    Pend *e;
    if (!g_ok || g_pn >= kPend) return -1;
    e = &g_pend[(g_ph + g_pn) % kPend];
    e->what = (short)what;
    e->message = message;
    e->when = when;
    e->v = (short)v;
    e->h = (short)h;
    e->mods = (short)mods;
    e->dest = (unsigned char)dest;
    g_pn++;
    return 0;
}

static void write_slot(unsigned char *slot, const Pend *e)
{
    wrs(slot + 0, e->what);
    wrlong(slot + 2, (unsigned long)e->message);
    wrlong(slot + 6, (unsigned long)e->when);
    wrs(slot + 10, e->v);
    wrs(slot + 12, e->h);
    wrs(slot + 14, e->mods);
}

/* Caller holds the busy flag. The filter will not read the ring. */
static void drop_held(void)
{
    int ring = ring_count();
    int n;
    if (ring < 0) ring = 0;
    n = g_pn + ring;
    wrs(g_block + OFF_COUNT, 0);
    wrs(g_block + OFF_HEAD, 0);
    wrs(g_block + OFF_TAIL, 0);
    g_ph = 0;
    g_pn = 0;
    g_drops += (unsigned long)n;
    g_watch = 0;
    g_seen = 0;
}

static void watch_note(int n, unsigned long now)
{
    if (n <= 0) {
        g_watch = 0;
        g_seen = 0;
        return;
    }
    /* A smaller count means the head was consumed. Appending behind a
       stuck head does not restart the clock. */
    if (!g_watch || n < g_seen) {
        g_watch = 1;
        g_born = now;
    }
    g_seen = n;
}

static int expire_due(int n, unsigned long now)
{
    if (!g_watch || n <= 0 || n < g_seen) return 0;
    return (long)(now - g_born) >= kStallTicks;
}

/* Process Manager traps run before the busy flag is set. GetFrontProcess
   can reenter GetNextEvent, and the filter bails while busy is set. */
static void refresh_front(int *mode, unsigned char *name)
{
    ProcessSerialNumber front;
    ProcessSerialNumber us;
    ProcessInfoRec info;
    Str255 pname;
    FSSpec spec;
    Boolean same = 0;
    int n;
    int i;
    memset(name, 0, 32);
    if (!nl_process_mgr()) {
        *mode = MODE_ONLY;
        return;
    }
    if (GetFrontProcess(&front) != noErr) {
        *mode = g_mode;
        memcpy(name, g_name, 32);
        return;
    }
    if (GetCurrentProcess(&us) == noErr &&
        SameProcess(&us, &front, &same) == noErr && same) {
        *mode = MODE_SELF;
        return;
    }
    memset(&info, 0, sizeof info);
    memset(&spec, 0, sizeof spec);
    info.processInfoLength = sizeof info;
    info.processName = pname;
    info.processAppSpec = &spec;
    pname[0] = 0;
    if (GetProcessInformation(&front, &info) != noErr) {
        *mode = g_mode;
        memcpy(name, g_name, 32);
        return;
    }
    n = pname[0];
    if (n > 31) n = 31;
    name[0] = (unsigned char)n;
    for (i = 0; i < n; i++) name[1 + i] = pname[1 + i];
    *mode = MODE_NAME;
}

unsigned long td_input_drops(void)
{
    return g_drops;
}

void td_input_drop_all(void)
{
    if (!g_ok || !g_block) return;
    set_busy(1);
    drop_held();
    set_busy(0);
}

void td_input_pump(void)
{
    int mode = MODE_UNKNOWN;
    unsigned char name[32];
    unsigned long now;
    int count;
    int tail;
    int n;
    if (!g_ok || !g_block) return;
    refresh_front(&mode, name);
    now = TickCount();
    set_busy(1);
    memcpy(g_block + OFF_NAME, name, 32);
    wrs(g_block + OFF_MODE, mode);
    g_mode = mode;
    memcpy(g_name, name, 32);
    count = rds(g_block + OFF_COUNT);
    tail = rds(g_block + OFF_TAIL);
    if (count < 0) count = 0;
    if (tail < 0 || tail >= TD_INJ_SLOTS) tail = 0;
    n = g_pn + count;
    watch_note(n, now);
    if (expire_due(n, now)) drop_held();
    count = rds(g_block + OFF_COUNT);
    tail = rds(g_block + OFF_TAIL);
    if (count < 0) count = 0;
    if (tail < 0 || tail >= TD_INJ_SLOTS) tail = 0;
    while (g_pn > 0 && count < TD_INJ_SLOTS) {
        write_slot(g_block + OFF_EV + tail * 16, &g_pend[g_ph]);
        g_block[OFF_DEST + tail] = g_pend[g_ph].dest;
        g_ph = (g_ph + 1) % kPend;
        g_pn--;
        tail++;
        if (tail >= TD_INJ_SLOTS) tail = 0;
        count++;
    }
    wrs(g_block + OFF_TAIL, tail);
    wrs(g_block + OFF_COUNT, count);
    watch_note(g_pn + count, now);
    set_busy(0);
}
