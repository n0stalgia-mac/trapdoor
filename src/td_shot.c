/* Screenshot from the main screen. 1-bit comes from screenBits when Color
   QuickDraw is absent; otherwise the main GDevice pixmap is used.
   On a 24-bit Mac the screen base is a slot address. Reads go through
   SwapMMUMode so the high byte is not ignored. The cursor is hidden for
   the whole read, and each copy runs with interrupts masked, so a still
   screen hashes the same. */
#include "td_shot.h"

#include "nillib/nl_samp.h"
#include "nillib/packbits.h"

#include <string.h>

#include <Events.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Quickdraw.h>

enum { kShotCap = 400000, kScratch = 8192, kMaxEdge = 4096, kGridMax = 8192 };

static unsigned char *g_buf;
static int g_cap;

typedef struct GridSlot {
    int valid;
    int cols;
    int rows;
    int step;
    int n;
    char sig[9];
} GridSlot;

static GridSlot g_grid[2];
/* Source colour table for a mono pass. Not a second framebuffer. */
static unsigned char g_clut[256 * 6];
static int g_clut_n;

typedef struct Src {
    const unsigned char *base;
    int stride;
    int depth;
    Rect bounds;
    int indexed;
    CTabHandle ct;
    Handle lock_pm;
    Handle lock_ct;
    int ok;
} Src;

int td_shot_init(void)
{
    g_buf = (unsigned char *)NewPtr(kShotCap);
    g_cap = g_buf ? kShotCap : 0;
    return g_buf ? 0 : -1;
}

void td_shot_shutdown(void)
{
    if (g_buf) DisposePtr((Ptr)g_buf);
    g_buf = NULL;
    g_cap = 0;
}

static int color_qd(void)
{
    long v = 0;
    if (Gestalt(gestaltQuickdrawVersion, &v) != noErr) return 0;
    return v >= gestalt8BitQD;
}

#if TARGET_CPU_68K
/* High byte of a 32-bit address. Big-endian, and not a C compare, so the
   signed `<= 0xFFFFFF` rewrite cannot fire. */
static unsigned char addr_hi(unsigned long v)
{
    unsigned long hi;
    __asm__ volatile("clr.l %0\n\tmove.b %1, %0" : "=&d"(hi) : "m"(v) : "cc");
    return (unsigned char)hi;
}
#endif

static void close_src(Src *s)
{
    if (!s) return;
    if (s->lock_ct) HUnlock(s->lock_ct);
    if (s->lock_pm) HUnlock(s->lock_pm);
    s->lock_ct = NULL;
    s->lock_pm = NULL;
}

static void open_screen(Src *s)
{
    int stride = qd.screenBits.rowBytes;
    memset(s, 0, sizeof *s);
    if (stride & 0x8000) stride &= 0x3FFF;
    if (stride < 0) stride = 0;
    s->base = (const unsigned char *)qd.screenBits.baseAddr;
    s->stride = stride;
    s->depth = 1;
    s->bounds = qd.screenBits.bounds;
    s->indexed = 1;
    s->ok = s->base != NULL && stride > 0;
}

