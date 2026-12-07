/*
 * wssk.h - Minimal single-header C99 WebSocket + HTTP/1.1 + Raw TCP server
 *
 * Extracted from sk3 (skred) into a standalone, zero-dependency library.
 * Single listening port auto-detects:
 *   1. RFC 6455 WebSocket (pure-C SHA-1 + Base64 handshake, text/binary/ping/pong/close)
 *   2. Minimal HTTP/1.1 (GET, POST, PUT, DELETE, HEAD, OPTIONS CORS, Keep-Alive)
 *   3. Raw line-based TCP (optional fallback)
 *
 * USAGE
 *     #define WSSK_IMPLEMENTATION
 *     #include "wssk.h"
 *
 * MIT License - Copyright (c) 2026 octetta (Joseph E. Stewart)
 */
#ifndef WSSK_H
#define WSSK_H

#define WSSK_VERSION "0.1.1"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WSSK_MAX_CLIENTS
#define WSSK_MAX_CLIENTS 64
#endif

#ifndef WSSK_RX_BUF_SIZE
#define WSSK_RX_BUF_SIZE 32768
#endif

#ifndef WSSK_TX_BUF_SIZE
#define WSSK_TX_BUF_SIZE 65536
#endif

typedef enum {
    WSSK_PROTO_DETECT = 0,
    WSSK_PROTO_RAW_TCP,
    WSSK_PROTO_HTTP,
    WSSK_PROTO_WEBSOCKET,
    WSSK_PROTO_CLOSED
} wssk_proto_t;

typedef enum {
    WSSK_WS_CONT   = 0x0,
    WSSK_WS_TEXT   = 0x1,
    WSSK_WS_BINARY = 0x2,
    WSSK_WS_CLOSE  = 0x8,
    WSSK_WS_PING   = 0x9,
    WSSK_WS_PONG   = 0xA
} wssk_ws_opcode_t;

typedef struct wssk_conn   wssk_conn_t;
typedef struct wssk_server wssk_server_t;

typedef struct {
    int      port;
    int      running;
    int      active_connections;
    int      raw_clients;
    int      http_clients;
    int      ws_clients;
    uint64_t total_requests;
    uint64_t errors;
} wssk_metrics_t;

typedef struct {
    void (*on_open)(wssk_conn_t *c, wssk_proto_t proto, void *srv_ud);
    void (*on_http)(wssk_conn_t *c, const char *method, const char *path,
                    const char *headers, const char *body, int body_len, void *srv_ud);
    void (*on_ws)(wssk_conn_t *c, uint8_t opcode, const uint8_t *data, size_t len, void *srv_ud);
    void (*on_raw)(wssk_conn_t *c, const char *line, int len, void *srv_ud);
    void (*on_close)(wssk_conn_t *c, void *srv_ud);
    void *user_data;
    const char *server_name;  /* Optional HTTP Server header (default "wssk") */
    int disable_raw_tcp;      /* Non-zero to reject non-HTTP raw TCP connections */
    int bind_loopback_only;   /* Non-zero to bind 127.0.0.1 instead of 0.0.0.0 */
} wssk_config_t;

int  wssk_start(wssk_server_t *srv, int port, const wssk_config_t *cfg);
int  wssk_start_async(wssk_server_t *srv, int port, const wssk_config_t *cfg);
void wssk_stop(wssk_server_t *srv);
int  wssk_poll(wssk_server_t *srv, int timeout_ms);
int  wssk_port(const wssk_server_t *srv);
void wssk_metrics(const wssk_server_t *srv, wssk_metrics_t *out);

void  wssk_conn_set_user_data(wssk_conn_t *c, void *ud);
void *wssk_conn_user_data(const wssk_conn_t *c);
wssk_proto_t wssk_conn_proto(const wssk_conn_t *c);

void wssk_ws_send(wssk_conn_t *c, uint8_t opcode, const void *payload, int len);
void wssk_http_reply(wssk_conn_t *c, int status_code, const char *status_text,
                     const char *content_type, const void *body, int body_len);
void wssk_http_reply_cors_preflight(wssk_conn_t *c);
void wssk_raw_send(wssk_conn_t *c, const void *data, int len);
void wssk_close(wssk_conn_t *c);

const char *wssk_find_header(const char *headers, const char *name);

#ifdef __cplusplus
}
#endif

