/* Host tests: quoting, TD1 round trip, session, packbits, key codes. */
#include "td_keys.h"
#include "td_session.h"
#include "nillib/nl_mbin.h"
#include "nillib/nl_samp.h"
#include "nillib/packbits.h"
#include "nillib/td1.h"

#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL %s\n", msg);
        g_fail++;
    }
}

static int drain(TdSession *s, char *buf, int cap)
{
    int n = 0;
    if (cap < 1) return 0;
    while (td_session_sending(s) && n + 1 < cap) {
        const uint8_t *p;
        int len = 0;
        int take;
        if (!td_session_peek(s, &p, &len) || len <= 0) break;
        take = len;
        if (n + take >= cap) take = cap - n - 1;
        memcpy(buf + n, p, (size_t)take);
        n += take;
        td_session_advance(s, len);
    }
    buf[n] = 0;
    return n;
}

static int g_pings;

static int dispatch(void *ctx, const Td1View *req, TdReply *rep)
{
    (void)ctx;
    if (td_eq(req->cmd, "ping")) {
        g_pings++;
        td_reply_ok(rep, "pong");
        return 0;
    }
    if (td_eq(req->cmd, "echo")) {
        td_reply_ok(rep, "echo");
        td_reply_key(rep, "N", "1");
        rep->body = (const uint8_t *)"xyz";
        rep->body_len = 3;
        return 0;
    }
    if (td_eq(req->cmd, "bye")) {
        td_reply_ok(rep, "bye");
        return 0;
    }
    td_reply_err(rep, TD1_ERR_UNKNOWN, "unknown");
    return 0;
}

static void hello(void *ctx, TdReply *rep)
{
    (void)ctx;
    td_reply_key(rep, "AGENT", "test");
    td_reply_key(rep, "FORM", "host");
}

static void test_quote(void)
{
    char q[128];
    char args[4][TD1_ARG_LEN];
    int n = 0;
    check(td1_quote("plain", q, (int)sizeof q) > 0, "quote plain");
    check(strcmp(q, "plain") == 0, "plain unquoted");
    check(td1_quote("a b", q, (int)sizeof q) > 0, "quote space");
    check(strcmp(q, "\"a b\"") == 0, "space quoted");
    check(td1_quote("say \"hi\"", q, (int)sizeof q) > 0, "quote embed");
    check(td1_split("one \"two three\" four", args, 4, &n) == 0, "split");
    check(n == 3, "split count");
    check(strcmp(args[0], "one") == 0 && strcmp(args[1], "two three") == 0, "split values");
    check(strcmp(args[2], "four") == 0, "split last");
}

static void test_roundtrip(void)
{
    uint8_t buf[512];
    uint8_t body[32];
    Td1Parser p;
    Td1View v;
    char args[2][TD1_ARG_LEN];
    int n;
    int used = 0;
    int rc;
    memcpy(args[0], "HD:Folder:File", 15);
    n = td1_format_request(buf, (int)sizeof buf, 7, "launch", args, 1, NULL, NULL, 0, -1);
    check(n > 0, "format request");
    td1_parser_init(&p, body, (int)sizeof body);
    rc = td1_parser_feed(&p, buf, n, &used, &v);
    check(rc == 1, "parse request");
    check(used == n, "consumed all");
    check(v.seq == 7 && strcmp(v.cmd, "launch") == 0, "cmd");
    check(v.nargs == 1 && strcmp(v.args[0], "HD:Folder:File") == 0, "path arg");
}