static void open_src(Src *s)
{
    GDHandle gd;
    PixMapHandle pm;
    PixMap *pix;
    int depth;
    memset(s, 0, sizeof *s);
    if (!color_qd()) {
        open_screen(s);
        return;
    }
    gd = GetMainDevice();
    if (!gd || !*gd || !(*gd)->gdPMap) {
        open_screen(s);
        return;
    }
    pm = (*gd)->gdPMap;
    HLock((Handle)pm);
    s->lock_pm = (Handle)pm;
    pix = *pm;
    depth = pix->pixelSize;
    if (depth <= 0) depth = 1;
    s->depth = depth;
    s->stride = pix->rowBytes & 0x3FFF;
    s->base = (const unsigned char *)pix->baseAddr;
#if TARGET_CPU_68K
    /* A stripped pixmap base is low RAM, not the frame buffer.
       gcc -O2 turns `(v & 0xFF000000) == 0` into a signed `<= 0xFFFFFF`,
       which is true for a slot address. Compare the high byte itself. */
    if (LMGetMMU32Bit() == 0) {
        unsigned long base = (unsigned long)s->base;
        unsigned long scr = (unsigned long)LMGetScrnBase();
        if (addr_hi(base) == 0 && addr_hi(scr) != 0)
            s->base = (const unsigned char *)scr;
    }
#endif
    s->bounds = pix->bounds;
    s->indexed = depth <= 8;
    s->ct = pix->pmTable;
    if (s->ct && *s->ct) {
        HLock((Handle)s->ct);
        s->lock_ct = (Handle)s->ct;
    }
    s->ok = s->base != NULL && s->stride > 0 &&
            (depth == 1 || depth == 2 || depth == 4 || depth == 8 ||
             depth == 16 || depth == 32);
    if (!s->ok) close_src(s);
}

void td_screen_info(int *w, int *h, int *depth)
{
    Src s;
    open_src(&s);
    if (w) *w = s.ok ? (s.bounds.right - s.bounds.left) : 0;
    if (h) *h = s.ok ? (s.bounds.bottom - s.bounds.top) : 0;
    if (depth) *depth = s.ok ? s.depth : 0;
    close_src(&s);
}

static int row_out_bytes(int depth, int w)
{
    if (w <= 0) return -1;
    switch (depth) {
    case 1: return (w + 7) >> 3;
    case 2: return (w + 3) >> 2;
    case 4: return (w + 1) >> 1;
    case 8: return w;
    case 16: return w * 2;
    case 32: return w * 4;
    default: return -1;
    }
}

static void put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)((v >> 8) & 255);
    p[1] = (unsigned char)(v & 255);
}

static int write_clut(const Src *s, unsigned char *dst, int cap, int *nentry)
{
    int n;
    int i;
    *nentry = 0;
    if (!s->indexed) return 0;
    if (s->ct && *s->ct) {
        ColorTable *t = *s->ct;
        n = t->ctSize + 1;
        if (n < 1) n = 1;
        if (n > 256) n = 256;
        if (n * 6 > cap) return -1;
        for (i = 0; i < n; i++) memcpy(dst + i * 6, &t->ctTable[i].rgb, 6);
        *nentry = n;
        return n * 6;
    }
    n = 1 << s->depth;
    if (n > 256) n = 256;
    if (n < 2) n = 2;
    if (n * 6 > cap) return -1;
    for (i = 0; i < n; i++) {
        unsigned level = (s->depth == 1) ? (i ? 0 : 65535)
                                          : (unsigned)((i * 65535) / (n - 1));
        put16(dst + i * 6, level);
        put16(dst + i * 6 + 2, level);
        put16(dst + i * 6 + 4, level);
    }
    *nentry = n;
    return n * 6;
}

#if TARGET_CPU_68K
static void mmu_enter(Byte *prev, int *swapped)
{
    *swapped = 0;
    if (LMGetMMU32Bit() != 0) return;
    *prev = 1;
    SwapMMUMode(prev);
    *swapped = 1;
}

static void mmu_leave(Byte *prev, int swapped)
{
    if (swapped) SwapMMUMode(prev);
}
#else
static void mmu_enter(Byte *prev, int *swapped)
{
    (void)prev;
    *swapped = 0;
}

static void mmu_leave(Byte *prev, int swapped)
{
    (void)prev;
    (void)swapped;
}
#endif

#if TARGET_CPU_68K
static unsigned short irq_off(void)
{
    unsigned short sr;
    __asm__ volatile("move.w %%sr, %0\n\tori.w #0x0700, %%sr"
                     : "=d"(sr) :: "cc", "memory");
    return sr;
}

