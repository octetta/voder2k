/*
 * udpsk.h - Minimal single-header C99 UDP server & peer-slot dispatcher
 *
 * Extracted from sk3 (src/udp.c) into a standalone, zero-dependency library.
 * Cross-platform POSIX + Winsock2, synchronous poll or background thread,
 * plus Knuth-hashed peer slot mapping for stateful per-client UDP protocols.
 *
 * USAGE
 *     #define UDPSK_IMPLEMENTATION
 *     #include "udpsk.h"
 *
 * MIT License - Copyright (c) 2026 octetta (Joseph E. Stewart)
 */
#ifndef UDPSK_H
#define UDPSK_H

#define UDPSK_VERSION "0.1.0"

#include <stddef.h>
#include <stdint.h>

#ifndef UDPSK_MAX_PEERS
#define UDPSK_MAX_PEERS 256
#endif

#ifndef UDPSK_RX_BUF_SIZE
#define UDPSK_RX_BUF_SIZE 4096
#endif

#ifndef _WIN32
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
typedef int udpsk_socket_t;
#define UDPSK_INVALID_SOCKET (-1)
#else
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t;
typedef SOCKET udpsk_socket_t;
#define UDPSK_INVALID_SOCKET INVALID_SOCKET
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct udpsk_server udpsk_server_t;

typedef struct {
    void (*on_datagram)(udpsk_server_t *srv,
                        const struct sockaddr_in *peer, socklen_t peer_len,
                        int peer_slot, const uint8_t *data, int len, void *ud);
    void *user_data;
    int   max_peers;           /* 0 => UDPSK_MAX_PEERS */
    int   bind_loopback_only;  /* non-zero => 127.0.0.1 */
    int   reuse_addr;          /* non-zero => SO_REUSEADDR */
} udpsk_config_t;

typedef struct {
    int      port;
    int      running;
    uint64_t packets;
    uint64_t bytes_rx;
    uint64_t errors;
} udpsk_metrics_t;

struct udpsk_server {
    udpsk_socket_t sock;
    int            port;
    volatile int   running;
    volatile int   thread_active;
    udpsk_config_t cfg;
    uint8_t        rx_buf[UDPSK_RX_BUF_SIZE];
    uint64_t       packets;
    uint64_t       bytes_rx;
    uint64_t       errors;
#ifndef _WIN32
    pthread_t      thread;
#else
    HANDLE         thread;
#endif
};

int  udpsk_start(udpsk_server_t *srv, int port, const udpsk_config_t *cfg);
int  udpsk_start_async(udpsk_server_t *srv, int port, const udpsk_config_t *cfg);
void udpsk_stop(udpsk_server_t *srv);
int  udpsk_poll(udpsk_server_t *srv, int timeout_ms);
int  udpsk_port(const udpsk_server_t *srv);
int  udpsk_sendto(udpsk_server_t *srv, const struct sockaddr_in *peer, socklen_t peer_len,
                  const void *data, int len);
int  udpsk_peer_slot(const struct sockaddr_in *addr, int max_peers);
void udpsk_metrics(const udpsk_server_t *srv, udpsk_metrics_t *out);
int  udpsk_send_once(const char *host, int port, const void *data, int len);

#ifdef __cplusplus
}
#endif
#endif /* UDPSK_H */

/* ========================================================================= */
#ifdef UDPSK_IMPLEMENTATION
#ifndef UDPSK_IMPLEMENTATION_DONE
#define UDPSK_IMPLEMENTATION_DONE

#include <string.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <sys/select.h>
#include <unistd.h>
#define UDPSK__CLOSE close
#else
#define UDPSK__CLOSE closesocket
#endif

static void udpsk__wsa_init(void) {
#ifdef _WIN32
    static int init = 0;
    if (!init) { WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa); init = 1; }
#endif
}

int udpsk_peer_slot(const struct sockaddr_in *addr, int max_peers) {
    if (!addr || max_peers <= 0) return 0;
    uint32_t ip   = (uint32_t)addr->sin_addr.s_addr;
    uint32_t port = (uint32_t)addr->sin_port;
    uint32_t hash = (ip ^ (port << 16) ^ port) * 2654435761u;
    return (int)(hash % (uint32_t)max_peers);
}

