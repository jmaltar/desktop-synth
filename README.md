# desktop-synth

A real-time FM synthesizer running natively on Linux. Plug in a USB MIDI keyboard or play notes with the computer keyboard -- 4-voice polyphonic FM synthesis with PortAudio output to your speakers/headphones. Uses [synth](https://github.com/jmaltar/synth) as a git submodule for the shared synthesis engine.

## Dependencies

- CMake >= 3.10
- C++17 compiler
- PortAudio
- PortMIDI

Install on Ubuntu:

```bash
sudo apt install cmake build-essential libportaudio-dev libportmidi-dev
```

## Build

Clone with submodules:

```bash
git clone --recurse-submodules https://github.com/jmaltar/desktop-synth.git
```

Build:

```bash
mkdir build && cd build
cmake ..
cmake --build . -j$(nproc)
```

For double-precision floating-point:

```bash
cmake .. -DSYNTH_USE_DOUBLE=ON
```

## Run

```bash
sudo ./desktop-synth
```

`sudo` is needed so the program can read `/dev/input/event*` (evdev) for proper key-up detection. Without it, the keyboard input falls back to raw terminal mode where only key presses are registered (no releases), so notes will not stop playing when you lift a key.

To avoid `sudo`, add your user to the `input` group:

```bash
sudo usermod -aG input $USER
```

Then log out and back in.

On startup, the program enumerates available MIDI devices and connects to the first one found. It also monitors for MIDI device connect/disconnect events at runtime. If no hardware MIDI controller is available, you can play notes with the computer keyboard.

## Keyboard controls

| Key | Action |
|-----|--------|
| `a` `w` `s` `e` `d` `f` `t` `g` `z` `h` `u` `j` `k` | Chromatic notes A4 -- A5 |
| `y` / `x` | Octave down / up (range: -4 to +4) |
| `Ctrl+C` | Quit |

## MIDI

Any hardware MIDI controller connected to the PC will be detected automatically via PortMIDI. The synth responds to note on (0x90) and note off (0x80) messages on any channel.

## Configuration

Voice count and headroom are set via CMake defines in `CMakeLists.txt`:

- `SYNTH_N_VOICES` (default: 4)
- `SYNTH_HEADROOM` (default: 0.2)