static void test_session(void)
{
    static TdSession s;
    static uint8_t body[256];
    char out[1024];
    const char *bad = "TD1 0 HELLO nope\r.\r";
    const char *ok = "TD1 0 HELLO trapdoor\r.\r";
    const char *two = "TD1 1 ping\r.\rTD1 2 ping\r.\r";
    const char *part = "TD1 3 pi";
    const char *rest = "ng\r.\r";
    const char *echo = "TD1 4 echo\r.\r";
    const char *bye = "TD1 5 bye\r.\r";
    int c;
    td_session_init(&s, body, (int)sizeof body, "trapdoor", dispatch, hello, NULL);
    c = td_session_input(&s, (const uint8_t *)bad, (int)strlen(bad));
    check(c == (int)strlen(bad), "bad hello consumed");
    check(s.close_after == 1, "bad token closes");
    drain(&s, out, (int)sizeof out);
    check(strstr(out, "ERR 1005") != NULL, "auth error");
    td_session_reset(&s);
    c = td_session_input(&s, (const uint8_t *)ok, (int)strlen(ok));
    check(c == (int)strlen(ok), "hello consumed");
    check(s.phase == TD_PHASE_READY, "ready");
    check(s.close_after == 0, "hello stays open");
    drain(&s, out, (int)sizeof out);
    check(strstr(out, "TD1 0 OK") != NULL, "hello ok");
    check(strstr(out, "AGENT test") != NULL, "hello key");
    c = td_session_input(&s, (const uint8_t *)two, (int)strlen(two));
    check(c > 0 && c < (int)strlen(two), "one command only");
    check(g_pings == 1, "one ping");
    drain(&s, out, (int)sizeof out);
    check(strstr(out, "pong") != NULL, "pong");
    c = td_session_input(&s, (const uint8_t *)two + c, (int)strlen(two) - c);
    check(g_pings == 2, "second ping");
    drain(&s, out, (int)sizeof out);
    c = td_session_input(&s, (const uint8_t *)part, (int)strlen(part));
    check(c == (int)strlen(part), "partial consumed");
    check(!td_session_sending(&s), "partial no reply");
    c = td_session_input(&s, (const uint8_t *)rest, (int)strlen(rest));
    check(g_pings == 3, "split ping");
    drain(&s, out, (int)sizeof out);
    c = td_session_input(&s, (const uint8_t *)echo, (int)strlen(echo));
    drain(&s, out, (int)sizeof out);
    check(strstr(out, "LEN 3") != NULL, "len line");
    check(strstr(out, "xyz") != NULL, "body");
    check(strstr(out, "\r.\r") != NULL || (out[strlen(out) - 2] == '.' ), "dot");
    c = td_session_input(&s, (const uint8_t *)bye, (int)strlen(bye));
    check(s.close_after == 1, "bye closes");
    drain(&s, out, (int)sizeof out);
    check(strstr(out, "bye") != NULL, "bye text");
    c = td_session_input(&s, (const uint8_t *)"??\r.\r", 5);
    drain(&s, out, (int)sizeof out);
    check(strstr(out, "1001") != NULL || strstr(out, "ERR") != NULL, "syntax");
}

static void test_pack(void)
{
    const uint8_t src[] = {'A', 'A', 'A', 'A', 'A', 'B', 'C'};
    uint8_t enc[32];
    uint8_t dec[16];
    int n;
    int used = 0;
    n = nl_packbits_encode(src, 7, enc, (int)sizeof enc);
    check(n > 0, "encode");
    check(nl_packbits_decode(enc, n, dec, 7, &used) == 0, "decode");
    check(used == n, "decode used");
    check(memcmp(src, dec, 7) == 0, "roundtrip");
    check(enc[0] == (uint8_t)(1 - 5) && enc[1] == 'A', "run of five");
}

