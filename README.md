# Voder2k — Chip's VocalTract & Touch Voder

A lazy Sunday vibe-coded experiment: a Bell Labs Voder–inspired multi-touch web instrument and C11 port of Chip Gracey's **VocalTract** 20 kHz formant synthesizer.

**Live Web App:** <https://octetta.github.io/voder2k/>

---

## What's Included

- **Touch Voder Web App (`index.html` / `voder.html`)** — Zero-build single-file WebAudio `AudioWorklet` running an exact 32-bit integer JavaScript port of `vocaltract.h` at 20 kHz:
  - **Vowel Tract XY Pad** (`F1`/`F2` with `OO`, `OH`, `AH`, `EH`, `EE` landmarks and per-vowel `ga` headroom scaling)
  - **Wrist Bar** (voiced `ga` ↔ whisper `aa`) + Vibrato (`vp`/`vr`), Glide, and Drive sliders
  - **Multi-Touch Articulation Keys** (`S/Z`, `SH/ZH`, `F/TH`, `M/N` nasal anti-formant, `T/K` stop burst, `Growl`)
  - **Pitch Ribbon** (`gp` in 1/48-octave steps, continuous or quantized)
  - **Guided Demo Mode** (`Hello`, `Voder`, `Computer`, `"Hello, my name is computer"`, `"I'm sorry Dave..."`, `"Would you like to play a game?"`, `"Greetings, Professor Falken"`, `"Daisy, Daisy"`, `Cylon`, `Dalek`, `Yes / No`, `A-E-I-O-U`) with `0.2×`–`1.35×` speed and curved visual hand motion
  - **Built-in `? Help` modal**, dark/light theme toggle, and responsive layout (full 3-column workstation/tablet view + compact phone layout)
- **C11 Synthesizer, Demos & SRR Bridge**
  - [`vocaltract.h`](vocaltract.h) — Single-header C11 port of Chip Gracey's `VocalTract.spin v1.1` (MIT)
  - [`talk.h`](talk.h) — Single-header C port of Phil Pilgrim's `talk.spin` phoneme speech layer (GPLv2)
  - [`vt_demo.c`](vt_demo.c) — Direct `vocaltract.h` vowel/formant demo with `miniaudio.h`
  - [`talk_demo.c`](talk_demo.c) — `talk.h` phoneme & `--spell` demo with `miniaudio.h`
  - [`bridge/SRR_VocalTract_Server.spin`](bridge/SRR_VocalTract_Server.spin) — Propeller P1 SRR server (`FullDuplexSerial` + `VocalTract.spin`, service `0x0051`)
  - [`bridge/vt_emu.c`](bridge/vt_emu.c) — Local C11 `vocaltract.h` + `miniaudio.h` SRR UDP server (`:8889`, linked against [`bridge/vendor/srr`](bridge/vendor/srr))
  - [`bridge/vt_ws_bridge.py`](bridge/vt_ws_bridge.py) — Zero-dependency WebSocket ↔ SRR UDP/Serial bridge (`ws://localhost:4002/ws`)
  - [`NOTES.md`](NOTES.md) — Architecture notes, comparison with `sk3`, and musical instrument ideas

---

## Design & Implementation Notes

- **Acoustic Vowel Quadrilateral (XY Pad)**: The 5 vowel landmarks (`OO`, `OH`, `AH`, `EH`, `EE`) are positioned in standard F1-vs-F2 space (X ≈ F2 back-to-front, Y ≈ F1 close-to-open) using the Peterson & Barney formant values and per-vowel `ga` ceilings from `vt_demo.c`.
- **Bit-Exact 20 kHz Integer `AudioWorklet` (Zero Build Step)**: `index.html` / `voder.html` inlines a pure-JS `AudioWorkletProcessor` using 32-bit unsigned/signed bitwise math (`Math.imul`, `>>> 0`, `| 0`) to mirror `vocaltract.h`'s 13-step CORDIC cascade, LFSR, and sine/antilog tables, linearly resampled to the browser's `AudioContext` rate.
- **Post-Formant Frication & Cascaded Headroom**: In `vocaltract.h`, glottal excitation is shifted right by 6 bits (`1/64`) before the CORDIC resonators while frication (`fa`) is summed directly into the output. Calibrating consonants to `talk.h` (`fa = 3..5` for fricatives, `fa = 24` for a 16 ms stop burst) and scaling `ga` down at higher pitches (`> 150 Hz`) or R-colored `F3` (`< 1900 Hz`) prevents 32-bit integer wrap-around.
- **Touch + Laptop Hybrid Ergonomics**: Multi-touch `PointerEvent` tracking with window-level release/blur cleanup (preventing stuck keys on Firefox/Linux touchscreens), iOS Safari auto-zoom prevention (`16px` `<select>` on small screens + `gesturestart` suppression), a compact phone layout, and full keyboard playability (`Q–T` vowel glides, `1–6` articulations, `Space`/`Shift` voiced/whisper, `Z–M` pitch).
- **Choreographed Demo Mode**: `▶ Demo` drives the live UI controls via `requestAnimationFrame` with quintic easing and subtle curved XY arcs so you can watch how words and melodies are played.