/* =========================================================================
 * Internal / Struct definitions (kept in header so wssk_server_t can be static)
 * ========================================================================= */
#ifndef _WIN32
#include <netinet/in.h>
#include <pthread.h>
typedef int wssk_socket_t;
#define WSSK_INVALID_SOCKET (-1)
#else
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET wssk_socket_t;
#define WSSK_INVALID_SOCKET INVALID_SOCKET
#endif

typedef enum {
    WSSK_HTTP_READING_HEADERS = 0,
    WSSK_HTTP_READING_BODY,
    WSSK_HTTP_SENDING_RESPONSE
} wssk_http_state_t;

struct wssk_conn {
    wssk_server_t    *srv;
    wssk_socket_t     sock;
    struct sockaddr_in addr;
    int               in_use;
    wssk_proto_t      proto;
    wssk_http_state_t http_state;
    char              rx_buf[WSSK_RX_BUF_SIZE];
    int               rx_len;
    char              tx_buf[WSSK_TX_BUF_SIZE];
    int               tx_len;
    int               tx_sent;
    int               content_length;
    int               body_offset;
    int               keep_alive;
    char              method[16];
    char              path[256];
    void             *user_data;
};

struct wssk_server {
    wssk_socket_t  listen_sock;
    int            port;
    volatile int   running;
    volatile int   thread_active;
    wssk_config_t  cfg;
    wssk_conn_t    clients[WSSK_MAX_CLIENTS];
    uint64_t       total_requests;
    uint64_t       errors;
#ifndef _WIN32
    pthread_t      thread;
#else
    HANDLE         thread;
#endif
};

#endif /* WSSK_H */

/* ========================================================================= */
#ifdef WSSK_IMPLEMENTATION
#ifndef WSSK_IMPLEMENTATION_DONE
#define WSSK_IMPLEMENTATION_DONE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#define WSSK_CLOSE_SOCK close
#else
typedef int socklen_t;
#define WSSK_CLOSE_SOCK closesocket
#ifndef strncasecmp
#define strncasecmp _strnicmp
#endif
#endif

#define WSSK__WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

/* ---- Pure-C SHA-1 (RFC 3174) ---- */
typedef struct {
    uint32_t state[5];
    uint32_t count[2];
    uint8_t  buffer[64];
} wssk__sha1_t;

static inline uint32_t wssk__rol(uint32_t v, uint32_t b) { return (v << b) | (v >> (32 - b)); }

static void wssk__sha1_xfrm(uint32_t st[5], const uint8_t buf[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)buf[i * 4] << 24) | ((uint32_t)buf[i * 4 + 1] << 16) |
               ((uint32_t)buf[i * 4 + 2] << 8) | (uint32_t)buf[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++) {
        w[i] = wssk__rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & c) | ((~b) & d);           k = 0x5A827999u; }
        else if (i < 40) { f = b ^ c ^ d;                      k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d);    k = 0x8F1BBCDCu; }
        else             { f = b ^ c ^ d;                      k = 0xCA62C1D6u; }
        uint32_t t = wssk__rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = wssk__rol(b, 30); b = a; a = t;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d; st[4] += e;
}

static void wssk__sha1_init(wssk__sha1_t *ctx) {
    ctx->state[0] = 0x67452301u; ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu; ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->count[0] = ctx->count[1] = 0;
}

static void wssk__sha1_update(wssk__sha1_t *ctx, const uint8_t *data, size_t len) {
    size_t i = 0, j = (ctx->count[0] >> 3) & 63;
    if ((ctx->count[0] += (uint32_t)(len << 3)) < (uint32_t)(len << 3)) ctx->count[1]++;
    ctx->count[1] += (uint32_t)(len >> 29);
    if ((j + len) > 63) {
        memcpy(&ctx->buffer[j], data, (i = 64 - j));
        wssk__sha1_xfrm(ctx->state, ctx->buffer);
        for (; i + 63 < len; i += 64) wssk__sha1_xfrm(ctx->state, &data[i]);
        j = 0;
    }
    memcpy(&ctx->buffer[j], &data[i], len - i);
}

