/*
 * vt_demo.c - play / render the C port of Chip Gracey's VocalTract with miniaudio
 *
 *   cc -O2 -o vt_demo vt_demo.c -lm -lpthread -ldl        (Linux)
 *   cc -O2 -o vt_demo vt_demo.c -framework CoreFoundation -framework CoreAudio \
 *                               -framework AudioToolbox                         (macOS)
 *
 *   ./vt_demo              play through the default audio device
 *   ./vt_demo --wav o.wav  render offline to a 20 kHz mono 16-bit WAV (no audio device)
 *   ./vt_demo --null       run the real-time path against miniaudio's null backend
 *
 * The synth runs at its native 20 kHz; miniaudio's device converter resamples to
 * whatever the hardware wants (set VT_DEVICE_RATE to run the device at 20 kHz
 * explicitly, or 0 for the device-native rate with your own resampling).
 */
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#define VOCALTRACT_IMPLEMENTATION
#include "vocaltract.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VT_DEVICE_RATE VT_SAMPLE_RATE

/* ---- a tiny "score": vowels from Peterson & Barney (male) -------------- */
/* ga = glottal amplitude tuned per vowel to sit just under numerical overflow
 * (Chip: "worthwhile to maximize amplitudes such as ga to the point just shy of overflow") */
typedef struct { const char *name; double f1, f2, f3, f4; int ga; } vowel_t;
static const vowel_t V_AH = {"ah", 730, 1090, 2440, 3500,  30};
static const vowel_t V_EH = {"eh", 530, 1840, 2480, 3500,  80};
static const vowel_t V_EE = {"ee", 270, 2290, 3010, 3500, 130};
static const vowel_t V_OH = {"oh", 570,  840, 2410, 3500,  24};
static const vowel_t V_OO = {"oo", 300,  870, 2240, 3500,  34};

static vt_tract voiced(const vowel_t *w, double pitch_hz, int vib_depth) {
    vt_tract t = {0};
    t.ga = (uint8_t)w->ga;
    t.gp = VT_PITCH_HZ(pitch_hz);
    t.vp = (uint8_t)vib_depth;
    t.vr = VT_VIBRATO_HZ(5.0);
    t.f1 = VT_FORMANT_HZ(w->f1); t.f2 = VT_FORMANT_HZ(w->f2);
    t.f3 = VT_FORMANT_HZ(w->f3); t.f4 = VT_FORMANT_HZ(w->f4);
    return t;
}
static vt_tract silence_of(vt_tract t) { t.ga = 0; t.aa = 0; t.fa = 0; t.na = 0; return t; }

/* queue helper: in real-time mode vt_go blocks; offline we pump the synth ourselves */
typedef struct { vt *v; FILE *wav_pcm; uint32_t nsamples; int offline; } ctx_t;

static void pump(ctx_t *c, uint32_t n) {            /* offline: render n samples to the file */
    int16_t buf[512];
    while (n) {
        uint32_t k = n < 512 ? n : 512;
        vt_render_i16(c->v, buf, k);
        fwrite(buf, 2, k, c->wav_pcm);
        c->nsamples += k; n -= k;
    }
}
static void go(ctx_t *c, const vt_tract *t, int time) {
    if (!c->offline) { vt_go(c->v, t, time); return; }
    while (!vt_try_go(c->v, t, time)) pump(c, 140);   /* 7 ms */
}
static void finish(ctx_t *c) {
    if (!c->offline) { while (!vt_empty(c->v)) { struct timespec ts = {0, 5000000}; nanosleep(&ts, NULL); } return; }
    while (!vt_empty(c->v)) pump(c, 140);
    pump(c, VT_SAMPLE_RATE / 4);                      /* let it ring out */
}

