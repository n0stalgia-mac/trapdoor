/* Screenshot from the main screen. 1-bit comes from screenBits when Color
   QuickDraw is absent; otherwise the main GDevice pixmap is used.
   On a 24-bit Mac the screen base is a slot address. Reads go through
   SwapMMUMode so the high byte is not ignored. */
#include "td_shot.h"

#include "nillib/packbits.h"

#include <string.h>

#include <Events.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Quickdraw.h>

enum { kShotCap = 400000, kScratch = 8192, kMaxEdge = 4096 };

static unsigned char *g_buf;
static int g_cap;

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
    /* A stripped pixmap base is low RAM, not the frame buffer. */
    if (LMGetMMU32Bit() == 0) {
        unsigned long base = (unsigned long)s->base;
        unsigned long scr = (unsigned long)LMGetScrnBase();
        if ((base & 0xFF000000UL) == 0 && (scr & 0xFF000000UL) != 0)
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

static void extract_row(const Src *s, int gx, int gy, int w, unsigned char *dst, int nbytes)
{
    int x0 = gx - s->bounds.left;
    int y0 = gy - s->bounds.top;
    const unsigned char *src;
    int x;
    Byte prev = 0;
    int swapped = 0;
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
}

static void add_key_i(TdReply *rep, const char *key, int v)
{
    char b[16];
    td_fmt_i(v, b, (int)sizeof b);
    td_reply_key(rep, key, b);
}

void td_capture(int x, int y, int w, int h, int full, int raw, TdReply *rep)
{
    Src s;
    Rect rect;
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
    if (full) {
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
    rowb = row_out_bytes(s.depth, w);
    if (rowb <= 0 || rowb > kScratch) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    usable = g_cap - kScratch;
    scratch = g_buf + g_cap - kScratch;
    clut_bytes = write_clut(&s, g_buf, usable, &clut_n);
    if (clut_bytes < 0) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    per = raw ? rowb : (rowb + rowb / 128 + 2);
    need = (long)clut_bytes + (long)h * (long)per;
    if (need > usable) {
        close_src(&s);
        td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
        return;
    }
    out = g_buf + clut_bytes;
    space = usable - clut_bytes;
    for (row = 0; row < h; row++) {
        int n;
        extract_row(&s, rect.left, rect.top + row, w, scratch, rowb);
        if (raw) {
            memcpy(out, scratch, (size_t)rowb);
            out += rowb;
            space -= rowb;
        } else {
            n = nl_packbits_encode(scratch, rowb, out, space);
            if (n < 0) {
                close_src(&s);
                td_reply_err(rep, TD1_ERR_TOOBIG, "too big");
                return;
            }
            out += n;
            space -= n;
        }
        if ((row & 31) == 31) SystemTask();
    }
    close_src(&s);
    td_reply_ok(rep, "screenshot");
    add_key_i(rep, "X", rect.left);
    add_key_i(rep, "Y", rect.top);
    add_key_i(rep, "W", w);
    add_key_i(rep, "H", h);
    add_key_i(rep, "DEPTH", s.depth);
    add_key_i(rep, "ROW", rowb);
    td_reply_key(rep, "FMT", raw ? "raw" : "packbits");
    add_key_i(rep, "CLUT", clut_n);
    rep->body = g_buf;
    rep->body_len = (int)(out - g_buf);
}