static void wssk__sha1_final(wssk__sha1_t *ctx, uint8_t digest[20]) {
    uint8_t fc[8];
    for (int i = 0; i < 8; i++) fc[i] = (uint8_t)((ctx->count[(i >= 4 ? 0 : 1)] >> ((3 - (i & 3)) * 8)) & 0xFF);
    uint8_t c = 0x80, z = 0x00;
    wssk__sha1_update(ctx, &c, 1);
    while ((ctx->count[0] & 504) != 448) wssk__sha1_update(ctx, &z, 1);
    wssk__sha1_update(ctx, fc, 8);
    for (int i = 0; i < 20; i++) digest[i] = (uint8_t)((ctx->state[i >> 2] >> ((3 - (i & 3)) * 8)) & 0xFF);
}

static int wssk__b64_encode(const uint8_t *in, int in_len, char *out, int out_max) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int out_len = 4 * ((in_len + 2) / 3);
    if (out_max < out_len + 1) return -1;
    int o = 0;
    for (int i = 0; i < in_len; i += 3) {
        int rem = in_len - i;
        uint32_t a = in[i], b = rem > 1 ? in[i + 1] : 0, c = rem > 2 ? in[i + 2] : 0;
        uint32_t tri = (a << 16) | (b << 8) | c;
        out[o++] = tab[(tri >> 18) & 0x3F];
        out[o++] = tab[(tri >> 12) & 0x3F];
        out[o++] = (rem > 1) ? tab[(tri >> 6) & 0x3F] : '=';
        out[o++] = (rem > 2) ? tab[tri & 0x3F] : '=';
    }
    out[o] = '\0';
    return o;
}

static int wssk__set_nonblocking(wssk_socket_t sock) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(sock, FIONBIO, &mode);
#else
    int flags = fcntl(sock, F_GETFL, 0);
    return (flags < 0) ? -1 : fcntl(sock, F_SETFL, flags | O_NONBLOCK);
#endif
}

static int wssk__strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || ca == 0) return (int)ca - (int)cb;
    }
    return 0;
}

const char *wssk_find_header(const char *headers, const char *name) {
    if (!headers || !name) return NULL;
    size_t nlen = strlen(name);
    const char *p = headers;
    while (*p) {
        if (wssk__strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *val = p + nlen + 1;
            while (*val == ' ' || *val == '\t') val++;
            return val;
        }
        p = strstr(p, "\r\n");
        if (!p) break;
        p += 2;
    }
    return NULL;
}

static int wssk__str_contains_case(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    size_t nlen = strlen(needle);
    while (*hay) {
        if (wssk__strncasecmp(hay, needle, nlen) == 0) return 1;
        hay++;
    }
    return 0;
}

static void wssk__queue_tx(wssk_conn_t *c, const void *data, int len) {
    if (!c || c->sock == WSSK_INVALID_SOCKET || len <= 0) return;
    if (c->tx_sent > 0) {
        int unsent = c->tx_len - c->tx_sent;
        if (unsent > 0) memmove(c->tx_buf, c->tx_buf + c->tx_sent, (size_t)unsent);
        c->tx_len = unsent;
        c->tx_sent = 0;
    }
    if (c->tx_len == 0) {
        int n = (int)send(c->sock, (const char *)data, (size_t)len, 0);
        if (n == len) return;
        if (n > 0) {
            int rem = len - n;
            if (rem <= (int)sizeof(c->tx_buf)) {
                memcpy(c->tx_buf, (const char *)data + n, (size_t)rem);
                c->tx_len = rem;
            }
            return;
        }
    }
    if (c->tx_len + len <= (int)sizeof(c->tx_buf)) {
        memcpy(c->tx_buf + c->tx_len, data, (size_t)len);
        c->tx_len += len;
    }
}

void wssk_conn_set_user_data(wssk_conn_t *c, void *ud) { if (c) c->user_data = ud; }
void *wssk_conn_user_data(const wssk_conn_t *c) { return c ? c->user_data : NULL; }
wssk_proto_t wssk_conn_proto(const wssk_conn_t *c) { return c ? c->proto : WSSK_PROTO_CLOSED; }

void wssk_close(wssk_conn_t *c) {
    if (!c || !c->in_use) return;
    wssk_server_t *srv = c->srv;
    if (srv && srv->cfg.on_close) srv->cfg.on_close(c, srv->cfg.user_data);
    if (c->sock != WSSK_INVALID_SOCKET) {
        WSSK_CLOSE_SOCK(c->sock);
        c->sock = WSSK_INVALID_SOCKET;
    }
    c->in_use = 0;
    c->proto = WSSK_PROTO_CLOSED;
}

