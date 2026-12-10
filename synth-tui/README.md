# synth-tui

The synthesis engine played from a terminal: one `Synth` with five voice types, the delay and the
reverberator, a display of what the engine does, and a command line.

![synth-tui during its demo](imgs/screenshot.png)

The picture shows the demo (key `m`), in which three voice types sound in one `Synth`. It is the screen that the
application draws, rendered from a recorded terminal session of 104 columns and 34 rows.

It is a second application of this repository, beside `desktop-synth`, and is built on its own. It needs the
engine, i.e., the submodule `synth` of this repository (or `-DSYNTH_DIR=<path>` for another checkout), a C++20
compiler, CMake, PortAudio and PortMidi (`sudo apt install portaudio19-dev libportmidi-dev`). In this directory:

    cmake -S . -B build && cmake --build build
    ./build/synth-tui

The terminal should have at least 76 columns and 24 rows and show 24-bit colors; more rows give a larger waveform.

## What it shows

| Part | Content |
|---|---|
| waveform, spectrum | the output of the last blocks |
| slots | the 16 slots of `Synth`: note, voice type (color), level; a slot that is being faded before reuse is red |
| sound, effects, play | the settings; the selected one is changed with the arrow keys or the mouse |
| keyboard | sounding notes in the color of their voice type; the letters are the computer keys |
| status | output level, time of a rendered block against the period of a block (1333 µs), underruns, MIDI device |

## Keys

| Key | Action |
|---|---|
| `a w s e d f t g z h u j k o l p` | notes from C upwards (`z` or `y`, so that both keyboard layouts work) |
| `x` `c`, PgDn PgUp | octave down and up |
| space | hold the notes |
| esc | release everything and clear the effects |
| ↑ ↓, tab | select a setting, jump to the next frame |
| ← →, with shift | change it in small or large steps |
| `1` to `8` | presets: epiano, bell, brass, organ, pad, lead, pluck, harp |
| `m` | demo: string bass, pad with `ADSR_Ramp`, FM arpeggio with `ADSR_LI`, i.e., three voice types in one `Synth` |
| `/` or enter | command line; tab completes a command |
| `?` | help |
| ctrl-c | quit |

The mouse plays the keyboard, selects a setting, drags a slider, and its wheel changes the setting under it.

## MIDI keyboard and sound output

A MIDI keyboard can be connected before or after the start: the first input device is opened as soon as it
appears (notes, sustain pedal, modulation wheel as FM index, volume), and when it is removed its notes are
released. `/midi` and a space lists the devices, `/midi NAME` chooses one, `/midi off` closes it; `--no-midi`
starts without one. The loop-back port of ALSA and the boards of this project (which appear as "... synth
MIDI" and only receive notes) are never opened.

The sound goes to the default output of the system. With PipeWire or PulseAudio this output can be changed
while the application runs, in the sound settings of the desktop: after a USB converter or an audio interface
is connected and selected there, the sound follows. A device can also be opened directly: `/audio` and a space
lists the outputs, `/audio NAME` (a part of the name or its number) changes to it, and `/audio` alone looks for
the devices again, which is needed for a device connected after the start. `--list-devices` and `--device N`
do the same at the start.

## Commands

    /voice simple|fm|string        voice type of new notes
    /env table|ramp                ADSR_LI or ADSR_Ramp
    /wave sine|square|sawup|sawdown|triangle
    /adsr A D S R                  attack, decay (s), sustain (0..1), release (s)
    /fm RATIO INDEX
    /string RING MUTE              decay while the key is held and after it is released (s)
    /delay on|off   or   /delay MS FEEDBACK MIX
    /reverb on|off  or   /reverb SECONDS MIX
    /split NOTE VOICE   or   /split off     e.g. /split C4 string
    /preset NAME    /volume 0..1    /octave N    /velocity N
    /midi [NAME|off]   /audio [NAME]
    /hold   /demo   /panic   /help   /quit

## How it uses the engine

- `engine.h`: `Synth<SimpleVoice<64, ADSR_LI>, SimpleVoice<64, ADSR_Ramp>, FMVoice<64, ADSR_LI>,
  FMVoice<64, ADSR_Ramp>, KarplusStrongVoice<64>>`, `Delay<64, 24000>` and `Reverb<64>`. The engine is not changed.
- The engine requires that none of its functions is called while a block is rendered. The terminal thread
  therefore never calls it: note events and changed settings go through a lock-free queue, which the audio
  callback empties before every block. What is displayed comes back through atomic variables.
- The table of a new `ADSR_LI` shape is computed in the terminal thread; the audio callback copies the finished
  shape and moves the position of every running envelope to the same place of the new shape.
- The time shown as "load" is that of the callback's work for one block (queue, `Synth`, effects), measured with
  `std::chrono::steady_clock`.

## Keys that are released

A terminal normally reports only that a key was pressed. Where the terminal implements the keyboard protocol of
kitty, the application asks for press and release events and a note lasts as long as its key ("keys: press +
release" in the status line). Otherwise a note lasts as long as the key repeats, and at least 0.6 s ("keys: timed
notes"); chords are then best played with hold (space), the mouse or a MIDI keyboard.

## Files

`main.cpp` (application, PortAudio, PortMidi), `engine.h` (audio side), `model.h` (settings), `ui.h` (drawing),
`term.h` (terminal input and output).
