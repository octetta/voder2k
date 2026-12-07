/*
 * vt_emu.c - Local C11 VocalTract SRR UDP Server (vocaltract.h + miniaudio.h + udpsk.h + srr_wire.h)
 *
 * Mirrors bridge/SRR_VocalTract_Server.spin on SRR service ID 0x0051 over UDP
 * (:8889 by default), rendering 20 kHz audio via miniaudio.
 *
 *   make -C bridge
 *   ./bridge/vt_emu              # listen on UDP :8889 with audio output
 *   ./bridge/vt_emu --null       # headless (miniaudio null backend)
 */
#define _POSIX_C_SOURCE 200809L
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#define VOCALTRACT_IMPLEMENTATION
#include "vocaltract.h"
#include "srr/srr_wire.h"
#define UDPSK_IMPLEMENTATION
#include "udpsk.h"
#define WSSK_MAX_CLIENTS 8
#define WSSK_TX_BUF_SIZE 131072
#define WSSK_IMPLEMENTATION
#include "wssk.h"
#define SK_SCOPE_IPC_IMPLEMENTATION
#include "sk_scope_ipc.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SVC_VOCALTRACT 0x0051u
#define OP_VT_GO       0x0001u
#define OP_VT_CONFIG   0x0002u
#define OP_VT_RESET    0x0004u
#define OP_IDENTIFY    0x0014u

static volatile sig_atomic_t g_running = 1;
static void on_sig(int s) { (void)s; g_running = 0; }

static char *g_html_buf = NULL;
static int   g_html_len = 0;

static void load_html(const char *explicit_path) {
    const char *candidates[] = {
        explicit_path,
        "index.html",
        "../index.html",
        "voder.html",
        "../voder.html",
        NULL
    };
    for (int i = explicit_path ? 0 : 1; candidates[i]; i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (!f) continue;
        if (fseek(f, 0, SEEK_END) == 0) {
            long sz = ftell(f);
            if (sz > 0 && sz < (long)(WSSK_TX_BUF_SIZE - 1024)) {
                rewind(f);
                g_html_buf = (char *)malloc((size_t)sz + 1);
                if (g_html_buf && fread(g_html_buf, 1, (size_t)sz, f) == (size_t)sz) {
                    g_html_buf[sz] = '\0';
                    g_html_len = (int)sz;
                    fclose(f);
                    return;
                }
                free(g_html_buf);
                g_html_buf = NULL;
            }
        }
        fclose(f);
    }
}

static void on_http(wssk_conn_t *c, const char *method, const char *path,
                    const char *headers, const char *body, int body_len, void *ud) {
    (void)headers; (void)body; (void)body_len; (void)ud;
    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        wssk_http_reply(c, 405, "Method Not Allowed", "text/plain", "Method Not Allowed\n", 19);
        return;
    }
    int is_root = (strcmp(path, "/") == 0 || strncmp(path, "/?", 2) == 0 ||
                   strcmp(path, "/index.html") == 0 || strncmp(path, "/index.html?", 12) == 0 ||
                   strcmp(path, "/voder.html") == 0 || strncmp(path, "/voder.html?", 12) == 0);
    if (!is_root) {
        wssk_http_reply(c, 404, "Not Found", "text/plain", "Not Found\n", 10);
        return;
    }
    if (g_html_buf && g_html_len > 0) {
        int rlen = (strcmp(method, "HEAD") == 0) ? 0 : g_html_len;
        wssk_http_reply(c, 200, "OK", "text/html; charset=utf-8", g_html_buf, rlen);
    } else {
        const char *msg = "index.html not found (run vt_emu from repo root or pass --html <path>)\n";
        wssk_http_reply(c, 404, "Not Found", "text/plain", msg, (int)strlen(msg));
    }
}

static void handle_op(vt *v, uint16_t op, const uint8_t *pl, uint32_t plen);