void wssk_raw_send(wssk_conn_t *c, const void *data, int len) {
    wssk__queue_tx(c, data, len);
}

void wssk_ws_send(wssk_conn_t *c, uint8_t opcode, const void *payload, int len) {
    if (!c || c->sock == WSSK_INVALID_SOCKET) return;
    if (len < 0) len = 0;
    uint8_t hdr[10];
    int hdr_len;
    hdr[0] = (uint8_t)(0x80u | (opcode & 0x0Fu));
    if (len < 126) {
        hdr[1] = (uint8_t)len;
        hdr_len = 2;
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = (uint8_t)((len >> 8) & 0xFF);
        hdr[3] = (uint8_t)(len & 0xFF);
        hdr_len = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; i++) hdr[2 + i] = (uint8_t)(((uint64_t)len >> ((7 - i) * 8)) & 0xFF);
        hdr_len = 10;
    }
    if (len <= 4096) {
        uint8_t tmp[4106];
        memcpy(tmp, hdr, (size_t)hdr_len);
        if (len > 0 && payload) memcpy(tmp + hdr_len, payload, (size_t)len);
        wssk__queue_tx(c, tmp, hdr_len + len);
    } else {
        wssk__queue_tx(c, hdr, hdr_len);
        if (len > 0 && payload) wssk__queue_tx(c, payload, len);
    }
}

void wssk_http_reply(wssk_conn_t *c, int status_code, const char *status_text,
                     const char *content_type, const void *body, int body_len) {
    if (!c || !c->in_use) return;
    if (body_len < 0) body_len = 0;
    const char *srv_name = (c->srv && c->srv->cfg.server_name) ? c->srv->cfg.server_name : "wssk";
    const char *ctype = content_type ? content_type : "text/plain; charset=utf-8";
    const char *stext = status_text ? status_text : "OK";
    int hlen = snprintf(c->tx_buf, sizeof(c->tx_buf),
        "HTTP/1.1 %d %s\r\n"
        "Server: %s\r\n"
        "Content-Type: %s\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type, Authorization, X-Requested-With\r\n"
        "Access-Control-Allow-Private-Network: true\r\n"
        "Connection: %s\r\n"
        "Content-Length: %d\r\n\r\n",
        status_code, stext, srv_name, ctype,
        c->keep_alive ? "keep-alive" : "close", body_len);
    if (hlen < 0) hlen = 0;
    if (hlen > (int)sizeof(c->tx_buf)) hlen = (int)sizeof(c->tx_buf);
    int copy_len = body_len;
    if (hlen + copy_len > (int)sizeof(c->tx_buf)) copy_len = (int)sizeof(c->tx_buf) - hlen;
    if (copy_len > 0 && body) memcpy(c->tx_buf + hlen, body, (size_t)copy_len);
    c->tx_len = hlen + copy_len;
    c->tx_sent = 0;
    c->http_state = WSSK_HTTP_SENDING_RESPONSE;
}

void wssk_http_reply_cors_preflight(wssk_conn_t *c) {
    if (!c || !c->in_use) return;
    const char *srv_name = (c->srv && c->srv->cfg.server_name) ? c->srv->cfg.server_name : "wssk";
    c->tx_len = snprintf(c->tx_buf, sizeof(c->tx_buf),
        "HTTP/1.1 204 No Content\r\n"
        "Server: %s\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Content-Type, Authorization, X-Requested-With\r\n"
        "Access-Control-Allow-Private-Network: true\r\n"
        "Access-Control-Max-Age: 86400\r\n"
        "Connection: %s\r\n"
        "Content-Length: 0\r\n\r\n",
        srv_name, c->keep_alive ? "keep-alive" : "close");
    c->tx_sent = 0;
    c->http_state = WSSK_HTTP_SENDING_RESPONSE;
}