static void irq_on(unsigned short sr)
{
    __asm__ volatile("move.w %0, %%sr" :: "d"(sr) : "cc", "memory");
}
#else
static unsigned short irq_off(void)
{
    return 0;
}

static void irq_on(unsigned short sr)
{
    (void)sr;
}
#endif

/* HideCursor erases the arrow. CrsrBusy keeps the VBL from drawing it
   back while the sample is in progress. Toolbox calls stay in the
   caller's MMU mode. */
static int g_held;

static void cursor_hold(void)
{
    if (g_held) return;
    HideCursor();
    LMSetCrsrBusy(1);
    g_held = 1;
}

static void cursor_drop(void)
{
    if (!g_held) return;
    LMSetCrsrBusy(0);
    ShowCursor();
    g_held = 0;
}

static void copy_src_rows(const Src *s, int y0, int rows, unsigned char *dst)
{
    int dy;
    unsigned short sr;
    Byte prev = 0;
    int swapped = 0;
    sr = irq_off();
    mmu_enter(&prev, &swapped);
    for (dy = 0; dy < rows; dy++) {
        const unsigned char *src = s->base + (long)(y0 + dy) * s->stride;
        memcpy(dst + (long)dy * s->stride, src, (size_t)s->stride);
    }
    mmu_leave(&prev, swapped);
    irq_on(sr);
}

static void extract_row(const Src *s, int gx, int gy, int w, unsigned char *dst, int nbytes)
{
    int x0 = gx - s->bounds.left;
    int y0 = gy - s->bounds.top;
    const unsigned char *src;
    int x;
    Byte prev = 0;
    int swapped = 0;
    unsigned short sr;
    sr = irq_off();
    mmu_enter(&prev, &swapped);
    memset(dst, 0, (size_t)nbytes);
    if (y0 < 0 || x0 < 0 || s->stride <= 0) goto out;
    src = s->base + (long)y0 * s->stride;
    if (s->depth == 8 || s->depth == 16 || s->depth == 32) {
        int bpp = s->depth == 32 ? 4 : (s->depth == 16 ? 2 : 1);
        int off = x0 * bpp;
        int n = w * bpp;
        if (off >= s->stride) goto out;
        if (off + n > s->stride) n = s->stride - off;
        if (n > nbytes) n = nbytes;
        if (n > 0) memcpy(dst, src + off, (size_t)n);
        goto out;
    }
    if (s->depth == 1 && (x0 & 7) == 0) {
        int n = (w + 7) >> 3;
        int off = x0 >> 3;
        if (off >= s->stride) goto out;
        if (off + n > s->stride) n = s->stride - off;
        if (n > nbytes) n = nbytes;
        if (n > 0) memcpy(dst, src + off, (size_t)n);
        if ((w & 7) && n > 0) {
            unsigned char mask = (unsigned char)(0xFFu << (8 - (w & 7)));
            dst[n - 1] = (unsigned char)(dst[n - 1] & mask);
        }
        goto out;
    }
    for (x = 0; x < w; x++) {
        int sx = x0 + x;
        unsigned val = 0;
        if (s->depth == 1) {
            if ((sx >> 3) < s->stride)
                val = (unsigned)((src[sx >> 3] >> (7 - (sx & 7))) & 1);
            if (val) dst[x >> 3] = (unsigned char)(dst[x >> 3] | (1u << (7 - (x & 7))));
        } else if (s->depth == 2) {
            if ((sx >> 2) < s->stride)
                val = (unsigned)((src[sx >> 2] >> ((3 - (sx & 3)) * 2)) & 3);
            dst[x >> 2] = (unsigned char)(dst[x >> 2] | (val << ((3 - (x & 3)) * 2)));
        } else if (s->depth == 4) {
            if ((sx >> 1) < s->stride)
                val = (sx & 1) ? (unsigned)(src[sx >> 1] & 15)
                               : (unsigned)(src[sx >> 1] >> 4);
            if (x & 1) dst[x >> 1] = (unsigned char)(dst[x >> 1] | val);
            else dst[x >> 1] = (unsigned char)(dst[x >> 1] | (val << 4));
        }
    }
out:
    mmu_leave(&prev, swapped);
    irq_on(sr);
}

