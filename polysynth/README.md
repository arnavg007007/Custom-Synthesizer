# PolySynth

A 15-voice polyphonic **additive synthesizer** written from scratch in C++, in two forms:

- **Desktop** – real-time synth played from the PC keyboard, with a full effects chain (drive, cabinet simulation, 3-band EQ, feedback delay), audio via PortAudio.
- **Hardware** – the same synthesis engine ported to an **ESP32**, played from a **MIDI keyboard** through an **Arduino Uno** controller with waveform buttons, ADSR knobs and an LCD, with audio from the ESP32's on-chip DACs.

No synthesis or DSP libraries are used: oscillators, envelopes, filters and effects are all implemented by hand.

**Demo audio:** [`docs/demo.wav`](docs/demo.wav) – an arpeggio and chord on each waveform, rendered offline by `render_demo`.

---

## Features

| | Desktop | ESP32 |
|---|---|---|
| Polyphony | 15 voices | 15 voices |
| Oscillators | 2 per voice, detuned 1% | 1 per voice |
| Waveforms | Sawtooth / Square / Triangle (band-limited additive) | Same, up to 3 harmonics |
| Envelope | Exponential ADSR | Exponential ADSR, set live from 4 pots |
| Filter | Envelope-tracking one-pole low-pass | Same |
| Modulation | 5 Hz vibrato LFO | – |
| Effects | tanh drive → cabinet LPF → 3-band EQ → feedback delay | – |
| Velocity | – | Yes (MIDI velocity → voice amplitude) |
| Sample rate | 44.1 kHz | 8 kHz |
| Output | PortAudio (float32) | 8-bit differential DAC (GPIO25/26) |

## Signal chain (desktop)

```mermaid
flowchart LR
    K[PC keyboard] -->|lock-free event queue| V
    subgraph V[Per voice x15]
        O1[Osc 1] --> M((+))
        O2[Osc 2, +1% detune] --> M
        L[Vibrato LFO] -.-> O1 & O2
        M --> E[ADSR] --> F[Envelope-tracking LPF]
        E -.->|opens filter| F
    end
    V --> S((Σ)) --> D[tanh drive] --> C[Cabinet LPF] --> Q[3-band EQ] --> DL[Feedback delay] --> OUT[PortAudio]
```

## Repository layout

```
desktop/
  src/synth_engine.h/.cpp   platform-independent DSP engine
  src/main.cpp              live front end: Windows keyboard + PortAudio
  tools/render_demo.cpp     offline renderer -> WAV (any OS)
  tests/test_engine.cpp     self-checking engine tests (any OS)
  CMakeLists.txt
firmware/
  controller_arduino/       Arduino Uno: MIDI in, buttons, pots, LCD -> UART link
  synth_esp32/              ESP32: link parser, synthesis, DAC output
docs/
  demo.wav
```

---

## Desktop

### Build (Windows, MSYS2)

```bash
pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-portaudio
cmake -S desktop -B build -G "MinGW Makefiles"
cmake --build build
./build/polysynth.exe
```

With Visual Studio + vcpkg instead: `vcpkg install portaudio`, then configure with
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`.

### Controls

| Key | Action |
|---|---|
| `A W S E D F T G Y H U J K O L` | Chromatic notes from A4 (440 Hz) up to B5 |
| `1` / `2` / `3` | Sawtooth / Triangle / Square |
| `Esc` | Quit |

### Tests and offline rendering (any OS)

The engine has no platform dependencies, so it builds and runs on Linux and macOS as well:

```bash
cmake -S desktop -B build && cmake --build build
ctest --test-dir build --output-on-failure   # envelope, voice allocation, event queue, stability
./build/render_demo demo.wav                 # renders the demo phrase to a WAV file
```

---

## Hardware

```
MIDI keyboard --MIDI--> Arduino Uno --UART 9600--> ESP32 --DAC25/DAC26--> amplifier --> speaker
                         |  3 buttons (waveform)
                         |  4 pots (A, D, S, R)
                         |  16x2 LCD