static void test_samp(void)
{
    uint8_t src[8];
    uint8_t dst[8];
    uint8_t clut[12];
    char hex[9];
    uint32_t sig;
    uint32_t again;
    memset(src, 0, sizeof src);
    src[0] = 0x80;
    memset(dst, 0, sizeof dst);
    check(nl_samp_row(src, 1, 1, 0, 8, 1, 1, NULL, 0, dst) == 0, "mono 1-bit");
    check(dst[0] == 0x80, "1-bit black stays black");
    src[0] = 1;
    src[1] = 0;
    src[2] = 0;
    src[3] = 0;
    memset(clut, 0, sizeof clut);
    clut[0] = 255;
    clut[1] = 255;
    clut[2] = 255;
    clut[3] = 255;
    clut[4] = 255;
    clut[5] = 255;
    memset(dst, 0, sizeof dst);
    check(nl_samp_row(src, 4, 8, 0, 2, 2, 1, clut, 2, dst) == 0, "mono step");
    check(dst[0] == 0x80, "step 2 keeps the black sample");
    check(nl_samp_step(640, 1, 320) == 2, "maxw 320");
    check(nl_samp_step(640, 1, 200) == 4, "maxw 200");
    check(nl_samp_step(640, 4, 300) == 4, "step wins over a finer maxw");
    check(nl_samp_step(333, 1, 120) == 3, "333 into 120");
    check(nl_samp_count(333, 3) == 111, "333 samples to 111");
    check(nl_samp_sig_step(640, 480) == 8, "640 sig step");
    check(nl_samp_sig_step(512, 342) == 8, "512 sig step");
    check(nl_samp_sig_step(1024, 768) == 16, "1024 sig step");
    check(nl_samp_black(0x7C00u, 16, NULL, 0) == 1, "pure red is black");
    check(nl_samp_black(0x03E0u, 16, NULL, 0) == 0, "pure green is white");
    check(nl_samp_black(0x001Fu, 16, NULL, 0) == 1, "pure blue is black");
    sig = nl_samp_sig_begin(8, 1, 8, 2);
    sig = nl_samp_sig_mix(sig, 3);
    nl_samp_sig_hex(sig, hex);
    check(strcmp(hex, "56c61765") == 0, "sig golden");
    src[0] = 3;
    src[1] = 9;
    again = nl_samp_sig_row(nl_samp_sig_begin(8, 1, 8, 2), src, 2, 8, 0, 1, 2);
    check(again == sig, "sig row matches mix");
    src[0] = 4;
    check(nl_samp_sig_row(nl_samp_sig_begin(8, 1, 8, 2), src, 2, 8, 0, 1, 2) != sig,
          "sig changes with the pixel");
    memset(src, 0, sizeof src);
    src[0] = 0x12;
    src[1] = 0x34;
    src[2] = 0xAA;
    src[3] = 0xBB;
    src[4] = 0x56;
    src[5] = 0x78;
    src[6] = 0xFF;
    src[7] = 0xFF;
    memset(dst, 0, sizeof dst);
    check(nl_samp_row(src, 8, 16, 0, 2, 2, 0, NULL, 0, dst) == 0, "16-bit step");
    check(dst[0] == 0x12 && dst[1] == 0x34 && dst[2] == 0x56 && dst[3] == 0x78,
          "16-bit keeps every second word");
    src[0] = 0xAA;
    memset(dst, 0, sizeof dst);
    check(nl_samp_row(src, 1, 1, 0, 4, 2, 0, NULL, 0, dst) == 0, "point checker");
    check(dst[0] == 0xF0, "point sample of a checker is solid");
    src[0] = 0x80;
    memset(dst, 0, sizeof dst);
    {
        uint8_t inv[12];
        memset(inv, 0, sizeof inv);
        inv[6] = 255;
        inv[7] = 255;
        inv[8] = 255;
        inv[9] = 255;
        inv[10] = 255;
        inv[11] = 255;
        check(nl_samp_row(src, 1, 1, 0, 8, 1, 1, inv, 2, dst) == 0, "mono invert");
        check(dst[0] == 0x7F, "inverted 1-bit is one byte");
    }
    src[0] = 0xAA;
    src[1] = 0x55;
    memset(dst, 0, sizeof dst);
    check(nl_samp_area(src, 1, 1, 0, 8, 4, 2, 2, 0, 0, NULL, 0, dst) == 0,
          "area checker");
    check(dst[0] == 0xA0, "checker stays patterned");
    src[0] = 0xFF;
    src[1] = 0xFF;
    memset(dst, 0, sizeof dst);
    check(nl_samp_area(src, 1, 1, 0, 8, 4, 2, 2, 0, 0, NULL, 0, dst) == 0,
          "area black");
    check(dst[0] == 0xF0, "solid black stays black");
    src[0] = 0x00;
    src[1] = 0x00;
    memset(dst, 0, sizeof dst);
    check(nl_samp_area(src, 1, 1, 0, 8, 4, 2, 2, 0, 0, NULL, 0, dst) == 0,
          "area white");
    check(dst[0] == 0x00, "solid white stays white");
    src[0] = 0xAA;
    src[1] = 0x55;
    src[2] = 0xAA;
    src[3] = 0x55;
    memset(dst, 0, sizeof dst);
    check(nl_samp_area(src, 1, 1, 0, 8, 2, 4, 4, 0, 0, NULL, 0, dst) == 0,
          "area step 4");
    check(dst[0] == 0x80, "step 4 checker is half black");
    src[0] = 0x80;
    memset(dst, 0, sizeof dst);
    check(nl_samp_area(src, 1, 1, 0, 8, 8, 1, 1, 0, 1, NULL, 0, dst) == 0,
          "area step 1");
    check(dst[0] == 0x80, "area step 1 copies");
}