static void wssk__read_ws(wssk_conn_t *c) {
    while (c->in_use && c->rx_len >= 2) {
        uint8_t *data = (uint8_t *)c->rx_buf;
        uint8_t opcode = data[0] & 0x0Fu;
        int masked = (data[1] & 0x80u) != 0;
        uint64_t plen = data[1] & 0x7Fu;
        int hlen = 2;
        if (plen == 126) {
            if (c->rx_len < 4) return;
            plen = ((uint64_t)data[2] << 8) | (uint64_t)data[3];
            hlen = 4;
        } else if (plen == 127) {
            if (c->rx_len < 10) return;
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | (uint64_t)data[2 + i];
            hlen = 10;
        }
        if (plen > (uint64_t)(sizeof(c->rx_buf) - 64)) {
            if (c->srv) c->srv->errors++;
            wssk_ws_send(c, WSSK_WS_CLOSE, NULL, 0);
            wssk_close(c);
            return;
        }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (c->rx_len < hlen + 4) return;
            memcpy(mask, data + hlen, 4);
            hlen += 4;
        }
        if ((uint64_t)c->rx_len < (uint64_t)hlen + plen) return;
        uint8_t *payload = data + hlen;
        if (masked) {
            for (uint64_t i = 0; i < plen; i++) payload[i] ^= mask[i & 3];
        }
        if (opcode == WSSK_WS_CLOSE) {
            wssk_ws_send(c, WSSK_WS_CLOSE, payload, (int)plen);
            wssk_close(c);
            return;
        } else if (opcode == WSSK_WS_PING) {
            wssk_ws_send(c, WSSK_WS_PONG, payload, (int)plen);
        } else if (opcode != WSSK_WS_PONG) {
            if (c->srv) c->srv->total_requests++;
            if (c->srv && c->srv->cfg.on_ws) {
                c->srv->cfg.on_ws(c, opcode, payload, (size_t)plen, c->srv->cfg.user_data);
            }
        }
        int total = hlen + (int)plen;
        int rem = c->rx_len - total;
        if (rem > 0) memmove(c->rx_buf, c->rx_buf + total, (size_t)rem);
        c->rx_len = rem;
        c->rx_buf[c->rx_len] = '\0';
    }
}

static int wssk__is_ws_upgrade(const char *headers, char *key_out, int key_max) {
    const char *upg = wssk_find_header(headers, "Upgrade");
    if (!upg || !wssk__str_contains_case(upg, "websocket")) return 0;
    const char *key = wssk_find_header(headers, "Sec-WebSocket-Key");
    if (!key) return 0;
    int i = 0;
    while (key[i] && key[i] != '\r' && key[i] != '\n' && key[i] != ' ' && i < key_max - 1) {
        key_out[i] = key[i];
        i++;
    }
    key_out[i] = '\0';
    return i > 0;
}

