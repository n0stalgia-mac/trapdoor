/* US ADB key codes. Clean-room table of the documented keyboard. */
#include "td_keys.h"

static int eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a++ != *b++) return 0;
    }
    return *a == 0 && *b == 0;
}

static int letter_code(unsigned char ch)
{
    switch (ch) {
    case 'a': return 0x00;
    case 'b': return 0x0B;
    case 'c': return 0x08;
    case 'd': return 0x02;
    case 'e': return 0x0E;
    case 'f': return 0x03;
    case 'g': return 0x05;
    case 'h': return 0x04;
    case 'i': return 0x22;
    case 'j': return 0x26;
    case 'k': return 0x28;
    case 'l': return 0x25;
    case 'm': return 0x2E;
    case 'n': return 0x2D;
    case 'o': return 0x1F;
    case 'p': return 0x23;
    case 'q': return 0x0C;
    case 'r': return 0x0F;
    case 's': return 0x01;
    case 't': return 0x11;
    case 'u': return 0x20;
    case 'v': return 0x09;
    case 'w': return 0x0D;
    case 'x': return 0x07;
    case 'y': return 0x10;
    case 'z': return 0x06;
    default: return -1;
    }
}

static int digit_code(unsigned char ch)
{
    switch (ch) {
    case '1': return 0x12;
    case '2': return 0x13;
    case '3': return 0x14;
    case '4': return 0x15;
    case '5': return 0x17;
    case '6': return 0x16;
    case '7': return 0x1A;
    case '8': return 0x1C;
    case '9': return 0x19;
    case '0': return 0x1D;
    default: return -1;
    }
}

static int plain_code(unsigned char ch)
{
    switch (ch) {
    case '-': return 0x1B;
    case '=': return 0x18;
    case '[': return 0x21;
    case ']': return 0x1E;
    case '\\': return 0x2A;
    case ';': return 0x29;
    case '\'': return 0x27;
    case '`': return 0x32;
    case ',': return 0x2B;
    case '.': return 0x2F;
    case '/': return 0x2C;
    case ' ': return 0x31;
    default: return -1;
    }
}

/* Shifted symbol -> the unshifted key that produces it. */
static int shift_base(unsigned char ch, unsigned char *base)
{
    switch (ch) {
    case '!': *base = '1'; return 0;
    case '@': *base = '2'; return 0;
    case '#': *base = '3'; return 0;
    case '$': *base = '4'; return 0;
    case '%': *base = '5'; return 0;
    case '^': *base = '6'; return 0;
    case '&': *base = '7'; return 0;
    case '*': *base = '8'; return 0;
    case '(': *base = '9'; return 0;
    case ')': *base = '0'; return 0;
    case '_': *base = '-'; return 0;
    case '+': *base = '='; return 0;
    case '{': *base = '['; return 0;
    case '}': *base = ']'; return 0;
    case '|': *base = '\\'; return 0;
    case ':': *base = ';'; return 0;
    case '"': *base = '\''; return 0;
    case '~': *base = '`'; return 0;
    case '<': *base = ','; return 0;
    case '>': *base = '.'; return 0;
    case '?': *base = '/'; return 0;
    default: return -1;
    }
}

int td_key_char(unsigned char ch, unsigned char *code, unsigned char *out_ch, int *mods)
{
    int c;
    int m = TD_MOD_BTN;
    unsigned char base;
    if (!code || !out_ch || !mods) return -1;
    if (ch == '\n') ch = '\r';
    if (ch >= 'a' && ch <= 'z') {
        c = letter_code(ch);
    } else if (ch >= 'A' && ch <= 'Z') {
        c = letter_code((unsigned char)(ch - 'A' + 'a'));
        m |= TD_MOD_SHIFT;
    } else if (ch >= '0' && ch <= '9') {
        c = digit_code(ch);
    } else if (ch == '\r') {
        c = 0x24;
    } else if (ch == '\t') {
        c = 0x30;
    } else if (ch == 0x1B) {
        c = 0x35;
    } else if (ch == 0x08 || ch == 0x7F) {
        c = 0x33;
        ch = 0x08;
    } else if (shift_base(ch, &base) == 0) {
        c = (base >= '0' && base <= '9') ? digit_code(base) : plain_code(base);
        m |= TD_MOD_SHIFT;
    } else {
        c = plain_code(ch);
    }
    if (c < 0) return -1;
    *code = (unsigned char)c;
    *out_ch = ch;
    *mods = m;
    return 0;
}

static int named(unsigned char code, unsigned char ch, int extra,
                 unsigned char *ocode, unsigned char *och, int *mods)
{
    if (!ocode || !och || !mods) return -1;
    *ocode = code;
    *och = ch;
    *mods = TD_MOD_BTN | extra;
    return 0;
}

