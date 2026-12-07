# Chip's VocalTract & Talk — Notes & Instrument Ideas

## What's in This Directory

- **`vocaltract.h`** — Single-header C11 port of Chip Gracey's *VocalTract.spin v1.1* (2006, Parallax, **MIT License**). Bit-faithful 32-bit integer re-implementation of the Propeller 1 PASM cog running at **20 kHz**:
  - 32-bit LFSR white noise (`VT__LFSR_TAPS = 0x80061000`)
  - Log/antilog pitch & asymmetric glottal pulse shaping
  - 4 cascaded 13-step CORDIC formant resonators (`f1`–`f4`, ~0.984 damping)
  - 1 nasal anti-formant (`na`, `nf`)
  - Phase-noise-driven sine frication (`fa`, `ff`)
  - Lock-free 8-slot SPSC ring buffer (`vt_try_go` / `vt_go`) with 14-sample (0.7 ms) cooperative parameter interpolation (`vt__frame_tick`)
- **`talk.h`** — Single-header C port of Phil Pilgrim's *talk.spin* (**GPLv2**) phoneme-to-VocalTract speech layer:
  - Compact phoneme notation (e.g. `"h'eloa, ,m'ae n'aem iz k'omp'ewtur"`), plus `talk_spell()`
  - Audio "kerning" (lead-in / play / lead-out blending), whisper mode, pace dilation, and 10 speaker pitch slots
- **`vt_demo.c`** — Demo driving `vocaltract.h` directly with Peterson & Barney vowel formants (`ah`, `eh`, `ee`, `oh`, `oo`) and tuned `ga` headroom.
- **`talk_demo.c`** (compiled as **`td`**) — Demo driving `talk.h` with phoneme strings or `--spell`, supporting live audio, `--wav`, and `--null`.
- **`miniaudio.h`** — Vendored single-header audio I/O library.
- **`hello.wav`**, **`talk_demo.wav`** — 20 kHz mono 16-bit rendered WAV outputs.
- **`voder.html`** — Local touch-screen web app implementing a live Voder-style controller and the 20 kHz `vocaltract.h` DSP engine in a WebAudio `AudioWorklet`.

---

## Comparison with `~/book/sk3` (`tts!` / `sk_dsp.h`)

| Aspect | `vocaltract.h` + `talk.h` | `sk3` (`sk_dsp.h` + `skode-words-dsp.c`) |
| :--- | :--- | :--- |
| **DSP Engine** | 32-bit integer CORDIC cascade + LFSR + ROM tables @ 20 kHz | Floating-point Klatt/Holmes 5-pole parallel formant bank + Rosenberg-Klatt glottal pulse + biquad frication @ 48 kHz |
| **Formants** | 4 cascaded resonators + 1 nasal anti-formant | 5 parallel 2-pole/2-zero resonators (`+F1 - F2 + F3 - F4 + F5`) with per-formant bandwidth & gain |
| **Speech DSL** | Phil Pilgrim phoneme strings (`talk.h`) | Bracketed ARPAbet DSL with durations & cue markers (`[HH:70 EH1:110 L:70 OW1:150] tts!`) |
| **Voices / Extras** | 10 pitch slots, whisper, `talk_spell` | 6 DECtalk/SAM personas (Paul, Harry, Betty, SAM, Robot, Elf), 2D vowel morphing, `wave>phonemes` LPC analyzer |
| **Execution** | Real-time streaming (8-slot SPSC queue) | Offline render into wave slots for sequencer playback |

---

## Musical Instrument Possibilities

The 1939 **Bell Labs Voder** is a natural fit here: instead of text-to-speech, a performer directly controls pitch, voiced/unvoiced excitation, and vocal tract resonances in real time.

1. **Touch-Screen / MIDI "Voder" (`vocaltract.h` directly, MIT)**
   - **Pitch (`gp`)**: Continuous touch ribbon or quantized keyboard (1/48-octave steps; `gp = 100` is 110 Hz).
   - **Vowel XY Pad (`f1`–`f4` + `ga`)**: 2D pad interpolating between `ee`, `eh`, `ah`, `oh`, `oo` (scaling `ga` per vowel to stay just below integer overflow, as noted in `vt_demo.c`).
   - **Voiced / Whisper "Wrist Bar" (`ga` vs `aa`)**: Crossfade glottal voicing and aspiration noise.
   - **Consonant / Articulation Keys**: Momentary multi-touch pads for frication (`fa`/`ff`), nasal anti-formant (`na`/`nf`), and plosive/stop closures.
   - **Vibrato (`vp`, `vr`) & Glide (`time` / `pace`)**: Continuous modulation and portamento speed.

2. **Polyphonic "Propeller Choir"**
   - Instantiate N independent `vt` structs, render each with `vt_render_f32()`, and mix with slight formant/vibrato/pace offsets per voice.

3. **Beat-Synced Singing Sequencer**
   - Step-sequence `vt_tract` snapshots locked to a musical clock (`time` in 0.7 ms units), or chop/trigger `talk.h` phrases as pitched/rhythmic vocal hits.

4. **Experimental CORDIC / LFSR Percussion & Wind Synth**
   - Use `fa`/`ff` (phase-noise sine frication), `na`/`nf` (nasal anti-formant), and fast `f1`–`f4` sweeps—or push `ga` past the clean vowel ceiling for gritty 20 kHz integer growls.

---

## Running the Touch-Screen Voder Web App

WebAudio `AudioWorklet` requires `http://localhost` (not `file://`):

```bash
python3 -m http.server 8000
```

Then open <http://localhost:8000/voder.html> in Chrome/Firefox/Edge on your touch-screen laptop. Tap **Start Audio**, then use multiple fingers simultaneously on the **Vowel XY Pad**, **Pitch Ribbon**, **Excitation / Wrist Bar**, and **Consonant Keys**.

---

## SRR Bridge (`C vt_emu` & Real Propeller P1 Hardware)

Using the same **SRR (`SRR1` + CRC-16-CCITT + COBS)** wire contract as `srr` / `srr_wire` / `srr-beam-p1`, `voder2k` can drive three identical 20 kHz targets from one browser tab:

1. **Browser `AudioWorklet`** (default, standalone)
2. **Local C `vt_emu`** ([`bridge/vt_emu.c`](bridge/vt_emu.c) over SRR UDP `:8889`, service `0x0051`)
3. **Real Propeller P1** ([`bridge/SRR_VocalTract_Server.spin`](bridge/SRR_VocalTract_Server.spin) over UART `/dev/ttyUSB0` @ `115200` baud)

[`bridge/vt_ws_bridge.py`](bridge/vt_ws_bridge.py) bridges `ws://127.0.0.1:4002/ws` to SRR UDP / Serial COBS, allowing live switching between targets via `?ws=ws://127.0.0.1:4002/ws` or the **`? Help`** modal.