```

### Wiring

| From | To | Notes |
|---|---|---|
| MIDI keyboard | Uno D0 (hardware RX) | 31250 baud, via a MIDI IN circuit |
| Uno D10 (SoftwareSerial TX) | ESP32 GPIO19 | **5 V → 3.3 V: use a voltage divider or level shifter** |
| Uno GND | ESP32 GND | common ground |
| Buttons | Uno D8 / D7 / D6 → GND | Sawtooth / Square / Triangle, internal pull-ups |
| Pots (wipers) | Uno A3 / A2 / A1 / A0 | Attack / Decay / Sustain / Release |
| LCD RS, EN, D4–D7 | Uno 12, 11, 5, 4, 3, 2 | HD44780, 4-bit mode |
| ESP32 GPIO25 / GPIO26 | Amplifier input | Differential: positive / negative half-wave |

### Flashing

- **Arduino Uno** – Arduino IDE with the *MIDI Library* (FortySevenEffects) and *LiquidCrystal*. Open `firmware/controller_arduino`.
- **ESP32** – Arduino-ESP32 core **3.x or newer** (uses the `timerBegin(frequency)` timer API). Open `firmware/synth_esp32`.

### Link protocol

Fixed 4-byte packets `[status][d1][d2][d3]`. Status bytes have the top bit set and data bytes never do (the same idea as MIDI), so if a byte is lost the receiver discards the partial packet and resynchronises on the next status byte.

| Status | Meaning | d1 | d2 | d3 |
|---|---|---|---|---|
| `0x81` | Note on | MIDI note | velocity (0 = note off) | 0 |
| `0x82` | Note off | MIDI note | 0 | 0 |
| `0x83` | Waveform | 0 saw, 1 square, 2 triangle | 0 | 0 |
| `0x84` | Envelope param | 0 A, 1 D, 2 S, 3 R | value bits 0–6 | value bits 7–9 |

Pot ranges on the ESP32: attack 0–2 s, decay 0–1 s, sustain 0–1, release 0–2 s.

---

## Design notes

- **Band-limited additive oscillators.** Each waveform is built as a Fourier series, summing only harmonics below Nyquist (`k·f < fs/2`), so there is no aliasing at any pitch. The cost grows with the number of harmonics, which is why the ESP32 version is capped at 3.
- **Exponential ADSR.** Attack, decay and release follow `1 − e^(−ct)` / `e^(−ct)` curves (c = 5) rather than linear ramps. Release decays from whatever level the note is at, so releasing mid-attack does not click.
- **Envelope-tracking filter.** The low-pass coefficient is `base + depth × envelope`, so notes get brighter as they get louder.
- **Real-time-safe threading (desktop).** The keyboard thread never touches synth state. It pushes note events into a lock-free single-producer/single-consumer ring buffer (`std::atomic` head/tail, acquire/release ordering), which the PortAudio callback drains at the start of each buffer. The audio thread never locks or allocates.
- **Minimal ISR (ESP32).** All synthesis runs in `loop()`, which keeps a 256-sample ring buffer full. The 8 kHz timer interrupt only pops one precomputed sample and writes the DACs, so the ISR does no floating-point work and shares no voice state with the main loop.
- **Differential DAC output.** Positive samples go to GPIO25 and negative samples to GPIO26, so both 8-bit DACs together give a full bipolar signal.

## Known limitations

- No voice stealing: if all 15 voices are busy, new notes are dropped.
- The live desktop front end is Windows-only (`GetAsyncKeyState`). The engine itself is portable.
- The desktop EQ uses first-order filters, so it behaves as a gentle tone tilt rather than a sharp 3-way crossover.
- ESP32 audio is 8 kHz / 8-bit with at most 3 harmonics per voice: a lo-fi sound by design, limited by the CPU budget.

## License

MIT – see [LICENSE](LICENSE).