static unsigned char shift_char(unsigned char ch)
{
    if (ch >= 'a' && ch <= 'z') return (unsigned char)(ch - 'a' + 'A');
    switch (ch) {
    case '1': return '!';
    case '2': return '@';
    case '3': return '#';
    case '4': return '$';
    case '5': return '%';
    case '6': return '^';
    case '7': return '&';
    case '8': return '*';
    case '9': return '(';
    case '0': return ')';
    case '-': return '_';
    case '=': return '+';
    case '[': return '{';
    case ']': return '}';
    case '\\': return '|';
    case ';': return ':';
    case '\'': return '"';
    case '`': return '~';
    case ',': return '<';
    case '.': return '>';
    case '/': return '?';
    default: return 0;
    }
}

int td_mod_bit(const char *name, int *bit)
{
    char buf[16];
    int i;
    if (!name || !name[0] || !bit) return -1;
    for (i = 0; name[i]; i++) {
        char c = name[i];
        if (i >= (int)sizeof buf - 1) return -1;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        buf[i] = c;
    }
    buf[i] = 0;
    if (eq(buf, "cmd") || eq(buf, "command")) {
        *bit = TD_MOD_CMD;
        return 0;
    }
    if (eq(buf, "shift")) {
        *bit = TD_MOD_SHIFT;
        return 0;
    }
    if (eq(buf, "opt") || eq(buf, "option")) {
        *bit = TD_MOD_OPT;
        return 0;
    }
    if (eq(buf, "ctrl") || eq(buf, "control")) {
        *bit = TD_MOD_CTRL;
        return 0;
    }
    if (eq(buf, "caps") || eq(buf, "capslock")) {
        *bit = TD_MOD_CAPS;
        return 0;
    }
    return -1;
}

void td_key_extra(unsigned char *ch, int *mods, int extra)
{
    unsigned char shifted;
    if (!ch || !mods || !extra) return;
    if ((extra & TD_MOD_SHIFT) && (*mods & TD_MOD_SHIFT) == 0) {
        shifted = shift_char(*ch);
        if (shifted) *ch = shifted;
    }
    *mods |= extra;
}

int td_key_name(const char *name, unsigned char *code, unsigned char *ch, int *mods)
{
    char buf[32];
    int i;
    if (!name || !name[0] || !code || !ch || !mods) return -1;
    if (name[1] == 0) return td_key_char((unsigned char)name[0], code, ch, mods);
    for (i = 0; name[i] && i < (int)sizeof buf - 1; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        buf[i] = c;
    }
    buf[i] = 0;
    if (buf[0] == 'f' && buf[1] >= '1' && buf[1] <= '9' && buf[2] == 0) {
        static const unsigned char f[] = {0, 0x7A, 0x78, 0x63, 0x76, 0x60, 0x61, 0x62, 0x64, 0x65};
        return named(f[buf[1] - '0'], 0x10, 0, code, ch, mods);
    }
    if (eq(buf, "f10")) return named(0x6D, 0x10, 0, code, ch, mods);
    if (eq(buf, "f11")) return named(0x67, 0x10, 0, code, ch, mods);
    if (eq(buf, "f12")) return named(0x6F, 0x10, 0, code, ch, mods);
    if (eq(buf, "return") || eq(buf, "ret"))
        return named(0x24, '\r', 0, code, ch, mods);
    if (eq(buf, "enter"))
        return named(0x4C, 0x03, 0, code, ch, mods);
    if (eq(buf, "tab"))
        return named(0x30, '\t', 0, code, ch, mods);
    if (eq(buf, "escape") || eq(buf, "esc"))
        return named(0x35, 0x1B, 0, code, ch, mods);
    if (eq(buf, "space"))
        return named(0x31, ' ', 0, code, ch, mods);
    if (eq(buf, "delete") || eq(buf, "backspace"))
        return named(0x33, 0x08, 0, code, ch, mods);
    if (eq(buf, "left"))
        return named(0x7B, 0x1C, 0, code, ch, mods);
    if (eq(buf, "right"))
        return named(0x7C, 0x1D, 0, code, ch, mods);
    if (eq(buf, "up"))
        return named(0x7E, 0x1E, 0, code, ch, mods);
    if (eq(buf, "down"))
        return named(0x7D, 0x1F, 0, code, ch, mods);
    if (eq(buf, "home"))
        return named(0x73, 0x01, 0, code, ch, mods);
    if (eq(buf, "end"))
        return named(0x77, 0x04, 0, code, ch, mods);
    if (eq(buf, "pageup") || eq(buf, "pgup"))
        return named(0x74, 0x0B, 0, code, ch, mods);
    if (eq(buf, "pagedown") || eq(buf, "pgdn"))
        return named(0x79, 0x0C, 0, code, ch, mods);
    if (eq(buf, "help"))
        return named(0x72, 0x05, 0, code, ch, mods);
    if (eq(buf, "command") || eq(buf, "cmd"))
        return named(0x37, 0, TD_MOD_CMD, code, ch, mods);
    if (eq(buf, "shift"))
        return named(0x38, 0, TD_MOD_SHIFT, code, ch, mods);
    if (eq(buf, "option") || eq(buf, "opt"))
        return named(0x3A, 0, TD_MOD_OPT, code, ch, mods);
    if (eq(buf, "control") || eq(buf, "ctrl"))
        return named(0x3B, 0, TD_MOD_CTRL, code, ch, mods);
    return -1;
}
