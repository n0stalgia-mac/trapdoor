/* TD1 session. No Toolbox calls. */
#include "td_session.h"

#include <string.h>

static Td1View g_view;
static TdReply g_rep;

static void scrub(char *s)
{
    if (!s) return;
    for (; *s; s++) {
        if (*s == '\r' || *s == '\n') *s = ' ';
    }
}

void td_copy(char *dst, int cap, const char *src)
{
    int n = 0;
    if (!dst || cap < 1) return;
    if (!src) src = "";
    while (src[n] && n + 1 < cap) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

void td_fmt_i(int v, char *dst, int cap)
{
    char tmp[16];
    unsigned u;
    int t = 0;
    int n = 0;
    int neg = 0;
    if (!dst || cap < 2) {
        if (dst && cap > 0) dst[0] = 0;
        return;
    }
    if (v < 0) {
        neg = 1;
        u = (unsigned)(-(v + 1)) + 1U;
    } else {
        u = (unsigned)v;
    }
    if (u == 0) tmp[t++] = '0';
    while (u && t < (int)sizeof tmp) {
        tmp[t++] = (char)('0' + (u % 10U));
        u /= 10U;
    }
    if (neg) dst[n++] = '-';
    while (t > 0 && n + 1 < cap) dst[n++] = tmp[--t];
    dst[n] = 0;
}

void td_reply_ok(TdReply *r, const char *text)
{
    if (!r) return;
    memset(r, 0, sizeof *r);
    r->ok = 1;
    td_copy(r->text, TD1_TEXT_LEN, text ? text : "");
    scrub(r->text);
}

void td_reply_err(TdReply *r, int code, const char *text)
{
    if (!r) return;
    memset(r, 0, sizeof *r);
    r->ok = 0;
    r->code = code;
    td_copy(r->text, TD1_TEXT_LEN, text ? text : "");
    scrub(r->text);
}

int td_reply_key(TdReply *r, const char *key, const char *val)
{
    if (!r || !key || !key[0] || r->nkeys >= TD1_MAX_KEYS) return -1;
    td_copy(r->keys[r->nkeys], TD1_KEY_LEN, key);
    td_copy(r->vals[r->nkeys], TD1_VAL_LEN, val ? val : "");
    scrub(r->keys[r->nkeys]);
    scrub(r->vals[r->nkeys]);
    r->nkeys++;
    return 0;
}

const char *td_view_key(const Td1View *v, const char *key)
{
    int i;
    if (!v || !key) return NULL;
    for (i = 0; i < v->nkeys; i++) {
        if (td_eq(v->keys[i], key)) return v->vals[i];
    }
    return NULL;
}

int td_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return 0;
    }
    return *a == 0 && *b == 0;
}

void td_session_init(TdSession *s, uint8_t *parse_body, int parse_cap,
                     const char *token, TdDispatchFn dispatch, TdHelloFn hello,
                     void *ctx)
{
    if (!s) return;
    memset(s, 0, sizeof *s);
    s->parse_body = parse_body;
    s->parse_cap = parse_cap;
    td_copy(s->token, (int)sizeof s->token, token ? token : "");
    s->dispatch = dispatch;
    s->hello = hello;
    s->ctx = ctx;
    s->dotb[0] = '.';
    s->dotb[1] = '\r';
    s->phase = TD_PHASE_HELLO;
    td1_parser_init(&s->parser, parse_body, parse_cap);
}

void td_session_reset(TdSession *s)
{
    uint8_t *body;
    int cap;
    char token[64];
    TdDispatchFn dispatch;
    TdHelloFn hello;
    void *ctx;
    if (!s) return;
    body = s->parse_body;
    cap = s->parse_cap;
    memcpy(token, s->token, sizeof token);
    dispatch = s->dispatch;
    hello = s->hello;
    ctx = s->ctx;
    memset(s, 0, sizeof *s);
    s->parse_body = body;
    s->parse_cap = cap;
    memcpy(s->token, token, sizeof token);
    s->dispatch = dispatch;
    s->hello = hello;
    s->ctx = ctx;
    s->dotb[0] = '.';
    s->dotb[1] = '\r';
    s->phase = TD_PHASE_HELLO;
    td1_parser_init(&s->parser, body, cap);
}

const char *td_session_last_cmd(const TdSession *s)
{
    return s ? s->last_cmd : "";
}