static void on_ws(wssk_conn_t *c, uint8_t opcode, const uint8_t *data, size_t len, void *ud) {
    (void)c;
    vt *engine = (vt *)ud;
    if (opcode == WSSK_WS_BINARY && len >= 2) {
        if (data[0] == 0x56 && len >= 16) { /* 'V' VT_GO */
            handle_op(engine, OP_VT_GO, data + 1, (uint32_t)(len - 1));
        }
    }
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void data_cb(ma_device *d, void *out, const void *in, ma_uint32 n) {
    (void)in;
    float *mono = (float *)out;
    vt_render_f32((vt *)d->pUserData, mono, n);
    if (scope_ipc_active()) {
        sk_scope_bus_t *bus = scope_ipc_begin_block((int)n);
        if (bus) {
            memset(bus->frames, 0, (size_t)n * (size_t)bus->channels * sizeof(float));
            for (ma_uint32 i = 0; i < n; i++) {
                bus->frames[(size_t)i * (size_t)bus->channels + 0] = mono[i];
                bus->frames[(size_t)i * (size_t)bus->channels + 1] = mono[i];
            }
            scope_ipc_publish(bus->frames, (int)n);
        }
    }
}

static void handle_op(vt *v, uint16_t op, const uint8_t *pl, uint32_t plen) {
    if (op == OP_VT_GO && plen >= 15) {
        vt_tract t;
        memcpy(&t, pl, 13);
        int time_val = (int)rd16(pl + 13);
        if (time_val < 2) time_val = 2;
        vt_try_go(v, &t, time_val);
        char ev[32];
        snprintf(ev, sizeof(ev), "GO t=%d", time_val);
        scope_ipc_publish_event(ev);
    } else if (op == OP_VT_CONFIG && plen >= 2) {
        vt_set_attenuation(v, pl[0] & 7);
        vt_set_pace(v, pl[1] < 1 ? 1 : pl[1]);
        scope_ipc_publish_event("CFG");
    } else if (op == OP_VT_RESET) {
        vt_tract z = {0};
        vt_try_go(v, &z, 2);
        scope_ipc_publish_event("RESET");
    }
}

static void on_dgram(udpsk_server_t *srv,
                     const struct sockaddr_in *peer, socklen_t peer_len,
                     int peer_slot, const uint8_t *buf, int n, void *ud) {
    (void)peer_slot;
    vt *engine = (vt *)ud;
    if (n < SRR_MIN_FRAME_RAW) return;
    if (srr_crc16(buf, (size_t)n - 2, 0xFFFFu) != rd16(buf + n - 2)) return;

    srr_wire_header_t hdr;
    if (!srr_wire_decode_header(buf, SRR_HEADER_SIZE, &hdr)) return;
    if (hdr.service_id != SVC_VOCALTRACT || (size_t)(SRR_MIN_FRAME_RAW + hdr.payload_len) > (size_t)n) return;

    if (hdr.msg_type == SRR_WIRE_PULSE) {
        handle_op(engine, hdr.operation_id, buf + SRR_HEADER_SIZE, hdr.payload_len);
    } else if (hdr.msg_type == SRR_WIRE_REQUEST) {
        uint8_t tx[64];
        uint32_t rlen = 1;
        if (hdr.operation_id == OP_IDENTIFY) {
            tx[SRR_HEADER_SIZE + 0] = 1;
            tx[SRR_HEADER_SIZE + 1] = 1;
            tx[SRR_HEADER_SIZE + 2] = 1;
            tx[SRR_HEADER_SIZE + 3] = 0;
            rlen = 4;
        } else {
            handle_op(engine, hdr.operation_id, buf + SRR_HEADER_SIZE, hdr.payload_len);
            tx[SRR_HEADER_SIZE] = 0;
        }
        hdr.msg_type    = SRR_WIRE_REPLY;
        hdr.flags       = 0;
        hdr.payload_len = rlen;
        srr_wire_encode_header(&hdr, tx, SRR_HEADER_SIZE);
        uint16_t rcrc = srr_crc16(tx, SRR_HEADER_SIZE + rlen, 0xFFFFu);
        wr16(tx + SRR_HEADER_SIZE + rlen, rcrc);
        udpsk_sendto(srv, peer, peer_len, tx, (int)(SRR_HEADER_SIZE + rlen + SRR_CRC_SIZE));
    }
}

int main(int argc, char **argv) {
    int port = 8889;
    int ws_port = 4002;
    int null_be = 0;
    int use_scope = 1;
    int use_ws = 1;
    const char *scope_name = "voder2k-scope";
    const char *html_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--null")) null_be = 1;
        else if (!strcmp(argv[i], "--no-scope")) use_scope = 0;
        else if (!strcmp(argv[i], "--no-ws")) use_ws = 0;
        else if (!strcmp(argv[i], "--scope") && i + 1 < argc) scope_name = argv[++i];
        else if (!strcmp(argv[i], "--html") && i + 1 < argc) html_path = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ws-port") && i + 1 < argc) ws_port = atoi(argv[++i]);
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
    if (ma_device_init(null_be ? &ctx : NULL, &cfg, &dev) != MA_SUCCESS ||
        ma_device_start(&dev) != MA_SUCCESS) {
        fprintf(stderr, "vt_emu: audio device init/start failed\n");
        if (null_be) ma_context_uninit(&ctx);
        return 1;
    }

    if (use_scope) {
        if (scope_ipc_init(4096, VT_SAMPLE_RATE) == 0 &&
            scope_ipc_start(scope_name, 0x3u, 1.0) == 0) {
            scope_ipc_track_metadata_set(0, "voder2k", 0.0f);
        } else {
            fprintf(stderr, "vt_emu: warning: scope_ipc failed for '%s'\n", scope_name);
            use_scope = 0;
        }
    }

    udpsk_server_t srv;
    udpsk_config_t ucfg = {
        .on_datagram        = on_dgram,
        .user_data          = &engine,
        .bind_loopback_only = 1,
        .reuse_addr         = 1
    };
    if (udpsk_start(&srv, port, &ucfg) < 0) {
        fprintf(stderr, "vt_emu: failed to bind UDP :%d\n", port);
        if (use_scope) { scope_ipc_stop(); scope_ipc_uninit(); }
        ma_device_uninit(&dev);
        if (null_be) ma_context_uninit(&ctx);
        return 1;
    }

    wssk_server_t *ws_srv = NULL;
    if (use_ws) {
        load_html(html_path);
        ws_srv = (wssk_server_t *)calloc(1, sizeof(*ws_srv));
        wssk_config_t wcfg = {
            .on_http            = on_http,
            .on_ws              = on_ws,
            .user_data          = &engine,
            .server_name        = "voder2k-vt_emu",
            .disable_raw_tcp    = 1,
            .bind_loopback_only = 1
        };
        if (!ws_srv || wssk_start(ws_srv, ws_port, &wcfg) < 0) {
            fprintf(stderr, "vt_emu: warning: HTTP/WS failed to bind :%d\n", ws_port);
            free(ws_srv);
            ws_srv = NULL;
            use_ws = 0;
        }
    }

    printf("vt_emu: listening on UDP 127.0.0.1:%d (SRR svc 0x%04X, udpsk v%s, scope=%s)%s\n",
           port, SVC_VOCALTRACT, UDPSK_VERSION,
           use_scope ? scope_name : "off",
           null_be ? " [null audio]" : "");
    if (use_ws) {
        printf("vt_emu: web UI + WS on http://127.0.0.1:%d/ (wssk v%s, html=%s)\n",
               ws_port, WSSK_VERSION, g_html_buf ? "loaded" : "none");
    }
    fflush(stdout);

    while (g_running) {
        udpsk_poll(&srv, use_ws ? 5 : 50);
        if (use_ws) wssk_poll(ws_srv, 5);
    }

    if (use_ws) {
        wssk_stop(ws_srv);
        free(ws_srv);
        free(g_html_buf);
    }
    udpsk_stop(&srv);
    if (use_scope) {
        scope_ipc_stop();
        scope_ipc_uninit();
    }
    ma_device_uninit(&dev);
    if (null_be) ma_context_uninit(&ctx);
    return 0;
}