---

## Running Locally

### Web App
WebAudio `AudioWorklet` requires `http://localhost` or HTTPS (not `file://`):

```bash
python3 -m http.server 8000
```

Open <http://localhost:8000/> and tap **Start Audio**.

### C Demos (Linux)
```bash
cc -O2 -o vt_demo vt_demo.c -lm -lpthread -ldl
./vt_demo --wav out.wav

cc -O2 -o talk_demo talk_demo.c -lm -lpthread -ldl
./talk_demo --wav hello.wav "h'eloa"
```

### SRR Bridge: Drive C `vt_emu` or Real Propeller P1 Hardware
`voder2k` can switch live between three identical 20 kHz engines from the same browser UI:
1. **Browser `AudioWorklet`** (`Out: Browser`, default)
2. **Local C `vocaltract.h` + `miniaudio`** (`Out: C (vt_emu)`, over SRR UDP `:8889`)
3. **Real Propeller P1** (`Out: Propeller P1`, running `bridge/SRR_VocalTract_Server.spin` + `VocalTract.spin` + `FullDuplexSerial.spin` over `/dev/ttyUSB0` at `115200` baud using SRR COBS + CRC-16-CCITT)

```bash
# 1. Build and run the C VocalTract SRR UDP server (uses vendored srr_wire)
make -C bridge
./bridge/vt_emu

# 2. Run the zero-dependency WebSocket <-> SRR bridge (add --serial /dev/ttyUSB0 for P1)
python3 bridge/vt_ws_bridge.py --serial /dev/ttyUSB0
```

Open <https://octetta.github.io/voder2k/?ws=ws://127.0.0.1:4002/ws> (or connect from the **`? Help`** modal) and use the **`Out:`** selector to switch targets live.

- **SRR Service (`0x0051`)**: `OP_VT_GO` (`0x0001`, 15-byte payload: `vt_tract[13] + uint16_le time`), `OP_VT_CONFIG` (`0x0002`, `[atten, pace]`), `OP_VT_RESET` (`0x0004`), `OP_IDENTIFY` (`0x0014`).
- **Browser WebSocket Protocol**: `[0x56, ...13B tract..., time_lo, time_hi]` (`VT_GO`), `[0x54, mode]` (`0` = C `vt_emu` UDP, `1` = P1 UART).

---

## Attributions & Licenses

| Component | Author / Origin | License |
| :--- | :--- | :--- |
| **Voder2k Web App & Docs** (`index.html`, `voder.html`, `README.md`, `NOTES.md`) | Created by `octetta` with AI-generated code at the author's direction (2026) | [MIT License](LICENSE) |
| **VocalTract Engine** (`vocaltract.h`, `vt_demo.c`) | C11 port of *Vocal Tract v1.1* (`VocalTract.spin`, © 2006 Chip Gracey / Parallax, Inc., OBEX #2716) | MIT License |
| **Phoneme Speech Layer** (`talk.h`, `talk_demo.c`) | Derivative of *talk.spin* (© 2006 Philip C. Pilgrim) via Parallax Simple-Libraries `libtext2speech` (`spin2cpp`) | GPLv2 |
| **Audio I/O** (`miniaudio.h`) | David Reid (`mackron`) — <https://miniaud.io/> | MIT-0 / Public Domain |
| **Voder Concept** | Inspired by Homer Dudley's 1939 Bell Labs Voder | — |
