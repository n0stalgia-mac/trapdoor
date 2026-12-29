/* TD1 session. No Toolbox calls: the app shell and a future INIT share it. */
#ifndef TRAPDOOR_TD_SESSION_H
#define TRAPDOOR_TD_SESSION_H

#include "nillib/td1.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    TD_PHASE_HELLO = 0,
    TD_PHASE_READY = 1
};

typedef struct TdReply {
    int ok;
    int code;
    char text[TD1_TEXT_LEN];
    int nkeys;
    char keys[TD1_MAX_KEYS][TD1_KEY_LEN];
    char vals[TD1_MAX_KEYS][TD1_VAL_LEN];
    const uint8_t *body;
    int body_len;
} TdReply;

typedef struct TdSession TdSession;

/* 0 = reply filled. body_len < 0 means no raw body. */
typedef int (*TdDispatchFn)(void *ctx, const Td1View *req, TdReply *rep);

/* Fills the HELLO capability keys. */
typedef void (*TdHelloFn)(void *ctx, TdReply *rep);

struct TdSession {
    Td1Parser parser;
    uint8_t *parse_body;
    int parse_cap;
    char token[64];
    int phase;
    int close_after;
    int drop_silent;
    TdDispatchFn dispatch;
    TdHelloFn hello;
    void *ctx;
    uint8_t hdr[TD1_MAX_HEADER];
    int hdr_len;
    int hdr_off;
    const uint8_t *body;
    int body_len;
    int body_off;
    int send_dot;
    int dot_off;
    uint8_t dotb[2];
    char last_cmd[TD1_CMD_LEN];
};

void td_reply_ok(TdReply *r, const char *text);
void td_reply_err(TdReply *r, int code, const char *text);
int td_reply_key(TdReply *r, const char *key, const char *val);

const char *td_view_key(const Td1View *v, const char *key);
int td_eq(const char *a, const char *b);

void td_session_init(TdSession *s, uint8_t *parse_body, int parse_cap,
                     const char *token, TdDispatchFn dispatch, TdHelloFn hello,
                     void *ctx);
void td_session_reset(TdSession *s);

/* Bytes of data consumed. At most one reply is queued. */
int td_session_input(TdSession *s, const uint8_t *data, int n);

int td_session_sending(const TdSession *s);
/* Next unsent slice. 0 when idle. */
int td_session_peek(const TdSession *s, const uint8_t **ptr, int *len);
void td_session_advance(TdSession *s, int n);

const char *td_session_last_cmd(const TdSession *s);
void td_copy(char *dst, int cap, const char *src);
void td_fmt_i(int v, char *dst, int cap);

#ifdef __cplusplus
}
#endif

#endif
