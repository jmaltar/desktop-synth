# desktop-synth

A real-time polyphonic synthesizer on a desktop computer (Linux), built on the [synth](https://github.com/jmaltar/synth) engine, which is included as a git submodule. It runs as an ordinary program: the engine is called from the audio thread of PortAudio. Play it from a USB MIDI keyboard or from the computer keyboard, and the sound comes out of the sound output of the computer at 48 kHz.

![synth-tui during its demo](synth-tui/imgs/screenshot.png)

The repository contains two applications:

- **`desktop-synth`** is the minimal one and the counterpart of the three firmware projects: notes from MIDI or from the computer keyboard, one voice type, sound through PortAudio. The voice type, its envelope and the number of voices are compile-time settings (see [Configuration](#configuration)). The sections below describe this application.
- **[`synth-tui`](synth-tui/README.md)**, shown in the picture, plays the engine from a terminal: five voice types in one synthesizer with 16 voices, the delay and the reverberator, a display of the waveform, the spectrum and the voices, presets and a command line (see [Terminal application](#terminal-application)).

The same engine runs in [stm32f411-synth](https://github.com/jmaltar/stm32f411-synth) (Cortex-M4), [stm32h723-synth](https://github.com/jmaltar/stm32h723-synth) (Cortex-M7) and [esp32-s3-synth](https://github.com/jmaltar/esp32-s3-synth) (Xtensa LX7).

## How it works

The engine is called by one thread only, i.e., the audio thread of PortAudio, which renders one block of audio (64 mono samples, written as 64 stereo frames) per callback by summing all active voices. The main thread reads the computer keyboard and the MIDI devices and never calls the engine: it writes the note events and the choice of the waveform into a lock-free queue (one writer, one reader), and the audio callback empties this queue before it renders a block.

## Toolchain

- A C++20 compiler
- CMake >= 3.10
- PortAudio and PortMIDI

Install on Ubuntu/Debian:

```bash
sudo apt install cmake build-essential portaudio19-dev libportmidi-dev
```

## Build

Clone with submodules:

```bash
git clone --recurse-submodules https://github.com/jmaltar/desktop-synth.git
```

Build:

```bash
cmake -S . -B build
cmake --build build -j$(nproc)
```

The build compiles every source file with `-O2`, without `-ffast-math` and without link-time optimization, and with `-std=c++20`, without compiler extensions. `Release` is the build type when none is given.

For double-precision samples:

```bash
cmake -S . -B build -DSYNTH_USE_DOUBLE=ON
```

To build against another checkout of the engine instead of the submodule:

```bash
cmake -S . -B build -DSYNTH_DIR=/path/to/synth
```

## Run

```bash
sudo ./build/desktop-synth
```

`sudo` is needed so the program can read `/dev/input/event*` (evdev) for proper key-up detection. Without it, the keyboard input falls back to raw terminal mode where only key presses are registered (no releases), so notes will not stop playing when you lift a key.

To avoid `sudo`, add your user to the `input` group:

```bash
sudo usermod -aG input $USER
```

Then log out and back in.

### Keyboard controls

| Key | Action |
|-----|--------|
| `a` `w` `s` `e` `d` `f` `t` `g` `z` `h` `u` `j` `k` | Chromatic notes A4 -- A5 |
| `y` / `x` | Octave down / up (range: -4 to +4) |
| Arrow up / down | Previous / next waveform of the carrier (sine, square, rising sawtooth, falling sawtooth, triangle) |
| `Ctrl+C` | Quit |

### MIDI

On startup, the program enumerates the available MIDI devices and connects to the first one found, and it follows MIDI devices that are connected or removed while it runs. The synth responds to note on (0x90) and note off (0x80) messages on any channel. If no hardware MIDI controller is available, play the notes with the computer keyboard.

## Configuration

- `SYNTH_N_VOICES=4` -- the number of voices that can sound together (set in `CMakeLists.txt`)
- `SYNTH_HEADROOM=0.2` -- the gain of one voice at full velocity (set in `CMakeLists.txt`)
- The voice type and the block length (64 mono samples per audio callback) are set at the top of `main.cpp`, e.g., `SimpleVoice<block_length>` instead of `FMVoice<block_length>`, or `FMVoice<block_length, ADSR_Ramp>` for the other envelope
- Sample type: `float`, or `double` with `-DSYNTH_USE_DOUBLE=ON`

## Terminal application

The second application is in the directory [`synth-tui`](synth-tui/README.md), whose README describes its keys, its commands and how it uses the engine. It is built on its own:

```bash
cmake -S synth-tui -B synth-tui/build
cmake --build synth-tui/build -j$(nproc)
./synth-tui/build/synth-tui
```
