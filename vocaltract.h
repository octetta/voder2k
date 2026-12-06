/*
 * vocaltract.h - C port of Chip Gracey's VocalTract.spin v1.1 (Propeller 1)
 *
 * Original: "Vocal Tract v1.1" by Chip Gracey, (c) 2006 Parallax, Inc., MIT License
 *           (Parallax OBEX #2716).  This is a bit-faithful integer re-implementation
 *           of the PASM cog: same LFSR noise, same log/antilog pitch path, same
 *           glottal pulse shaping, same CORDIC formant resonators (13 steps, same
 *           0.984 damping), same nasal anti-formant, same frame interpolator
 *           (including its one-parameter-per-sample cooperative timing).
 *
 * The cog ran at 20 kHz.  vt_step() produces one 20 kHz sample (int32).
 * Hook it to miniaudio (see vt_demo.c) or render to a buffer.
 *
 * USAGE
 *     #define VOCALTRACT_IMPLEMENTATION   // in exactly one .c file
 *     #include "vocaltract.h"
 *
 *     vt v;  vt_init(&v);
 *     vt_tract t = { .aa=0,.ga=..,.gp=100,.vp=..,.vr=..,.f1=..,.f2=..,.f3=..,.f4=..,
 *                    .na=0,.nf=..,.fa=0,.ff=.. };
 *     vt_go(&v, &t, 100);                 // glide to t over 100*0.7ms
 *     ...audio thread:  vt_render_f32(&v, buf, n);
 *
 * Threading: the producer (vt_go / vt_try_go / vt_set_*) may run in one thread
 * and the consumer (vt_step / vt_render_*) in another, exactly like the original
 * (Spin cog + PASM cog).  Needs C11 <stdatomic.h>.  C only (not C++).
 *
 * Parameter units (from the original docs):
 *   aa  aspiration amplitude 0..255      ga  glottal amplitude 0..255
 *   gp  glottal pitch, 1/48 octave steps, gp=100 -> 110.00 Hz (A2)
 *   vp  vibrato pitch depth, 1/48 octave (+/-)   vr  vibrato rate, 0.0763 Hz steps
 *   f1..f4  formant frequencies, 19.53 Hz steps (0..255 -> 0..~4980 Hz)
 *   na  nasal anti-formant amplitude   nf  nasal frequency (19.53 Hz steps)
 *   fa  frication amplitude   ff  frication frequency (39.06 Hz steps)
 */
#ifndef VOCALTRACT_H
#define VOCALTRACT_H

#include <stdint.h>
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VT_SAMPLE_RATE   20000
#define VT_FRAME_BUFFERS 8
#define VT_NUM_PARAMS    13

/* helpers to convert natural units to parameter bytes */
#define VT_FORMANT_HZ(hz)   ((uint8_t)(((hz) / 19.53125) + 0.5))        /* f1..f4, nf */
#define VT_FRIC_HZ(hz)      ((uint8_t)(((hz) / 39.0625) + 0.5))         /* ff         */
#define VT_PITCH_HZ(hz)     ((uint8_t)(100.5 + 48.0 * (log((hz) / 110.0) / 0.69314718055994531))) /* gp, needs <math.h> */
#define VT_VIBRATO_HZ(hz)   ((uint8_t)(((hz) / 0.0763) + 0.5))          /* vr         */

typedef struct vt_tract {          /* 13 bytes, same order as the Spin VAR block */
    uint8_t aa, ga, gp, vp, vr, f1, f2, f3, f4, na, nf, fa, ff;
} vt_tract;

typedef struct vt {
    /* --- producer side ("Spin" side) --- */
    atomic_int      attenuation;                 /* 0..7, 3 dB steps */
    atomic_int      pace;                        /* percent, default 100 */
    uint8_t         slot_p[VT_FRAME_BUFFERS][VT_NUM_PARAMS];
    atomic_uint     slot_step[VT_FRAME_BUFFERS]; /* 0 = free, !0 = queued */
    uint32_t        index;

    /* --- consumer side ("PASM cog" side), all registers are 32-bit --- */
    uint32_t cur[VT_NUM_PARAMS], next[VT_NUM_PARAMS], pstep[VT_NUM_PARAMS];
    uint32_t lfsr, vphase, gphase, fphase;
    uint32_t fx[4], fy[4], nx, x;
    int      st, idx;
    uint32_t step_size, step_acc, frame_index;

    /* ROM tables the P1 kept at $E000 (sine) and $D000 (antilog) */
    uint16_t sine_tab[2049];
    uint16_t antilog_tab[2048];
} vt;

