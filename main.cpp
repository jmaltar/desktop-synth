#include <iostream>
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <vector>
#include <type_traits>

#include "constants.h"

#include "midi.h"
#include "audio.h"
#include "synth.h"

#include "keyboard.h"

int main() {
    // MIDI
    PortMidiStream* midi_stream = midi::factory();

    // AUDIO
    Audio audio;

    // SYNTH
    Synth<FMVoice<buffer_length>> synth{sample_rate};
    synth.set_oscillator_1(Wavetable::sine);
    std::vector<sample_t> render_buffer(buffer_length * 2);

    // AUDIO + SYNTH
    bool audio_initialized = audio.start(sample_rate, buffer_length, [&](float* out, uint16_t frames) {
        if constexpr (std::is_same_v<sample_t, float>) {
            synth(reinterpret_cast<sample_t*>(out));
            return;
        }

        if (render_buffer.size() != static_cast<size_t>(frames) * 2) {
            render_buffer.resize(static_cast<size_t>(frames) * 2);
        }
        synth(render_buffer.data());
        for (size_t i = 0; i < static_cast<size_t>(frames) * 2; ++i) {
            out[i] = static_cast<float>(render_buffer[i]);
        }
    });

    if (!audio_initialized) {
        std::cerr << "Failed to start audio backend.\n";
        midi::terminate(midi_stream);
        return 1;
    }

    int keyboard_octave_shift = 0; // in octaves relative to base layout
    std::unordered_map<int, int> pressed_keyboard_notes; // key char -> midi note

    auto key_to_midi_note = [](int ch) -> int {
        switch (ch) {
            case 'a': return 69; // A4
            case 'w': return 70;
            case 's': return 71;
            case 'e': return 72; // C5
            case 'd': return 73;
            case 'f': return 74;
            case 't': return 75;
            case 'g': return 76;
            case 'z': return 77;
            case 'h': return 78;
            case 'u': return 79;
            case 'j': return 80;
            case 'k': return 81; // A5
            default:  return -1;
        }
    };


    auto on_keyboard_event = [&](const KeyEvent& ev) {
        if (!ev.isArrow) {
            if (ev.ch == 3 && ev.isPress) {       // CTRL-C
                midi::terminate(midi_stream);
                return;
            }

            const int lower = std::tolower(static_cast<unsigned char>(ev.ch));

            if (lower == 'y' && ev.isPress) {
                keyboard_octave_shift = std::max(-4, keyboard_octave_shift - 1);
                std::cout << "Keyboard octave: " << keyboard_octave_shift << "\n";
                return;
            }

            if (lower == 'x' && ev.isPress) {
                keyboard_octave_shift = std::min(4, keyboard_octave_shift + 1);
                std::cout << "Keyboard octave: " << keyboard_octave_shift << "\n";
                return;
            }

            const int base_note = key_to_midi_note(lower);
            if (base_note != -1) {
                if (ev.isPress) {
                    const int note = base_note + keyboard_octave_shift * 12;
                    if (!valid_note(note)) return;

                    auto it = pressed_keyboard_notes.find(lower);
                    if (it != pressed_keyboard_notes.end() && it->second != note)
                        synth.note_off(it->second);

                    pressed_keyboard_notes[lower] = note;
                    synth.note_on(note, 100);
                } else if (ev.isRelease) {
                    auto it = pressed_keyboard_notes.find(lower);
                    if (it != pressed_keyboard_notes.end()) {
                        synth.note_off(it->second);
                        pressed_keyboard_notes.erase(it);
                    }
                }
                return;
            }
        }

        if (ev.isArrow) {
            switch (ev.arrow) {
                case ArrowKey::Up:
                    synth.set_oscillator_up();
                    break;
                case ArrowKey::Down:
                    synth.set_oscillator_down();
                    break;
                case ArrowKey::Left:
                    break;
                case ArrowKey::Right:
                    break;
            }
        }
    };


    auto on_midi_event = [&](const PmEvent& ev){
        // midi::log_event(ev);
        unsigned int m = ev.message;
        unsigned char st = m & 0xFF, d1 = (m>>8)&0xFF, d2 = (m>>16)&0xFF;
        switch (st & 0xF0) {
            case 0x90: if (d2 == 0) synth.note_off(d1); else synth.note_on(d1, d2); break;
            case 0x80: synth.note_off(d1); break;
            default: break;
        }
    };

    auto on_midi_disconnect = [&](int device_id, const std::string& device_name) {
        std::cerr << "MIDI device disconnected: [" << device_id << "] \""
                  << device_name << "\"\n";
    };

    auto on_midi_connect = [&](int device_id, const std::string& device_name) {
        std::cout << "MIDI device connected: [" << device_id << "] \""
                  << device_name << "\"\n";
    };

    midi::loop(midi_stream, on_midi_event, on_keyboard_event, on_midi_disconnect, on_midi_connect);

    // EXIT
    audio.stop();
    midi::terminate(midi_stream);


    return 0;
}
