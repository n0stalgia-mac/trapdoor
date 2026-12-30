/* Classic Mac key names and MacRoman characters to ADB key codes. */
#ifndef TRAPDOOR_TD_KEYS_H
#define TRAPDOOR_TD_KEYS_H

#ifdef __cplusplus
extern "C" {
#endif

enum {
    TD_MOD_BTN = 0x0080,
    TD_MOD_CMD = 0x0100,
    TD_MOD_SHIFT = 0x0200,
    TD_MOD_CAPS = 0x0400,
    TD_MOD_OPT = 0x0800,
    TD_MOD_CTRL = 0x1000
};

/* 0 on a known name. ch is the character to put in the event. */
int td_key_name(const char *name, unsigned char *code, unsigned char *ch, int *mods);

/* 0 when ch can be typed on a US keyboard. */
int td_key_char(unsigned char ch, unsigned char *code, unsigned char *out_ch, int *mods);

/* 0 when name is a modifier word. *bit is one TD_MOD_ value.
   Accepted: cmd, command, shift, opt, option, ctrl, control, caps, capslock. */
int td_mod_bit(const char *name, int *bit);

/* OR extra modifier bits onto a key. SHIFT changes an unshifted US
   letter or symbol. CMD, OPT, CTRL, and CAPS leave the character alone. */
void td_key_extra(unsigned char *ch, int *mods, int extra);

#ifdef __cplusplus
}
#endif

#endif