void     vt_init(vt *v);
void     vt_set_attenuation(vt *v, int level);        /* 0..7 */
void     vt_set_pace(vt *v, int percent);              /* default 100 */
int      vt_try_go(vt *v, const vt_tract *t, int time);/* 1 queued, 0 queue full */
void     vt_go(vt *v, const vt_tract *t, int time);    /* blocks while queue full */
int      vt_full(vt *v);
int      vt_empty(vt *v);                              /* true when all frames finished */
int32_t  vt_step(vt *v);                               /* one 20 kHz sample, signed 32-bit */
void     vt_render_f32(vt *v, float *out, uint32_t n); /* n samples @20 kHz, -1..1 */
void     vt_render_i16(vt *v, int16_t *out, uint32_t n);

#ifdef __cplusplus
}
#endif
#endif /* VOCALTRACT_H */

/* ====================================================================== */
#ifdef VOCALTRACT_IMPLEMENTATION
#ifndef VOCALTRACT_IMPLEMENTATION_DONE
#define VOCALTRACT_IMPLEMENTATION_DONE

#include <math.h>
#include <string.h>
#ifdef _WIN32
  #include <windows.h>
  static void vt__sleep_ms(unsigned ms) { Sleep(ms); }
#else
  #include <time.h>
  static void vt__sleep_ms(unsigned ms) {
      struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
      nanosleep(&ts, NULL);
  }
#endif

_Static_assert(sizeof(vt_tract) == VT_NUM_PARAMS, "vt_tract must be 13 bytes");

enum { VT_AA, VT_GA, VT_GP, VT_VP, VT_VR, VT_F1, VT_F2, VT_F3, VT_F4,
       VT_NA, VT_NF, VT_FA, VT_FF };
enum { ST_WAIT, ST_FINAL, ST_SET, ST_STEPFRAME, ST_STEP };

#define VT__LFSR_TAPS 0x80061000u
#define VT__TUNE      0x66920000u     /* scale tuned to 110.00 Hz at gp=100 */

static const uint32_t vt__cordic_delta[13] = {
    0x4B901476u, 0x27ECE16Du, 0x14444750u, 0x0A2C350Cu, 0x05175F85u, 0x028BD879u,
    0x0145F154u, 0x00A2F94Du, 0x00517CBBu, 0x0028BE60u, 0x00145F30u, 0x000A2F98u,
    0x80000000u /* only read by the (unused) angle update of the last step */
};

/* ---- 32-bit register helpers (wrap-around like the cog) ---- */
static inline uint32_t vt__sar(uint32_t v, unsigned n) { return (uint32_t)((int32_t)v >> (n & 31)); }
static inline unsigned vt__parity(uint32_t v) {
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v &= 0xF; return (0x6996u >> v) & 1u;
}

/* antilog: in t1 = log (top 4 bits whole, next 11 bits fraction), out = antilog */
static inline uint32_t vt__antilog(const vt *v, uint32_t t1) {
    uint32_t frac  = (t1 >> 17) & 0x7FFu;            /* (t1>>16)&$FFE, as word index */
    uint32_t whole = t1 >> 28;
    uint32_t t2    = (uint32_t)v->antilog_tab[frac] | 0x00010000u;
    return t2 << whole;
}

/* scaled sine: t1 = unsigned scale (15 top bits), t2 = angle (13 top bits).
 * Returns the 32-bit signed product (17-bit sine * 15-bit scale).
 * Mirrors the asm: sine table lookup + negate + `mult` fall-through. */
static inline uint32_t vt__sine(const vt *v, uint32_t t1, uint32_t t2) {
    t2 >>= 32 - 13;
    int nz = (t2 & 0x1000u) != 0;                    /* quadrant 3|4 */
    int c  = (t2 & 0x0800u) != 0;                    /* quadrant 2|4 */
    if (c) t2 = (uint32_t)0 - t2;
    uint32_t w = v->sine_tab[t2 & 0xFFFu];           /* index 0..2048 */
    if (nz) w = (uint32_t)0 - w;
    t2 = w << 15;                                    /* msb-justify */
    /* mult: unsigned 15-bit multiplier x signed 17-bit multiplicand */
    uint32_t m  = t1 >> (32 - 15);
    int32_t  ms = (int32_t)vt__sar(t2, 15);
    return (uint32_t)((int32_t)m * ms);
}
static inline uint32_t vt__mult(uint32_t t1, uint32_t t2) {
    uint32_t m  = t1 >> (32 - 15);
    int32_t  ms = (int32_t)vt__sar(t2, 15);
    return (uint32_t)((int32_t)m * ms);
}

