/*
 * vt_emu.c - Local C11 VocalTract SRR UDP Server (vocaltract.h + miniaudio.h)
 *
 * Mirrors bridge/SRR_VocalTract_Server.spin on SRR service ID 0x0051 over UDP
 * (:8889 by default), rendering 20 kHz audio via miniaudio.
 *
 *   cc -O2 -I.. bridge/vt_emu.c -o bridge/vt_emu -lm -lpthread -ldl
 *   ./bridge/vt_emu              # listen on UDP :8889 with audio output
 *   ./bridge/vt_emu --null       # headless (miniaudio null backend)
 */
#define _POSIX_C_SOURCE 200809L
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#define VOCALTRACT_IMPLEMENTATION
#include "vocaltract.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define SRR_MAGIC      0x53525231u /* "SRR1" */
#define SRR_VERSION    1u
#define SRR_MSG_REQ    2u
#define SRR_MSG_REPLY  3u
#define SRR_MSG_PULSE  5u

#define SVC_VOCALTRACT 0x0051u
#define OP_VT_GO       0x0001u
#define OP_VT_CONFIG   0x0002u
#define OP_VT_RESET    0x0004u
#define OP_IDENTIFY    0x0014u

static volatile sig_atomic_t g_running = 1;
static void on_sig(int s) { (void)s; g_running = 0; }

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint16_t crc16_ccitt(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int j = 0; j < 8; j++) {
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static void data_cb(ma_device *d, void *out, const void *in, ma_uint32 n) {
    (void)in;
    vt_render_f32((vt *)d->pUserData, (float *)out, n);
}

static void handle_op(vt *v, uint16_t op, const uint8_t *pl, uint32_t plen) {
    if (op == OP_VT_GO && plen >= 15) {
        vt_tract t;
        memcpy(&t, pl, 13);
        int time_val = (int)rd16(pl + 13);
        if (time_val < 2) time_val = 2;
        vt_try_go(v, &t, time_val);
    } else if (op == OP_VT_CONFIG && plen >= 2) {
        vt_set_attenuation(v, pl[0] & 7);
        vt_set_pace(v, pl[1] < 1 ? 1 : pl[1]);
    } else if (op == OP_VT_RESET) {
        vt_tract z = {0};
        vt_try_go(v, &z, 2);
    }
}

int main(int argc, char **argv) {
    uint16_t port = 8889;
    int null_be = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--null")) null_be = 1;
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = (uint16_t)atoi(argv[++i]);
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    vt engine;
    vt_init(&engine);

    ma_backend bes[] = { ma_backend_null };
    ma_context ctx;
    if (null_be && ma_context_init(bes, 1, NULL, &ctx) != MA_SUCCESS) {
        fprintf(stderr, "vt_emu: ma_context_init failed\n");
        return 1;
    }
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_f32;
    cfg.playback.channels = 1;
    cfg.sampleRate        = VT_SAMPLE_RATE;
    cfg.dataCallback      = data_cb;
    cfg.pUserData         = &engine;
    ma_device dev;
    if (ma_device_init(null_be ? &ctx : NULL, &cfg, &dev) != MA_SUCCESS) {
        fprintf(stderr, "vt_emu: ma_device_init failed\n");
        if (null_be) ma_context_uninit(&ctx);
        return 1;
    }
    if (ma_device_start(&dev) != MA_SUCCESS) {
        fprintf(stderr, "vt_emu: ma_device_start failed\n");
        ma_device_uninit(&dev);
        if (null_be) ma_context_uninit(&ctx);
        return 1;
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind"); close(fd); return 1;
    }

    printf("vt_emu: listening on UDP 127.0.0.1:%u (SRR svc 0x%04X)%s\n",
           port, SVC_VOCALTRACT, null_be ? " [null audio]" : "");
    fflush(stdout);

    uint8_t buf[256];
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    while (g_running) {
        if (poll(&pfd, 1, 50) <= 0) continue;
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&peer, &peer_len);
        if (n < 34) continue;
        uint16_t crc_calc = crc16_ccitt(buf, (size_t)n - 2);
        uint16_t crc_pkt  = rd16(buf + n - 2);
        if (crc_calc != crc_pkt) continue;
        if (rd32(buf) != SRR_MAGIC || rd16(buf + 4) != SRR_VERSION) continue;

        uint16_t msg_type = rd16(buf + 6);
        uint16_t svc      = rd16(buf + 10);
        uint16_t op       = rd16(buf + 12);
        uint32_t plen     = rd32(buf + 28);
        if (svc != SVC_VOCALTRACT || (size_t)(34 + plen) > (size_t)n) continue;

        if (msg_type == SRR_MSG_PULSE) {
            handle_op(&engine, op, buf + 32, plen);
        } else if (msg_type == SRR_MSG_REQ) {
            uint8_t tx[64];
            memcpy(tx, buf, 32);
            wr16(tx + 6, SRR_MSG_REPLY);
            wr16(tx + 8, 0);
            uint32_t rlen = 1;
            if (op == OP_IDENTIFY) {
                tx[32] = 1; tx[33] = 1; tx[34] = 1; tx[35] = 0;
                rlen = 4;
            } else {
                handle_op(&engine, op, buf + 32, plen);
                tx[32] = 0;
            }
            wr32(tx + 28, rlen);
            uint16_t rcrc = crc16_ccitt(tx, 32 + rlen);
            wr16(tx + 32 + rlen, rcrc);
            sendto(fd, tx, 34 + rlen, 0, (struct sockaddr *)&peer, peer_len);
        }
    }

    ma_device_uninit(&dev);
    if (null_be) ma_context_uninit(&ctx);
    close(fd);
    return 0;
}