static void wssk__read_http(wssk_conn_t *c) {
    if (c->http_state == WSSK_HTTP_READING_HEADERS) {
        char *hdr_end = strstr(c->rx_buf, "\r\n\r\n");
        int delim_len = 4;
        if (!hdr_end) { hdr_end = strstr(c->rx_buf, "\n\n"); delim_len = 2; }
        if (!hdr_end) return;
        c->body_offset = (int)(hdr_end - c->rx_buf) + delim_len;
        *hdr_end = '\0';

        char ws_key[64];
        if (wssk__is_ws_upgrade(c->rx_buf, ws_key, sizeof(ws_key))) {
            char combined[128], accept[64];
            snprintf(combined, sizeof(combined), "%s%s", ws_key, WSSK__WS_GUID);
            wssk__sha1_t sha;
            uint8_t digest[20];
            wssk__sha1_init(&sha);
            wssk__sha1_update(&sha, (const uint8_t *)combined, strlen(combined));
            wssk__sha1_final(&sha, digest);
            wssk__b64_encode(digest, 20, accept, sizeof(accept));
            c->tx_len = snprintf(c->tx_buf, sizeof(c->tx_buf),
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
            c->tx_sent = 0;
            c->proto = WSSK_PROTO_WEBSOCKET;
            if (c->srv && c->srv->cfg.on_open) c->srv->cfg.on_open(c, WSSK_PROTO_WEBSOCKET, c->srv->cfg.user_data);
            int rem = c->rx_len - c->body_offset;
            if (rem > 0) {
                memmove(c->rx_buf, c->rx_buf + c->body_offset, (size_t)rem);
                c->rx_len = rem;
                c->rx_buf[c->rx_len] = '\0';
                wssk__read_ws(c);
            } else {
                c->rx_len = 0;
            }
            return;
        }

        const char *conn_val = wssk_find_header(c->rx_buf, "Connection");
        c->keep_alive = conn_val ? (wssk__strncasecmp(conn_val, "close", 5) != 0) : 1;
        const char *cl_val = wssk_find_header(c->rx_buf, "Content-Length");
        c->content_length = cl_val ? atoi(cl_val) : 0;
        if (c->content_length < 0) c->content_length = 0;

        c->method[0] = '\0';
        const char *sp1 = strchr(c->rx_buf, ' ');
        if (sp1) {
            int mlen = (int)(sp1 - c->rx_buf);
            if (mlen > 0 && mlen < (int)sizeof(c->method)) {
                memcpy(c->method, c->rx_buf, (size_t)mlen);
                c->method[mlen] = '\0';
            }
            sp1++;
            const char *sp2 = strchr(sp1, ' ');
            if (sp2 && (sp2 - sp1) < (int)sizeof(c->path)) {
                memcpy(c->path, sp1, (size_t)(sp2 - sp1));
                c->path[sp2 - sp1] = '\0';
            }
        }
        if (strcmp(c->method, "OPTIONS") == 0) {
            wssk_http_reply_cors_preflight(c);
            int rem = c->rx_len - c->body_offset;
            if (rem > 0) memmove(c->rx_buf, c->rx_buf + c->body_offset, (size_t)rem);
            c->rx_len = rem > 0 ? rem : 0;
            return;
        }
        c->http_state = WSSK_HTTP_READING_BODY;
    }

    if (c->http_state == WSSK_HTTP_READING_BODY) {
        int avail = c->rx_len - c->body_offset;
        if (avail >= c->content_length) {
            const char *body = c->rx_buf + c->body_offset;
            if (c->srv) c->srv->total_requests++;
            if (c->srv && c->srv->cfg.on_http) {
                c->srv->cfg.on_http(c, c->method, c->path, c->rx_buf, body, c->content_length, c->srv->cfg.user_data);
            } else {
                wssk_http_reply(c, 200, "OK", "text/plain; charset=utf-8", "OK\n", 3);
            }
            int consumed = c->body_offset + c->content_length;
            int rem = c->rx_len - consumed;
            if (rem > 0) {
                memmove(c->rx_buf, c->rx_buf + consumed, (size_t)rem);
                c->rx_len = rem;
                c->rx_buf[c->rx_len] = '\0';
            } else {
                c->rx_len = 0;
            }
        }
    }
}

static void wssk__read_raw(wssk_conn_t *c) {
    char *start = c->rx_buf;
    char *nl;
    while (c->in_use && (nl = strchr(start, '\n')) != NULL) {
        int len = (int)(nl - start);
        if (len > 0 && start[len - 1] == '\r') len--;
        start[len] = '\0';
        if (c->srv && c->srv->cfg.on_raw) c->srv->cfg.on_raw(c, start, len, c->srv->cfg.user_data);
        start = nl + 1;
    }
    int rem = (int)((c->rx_buf + c->rx_len) - start);
    if (rem > 0 && start != c->rx_buf) memmove(c->rx_buf, start, (size_t)rem);
    c->rx_len = rem > 0 ? rem : 0;
    c->rx_buf[c->rx_len] = '\0';
}

static void wssk__client_read(wssk_conn_t *c) {
    int space = (int)sizeof(c->rx_buf) - 1 - c->rx_len;
    if (space <= 0) {
        if (c->srv) c->srv->errors++;
        wssk_close(c);
        return;
    }
    int n = (int)recv(c->sock, c->rx_buf + c->rx_len, (size_t)space, 0);
    if (n == 0) { wssk_close(c); return; }
    if (n < 0) {
#ifdef _WIN32
        if (WSAGetLastError() == WSAEWOULDBLOCK) return;
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
#endif
        wssk_close(c);
        return;
    }
    c->rx_len += n;
    c->rx_buf[c->rx_len] = '\0';

    if (c->proto == WSSK_PROTO_DETECT) {
        const char *p = c->rx_buf;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (strncmp(p, "GET ", 4) == 0 || strncmp(p, "POST ", 5) == 0 ||
            strncmp(p, "OPTIONS ", 8) == 0 || strncmp(p, "HEAD ", 5) == 0 ||
            strncmp(p, "PUT ", 4) == 0 || strncmp(p, "DELETE ", 7) == 0) {
            c->proto = WSSK_PROTO_HTTP;
            c->http_state = WSSK_HTTP_READING_HEADERS;
            wssk__read_http(c);
            return;
        } else if (strchr(c->rx_buf, '\n') != NULL || c->rx_len >= 8) {
            if (c->srv && c->srv->cfg.disable_raw_tcp) { wssk_close(c); return; }
            c->proto = WSSK_PROTO_RAW_TCP;
            if (c->srv && c->srv->cfg.on_open) c->srv->cfg.on_open(c, WSSK_PROTO_RAW_TCP, c->srv->cfg.user_data);
            wssk__read_raw(c);
            return;
        }
        return;
    }
    if (c->proto == WSSK_PROTO_RAW_TCP) wssk__read_raw(c);
    else if (c->proto == WSSK_PROTO_HTTP) wssk__read_http(c);
    else if (c->proto == WSSK_PROTO_WEBSOCKET) wssk__read_ws(c);
}

static void wssk__client_write(wssk_conn_t *c) {
    int rem = c->tx_len - c->tx_sent;
    if (rem <= 0) {
        c->tx_len = c->tx_sent = 0;
        if (c->proto == WSSK_PROTO_HTTP && c->http_state == WSSK_HTTP_SENDING_RESPONSE) {
            if (c->keep_alive) {
                c->http_state = WSSK_HTTP_READING_HEADERS;
                c->content_length = c->body_offset = 0;
                if (c->rx_len > 0) wssk__read_http(c);
            } else {
                wssk_close(c);
            }
        }
        return;
    }
    int n = (int)send(c->sock, c->tx_buf + c->tx_sent, (size_t)rem, 0);
    if (n < 0) {
#ifdef _WIN32
        if (WSAGetLastError() == WSAEWOULDBLOCK) return;
#else
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
#endif
        wssk_close(c);
        return;
    }
    c->tx_sent += n;
    if (c->tx_sent >= c->tx_len) {
        c->tx_len = c->tx_sent = 0;
        if (c->proto == WSSK_PROTO_HTTP && c->http_state == WSSK_HTTP_SENDING_RESPONSE) {
            if (c->keep_alive) {
                c->http_state = WSSK_HTTP_READING_HEADERS;
                c->content_length = c->body_offset = 0;
                if (c->rx_len > 0) wssk__read_http(c);
            } else {
                wssk_close(c);
            }
        }
    }
}

int wssk_poll(wssk_server_t *srv, int timeout_ms) {
    if (!srv || srv->listen_sock == WSSK_INVALID_SOCKET) return 0;
    fd_set rfds, wfds;
    FD_ZERO(&rfds);
    FD_ZERO(&wfds);
    FD_SET(srv->listen_sock, &rfds);
    wssk_socket_t max_fd = srv->listen_sock;

    for (int i = 0; i < WSSK_MAX_CLIENTS; i++) {
        wssk_conn_t *c = &srv->clients[i];
        if (!c->in_use || c->sock == WSSK_INVALID_SOCKET) continue;
        if (c->proto != WSSK_PROTO_HTTP || c->http_state != WSSK_HTTP_SENDING_RESPONSE) {
            FD_SET(c->sock, &rfds);
        }
        if (c->tx_len > c->tx_sent) FD_SET(c->sock, &wfds);
        if (c->sock > max_fd) max_fd = c->sock;
    }

    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = select((int)(max_fd + 1), &rfds, &wfds, NULL, &tv);
    if (r <= 0) return r;

    if (FD_ISSET(srv->listen_sock, &rfds)) {
        struct sockaddr_in ca;
        socklen_t calen = sizeof(ca);
        wssk_socket_t cs = accept(srv->listen_sock, (struct sockaddr *)&ca, &calen);
        if (cs != WSSK_INVALID_SOCKET) {
            wssk__set_nonblocking(cs);
            int nodelay = 1;
            setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
            int slot = -1;
            for (int i = 0; i < WSSK_MAX_CLIENTS; i++) {
                if (!srv->clients[i].in_use) { slot = i; break; }
            }
            if (slot >= 0) {
                wssk_conn_t *c = &srv->clients[slot];
                memset(c, 0, sizeof(*c));
                c->srv = srv;
                c->sock = cs;
                c->addr = ca;
                c->in_use = 1;
                c->proto = WSSK_PROTO_DETECT;
                c->http_state = WSSK_HTTP_READING_HEADERS;
                c->keep_alive = 1;
            } else {
                const char *busy = "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\n\r\n";
                send(cs, busy, strlen(busy), 0);
                WSSK_CLOSE_SOCK(cs);
            }
        }
    }

    for (int i = 0; i < WSSK_MAX_CLIENTS; i++) {
        wssk_conn_t *c = &srv->clients[i];
        if (!c->in_use) continue;
        if (FD_ISSET(c->sock, &rfds)) wssk__client_read(c);
        if (c->in_use && FD_ISSET(c->sock, &wfds)) wssk__client_write(c);
    }
    return r;
}

#ifndef _WIN32
static void *wssk__thread(void *arg) {
    wssk_server_t *srv = (wssk_server_t *)arg;
    srv->thread_active = 1;
    while (srv->running) wssk_poll(srv, 20);
    srv->thread_active = 0;
    return NULL;
}
#else
static DWORD WINAPI wssk__thread(LPVOID arg) {
    wssk_server_t *srv = (wssk_server_t *)arg;
    srv->thread_active = 1;
    while (srv->running) wssk_poll(srv, 20);
    srv->thread_active = 0;
    return 0;
}
#endif

int wssk_start(wssk_server_t *srv, int port, const wssk_config_t *cfg) {
    if (!srv || port <= 0) return -1;
    memset(srv, 0, sizeof(*srv));
    srv->listen_sock = WSSK_INVALID_SOCKET;
    if (cfg) srv->cfg = *cfg;

#ifdef _WIN32
    static int wsa_init = 0;
    if (!wsa_init) { WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa); wsa_init = 1; }
#endif

    wssk_socket_t ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls == WSSK_INVALID_SOCKET) return -1;
    int opt = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
    wssk__set_nonblocking(ls);

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(srv->cfg.bind_loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
    sin.sin_port = htons((uint16_t)port);
    if (bind(ls, (struct sockaddr *)&sin, sizeof(sin)) < 0 || listen(ls, 32) < 0) {
        WSSK_CLOSE_SOCK(ls);
        return -1;
    }
    srv->listen_sock = ls;
    srv->port = port;
    srv->running = 1;
    return port;
}