static void add_key_i(TdReply *rep, const char *key, int v)
{
    char b[16];
    td_fmt_i(v, b, (int)sizeof b);
    td_reply_key(rep, key, b);
}

static int write_mono_clut(unsigned char *dst, int cap, int *nentry)
{
    if (cap < 12) return -1;
    put16(dst, 65535);
    put16(dst + 2, 65535);
    put16(dst + 4, 65535);
    put16(dst + 6, 0);
    put16(dst + 8, 0);
    put16(dst + 10, 0);
    *nentry = 2;
    return 12;
}

/* Packed 6-byte entries so the mono test does not walk a ColorSpec. */
static void copy_clut(const Src *s)
{
    int n;
    int i;
    g_clut_n = 0;
    if (!s->indexed || !s->ct || !*s->ct) return;
    n = (*s->ct)->ctSize + 1;
    if (n < 1) n = 1;
    if (n > 256) n = 256;
    for (i = 0; i < n; i++)
        memcpy(g_clut + i * 6, &(*s->ct)->ctTable[i].rgb, 6);
    g_clut_n = n;
}

/* Point sample. The source row is copied out of the framebuffer first
   when it fits beside dst in the scratch area, so a mono pass does not
   run with interrupts off. */
static void sample_into(const Src *s, int gx, int gy, int nout, int step, int mono,
                        unsigned char *dst, int nbytes)
{
    int x0 = gx - s->bounds.left;
    int y0 = gy - s->bounds.top;
    const unsigned char *clut = NULL;
    int clut_n = 0;
    unsigned char *scratch = g_buf ? g_buf + g_cap - kScratch : NULL;
    memset(dst, 0, (size_t)nbytes);
    if (y0 < 0 || x0 < 0 || s->stride <= 0) return;
    if (y0 >= s->bounds.bottom - s->bounds.top) return;
    if (mono && g_clut_n > 0) {
        clut = g_clut;
        clut_n = g_clut_n;
    }
    if (scratch && dst == scratch && nbytes >= 0 &&
        (long)nbytes + s->stride <= kScratch) {
        unsigned char *src_copy = dst + nbytes;
        copy_src_rows(s, y0, 1, src_copy);
        nl_samp_row(src_copy, s->stride, s->depth, x0, nout, step, mono,
                    clut, clut_n, dst);
        return;
    }
    {
        Byte prev = 0;
        int swapped = 0;
        const unsigned char *src;
        mmu_enter(&prev, &swapped);
        src = s->base + (long)y0 * s->stride;
        nl_samp_row(src, s->stride, s->depth, x0, nout, step, mono,
                    clut, clut_n, dst);
        mmu_leave(&prev, swapped);
    }
}