static int queue_reply(TdSession *s, int seq, TdReply *r)
{
    int bl;
    int n;
    if (seq < 0) seq = 0;
    bl = (r->body && r->body_len > 0) ? r->body_len : -1;
    n = td1_format_reply(s->hdr, TD1_MAX_HEADER, seq, r->ok, r->code, r->text,
                         r->keys, r->vals, r->nkeys, bl);
    if (n < 0) {
        bl = -1;
        n = td1_format_reply(s->hdr, TD1_MAX_HEADER, seq, 0, TD1_ERR_TOOBIG,
                             "too big", NULL, NULL, 0, -1);
    }
    if (n < 0) return -1;
    s->hdr_len = n;
    s->hdr_off = 0;
    if (bl >= 0) {
        s->body = r->body;
        s->body_len = bl;
        s->body_off = 0;
        s->send_dot = 1;
        s->dot_off = 0;
    } else {
        s->body = NULL;
        s->body_len = 0;
        s->body_off = 0;
        s->send_dot = 0;
        s->dot_off = 0;
    }
    return 0;
}

static void handle_view(TdSession *s, const Td1View *v)
{
    td_copy(s->last_cmd, TD1_CMD_LEN, v->cmd);
    if (td_eq(v->cmd, "hello")) {
        if (s->phase == TD_PHASE_HELLO) {
            if (v->nargs < 1 || strcmp(v->args[0], s->token) != 0) {
                td_reply_err(&g_rep, TD1_ERR_AUTH, "auth");
                s->close_after = 1;
            } else {
                td_reply_ok(&g_rep, "hello");
                if (s->hello) s->hello(s->ctx, &g_rep);
                s->phase = TD_PHASE_READY;
            }
        } else {
            td_reply_ok(&g_rep, "hello");
            if (s->hello) s->hello(s->ctx, &g_rep);
        }
    } else if (s->phase != TD_PHASE_READY) {
        td_reply_err(&g_rep, TD1_ERR_AUTH, "auth");
        s->close_after = 1;
    } else {
        td_reply_err(&g_rep, TD1_ERR_UNKNOWN, "unknown");
        if (s->dispatch) s->dispatch(s->ctx, v, &g_rep);
        if (td_eq(v->cmd, "bye") && g_rep.ok) s->close_after = 1;
    }
    queue_reply(s, v->seq, &g_rep);
}

int td_session_input(TdSession *s, const uint8_t *data, int n)
{
    int off = 0;
    if (!s || n <= 0 || !data) return 0;
    if (td_session_sending(s)) return 0;
    while (off < n) {
        int used = 0;
        int rc = td1_parser_feed(&s->parser, data + off, n - off, &used, &g_view);
        if (used < 0) used = 0;
        if (used > n - off) used = n - off;
        off += used;
        if (rc > 0) {
            handle_view(s, &g_view);
            break;
        }
        if (rc < 0) {
            td_reply_err(&g_rep, s->parser.err ? s->parser.err : TD1_ERR_SYNTAX, "syntax");
            queue_reply(s, 0, &g_rep);
            td1_parser_init(&s->parser, s->parse_body, s->parse_cap);
            if (used == 0) {
                /* Stuck error with nothing consumed: drop one byte. */
                if (off < n) off++;
            }
            break;
        }
        if (used == 0) break;
    }
    return off;
}

int td_session_peek(const TdSession *s, const uint8_t **ptr, int *len)
{
    if (!s || !ptr || !len) return 0;
    if (s->hdr_off < s->hdr_len) {
        *ptr = s->hdr + s->hdr_off;
        *len = s->hdr_len - s->hdr_off;
        return 1;
    }
    if (s->body && s->body_off < s->body_len) {
        *ptr = s->body + s->body_off;
        *len = s->body_len - s->body_off;
        return 1;
    }
    if (s->send_dot && s->dot_off < 2) {
        *ptr = s->dotb + s->dot_off;
        *len = 2 - s->dot_off;
        return 1;
    }
    return 0;
}

int td_session_sending(const TdSession *s)
{
    const uint8_t *p;
    int n;
    return td_session_peek(s, &p, &n);
}

void td_session_advance(TdSession *s, int n)
{
    if (!s || n <= 0) return;
    if (s->hdr_off < s->hdr_len) {
        int left = s->hdr_len - s->hdr_off;
        if (n < left) {
            s->hdr_off += n;
            return;
        }
        n -= left;
        s->hdr_off = s->hdr_len;
    }
    if (s->body_off < s->body_len) {
        int left = s->body_len - s->body_off;
        if (n < left) {
            s->body_off += n;
            return;
        }
        n -= left;
        s->body_off = s->body_len;
    }
    if (s->send_dot && s->dot_off < 2) {
        int left = 2 - s->dot_off;
        if (n < left) s->dot_off += n;
        else s->dot_off = 2;
    }
}
