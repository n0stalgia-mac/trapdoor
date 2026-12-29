/* Host tests: quoting, TD1 round trip, session, packbits, key codes. */
#include "td_keys.h"
#include "td_session.h"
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
}

int main(void)
{
    test_quote();
    test_roundtrip();
    test_session();
    test_pack();
    test_keys();
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("ok\n");
    return 0;
}