void td_capture(const TdShotIn *in, TdReply *rep)
{
    Src s;
    Rect rect;
    int x;
    int y;
    int w;
    int h;
    int raw;
    int mono;
    int step;
    int out_w;
    int out_h;
    int out_depth;
    int src_depth;
    int indexed_out;
    int rowb;
    int clut_n = 0;
    int clut_bytes;
    int usable;
    unsigned char *scratch;
    unsigned char *out;
    int space;
    int row;
    int per;
    long need;
    memset(&s, 0, sizeof s);
    if (!rep) return;
    /* The picture is written over the stored grids. */
    td_screen_forget(0);
    td_screen_forget(1);
    if (!in) {
        td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
        return;
    }
    if (!g_buf || g_cap <= kScratch) {
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    open_src(&s);
    if (!s.ok) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_UNAVAIL, "no screen");
        return;
    }
    raw = in->raw ? 1 : 0;
    mono = in->mono ? 1 : 0;
    x = in->x;
    y = in->y;
    w = in->w;
    h = in->h;
    if (in->full) {
        rect = s.bounds;
    } else {
        if (w <= 0 || h <= 0 || w > kMaxEdge || h > kMaxEdge ||
            x < -32768 || y < -32768 || x > 32767 || y > 32767 ||
            (long)x + w > 32767 || (long)y + h > 32767) {
            close_src(&s);
            td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
            return;
        }
        rect.top = (short)y;
        rect.left = (short)x;
        rect.bottom = (short)(y + h);
        rect.right = (short)(x + w);
        if (rect.left < s.bounds.left) rect.left = s.bounds.left;
        if (rect.top < s.bounds.top) rect.top = s.bounds.top;
        if (rect.right > s.bounds.right) rect.right = s.bounds.right;
        if (rect.bottom > s.bounds.bottom) rect.bottom = s.bounds.bottom;
    }
    w = rect.right - rect.left;
    h = rect.bottom - rect.top;
    if (w <= 0 || h <= 0) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
        return;
    }
    step = in->step;
    if (step != 2 && step != 4) step = 1;
    step = nl_samp_step(w, step, in->maxw);
    out_w = nl_samp_count(w, step);
    out_h = nl_samp_count(h, step);
    if (out_w <= 0 || out_h <= 0) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_SYNTAX, "screenshot");
        return;
    }
    out_depth = mono ? 1 : s.depth;
    src_depth = s.depth;
    rowb = row_out_bytes(out_depth, out_w);
    if (rowb <= 0 || rowb > kScratch) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    usable = g_cap - kScratch;
    scratch = g_buf + g_cap - kScratch;
    g_clut_n = 0;
    if (mono && s.indexed) copy_clut(&s);
    if (mono) clut_bytes = write_mono_clut(g_buf, usable, &clut_n);
    else clut_bytes = write_clut(&s, g_buf, usable, &clut_n);
    if (clut_bytes < 0) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    per = raw ? rowb : (rowb + rowb / 128 + 2);
    need = (long)clut_bytes + (long)out_h * (long)per;
    if (need > usable) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    out = g_buf + clut_bytes;
    space = usable - clut_bytes;
    cursor_hold();
    for (row = 0; row < out_h; row++) {
        int n;
        int gy = rect.top + row * step;
        unsigned char *rowbuf = scratch;
        if (!mono && step == 1) {
            extract_row(&s, rect.left, gy, w, scratch, rowb);
        } else if (step > 1) {
            int y0 = gy - s.bounds.top;
            int rows = step;
            int sh = s.bounds.bottom - s.bounds.top;
            int sb = s.stride;
            int x0 = rect.left - s.bounds.left;
            if (y0 < 0 || y0 >= sh || x0 < 0 || sb <= 0) rows = 0;
            else if (y0 + rows > sh) rows = sh - y0;
            if (rows >= 1 && (long)rows * (long)sb + rowb <= (long)kScratch) {
                unsigned char *copies = scratch;
                unsigned char *dest = scratch + (long)rows * sb;
                const unsigned char *aclut = NULL;
                int an = 0;
                if (mono) {
                    if (g_clut_n > 0) {
                        aclut = g_clut;
                        an = g_clut_n;
                    }
                } else if (s.indexed && clut_n > 0) {
                    aclut = g_buf;
                    an = clut_n;
                }
                copy_src_rows(&s, y0, rows, copies);
                memset(dest, 0, (size_t)rowb);
                nl_samp_area(copies, sb, s.depth, x0, w, out_w, step, rows,
                             row, mono, aclut, an, dest);
                rowbuf = dest;
            } else {
                sample_into(&s, rect.left, gy, out_w, step, mono, scratch, rowb);
            }
        } else {
            sample_into(&s, rect.left, gy, out_w, step, mono, scratch, rowb);
        }
        if (raw) {
            memcpy(out, rowbuf, (size_t)rowb);
            out += rowb;
            space -= rowb;
        } else {
            n = nl_packbits_encode(rowbuf, rowb, out, space);
            if (n < 0) {
                close_src(&s);
                cursor_drop();
                td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
                return;
            }
            out += n;
            space -= n;
        }
        if ((row & 31) == 31) {
            SystemTask();
            LMSetCrsrBusy(1);
        }
    }
    /* Direct colour has no palette to return. INDEXED stays 0 there. */
    indexed_out = (!mono && src_depth <= 8) ? 1 : 0;
    if (in->indexed && src_depth > 8) indexed_out = 0;
    close_src(&s);
    cursor_drop();
    td_reply_ok(rep, "screenshot");
    add_key_i(rep, "X", rect.left);
    add_key_i(rep, "Y", rect.top);
    add_key_i(rep, "W", out_w);
    add_key_i(rep, "H", out_h);
    add_key_i(rep, "DEPTH", out_depth);
    add_key_i(rep, "ROW", rowb);
    td_reply_key(rep, "FMT", raw ? "raw" : "packbits");
    add_key_i(rep, "CLUT", clut_n);
    add_key_i(rep, "STEP", step);
    add_key_i(rep, "MONO", mono);
    add_key_i(rep, "INDEXED", indexed_out);
    add_key_i(rep, "SRCW", w);
    add_key_i(rep, "SRCH", h);
    if (in->maxw > 0) add_key_i(rep, "MAXW", in->maxw);
    rep->body = g_buf;
    rep->body_len = (int)(out - g_buf);
}