/* CORDIC rotation of (x,y) by angle a (0..<90 deg = 0..<2^32), gain ~0.984 */
static inline void vt__cordic(uint32_t *px, uint32_t *py, uint32_t a) {
    uint32_t x = *px, y = *py, t1, t2;
    x = vt__sar(x, 1); t1 = vt__sar(x, 3); x += t1; t1 = vt__sar(x, 4); x += t1;
    y = vt__sar(y, 1); t1 = vt__sar(y, 3); y += t1; t1 = vt__sar(y, 4); y += t1;
    t1 = x; x -= y; y += t1;                         /* first step: +45 deg */
    unsigned c = (a < 0x80000000u);                  /* sub a,h80000000 wc */
    a -= 0x80000000u;
    for (int k = 1; k <= 13; k++) {
        if (k > 1) c = a >> 31;                      /* mov a,a wc */
        t1 = vt__sar(y, k);
        t2 = vt__sar(x, k);
        if (c) { x += t1; y -= t2; a += vt__cordic_delta[k - 1]; }
        else   { x -= t1; y += t2; a -= vt__cordic_delta[k - 1]; }
    }
    *px = x; *py = y;
}

void vt_init(vt *v) {
    memset(v, 0, sizeof *v);
    atomic_init(&v->attenuation, 0);
    atomic_init(&v->pace, 100);
    for (int i = 0; i < VT_FRAME_BUFFERS; i++) atomic_init(&v->slot_step[i], 0);
    v->lfsr = 1;
    v->st = ST_WAIT;
    for (int i = 0; i <= 2048; i++)
        v->sine_tab[i] = (uint16_t)lround(65535.0 * sin(i * (3.14159265358979323846 / 2.0) / 2048.0));
    for (int i = 0; i < 2048; i++)
        v->antilog_tab[i] = (uint16_t)lround((pow(2.0, i / 2048.0) - 1.0) * 65536.0);
}

void vt_set_attenuation(vt *v, int level) { atomic_store(&v->attenuation, level); }
void vt_set_pace(vt *v, int percent)      { atomic_store(&v->pace, percent < 1 ? 1 : percent); }

int vt_full(vt *v)  { return atomic_load_explicit(&v->slot_step[v->index], memory_order_acquire) != 0; }
int vt_empty(vt *v) {
    for (int i = 0; i < VT_FRAME_BUFFERS; i++)
        if (atomic_load_explicit(&v->slot_step[i], memory_order_acquire)) return 0;
    return 1;
}

/* actual time = integer(time * 100 / pace) #> 2   (units of 14 samples = 0.7 ms) */
int vt_try_go(vt *v, const vt_tract *t, int time) {
    uint32_t i = v->index;
    if (atomic_load_explicit(&v->slot_step[i], memory_order_acquire)) return 0;
    memcpy(v->slot_p[i], t, VT_NUM_PARAMS);
    int pace  = atomic_load(&v->pace);
    int steps = (int)((int64_t)time * 100 / pace);
    if (steps < 2) steps = 2;
    uint32_t ss = 0x01000000u / (uint32_t)steps;
    atomic_store_explicit(&v->slot_step[i], ss, memory_order_release);
    v->index = (i + 1) & (VT_FRAME_BUFFERS - 1);
    return 1;
}

void vt_go(vt *v, const vt_tract *t, int time) {
    while (!vt_try_go(v, t, time)) vt__sleep_ms(1);
}

/* One segment of the cooperative frame handler (the original ran one segment
 * per audio sample via jmpret).  Loads frames one parameter per sample,
 * interpolates in 14-sample steps, and finalizes parameters during gaps. */