int wssk_start_async(wssk_server_t *srv, int port, const wssk_config_t *cfg) {
    if (wssk_start(srv, port, cfg) < 0) return -1;
#ifndef _WIN32
    if (pthread_create(&srv->thread, NULL, wssk__thread, srv) != 0) { wssk_stop(srv); return -1; }
#else
    srv->thread = CreateThread(NULL, 0, wssk__thread, srv, 0, NULL);
    if (!srv->thread) { wssk_stop(srv); return -1; }
#endif
    return port;
}

void wssk_stop(wssk_server_t *srv) {
    if (!srv) return;
    srv->running = 0;
#ifndef _WIN32
    if (srv->thread_active) pthread_join(srv->thread, NULL);
#else
    if (srv->thread) { WaitForSingleObject(srv->thread, 2000); CloseHandle(srv->thread); srv->thread = NULL; }
#endif
    for (int i = 0; i < WSSK_MAX_CLIENTS; i++) {
        if (srv->clients[i].in_use) wssk_close(&srv->clients[i]);
    }
    if (srv->listen_sock != WSSK_INVALID_SOCKET) {
        WSSK_CLOSE_SOCK(srv->listen_sock);
        srv->listen_sock = WSSK_INVALID_SOCKET;
    }
    srv->port = 0;
}

int wssk_port(const wssk_server_t *srv) { return (srv && srv->running) ? srv->port : 0; }

void wssk_metrics(const wssk_server_t *srv, wssk_metrics_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!srv) return;
    out->port = srv->port;
    out->running = srv->running;
    out->total_requests = srv->total_requests;
    out->errors = srv->errors;
    for (int i = 0; i < WSSK_MAX_CLIENTS; i++) {
        if (!srv->clients[i].in_use) continue;
        out->active_connections++;
        if (srv->clients[i].proto == WSSK_PROTO_RAW_TCP) out->raw_clients++;
        else if (srv->clients[i].proto == WSSK_PROTO_HTTP) out->http_clients++;
        else if (srv->clients[i].proto == WSSK_PROTO_WEBSOCKET) out->ws_clients++;
    }
}

#endif /* WSSK_IMPLEMENTATION_DONE */
#endif /* WSSK_IMPLEMENTATION */