static void test_keys(void)
{
    unsigned char code = 0, ch = 0;
    int mods = 0;
    check(td_key_name("return", &code, &ch, &mods) == 0, "return name");
    check(code == 0x24 && ch == '\r', "return code");
    check(td_key_name("a", &code, &ch, &mods) == 0, "letter a");
    check(code == 0x00 && ch == 'a' && (mods & TD_MOD_SHIFT) == 0, "a unshifted");
    check(td_key_char('A', &code, &ch, &mods) == 0, "char A");
    check(code == 0x00 && ch == 'A' && (mods & TD_MOD_SHIFT) != 0, "A shifted");
    check(td_key_name("left", &code, &ch, &mods) == 0 && code == 0x7B, "left");
    check(td_key_char('!', &code, &ch, &mods) == 0 && code == 0x12, "bang is 1");
    check((mods & TD_MOD_SHIFT) != 0 && (mods & TD_MOD_BTN) != 0, "shift and button up");
    check(td_key_char(0x83, &code, &ch, &mods) != 0, "unmapped macroman");
    {
        int bit = 0;
        check(td_mod_bit("CMD", &bit) == 0 && bit == TD_MOD_CMD, "cmd bit");
        check(td_mod_bit("shift", &bit) == 0 && bit == TD_MOD_SHIFT, "shift bit");
        check(td_mod_bit("OPT", &bit) == 0 && bit == TD_MOD_OPT, "opt bit");
        check(td_mod_bit("CTRL", &bit) == 0 && bit == TD_MOD_CTRL, "ctrl bit");
        check(td_mod_bit("caps", &bit) == 0 && bit == TD_MOD_CAPS, "caps bit");
        check(td_mod_bit("a", &bit) != 0, "a is not a modifier");
        check(td_key_name("a", &code, &ch, &mods) == 0, "a for cmd");
        td_key_extra(&ch, &mods, TD_MOD_CMD);
        check(ch == 'a' && (mods & TD_MOD_CMD) != 0 && (mods & TD_MOD_SHIFT) == 0, "a cmd");
        check(td_key_name("s", &code, &ch, &mods) == 0, "s for all");
        td_key_extra(&ch, &mods, TD_MOD_CMD | TD_MOD_SHIFT | TD_MOD_OPT | TD_MOD_CTRL);
        check(ch == 'S', "s shifts");
        check((mods & TD_MOD_CMD) && (mods & TD_MOD_SHIFT) &&
              (mods & TD_MOD_OPT) && (mods & TD_MOD_CTRL), "s all mods");
        check(td_key_name("left", &code, &ch, &mods) == 0, "left for shift");
        td_key_extra(&ch, &mods, TD_MOD_SHIFT);
        check(code == 0x7B && ch == 0x1C && (mods & TD_MOD_SHIFT) != 0, "left shift");
        check(td_key_name("1", &code, &ch, &mods) == 0, "digit 1");
        td_key_extra(&ch, &mods, TD_MOD_SHIFT);
        check(ch == '!' && code == 0x12, "shifted 1");
        check(td_key_char('A', &code, &ch, &mods) == 0, "A again");
        td_key_extra(&ch, &mods, TD_MOD_SHIFT);
        check(ch == 'A' && (mods & TD_MOD_SHIFT) != 0, "A stays A");
    }
}

/* Same header host/trapdoor_client.py encodes for name Hello, data "A",
   empty resource, TEXT/ttxt, flags 0x8001, vpos -2, hpos 3, fldr 4,
   locked, created 0x01020304, modified 0x05060708. */
static const uint8_t k_golden_mbin[128] = {
    0x00, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x54, 0x45, 0x58, 0x54, 0x74, 0x74, 0x78, 0x74, 0x80, 0x00, 0xff, 0xfe, 0x00, 0x03, 0x00,
    0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
    0x06, 0x07, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x81, 0x81, 0x07, 0x0c, 0x00, 0x00
};