static void vt__frame_tick(vt *v) {
    switch (v->st) {
    case ST_WAIT: {
        uint32_t ss = atomic_load_explicit(&v->slot_step[v->frame_index], memory_order_acquire) & 0x00FFFFFFu;
        v->idx = 0;
        if (ss) { v->step_size = ss + 1; v->step_acc = v->step_size; v->st = ST_SET; }
        else    { v->st = ST_FINAL; }
        break;
    }
    case ST_FINAL:                                   /* no frame: current = next */
        v->cur[v->idx] = v->next[v->idx];
        if (++v->idx == VT_NUM_PARAMS) v->st = ST_WAIT;
        break;
    case ST_SET: {                                   /* load one parameter of new frame */
        int i = v->idx;
        uint32_t nw = (uint32_t)v->slot_p[v->frame_index][i] << 24;
        uint32_t t2 = v->next[i];
        v->cur[i]  = t2;                             /* current = old next */
        v->next[i] = nw;
        unsigned c = nw < t2;                        /* sub t1,t2 wc */
        uint32_t t1 = nw - t2;
        if (c) t1 = (uint32_t)0 - t1;                /* |delta| */
        for (int k = 0; k < 8; k++) {                /* delta * step_size (shift/add) */
            unsigned cc = t1 >> 31; t1 <<= 1; if (cc) t1 += v->step_size;
        }
        v->pstep[i] = c ? (uint32_t)0 - t1 : t1;
        if (++v->idx == VT_NUM_PARAMS) v->st = ST_STEPFRAME;
        break;
    }
    case ST_STEPFRAME:
        v->idx = 0; v->st = ST_STEP;
        break;
    case ST_STEP:
        v->cur[v->idx] += v->pstep[v->idx];
        if (++v->idx == VT_NUM_PARAMS) {
            v->step_acc += v->step_size;
            if (v->step_acc & 0x01000000u) {         /* frame steps done */
                atomic_store_explicit(&v->slot_step[v->frame_index], 0, memory_order_release);
                v->frame_index = (v->frame_index + 1) & (VT_FRAME_BUFFERS - 1);
                v->st = ST_WAIT;
            } else v->st = ST_STEPFRAME;
        }
        break;
    }
}

int32_t vt_step(vt *v) {
    uint32_t t1, t2, x, y;

    /* output the sample computed on the previous pass, after master attenuation */
    v->x = vt__sar(v->x, (unsigned)atomic_load_explicit(&v->attenuation, memory_order_relaxed));
    int32_t out = (int32_t)v->x;

    /* white noise: LFSR iterated three times */
    for (int i = 0; i < 3; i++)
        v->lfsr = (v->lfsr << 1) | vt__parity(v->lfsr & VT__LFSR_TAPS);

    /* aspiration */
    t1 = vt__mult(v->cur[VT_AA], v->lfsr);
    x  = vt__sar(t1, 8);

    /* vibrato */
    v->vphase += v->cur[VT_VR] >> 10;
    t1  = vt__sine(v, v->cur[VT_VP], v->vphase);
    t1 += v->cur[VT_GP];                             /* glottal pitch + vibrato */

    /* glottal pulse: pitch/3 (12 notes/octave scale), tune, antilog -> phase delta */
    t1 >>= 2;
    t2 = t1 >> 2; t1 += t2;
    t2 = t1 >> 4; t1 += t2;
    t2 = t1 >> 8; t1 += t2;
    t1 += VT__TUNE;
    v->gphase += vt__antilog(v, t1);

    t2  = vt__antilog(v, v->gphase) - 0x40000000u;   /* phase -> asymmetric pulse angle */
    t1  = vt__sine(v, v->cur[VT_GA], t2);
    x  += vt__sar(t1, 6);

    /* four cascaded CORDIC formant resonators */
    y = 0;
    for (int k = 0; k < 4; k++) {
        x += v->fx[k]; y += v->fy[k];
        vt__cordic(&x, &y, v->cur[VT_F1 + k]);
        v->fx[k] = x;  v->fy[k] = y;
    }

    /* nasal anti-formant */
    v->nx += x;
    vt__cordic(&x, &y, v->cur[VT_NF]);
    t1 = vt__mult(v->cur[VT_NA], x);
    x = v->nx;
    v->nx = (uint32_t)0 - t1;

    /* frication: phase-noise driven sine at ff */
    t1 = vt__sar(v->lfsr, 3);  v->fphase += t1;
    t1 = vt__sar(t1, 1);       v->fphase += t1;
    v->fphase += v->cur[VT_FF] >> 1;
    t1 = vt__sine(v, v->cur[VT_FA], v->fphase);
    x += t1;

    v->x = x;
    vt__frame_tick(v);                               /* one segment of frame handler */
    return out;
}

void vt_render_f32(vt *v, float *out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) out[i] = (float)((double)vt_step(v) / 2147483648.0);
}
void vt_render_i16(vt *v, int16_t *out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) out[i] = (int16_t)(vt_step(v) >> 16);
}

#endif /* VOCALTRACT_IMPLEMENTATION_DONE */
#endif /* VOCALTRACT_IMPLEMENTATION */
