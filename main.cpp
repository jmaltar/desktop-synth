#include <iostream>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <unordered_map>
#include <vector>
#include <type_traits>

#include "constants.h"

#include "midi.h"
#include "audio.h"
#include "synth.h"

#include "keyboard.h"

// Mono samples rendered by one call of the synthesizer, and stereo frames of
// one audio callback.
constexpr std::size_t block_length{64};
using SynthVoice = FMVoice<block_length>;

// Note events and the choice of the waveform come from the main thread, while
// the synthesizer is called by the audio thread. No function of the engine may
// be called while a block is rendered. Therefore, the main thread only writes
// into this queue, and the audio callback empties it before it renders a block.
struct Event {
    enum Type : uint8_t { note_on, note_off, waveform };
    Type type;
    uint8_t a, b;           // note and velocity, or the waveform
};

// One thread writes and one thread reads; neither waits for the other.
class EventQueue {
    std::array<Event, 256> events{};
    std::atomic<unsigned> head{0}, tail{0};

public:
    bool push(Event e) {
        const unsigned t{tail.load(std::memory_order_relaxed)};
        if (t - head.load(std::memory_order_acquire) == events.size())
            return false;   // full: the event is lost
        events[t % events.size()] = e;
        tail.store(t + 1, std::memory_order_release);
        return true;
    }

    bool pop(Event& e) {
        const unsigned h{head.load(std::memory_order_relaxed)};
        if (h == tail.load(std::memory_order_acquire))
            return false;
        e = events[h % events.size()];
        head.store(h + 1, std::memory_order_release);
        return true;
    }
};

int main() {
    // MIDI
    PortMidiStream* midi_stream = midi::factory();

    // AUDIO
    Audio audio;

    // SYNTH
    Synth<SynthVoice> synth;
    std::vector<sample_t> render_buffer(block_length * 2);
    EventQueue events;

    // Called by the audio thread before each block.
    auto apply_events = [&] {
        Event e;
        while (events.pop(e)) {
            switch (e.type) {
                case Event::note_on: synth.note_on(e.a, e.b); break;
                case Event::note_off: synth.note_off(e.a); break;
                case Event::waveform:
                    synth.configure<SynthVoice>([&](auto& voice) {
                        voice.oscillator.set_table(static_cast<Wavetable>(e.a));
                    });
                    break;
            }
        }
    };
    auto note_on = [&](int note, int velocity) {
        events.push({Event::note_on, static_cast<uint8_t>(note), static_cast<uint8_t>(velocity)});
    };
    auto note_off = [&](int note) {
        events.push({Event::note_off, static_cast<uint8_t>(note), 0});
    };

    // Waveform of the carrier, changed with the arrow keys: the next (+1) or
    // the previous (-1) one of the five waveforms of the engine.
    int waveform{static_cast<int>(Wavetable::sine)};
    auto change_waveform = [&](int step) {
        waveform = (waveform - 1 + step + 5) % 5 + 1;
        events.push({Event::waveform, static_cast<uint8_t>(waveform), 0});
    };

    // AUDIO + SYNTH
    bool audio_initialized = audio.start(sample_rate, block_length, [&](float* out, uint16_t frames) {
        apply_events();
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
                        note_off(it->second);

                    pressed_keyboard_notes[lower] = note;
                    note_on(note, 100);
                } else if (ev.isRelease) {
                    auto it = pressed_keyboard_notes.find(lower);
                    if (it != pressed_keyboard_notes.end()) {
                        note_off(it->second);
                        pressed_keyboard_notes.erase(it);
                    }
                }
                return;
            }
        }

        if (ev.isArrow) {
            switch (ev.arrow) {
                case ArrowKey::Up:
                    change_waveform(-1);
                    break;
                case ArrowKey::Down:
                    change_waveform(+1);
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
            case 0x90: if (d2 == 0) note_off(d1); else note_on(d1, d2); break;
            case 0x80: note_off(d1); break;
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