/* Two grids sit at the front of the screenshot buffer. Scratch stays
   at the end, so a wait and a capture are not concurrent and do not
   share those bytes. */
static uint32_t *grid_ptr(int slot)
{
    unsigned long base;
    unsigned long bytes;
    unsigned long end;
    unsigned long cap_end;
    if (!g_buf || g_cap <= 0 || slot < 0 || slot > 1) return 0;
    base = ((unsigned long)g_buf + 3UL) & ~3UL;
    bytes = (unsigned long)kGridMax * 4UL;
    end = base + bytes * 2UL;
    cap_end = (unsigned long)g_buf + (unsigned long)g_cap;
    if (end + (unsigned long)kScratch > cap_end) return 0;
    return (uint32_t *)(base + (unsigned long)slot * bytes);
}

/* slot < 0 hashes only, the same mix as the old screen_sig path.
   slot 0 or 1 also stores the samples. A skipped pixel is 0 and is
   not mixed, matching nl_samp_sig_row. */
static int sample_screen(int slot, char sig_out[9], int *w, int *h, int *depth, int *step_out)
{
    Src s;
    int sw;
    int sh;
    int step;
    int cols;
    int rows;
    int row;
    int src_depth;
    int filled = 0;
    int store = 0;
    uint32_t sig;
    uint32_t *gp = 0;
    if (!sig_out) return -1;
    if (slot >= 0 && slot <= 1) g_grid[slot].valid = 0;
    memset(&s, 0, sizeof s);
    cursor_hold();
    open_src(&s);
    if (!s.ok) {
        close_src(&s);
        cursor_drop();
        return -1;
    }
    sw = s.bounds.right - s.bounds.left;
    sh = s.bounds.bottom - s.bounds.top;
    src_depth = s.depth;
    if (sw <= 0 || sh <= 0) {
        close_src(&s);
        cursor_drop();
        return -1;
    }
    step = nl_samp_sig_step(sw, sh);
    cols = nl_samp_count(sw, step);
    rows = nl_samp_count(sh, step);
    if (slot >= 0 && slot <= 1) {
        gp = grid_ptr(slot);
        if (gp && cols > 0 && rows > 0 && (long)cols * (long)rows <= (long)kGridMax)
            store = 1;
        else
            gp = 0;
    }
    sig = nl_samp_sig_begin(sw, sh, src_depth, step);
    for (row = 0; row < rows; row++) {
        int y0 = row * step;
        unsigned char *scratch;
        uint32_t *dst = 0;
        if (y0 < 0 || y0 >= sh || s.stride <= 0) break;
        if (store && filled + cols <= kGridMax) dst = gp + filled;
        scratch = (g_buf && g_cap >= kScratch) ? g_buf + g_cap - kScratch : NULL;
        if (scratch && s.stride <= kScratch) {
            copy_src_rows(&s, y0, 1, scratch);
            sig = nl_samp_sig_grid_row(sig, scratch, s.stride, src_depth, 0, cols, step, dst);
        } else {
            Byte prev = 0;
            int swapped = 0;
            const unsigned char *src;
            mmu_enter(&prev, &swapped);
            src = s.base + (long)y0 * s.stride;
            sig = nl_samp_sig_grid_row(sig, src, s.stride, src_depth, 0, cols, step, dst);
            mmu_leave(&prev, swapped);
        }
        if (dst) filled += cols;
    }
    close_src(&s);
    cursor_drop();
    nl_samp_sig_hex(sig, sig_out);
    if (slot >= 0 && slot <= 1) {
        g_grid[slot].cols = cols;
        g_grid[slot].rows = rows;
        g_grid[slot].step = step;
        g_grid[slot].n = filled;
        memcpy(g_grid[slot].sig, sig_out, 9);
        g_grid[slot].valid = (store && rows > 0 && filled == cols * rows) ? 1 : 0;
    }
    if (w) *w = sw;
    if (h) *h = sh;
    if (depth) *depth = src_depth;
    if (step_out) *step_out = step;
    return 0;
}