int udpsk_start(udpsk_server_t *srv, int port, const udpsk_config_t *cfg) {
    if (!srv || port <= 0) return -1;
    memset(srv, 0, sizeof(*srv));
    srv->sock = UDPSK_INVALID_SOCKET;
    if (cfg) srv->cfg = *cfg;
    if (srv->cfg.max_peers <= 0) srv->cfg.max_peers = UDPSK_MAX_PEERS;

    udpsk__wsa_init();
    udpsk_socket_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == UDPSK_INVALID_SOCKET) return -1;

    if (srv->cfg.reuse_addr) {
        int opt = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
    }

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(srv->cfg.bind_loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
    sin.sin_port = htons((uint16_t)port);
    if (bind(s, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
        UDPSK__CLOSE(s);
        return -1;
    }

    srv->sock = s;
    srv->port = port;
    srv->running = 1;
    return port;
}

int udpsk_poll(udpsk_server_t *srv, int timeout_ms) {
    if (!srv || srv->sock == UDPSK_INVALID_SOCKET) return 0;
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(srv->sock, &rfds);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = select((int)(srv->sock + 1), &rfds, NULL, NULL, &tv);
    if (r <= 0) return r;

    if (FD_ISSET(srv->sock, &rfds)) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int n = (int)recvfrom(srv->sock, (char *)srv->rx_buf, sizeof(srv->rx_buf), 0,
                              (struct sockaddr *)&peer, &plen);
        if (n > 0) {
            srv->packets++;
            srv->bytes_rx += (uint64_t)n;
            if (srv->cfg.on_datagram) {
                int slot = udpsk_peer_slot(&peer, srv->cfg.max_peers);
                srv->cfg.on_datagram(srv, &peer, plen, slot, srv->rx_buf, n, srv->cfg.user_data);
            }
        } else if (n < 0) {
            srv->errors++;
        }
    }
    return r;
}

#ifndef _WIN32
static void *udpsk__thread(void *arg) {
    udpsk_server_t *srv = (udpsk_server_t *)arg;
    srv->thread_active = 1;
    while (srv->running) udpsk_poll(srv, 50);
    srv->thread_active = 0;
    return NULL;
}
#else
static DWORD WINAPI udpsk__thread(LPVOID arg) {
    udpsk_server_t *srv = (udpsk_server_t *)arg;
    srv->thread_active = 1;
    while (srv->running) udpsk_poll(srv, 50);
    srv->thread_active = 0;
    return 0;
}
#endif

int udpsk_start_async(udpsk_server_t *srv, int port, const udpsk_config_t *cfg) {
    if (udpsk_start(srv, port, cfg) < 0) return -1;
#ifndef _WIN32
    if (pthread_create(&srv->thread, NULL, udpsk__thread, srv) != 0) { udpsk_stop(srv); return -1; }
#else
    srv->thread = CreateThread(NULL, 0, udpsk__thread, srv, 0, NULL);
    if (!srv->thread) { udpsk_stop(srv); return -1; }
#endif
    return port;
}

void udpsk_stop(udpsk_server_t *srv) {
    if (!srv) return;
    srv->running = 0;
#ifndef _WIN32
    if (srv->thread_active) pthread_join(srv->thread, NULL);
#else
    if (srv->thread) { WaitForSingleObject(srv->thread, 2000); CloseHandle(srv->thread); srv->thread = NULL; }
#endif
    if (srv->sock != UDPSK_INVALID_SOCKET) {
        UDPSK__CLOSE(srv->sock);
        srv->sock = UDPSK_INVALID_SOCKET;
    }
    srv->port = 0;
}

int udpsk_port(const udpsk_server_t *srv) { return (srv && srv->running) ? srv->port : 0; }

int udpsk_sendto(udpsk_server_t *srv, const struct sockaddr_in *peer, socklen_t peer_len,
                 const void *data, int len) {
    if (!srv || srv->sock == UDPSK_INVALID_SOCKET || !peer || !data || len <= 0) return -1;
    return (int)sendto(srv->sock, (const char *)data, (size_t)len, 0,
                       (const struct sockaddr *)peer, peer_len);
}

void udpsk_metrics(const udpsk_server_t *srv, udpsk_metrics_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!srv) return;
    out->port = srv->port;
    out->running = srv->running;
    out->packets = srv->packets;
    out->bytes_rx = srv->bytes_rx;
    out->errors = srv->errors;
}

int udpsk_send_once(const char *host, int port, const void *data, int len) {
    if (!host || port <= 0 || !data || len <= 0) return -1;
    udpsk__wsa_init();
    udpsk_socket_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == UDPSK_INVALID_SOCKET) return -1;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)port);
    dst.sin_addr.s_addr = inet_addr(host);
    int n = (int)sendto(s, (const char *)data, (size_t)len, 0, (struct sockaddr *)&dst, sizeof(dst));
    UDPSK__CLOSE(s);
    return n;
}

#endif /* UDPSK_IMPLEMENTATION_DONE */
#endif /* UDPSK_IMPLEMENTATION */
