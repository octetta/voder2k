/*
 * talk_demo.c - speak phonemes with Phil Pilgrim's talk layer on the C VocalTract
 *
 *   cc -O2 -o talk_demo talk_demo.c -lm -lpthread -ldl
 *   ./talk_demo "h'eloa"                 speak through the default audio device
 *   ./talk_demo --wav hello.wav "h'eloa"  render offline (20 kHz mono 16-bit WAV)
 *   ./talk_demo --null "..."             real-time path on miniaudio's null backend
 *   ./talk_demo --spell "Hello 42"       spell text letter by letter
 * With no phrase it recites a short demo.
 */
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
#define VOCALTRACT_IMPLEMENTATION
#include "vocaltract.h"
#define TALK_IMPLEMENTATION
#include "talk.h"
#include <stdio.h>
#include <string.h>

static talk T;                                   /* ~ 10 KB, keep it static */

static void wr32(FILE *f, uint32_t x) { fputc(x, f); fputc(x >> 8, f); fputc(x >> 16, f); fputc(x >> 24, f); }
static void wr16(FILE *f, uint16_t x) { fputc(x, f); fputc(x >> 8, f); }

typedef struct { FILE *f; uint32_t n; } wavctx;
static void pump_wav(void *ud) {                 /* offline: render 7 ms whenever talk has to wait */
    wavctx *w = ud; int16_t b[140];
    vt_render_i16(&T.v, b, 140); fwrite(b, 2, 140, w->f); w->n += 140;
}
static void data_cb(ma_device *d, void *out, const void *in, ma_uint32 n) {
    (void)in; vt_render_f32((vt *)d->pUserData, (float *)out, n);
}

int main(int argc, char **argv) {
    const char *wav = NULL, *phrase = NULL; int null_be = 0, spell = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "--null")) null_be = 1;
        else if (!strcmp(argv[i], "--spell")) spell = 1;
        else phrase = argv[i];
    }
    /* Phil's own examples: "h'eloa" = hello; "m'ae n'aem~ iz k'omp'ewtur" etc. */
    if (!phrase) phrase = "h'eloa, ,m'ae n'aem iz k'omp'ewtur. ,ae k'an tauk";

    talk_init(&T);
    talk_set_speaker(&T, 1, 80);                 /* a second, lower voice: "#1" in phoneme text */

    if (wav) {
        wavctx w = { fopen(wav, "wb"), 0 };
        if (!w.f) { perror(wav); return 1; }
        char hdr[44] = {0}; fwrite(hdr, 1, 44, w.f);
        T.pump = pump_wav; T.pump_ud = &w;
        if (spell) talk_spell(&T, phrase); else talk_say(&T, phrase);
        talk_wait(&T);
        for (int i = 0; i < VT_SAMPLE_RATE / 4 / 140; i++) pump_wav(&w);   /* ring-out */
        uint32_t bytes = w.n * 2; fseek(w.f, 0, SEEK_SET);
        fwrite("RIFF", 1, 4, w.f); wr32(w.f, 36 + bytes); fwrite("WAVEfmt ", 1, 8, w.f);
        wr32(w.f, 16); wr16(w.f, 1); wr16(w.f, 1); wr32(w.f, VT_SAMPLE_RATE); wr32(w.f, VT_SAMPLE_RATE * 2);
        wr16(w.f, 2); wr16(w.f, 16); fwrite("data", 1, 4, w.f); wr32(w.f, bytes); fclose(w.f);
        printf("wrote %s (%.2f s)\n", wav, w.n / (double)VT_SAMPLE_RATE);
        return 0;
    }

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32; cfg.playback.channels = 1;
    cfg.sampleRate = VT_SAMPLE_RATE; cfg.dataCallback = data_cb; cfg.pUserData = &T.v;
    ma_context ctx; ma_device dev; ma_result r;
    if (null_be) { ma_backend be[] = { ma_backend_null };
        r = ma_context_init(be, 1, NULL, &ctx); if (r == MA_SUCCESS) r = ma_device_init(&ctx, &cfg, &dev); }
    else r = ma_device_init(NULL, &cfg, &dev);
    if (r != MA_SUCCESS) { fprintf(stderr, "audio init failed (%d)\n", (int)r); return 1; }
    ma_device_start(&dev);
    if (spell) talk_spell(&T, phrase); else talk_say(&T, phrase);
    talk_wait(&T);
    { struct timespec ts = {0, 300000000}; nanosleep(&ts, NULL); }
    ma_device_uninit(&dev); if (null_be) ma_context_uninit(&ctx);
    return 0;
}