int td_screen_sig(char sig_out[9], int *w, int *h, int *depth, int *step_out)
{
    return sample_screen(-1, sig_out, w, h, depth, step_out);
}

int td_screen_sample(int slot, char sig_out[9], int *w, int *h, int *depth, int *step_out)
{
    if (slot < 0 || slot > 1) return -1;
    return sample_screen(slot, sig_out, w, h, depth, step_out);
}

int td_screen_match(const char *sig)
{
    int i;
    if (!sig || !sig[0]) return -1;
    for (i = 0; i < 2; i++) {
        if (!g_grid[i].valid) continue;
        if (strcmp(g_grid[i].sig, sig) == 0) return i;
    }
    return -1;
}

int td_screen_kind(int slot_a, int slot_b)
{
    uint32_t *pa;
    uint32_t *pb;
    if (slot_a < 0 || slot_b < 0 || slot_a > 1 || slot_b > 1) return -1;
    if (!g_grid[slot_a].valid || !g_grid[slot_b].valid) return -1;
    if (g_grid[slot_a].cols != g_grid[slot_b].cols ||
        g_grid[slot_a].rows != g_grid[slot_b].rows ||
        g_grid[slot_a].step != g_grid[slot_b].step ||
        g_grid[slot_a].n != g_grid[slot_b].n)
        return 2;
    pa = grid_ptr(slot_a);
    pb = grid_ptr(slot_b);
    if (!pa || !pb) return -1;
    return nl_samp_change(pa, pb, g_grid[slot_a].n, g_grid[slot_a].cols, g_grid[slot_a].step);
}

void td_screen_forget(int slot)
{
    if (slot >= 0 && slot <= 1) g_grid[slot].valid = 0;
}

int td_screen_copy(int dst, int src)
{
    uint32_t *pd;
    uint32_t *ps;
    if (dst < 0 || src < 0 || dst > 1 || src > 1) return -1;
    if (!g_grid[src].valid) {
        g_grid[dst].valid = 0;
        return -1;
    }
    if (dst == src) return 0;
    pd = grid_ptr(dst);
    ps = grid_ptr(src);
    if (!pd || !ps) return -1;
    memcpy(pd, ps, (size_t)g_grid[src].n * sizeof(uint32_t));
    g_grid[dst] = g_grid[src];
    return 0;
}