static void play_score(ctx_t *c) {
    const int T = 430;                                /* ~300 ms in 0.7 ms units */
    const double P = 110.0;
    vt_tract t;

    /* "ah eh ee oh oo" at a steady pitch with a little vibrato, then a rising "ah" */
    const vowel_t *seq[] = { &V_AH, &V_EH, &V_EE, &V_OH, &V_OO };
    t = silence_of(voiced(&V_AH, P, 0));  go(c, &t, 40);       /* fade in from silence */
    for (int i = 0; i < 5; i++) {
        t = voiced(seq[i], P, 3);
        go(c, &t, 60);                                            /* glide into vowel */
        go(c, &t, T);                                             /* hold             */
    }
    /* diphthong "ah -> ee" while pitch rises an octave: 'aye' */
    t = voiced(&V_AH, P, 3);          go(c, &t, 80);
    t = voiced(&V_AH, P, 3);          go(c, &t, 200);
    t = voiced(&V_EE, P * 2, 3);      go(c, &t, 500);
    t = silence_of(t);                    go(c, &t, 120);

    /* whisper: aspiration only through the "ah" formants */
    t = voiced(&V_AH, P, 0); t.ga = 0; t.aa = 80;  go(c, &t, 40);
    go(c, &t, 500);
    t = silence_of(t);                      go(c, &t, 120);

    /* an "mmm" with the nasal anti-formant, then "sss" frication */
    t = voiced(&V_OO, P, 3); t.na = 200; t.nf = VT_FORMANT_HZ(1000); go(c, &t, 60);
    go(c, &t, 300);
    memset(&t, 0, sizeof t); t.f1=VT_FORMANT_HZ(300); t.f2=VT_FORMANT_HZ(2000);
    t.f3=VT_FORMANT_HZ(3000); t.f4=VT_FORMANT_HZ(4000);
    t.fa = 120; t.ff = VT_FRIC_HZ(4800);    go(c, &t, 40);
    go(c, &t, 300);
    t = silence_of(t);                      go(c, &t, 100);
    finish(c);
}

/* ---- WAV writer ------------------------------------------------------- */
static void wr32(FILE *f, uint32_t x) { fputc(x, f); fputc(x >> 8, f); fputc(x >> 16, f); fputc(x >> 24, f); }
static void wr16(FILE *f, uint16_t x) { fputc(x, f); fputc(x >> 8, f); }

/* ---- real-time callback ---------------------------------------------- */
static void data_callback(ma_device *dev, void *out, const void *in, ma_uint32 frames) {
    (void)in;
    vt_render_f32((vt *)dev->pUserData, (float *)out, frames);
}

int main(int argc, char **argv) {
    static vt voice;
    vt_init(&voice);
    ctx_t c = { &voice, NULL, 0, 0 };

    const char *wavpath = NULL; int use_null = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--wav") && i + 1 < argc) wavpath = argv[++i];
        else if (!strcmp(argv[i], "--null")) use_null = 1;
        else { fprintf(stderr, "usage: %s [--wav out.wav | --null]\n", argv[0]); return 1; }
    }

    if (wavpath) {                                    /* offline render */
        FILE *f = fopen(wavpath, "wb");
        if (!f) { perror(wavpath); return 1; }
        char hdr[44] = {0}; fwrite(hdr, 1, 44, f);    /* placeholder */
        c.wav_pcm = f; c.offline = 1;
        play_score(&c);
        uint32_t bytes = c.nsamples * 2;
        fseek(f, 0, SEEK_SET);
        fwrite("RIFF", 1, 4, f); wr32(f, 36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
        wr32(f, 16); wr16(f, 1); wr16(f, 1); wr32(f, VT_SAMPLE_RATE); wr32(f, VT_SAMPLE_RATE * 2);
        wr16(f, 2); wr16(f, 16); fwrite("data", 1, 4, f); wr32(f, bytes);
        fclose(f);
        printf("wrote %s: %u samples @ %d Hz (%.2f s)\n", wavpath, c.nsamples, VT_SAMPLE_RATE,
               c.nsamples / (double)VT_SAMPLE_RATE);
        return 0;
    }

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_f32;
    cfg.playback.channels = 1;
    cfg.sampleRate        = VT_DEVICE_RATE;
    cfg.dataCallback      = data_callback;
    cfg.pUserData         = &voice;

    ma_context ctx; ma_device dev; ma_result r;
    if (use_null) {
        ma_backend be[] = { ma_backend_null };
        r = ma_context_init(be, 1, NULL, &ctx);
        if (r == MA_SUCCESS) r = ma_device_init(&ctx, &cfg, &dev);
    } else {
        r = ma_device_init(NULL, &cfg, &dev);
    }
    if (r != MA_SUCCESS) { fprintf(stderr, "audio device init failed (%d)\n", (int)r); return 1; }
    printf("device: %s @ %u Hz (synth runs at %d Hz)\n", dev.playback.name,
           dev.sampleRate, VT_SAMPLE_RATE);
    if (ma_device_start(&dev) != MA_SUCCESS) { fprintf(stderr, "start failed\n"); return 1; }

    play_score(&c);                                   /* producer thread = main */
    { struct timespec ts = {0, 300000000}; nanosleep(&ts, NULL); }   /* tail */

    ma_device_uninit(&dev);
    if (use_null) ma_context_uninit(&ctx);
    return 0;
}