static void test_mbin(void)
{
    NlMbinInfo info;
    NlMbinInfo out;
    NlMbinLayout lay;
    uint8_t hdr[128];
    uint8_t stream[1024];
    static const uint32_t data_ns[4] = {0, 1, 128, 129};
    static const uint32_t rsrc_ns[3] = {0, 1, 200};
    int di;
    int ri;
    uint32_t total;
    memset(&info, 0, sizeof info);
    memcpy(info.name, "Hello", 5);
    info.name_len = 5;
    memcpy(info.type, "TEXT", 4);
    memcpy(info.creator, "ttxt", 4);
    info.flags = 0x8001;
    info.vpos = -2;
    info.hpos = 3;
    info.fldr = 4;
    info.locked = 1;
    info.data_len = 1;
    info.rsrc_len = 0;
    info.created = 0x01020304UL;
    info.modified = 0x05060708UL;
    check(nl_mbin_header(hdr, &info) == 0, "golden header");
    check(memcmp(hdr, k_golden_mbin, 128) == 0, "golden bytes");
    total = nl_mbin_total(1, 0);
    check(total == 256, "golden total");
    check(nl_mbin_parse(k_golden_mbin, total, &out) == 0, "golden parse");
    check(out.name_len == 5 && memcmp(out.name, "Hello", 5) == 0, "golden name");
    check(memcmp(out.type, "TEXT", 4) == 0 && memcmp(out.creator, "ttxt", 4) == 0, "golden type");
    check(out.flags == 0x8001 && out.vpos == -2 && out.hpos == 3, "golden finder");
    check(out.fldr == 4 && out.locked == 1, "golden lock");
    check(out.data_len == 1 && out.rsrc_len == 0, "golden forks");
    check(out.created == 0x01020304UL && out.modified == 0x05060708UL, "golden dates");
    check(nl_mbin_parse(k_golden_mbin, 129, &out) == 0, "short pad ok");
    check(nl_mbin_parse(k_golden_mbin, 128, &out) != 0, "short of data");
    check(nl_mbin_parse(k_golden_mbin, 257, &out) != 0, "past pad");
    hdr[124] ^= 0xff;
    check(nl_mbin_parse(hdr, total, &out) != 0, "bad crc");
    memcpy(hdr, k_golden_mbin, 128);
    hdr[99] = 1;
    check(nl_mbin_parse(hdr, total, &out) != 0, "comment");
    check(nl_mbin_pad(0) == 0 && nl_mbin_pad(1) == 127, "pad");
    check(nl_mbin_pad(128) == 0 && nl_mbin_pad(129) == 127, "pad 128");
    check(nl_mbin_total(0, 0) == 128, "empty stream");
    check(nl_mbin_total((uint32_t)NL_MBIN_MAX, 1) == 0, "over max");
    check(nl_mbin_total((uint32_t)NL_MBIN_MAX + 1U, 0) == 0, "one over");
    info.name_len = 0;
    check(nl_mbin_header(hdr, &info) != 0, "empty name");
    for (di = 0; di < 4; di++) {
        for (ri = 0; ri < 3; ri++) {
            uint32_t dlen = data_ns[di];
            uint32_t rlen = rsrc_ns[ri];
            uint32_t i;
            memset(&info, 0, sizeof info);
            memcpy(info.name, "Round", 5);
            info.name_len = 5;
            memcpy(info.type, "TEXT", 4);
            memcpy(info.creator, "ttxt", 4);
            info.flags = 0x2C00;
            info.vpos = -1;
            info.hpos = 8;
            info.fldr = 9;
            info.data_len = dlen;
            info.rsrc_len = rlen;
            info.created = 100;
            info.modified = 200;
            check(nl_mbin_header(stream, &info) == 0, "matrix header");
            nl_mbin_layout(dlen, rlen, &lay);
            if (lay.total > (uint32_t)sizeof stream) {
                check(0, "matrix fits");
                continue;
            }
            memset(stream + 128, 0, (size_t)(lay.total - 128U));
            for (i = 0; i < dlen; i++)
                stream[lay.data_at + i] = (uint8_t)((i * 3U + 1U) & 0xFFU);
            for (i = 0; i < rlen; i++)
                stream[lay.rsrc_at + i] = (uint8_t)((i * 5U + 7U) & 0xFFU);
            check(nl_mbin_parse(stream, lay.total, &out) == 0, "matrix parse");
            check(out.flags == 0x2C00 && out.data_len == dlen && out.rsrc_len == rlen,
                  "matrix fields");
            check(out.vpos == -1 && out.hpos == 8 && out.fldr == 9, "matrix finder");
            check(out.created == 100 && out.modified == 200 && out.locked == 0, "matrix dates");
            check(nl_mbin_parse(stream, lay.total - 1U, &out) != 0 ||
                  nl_mbin_pad(rlen == 0 ? dlen : rlen) != 0, "matrix short only in pad");
        }
    }
}

int main(void)
{
    test_quote();
    test_roundtrip();
    test_session();
    test_pack();
    test_keys();
    test_samp();
    test_mbin();
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("ok\n");
    return 0;
}
