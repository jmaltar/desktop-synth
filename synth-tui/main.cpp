// synth-tui: the synthesis engine played from a terminal.
//
// The terminal thread reads keys, mouse and MIDI, draws the screen, and sends
// commands to the audio callback (engine.h). The callback of PortAudio
// renders the blocks.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <portaudio.h>
#include <portmidi.h>

#include "engine.h"
#include "model.h"
#include "term.h"
#include "ui.h"

using steady = std::chrono::steady_clock;
using std::chrono::milliseconds;

static AudioEngine engine;

static std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

using Devices = std::vector<std::pair<int, std::string>>;

// The device whose name is `wanted`, else the first whose name contains it; -1 if there is none.
static int find_device(const Devices& devices, const std::string& wanted) {
    for (const auto& [id, name] : devices)
        if (lower(name) == wanted)
            return id;
    for (const auto& [id, name] : devices)
        if (lower(name).find(wanted) != std::string::npos)
            return id;
    return -1;
}

// --- audio output -----------------------------------------------------------

static int audio_callback(const void*, void* out, unsigned long frames, const PaStreamCallbackTimeInfo*,
                          PaStreamCallbackFlags flags, void*) {
    if (flags & paOutputUnderflow)
        engine.xruns.fetch_add(1, std::memory_order_relaxed);
    float* samples{static_cast<float*>(out)};
    unsigned long done{0};
    for (; done + block_length <= frames; done += block_length)
        engine.process(samples + 2 * done);
    std::fill(samples + 2 * done, samples + 2 * frames, 0.0f);
    return paContinue;
}

struct Audio {
    PaStream* stream{nullptr};
    std::string name;
    Devices outputs;                                    // found when the sound system was last started
    double latency{0.01};

    // Starts the output on device number `device` (negative: the default one) or, if `wanted` is
    // given, on the device with this name. The devices are looked for again each time.
    bool start(int device, double latency_s, std::string& error, const std::string& wanted = "") {
        latency = latency_s;
        if (const PaError e{Pa_Initialize()}; e != paNoError) {
            error = Pa_GetErrorText(e);
            return false;
        }
        outputs.clear();
        for (int i{0}; i < Pa_GetDeviceCount(); ++i)
            if (const PaDeviceInfo* info{Pa_GetDeviceInfo(i)}; info->maxOutputChannels >= 2)
                outputs.emplace_back(i, info->name);
        if (!wanted.empty() && (device = find_device(outputs, wanted)) < 0) {
            error = "no output device with this name";
            Pa_Terminate();
            return false;
        }
        PaStreamParameters out{};
        out.device = device >= 0 ? device : Pa_GetDefaultOutputDevice();
        const PaDeviceInfo* info{out.device == paNoDevice ? nullptr : Pa_GetDeviceInfo(out.device)};
        if (!info || info->maxOutputChannels < 2) {
            error = "no output device with two channels";
            Pa_Terminate();
            return false;
        }
        name = info->name;
        out.channelCount = 2;
        out.sampleFormat = paFloat32;
        out.suggestedLatency = latency_s;
        PaError e{Pa_OpenStream(&stream, nullptr, &out, static_cast<double>(sample_rate), block_length, paNoFlag, audio_callback, nullptr)};
        if (e == paNoError)
            e = Pa_StartStream(stream);
        if (e != paNoError) {
            error = Pa_GetErrorText(e);
            if (stream)
                Pa_CloseStream(stream);
            stream = nullptr;
            Pa_Terminate();
            return false;
        }
        return true;
    }

    void stop() {
        if (!stream)
            return;
        Pa_StopStream(stream);
        Pa_CloseStream(stream);
        Pa_Terminate();
        stream = nullptr;
    }

    static void list() {
        if (Pa_Initialize() != paNoError)
            return;
        const int fallback{Pa_GetDefaultOutputDevice()};
        for (int i{0}; i < Pa_GetDeviceCount(); ++i)
            if (const PaDeviceInfo* info{Pa_GetDeviceInfo(i)}; info->maxOutputChannels >= 2)
                std::printf("%3d  %s%s\n", i, info->name, i == fallback ? "   (default)" : "");
        Pa_Terminate();
    }
};

// Without a sound device: a thread renders the blocks at the pace of the sample rate.
struct SilentAudio {
    std::thread thread;
    std::atomic<bool> running{false};

    void start() {
        running = true;
        thread = std::thread{[this] {
            std::array<float, 2 * block_length> out{};
            auto next{steady::now()};
            while (running) {
                engine.process(out.data());
                next += std::chrono::microseconds(static_cast<long>(block_length * 1e6 / 48000.0));
                std::this_thread::sleep_until(next);
            }
        }};
    }

    void stop() {
        running = false;
        if (thread.joinable())
            thread.join();
    }
};

// --- MIDI input -------------------------------------------------------------

struct Midi {
    PortMidiStream* stream{nullptr};
    std::string name;
    bool initialized{false};

    void close() {
        if (stream)
            Pm_Close(stream);
        stream = nullptr;
        name.clear();
    }

    Devices inputs;                                     // found at the last scan

    // Not offered: the loop-back port of ALSA, and the boards of this project, which
    // appear as MIDI devices too but only receive notes.
    static bool usable(const PmDeviceInfo* info) {
        return info && info->input && !std::strstr(info->name, "Midi Through") && !std::strstr(info->name, "synth MIDI");
    }

    // Looks for the devices again and opens an input: number `id`, or the one named
    // `wanted`, or the first one.
    bool open(const std::string& wanted = "", int id = -1) {
        const bool opened{scan_and_open(wanted, id)};
        seen = ports();
        return opened;
    }

    // Whether a device was connected or removed since the last scan. PortMidi sees new devices
    // only when it is started again, which is therefore done only after a change.
    bool changed() const {
        const std::string now{ports()};
        return now.empty() || now != seen;
    }

    // The clients and ports of the ALSA sequencer; empty where this list does not exist.
    static std::string ports() {
        std::ifstream file{"/proc/asound/seq/clients"};
        std::string list, line;
        while (std::getline(file, line))
            if (line.rfind("Client", 0) == 0 || line.rfind("  Port", 0) == 0)
                list += line + '\n';
        return list;
    }

    std::string seen;

    bool scan_and_open(const std::string& wanted, int id) {
        close();
        if (initialized)
            Pm_Terminate();
        initialized = Pm_Initialize() == pmNoError;
        inputs.clear();
        if (!initialized)
            return false;
        for (int i{0}; i < Pm_CountDevices(); ++i)
            if (const PmDeviceInfo* info{Pm_GetDeviceInfo(i)}; usable(info))
                inputs.emplace_back(i, info->name);
        if (id >= 0 && std::none_of(inputs.begin(), inputs.end(), [id](const auto& d) { return d.first == id; }))
            id = -1;
        else if (id < 0 && !wanted.empty())
            id = find_device(inputs, wanted);
        else if (id < 0 && !inputs.empty())
            id = inputs.front().first;
        if (id < 0)
            return false;
        if (Pm_OpenInput(&stream, id, nullptr, 256, nullptr, nullptr) != pmNoError) {
            stream = nullptr;
            return false;
        }
        Pm_SetFilter(stream, PM_FILT_ACTIVE | PM_FILT_CLOCK | PM_FILT_SYSEX);
        name = Pm_GetDeviceInfo(id)->name;
        return true;
    }

    // Whether the open device is still connected. ALSA reports no error when a device is
    // unplugged, so its list of ports is read; where there is none, the answer is yes.
    bool present() const {
        const std::string list{ports()};
        return list.empty() || list.find('"' + name + '"') != std::string::npos;
    }

    template <typename F>
    void poll(F&& handle) {
        if (!stream)
            return;
        PmEvent events[64];
        int n;
        while ((n = Pm_Read(stream, events, 64)) > 0)
            for (int i{0}; i < n; ++i) {
                const auto m{static_cast<uint32_t>(events[i].message)};
                handle(static_cast<uint8_t>(m & 0xff), static_cast<uint8_t>(m >> 8 & 0xff), static_cast<uint8_t>(m >> 16 & 0xff));
            }
        if (n < 0)
            close();
    }

    void stop() {
        close();
        if (initialized)
            Pm_Terminate();
        initialized = false;
    }
};

// --- the application ----------------------------------------------------------

struct Preset {
    const char* name;
    int family, wave;
    float a, d, s, r;
    float ratio, index;
    float ring, mute;
    bool delay, reverb;
};

static constexpr Preset presets[]{
    {"epiano", f_fm, 0, 0.005f, 0.8f, 0.35f, 0.6f, 1.0f, 1.6f, 4, 0.1f, false, true},
    {"bell", f_fm, 0, 0.005f, 1.6f, 0.1f, 2.0f, 3.5f, 2.2f, 4, 0.1f, false, true},
    {"brass", f_fm, 0, 0.06f, 0.2f, 0.8f, 0.25f, 1.0f, 3.0f, 4, 0.1f, false, true},
    {"organ", f_simple, 1, 0.01f, 0.05f, 0.9f, 0.08f, 1, 1, 4, 0.1f, false, true},
    {"pad", f_simple, 4, 0.5f, 0.4f, 0.8f, 1.6f, 1, 1, 4, 0.1f, false, true},
    {"lead", f_simple, 3, 0.01f, 0.1f, 0.7f, 0.15f, 1, 1, 4, 0.1f, true, false},
    {"pluck", f_string, 0, 0, 0, 0, 0, 1, 1, 3.0f, 0.1f, false, false},
    {"harp", f_string, 0, 0, 0, 0, 0, 1, 1, 9.0f, 1.2f, false, true},
};

struct CommandSpec {
    const char* name;
    const char* arguments;
    const char* what;
};

static constexpr CommandSpec command_specs[]{
    {"/voice", "simple | fm | string", "voice type of new notes"},
    {"/env", "table | ramp", "envelope: ADSR_LI or ADSR_Ramp"},
    {"/wave", "sine | square | sawup | sawdown | triangle", "waveform"},
    {"/adsr", "A D S R", "attack, decay, sustain, release"},
    {"/fm", "RATIO INDEX", "modulator ratio, modulation index"},
    {"/string", "RING MUTE", "decay while held, after release (s)"},
    {"/delay", "on | off | MS FEEDBACK MIX", "feedback delay"},
    {"/reverb", "on | off | SECONDS MIX", "Schroeder reverberator"},
    {"/split", "NOTE VOICE | off", "another voice type below NOTE"},
    {"/preset", "NAME", "epiano bell brass organ pad lead pluck harp"},
    {"/volume", "0..1", "output volume"},
    {"/octave", "-3..3", "octave of the computer keys"},
    {"/velocity", "1..127", "velocity of keys and mouse"},
    {"/hold", "", "hold the notes"},
    {"/demo", "", "three voice types at once"},
    {"/midi", "NAME | off", "MIDI input: look again, or choose a device"},
    {"/audio", "NAME", "sound output: look again, or choose a device"},
    {"/panic", "", "release everything, clear the effects"},
    {"/help", "", "keys and commands"},
    {"/quit", "", "leave"},
};

struct App {
    enum Source { from_keys, from_mouse, from_midi, from_demo, source_count };

    term::Terminal terminal;
    ui::Screen screen;
    Midi midi;
    Audio* audio{nullptr};                              // null: no sound device (--no-audio)
    bool use_midi{true};
    std::string audio_name;
    Model model;
    std::vector<Param> params{parameters(model)};
    int selected{0};

    bool quit{false};
    bool typing{false};
    bool help{false};
    std::string prompt;
    int suggestion{0};
    std::string message;
    steady::time_point message_at{};

    // Which voice type each sounding note of each source was started with.
    struct Held {
        int8_t kind{-1};
        bool sustained{false};
    };
    std::array<std::array<Held, 128>, source_count> held{};
    bool pedal{false};

    // Computer keys: the note each key plays, and, where the terminal does not
    // report releases, the time at which the note ends.
    std::array<int, 128> key_note{};
    std::array<steady::time_point, 128> key_until{};
    int mouse_note{-1};
    int dragged{-1};

    // Settings that still have to be sent to the audio thread.
    bool dirty_wave{true}, dirty_fm{true}, dirty_string{true}, dirty_delay{true}, dirty_reverb{true}, dirty_volume{true};
    bool dirty_shape[2]{true, true};

    // Demo.
    bool demo{false};
    int demo_step{0};
    steady::time_point demo_next{};
    struct Ending {
        int note;
        steady::time_point at;
    };
    std::vector<Ending> demo_endings;

    steady::time_point midi_checked{};
    float shown_max_us{0};
    steady::time_point max_read{};
    uint32_t clipped_seen{0};
    steady::time_point clipped_at{};

    App() { key_note.fill(-1); }

    void say(std::string text) {
        message = std::move(text);
        message_at = steady::now();
    }

    // --- notes ----------------------------------------------------------------

    uint8_t kind_for(int note) const {
        const bool lower{model.split != 0 && note < static_cast<int>(model.split)};
        return kind_of(static_cast<uint8_t>(lower ? model.split_family : model.family), model.ramp != 0);
    }

    void send(Command c) { engine.commands.push(c); }

    void note_on(Source source, int note, int velocity, int kind = -1) {
        if (note < 0 || note > 127)
            return;
        Held& h{held[source][static_cast<std::size_t>(note)]};
        if (h.kind >= 0)
            send({Command::note_off, static_cast<uint8_t>(note), 0, static_cast<uint8_t>(h.kind)});
        h = {static_cast<int8_t>(kind >= 0 ? kind : kind_for(note)), false};
        send({Command::note_on, static_cast<uint8_t>(note), static_cast<uint8_t>(std::clamp(velocity, 1, 127)), static_cast<uint8_t>(h.kind)});
    }

    void note_off(Source source, int note) {
        if (note < 0 || note > 127)
            return;
        Held& h{held[source][static_cast<std::size_t>(note)]};
        if (h.kind < 0)
            return;
        if (source != from_demo && (model.hold != 0 || pedal)) {
            h.sustained = true;
            return;
        }
        send({Command::note_off, static_cast<uint8_t>(note), 0, static_cast<uint8_t>(h.kind)});
        h.kind = -1;
    }

    void release_sustained() {
        for (auto& source : held)
            for (std::size_t note{0}; note < 128; ++note)
                if (source[note].kind >= 0 && source[note].sustained) {
                    send({Command::note_off, static_cast<uint8_t>(note), 0, static_cast<uint8_t>(source[note].kind)});
                    source[note].kind = -1;
                }
    }

    void release_source(Source s) {
        for (std::size_t note{0}; note < 128; ++note)
            if (held[s][note].kind >= 0) {
                send({Command::note_off, static_cast<uint8_t>(note), 0, static_cast<uint8_t>(held[s][note].kind)});
                held[s][note].kind = -1;
            }
    }

    void release_keys() {
        for (std::size_t key{0}; key < 128; ++key)
            if (key_note[key] >= 0) {
                note_off(from_keys, key_note[key]);
                key_note[key] = -1;
            }
    }

    void panic() {
        send({Command::panic});
        for (auto& source : held)
            source.fill(Held{});
        key_note.fill(-1);
        mouse_note = -1;
        demo_endings.clear();
    }

    // --- settings ---------------------------------------------------------------

    void changed(const Param& p) {
        switch (p.sync) {
        case Param::wave: dirty_wave = true; break;
        case Param::shape: dirty_shape[static_cast<int>(model.family)] = true; break;
        case Param::fm: dirty_fm = true; break;
        case Param::string: dirty_string = true; break;
        case Param::delay: dirty_delay = true; break;
        case Param::reverb: dirty_reverb = true; break;
        case Param::volume: dirty_volume = true; break;
        case Param::none: break;
        }
        if (p.v == &model.hold && model.hold == 0 && !pedal)
            release_sustained();
        const float* const value{p.v};
        params = parameters(model);                     // the list depends on the voice
        for (std::size_t i{0}; i < params.size(); ++i)
            if (params[i].v == value)
                selected = static_cast<int>(i);
        selected = std::clamp(selected, 0, static_cast<int>(params.size()) - 1);
    }

    void all_changed() {
        dirty_wave = dirty_fm = dirty_string = dirty_delay = dirty_reverb = dirty_volume = true;
        dirty_shape[0] = dirty_shape[1] = true;
        params = parameters(model);
        selected = std::clamp(selected, 0, static_cast<int>(params.size()) - 1);
    }

    // Sends what has changed to the audio thread.
    void flush() {
        if (dirty_wave) {
            for (uint8_t family{0}; family < 2; ++family)
                send({Command::wave, family, static_cast<uint8_t>(static_cast<int>(model.wave[family]) + 1)});
            dirty_wave = false;
        }
        if (dirty_fm) {
            send({Command::fm, 0, 0, 0, model.ratio, model.index});
            dirty_fm = false;
        }
        if (dirty_string) {
            send({Command::string, 0, 0, 0, model.ring, model.mute});
            dirty_string = false;
        }
        if (dirty_delay) {
            send({Command::delay, static_cast<uint8_t>(model.delay_on != 0), 0, 0, model.delay_ms * 48.0f, model.delay_feedback, model.delay_mix});
            dirty_delay = false;
        }
        if (dirty_reverb) {
            send({Command::reverb, static_cast<uint8_t>(model.reverb_on != 0), 0, 0, model.reverb_s, model.reverb_mix});
            dirty_reverb = false;
        }
        if (dirty_volume) {
            send({Command::volume, 0, 0, 0, model.volume});
            dirty_volume = false;
        }
        // One shape at a time: the next one waits until the audio thread has taken this one.
        ShapeUpdate& update{engine.shape_update};
        for (uint8_t family{0}; family < 2; ++family)
            if (dirty_shape[family] && update.pending.load(std::memory_order_acquire) == 0) {
                const float* adsr{model.adsr[family]};
                update.family = family;
                update.table.set(adsr[0], adsr[1], adsr[2], adsr[3]);
                update.ramp.set(adsr[0], adsr[1], adsr[2], adsr[3]);
                update.pending.store(1, std::memory_order_release);
                dirty_shape[family] = false;
            }
    }

    void apply_preset(std::size_t i) {
        const Preset& p{presets[i]};
        model.family = static_cast<float>(p.family);
        if (p.family != f_string) {
            model.wave[p.family] = static_cast<float>(p.wave);
            const float adsr[4]{p.a, p.d, p.s, p.r};
            std::copy(adsr, adsr + 4, model.adsr[p.family]);
        }
        if (p.family == f_fm) {
            model.ratio = p.ratio;
            model.index = p.index;
        }
        if (p.family == f_string) {
            model.ring = p.ring;
            model.mute = p.mute;
        }
        model.delay_on = p.delay;
        model.reverb_on = p.reverb;
        all_changed();
        say(std::string{"preset "} + std::to_string(i + 1) + ": " + p.name);
    }

    // --- demo -------------------------------------------------------------------

    void toggle_demo() {
        demo = !demo;
        if (demo) {
            model.wave[f_simple] = 4;
            const float pad[4]{0.5f, 0.4f, 0.75f, 1.4f}, keys[4]{0.005f, 0.3f, 0.25f, 0.5f};
            std::copy(pad, pad + 4, model.adsr[f_simple]);
            std::copy(keys, keys + 4, model.adsr[f_fm]);
            model.wave[f_fm] = 0;
            model.ratio = 3.0f;
            model.index = 1.2f;
            model.ring = 2.5f;
            model.mute = 0.15f;
            model.delay_on = 1;
            model.delay_ms = 312;
            model.delay_feedback = 0.35f;
            model.delay_mix = 0.25f;
            model.reverb_on = 1;
            model.reverb_s = 2.2f;
            model.reverb_mix = 0.3f;
            all_changed();
            demo_step = 0;
            demo_next = steady::now();
            say("demo: string bass, pad with the ramp envelope, FM arpeggio - one Synth, three voice types");
        } else {
            for (const Ending& e : demo_endings)
                note_off(from_demo, e.note);
            demo_endings.clear();
            say("demo stopped");
        }
    }

    void demo_play(int note, int velocity, uint8_t kind, int steps, steady::time_point now, milliseconds step) {
        note_on(from_demo, note, velocity, kind);
        demo_endings.push_back({note, now + step * steps - milliseconds(20)});
    }

    void run_demo(steady::time_point now) {
        for (std::size_t i{0}; i < demo_endings.size();)
            if (now >= demo_endings[i].at) {
                note_off(from_demo, demo_endings[i].note);
                demo_endings.erase(demo_endings.begin() + static_cast<long>(i));
            } else {
                ++i;
            }
        if (!demo || now < demo_next)
            return;

        static constexpr int roots[4]{45, 41, 48, 43};                          // A, F, C, G
        static constexpr int chords[4][3]{{57, 60, 64}, {57, 60, 65}, {55, 60, 64}, {55, 59, 62}};
        static constexpr int pattern[16]{0, 1, 2, 3, 2, 1, 2, 3, 4, 3, 2, 3, 2, 1, 2, 1};
        const milliseconds step{156};
        const int bar{demo_step / 16 % 4}, position{demo_step % 16};

        if (position == 0)
            for (int note : chords[bar])
                demo_play(note, 60, k_simple_ramp, 15, now, step);
        if (position == 0 || position == 6 || position == 8 || position == 14)
            demo_play(roots[bar] - (position == 6 || position == 14 ? 0 : 12) + 12, 110, k_string, 3, now, step);
        const int tone{pattern[position]};
        demo_play(chords[bar][tone % 3] + 12 + 12 * (tone / 3), 80 + 10 * (position % 4 == 0), k_fm_table, 1, now, step);

        ++demo_step;
        demo_next += step;
        if (now - demo_next > milliseconds(500))
            demo_next = now + step;
    }

    // --- commands -----------------------------------------------------------------

    std::vector<ui::Suggestion> suggestions() const {
        std::vector<ui::Suggestion> list;
        if (prompt.empty() || prompt[0] != '/')
            return list;
        const std::size_t space{prompt.find(' ')};
        const std::string word{prompt.substr(0, space)};
        if (space != std::string::npos && (word == "/midi" || (word == "/audio" && audio))) {
            const std::string typed{lower(prompt.substr(space + 1))};
            for (const auto& [id, name] : word == "/midi" ? midi.inputs : audio->outputs)
                if (lower(name).find(typed) != std::string::npos || std::to_string(id) == typed)
                    list.push_back({word + " " + std::to_string(id), "", name});
            if (!list.empty())
                return list;
        }
        for (const CommandSpec& spec : command_specs) {
            const std::string_view name{spec.name};
            if (space == std::string::npos ? name.substr(0, word.size()) == word : name == word)
                list.push_back({spec.name, spec.arguments, spec.what});
        }
        return list;
    }

    static bool number(const std::string& text, float& value) {
        char* end{nullptr};
        value = std::strtof(text.c_str(), &end);
        return end != text.c_str() && *end == '\0';
    }

    // "60", "C4", "f#3".
    static bool note_number(const std::string& text, int& note) {
        float v;
        if (number(text, v)) {
            note = static_cast<int>(v);
            return note >= 0 && note <= 127;
        }
        static constexpr int semitone[7]{9, 11, 0, 2, 4, 5, 7};                 // a b c d e f g
        if (text.empty() || text[0] < 'a' || text[0] > 'g')
            return false;
        std::size_t i{1};
        int s{semitone[text[0] - 'a']};
        if (i < text.size() && (text[i] == '#' || text[i] == 'b'))
            s += text[i++] == '#' ? 1 : -1;
        float octave;
        if (!number(text.substr(i), octave))
            return false;
        note = 12 * (static_cast<int>(octave) + 1) + s;
        return note >= 0 && note <= 127;
    }

    static int family_number(const std::string& word) {
        return word == "simple" ? f_simple : word == "fm" ? f_fm : word == "string" ? f_string : -1;
    }

    // Number or name of a device, as typed after /audio or /midi.
    static void device_argument(const std::vector<std::string>& words, int& id, std::string& wanted) {
        float number_typed;
        if (words.size() == 2 && number(words[1], number_typed) && number_typed >= 0) {
            id = static_cast<int>(number_typed);
            return;
        }
        for (std::size_t i{1}; i < words.size(); ++i)
            wanted += (i > 1 ? " " : "") + words[i];
    }

    void choose_midi(const std::vector<std::string>& words) {
        release_source(from_midi);
        pedal = false;
        if (model.hold == 0)
            release_sustained();
        if (words.size() == 2 && words[1] == "off") {
            midi.close();
            use_midi = false;
            return say("MIDI input off");
        }
        int id{-1};
        std::string wanted;
        device_argument(words, id, wanted);
        use_midi = true;
        midi_checked = steady::now();
        if (midi.open(wanted, id))
            say("MIDI input: " + midi.name);
        else if (midi.inputs.empty())
            say("no MIDI input device found; it is opened as soon as one is connected");
        else
            say("no such MIDI input device (" + std::to_string(midi.inputs.size()) + " found; /midi and a space lists them)");
    }

    void choose_audio(const std::vector<std::string>& words) {
        if (!audio)
            return say("started with --no-audio: there is no sound output to choose");
        int id{-1};
        std::string wanted{words.size() == 1 ? lower(audio->name) : ""};      // no argument: the same device, looked for again
        if (words.size() > 1)
            device_argument(words, id, wanted);
        const std::string before{lower(audio->name)};
        std::string error, second;
        audio->stop();
        if (audio->start(id, audio->latency, error, wanted))
            say("audio: " + audio->name + "   (" + std::to_string(audio->outputs.size()) + " outputs; /audio and a space lists them)");
        else if (audio->start(-1, audio->latency, second, before) || audio->start(-1, audio->latency, second))
            say(error + "; still on " + audio->name);
        else
            say("no sound output: " + second);
        audio_name = audio->stream ? audio->name : "none";
    }

    void execute(std::string line) {
        line = lower(std::move(line));
        std::vector<std::string> words;
        for (std::size_t i{0}; i < line.size();) {
            while (i < line.size() && line[i] == ' ')
                ++i;
            const std::size_t start{i};
            while (i < line.size() && line[i] != ' ')
                ++i;
            if (i > start)
                words.push_back(line.substr(start, i - start));
        }
        if (words.empty())
            return;
        std::string name{words[0]};
        if (name[0] != '/')
            name = "/" + name;
        const std::size_t n{words.size() - 1};
        const auto arg = [&](std::size_t i) -> const std::string& { return words[i + 1]; };
        float x{}, y{}, z{}, w{};
        const auto usage = [&] {
            for (const CommandSpec& spec : command_specs)
                if (name == spec.name)
                    say(std::string{"usage: "} + spec.name + " " + spec.arguments);
        };
        const int family{static_cast<int>(model.family)};

        if (name == "/voice" && n == 1 && family_number(arg(0)) >= 0) {
            model.family = static_cast<float>(family_number(arg(0)));
            all_changed();
            say("new notes play the voice type: " + std::string{ui::kind_name(kind_for(127))});
        } else if (name == "/env" && n == 1 && (arg(0) == "table" || arg(0) == "ramp")) {
            model.ramp = arg(0) == "ramp";
            all_changed();
            say(model.ramp != 0 ? "envelope: ADSR_Ramp, one value per block, interpolated" : "envelope: ADSR_LI, read from a table");
        } else if (name == "/wave" && n == 1 && family != f_string) {
            static const char* const names[5]{"sine", "square", "sawup", "sawdown", "triangle"};
            bool found{false};
            for (int i{0}; i < 5; ++i)
                if (arg(0) == names[i]) {
                    model.wave[family] = static_cast<float>(i);
                    found = true;
                }
            if (!found)
                return usage();
            dirty_wave = true;
            say("waveform: " + arg(0));
        } else if (name == "/adsr" && n == 4 && family != f_string && number(arg(0), x) && number(arg(1), y) && number(arg(2), z) && number(arg(3), w)) {
            const float adsr[4]{std::clamp(x, 0.005f, 4.0f), std::clamp(y, 0.005f, 4.0f), std::clamp(z, 0.05f, 1.0f), std::clamp(w, 0.005f, 6.0f)};
            std::copy(adsr, adsr + 4, model.adsr[family]);
            dirty_shape[family] = true;
            say("envelope shape set for the " + std::string{family_names[static_cast<std::size_t>(family)]} + " voice");
        } else if (name == "/fm" && n == 2 && number(arg(0), x) && number(arg(1), y)) {
            model.ratio = std::clamp(x, 0.25f, 12.0f);
            model.index = std::clamp(y, 0.0f, 10.0f);
            dirty_fm = true;
            say("FM: ratio and index set");
        } else if (name == "/string" && n == 2 && number(arg(0), x) && number(arg(1), y)) {
            model.ring = std::clamp(x, 0.2f, 12.0f);
            model.mute = std::clamp(y, 0.02f, 3.0f);
            dirty_string = true;
            say("string: decay times set");
        } else if (name == "/delay" && n == 1 && (arg(0) == "on" || arg(0) == "off")) {
            model.delay_on = arg(0) == "on";
            dirty_delay = true;
            say("delay " + arg(0));
        } else if (name == "/delay" && n == 3 && number(arg(0), x) && number(arg(1), y) && number(arg(2), z)) {
            model.delay_on = 1;
            model.delay_ms = std::clamp(x, 10.0f, 500.0f);
            model.delay_feedback = std::clamp(y, 0.0f, 0.9f);
            model.delay_mix = std::clamp(z, 0.0f, 1.0f);
            dirty_delay = true;
            say("delay on");
        } else if (name == "/reverb" && n == 1 && (arg(0) == "on" || arg(0) == "off")) {
            model.reverb_on = arg(0) == "on";
            dirty_reverb = true;
            say("reverb " + arg(0));
        } else if (name == "/reverb" && n == 2 && number(arg(0), x) && number(arg(1), y)) {
            model.reverb_on = 1;
            model.reverb_s = std::clamp(x, 0.2f, 8.0f);
            model.reverb_mix = std::clamp(y, 0.0f, 1.0f);
            dirty_reverb = true;
            say("reverb on");
        } else if (name == "/split" && n == 1 && arg(0) == "off") {
            model.split = 0;
            say("split off");
        } else if (int note{}; name == "/split" && n == 2 && note_number(arg(0), note) && family_number(arg(1)) >= 0) {
            model.split = static_cast<float>(std::clamp(note, 24, 96));
            model.split_family = static_cast<float>(family_number(arg(1)));
            say("notes below " + note_name(static_cast<int>(model.split)) + " play the " + arg(1) + " voice");
        } else if (name == "/preset" && n == 1) {
            for (std::size_t i{0}; i < std::size(presets); ++i)
                if (arg(0) == presets[i].name)
                    return apply_preset(i);
            usage();
        } else if (name == "/volume" && n == 1 && number(arg(0), x)) {
            model.volume = std::clamp(x, 0.0f, 1.0f);
            dirty_volume = true;
            say("volume set");
        } else if (name == "/octave" && n == 1 && number(arg(0), x)) {
            release_keys();
            model.octave = std::clamp(std::round(x), -3.0f, 3.0f);
            say("the key a plays " + note_name(60 + 12 * static_cast<int>(model.octave)));
        } else if (name == "/velocity" && n == 1 && number(arg(0), x)) {
            model.velocity = std::clamp(std::round(x), 1.0f, 127.0f);
            say("velocity set");
        } else if (name == "/hold" && n == 0) {
            model.hold = model.hold != 0 ? 0.0f : 1.0f;
            if (model.hold == 0 && !pedal)
                release_sustained();
            say(model.hold != 0 ? "hold on" : "hold off");
        } else if (name == "/demo" && n == 0) {
            toggle_demo();
        } else if (name == "/midi") {
            choose_midi(words);
        } else if (name == "/audio") {
            choose_audio(words);
        } else if (name == "/panic" && n == 0) {
            panic();
            say("silence");
        } else if (name == "/help" && n == 0) {
            help = true;
        } else if ((name == "/quit" || name == "/exit" || name == "/q") && n == 0) {
            quit = true;
        } else {
            bool known{false};
            for (const CommandSpec& spec : command_specs)
                known = known || name == spec.name;
            if (known)
                usage();
            else
                say("unknown command: " + words[0] + "   (/help lists them)");
        }
    }

    // --- input ------------------------------------------------------------------------

    void set_typing(bool on, std::string start = "") {
        typing = on;
        prompt = std::move(start);
        suggestion = 0;
        if (on)
            release_keys();
        terminal.report_releases(!on);
    }

    void step_selected(int n) {
        Param& p{params[static_cast<std::size_t>(selected)]};
        if (p.v == &model.octave)
            release_keys();
        p.step(n);
        changed(p);
    }

    void key_typing(const term::Event& e) {
        if (e.action == term::Event::release)
            return;
        const std::vector<ui::Suggestion> list{suggestions()};
        const auto complete = [&] {
            if (list.empty())
                return false;
            const ui::Suggestion& s{list[static_cast<std::size_t>(std::clamp(suggestion, 0, static_cast<int>(list.size()) - 1))]};
            const bool same{prompt == s.name};
            prompt = s.name + (s.arguments.empty() ? "" : " ");
            suggestion = 0;
            return !same && !s.arguments.empty();       // true: the arguments are still to be typed
        };

        switch (e.code) {
        case term::Event::escape:
            set_typing(false);
            break;
        case term::Event::enter:
            if (prompt.find(' ') == std::string::npos && complete())
                break;
            {
                // A list of devices: the selected one is taken, unless nothing was typed or selected.
                const bool device_list{!list.empty() && list.front().arguments.empty() && list.front().name.find(' ') != std::string::npos
                                       && (suggestion > 0 || prompt.back() != ' ')};
                const std::string line{device_list ? list[static_cast<std::size_t>(std::clamp(suggestion, 0, static_cast<int>(list.size()) - 1))].name : prompt};
                set_typing(false);
                execute(line);
            }
            break;
        case term::Event::tab:
            complete();
            break;
        case term::Event::up:
            suggestion = std::max(suggestion - 1, 0);
            break;
        case term::Event::down:
            suggestion = std::min(suggestion + 1, std::max(static_cast<int>(list.size()) - 1, 0));
            break;
        case term::Event::backspace:
            while (!prompt.empty() && (static_cast<unsigned char>(prompt.back()) & 0xc0) == 0x80)
                prompt.pop_back();
            if (!prompt.empty())
                prompt.pop_back();
            if (prompt.empty())
                set_typing(false);
            suggestion = 0;
            break;
        case term::Event::character:
            if (e.ctrl) {
                if (e.base == 'c' || e.base == 'u')
                    set_typing(false);
            } else if (e.ch >= 32 && e.ch < 127 && prompt.size() < 120 && !(e.ch == '/' && prompt == "/")) {
                prompt += static_cast<char>(e.ch);
                suggestion = 0;
            }
            break;
        default:
            break;
        }
    }

    void key_playing(const term::Event& e) {
        const bool down{e.action != term::Event::release};
        const bool pressed{e.action == term::Event::press};

        if (e.code == term::Event::character) {
            const char32_t base{e.base >= 'A' && e.base <= 'Z' ? e.base + 32 : e.base};
            if (e.ctrl) {
                if (pressed && (base == 'c' || base == 'q' || base == 'd'))
                    quit = true;
                return;
            }
            if (e.alt)
                return;
            if (down && (e.ch == '/' || e.ch == ':'))
                return set_typing(true, "/");
            if (down && e.ch == '?') {
                help = true;
                return;
            }

            const int semitone{base < 128 ? ui::key_semitone(base) : -1};
            if (semitone >= 0) {
                const std::size_t key{static_cast<std::size_t>(base)};
                if (!down) {
                    note_off(from_keys, key_note[key]);
                    key_note[key] = -1;
                } else if (key_note[key] < 0) {
                    key_note[key] = 60 + 12 * static_cast<int>(model.octave) + semitone;
                    note_on(from_keys, key_note[key], static_cast<int>(model.velocity));
                    key_until[key] = steady::now() + milliseconds(600);     // longer than the delay before a key repeats
                } else if (!terminal.key_releases) {
                    key_until[key] = steady::now() + milliseconds(120);     // the key repeats: it is still held
                }
                return;
            }
            if (!pressed)
                return;
            if (e.ch >= '1' && e.ch <= '8')
                return apply_preset(static_cast<std::size_t>(e.ch - '1'));
            switch (base) {
            case 'x': execute("/octave " + std::to_string(static_cast<int>(model.octave) - 1)); break;
            case 'c': execute("/octave " + std::to_string(static_cast<int>(model.octave) + 1)); break;
            case ' ': execute("/hold"); break;
            case 'm': toggle_demo(); break;
            default: break;
            }
            return;
        }

        if (!down)
            return;
        const int count{static_cast<int>(params.size())};
        switch (e.code) {
        case term::Event::up: selected = (selected + count - 1) % count; break;
        case term::Event::down: selected = (selected + 1) % count; break;
        case term::Event::left: step_selected(e.shift ? -5 : -1); break;
        case term::Event::right: step_selected(e.shift ? 5 : 1); break;
        case term::Event::tab: {
            const int group{params[static_cast<std::size_t>(selected)].group};
            const int wanted{(group + (e.shift ? 2 : 1)) % 3};
            for (int i{0}; i < count; ++i)
                if (params[static_cast<std::size_t>(i)].group == wanted) {
                    selected = i;
                    break;
                }
            break;
        }
        case term::Event::page_up: execute("/octave " + std::to_string(static_cast<int>(model.octave) + 1)); break;
        case term::Event::page_down: execute("/octave " + std::to_string(static_cast<int>(model.octave) - 1)); break;
        case term::Event::enter: set_typing(true, "/"); break;
        case term::Event::escape:
            panic();
            say("silence");
            break;
        default: break;
        }
    }

    void mouse(const term::Event& e) {
        using ui::Target;
        const Target* piano{screen.target_at(e.x, e.y, Target::piano)};
        const Target* slider{screen.target_at(e.x, e.y, Target::slider)};
        const Target* row{slider ? slider : screen.target_at(e.x, e.y, Target::param)};

        if (e.button == term::Event::wheel_up || e.button == term::Event::wheel_down) {
            if (row) {
                selected = row->index;
                step_selected(e.button == term::Event::wheel_up ? 1 : -1);
            }
            return;
        }
        if (e.button != term::Event::left_button)
            return;

        if (e.action == term::Event::release) {
            note_off(from_mouse, mouse_note);
            mouse_note = -1;
            dragged = -1;
            return;
        }

        // Pressed, or moved with the button down.
        if (dragged >= 0 || (slider && !e.motion)) {
            if (!e.motion)
                dragged = slider->index;
            for (const Target& t : screen.targets)
                if (t.type == Target::slider && t.index == dragged) {
                    selected = dragged;
                    Param& p{params[static_cast<std::size_t>(selected)]};
                    p.set_position(static_cast<float>(e.x - t.x0) / static_cast<float>(std::max(t.x1 - t.x0 - 1, 1)));
                    changed(p);
                    dragged = selected;
                }
            return;
        }
        if (piano && (mouse_note >= 0 || !e.motion)) {
            if (piano->index != mouse_note) {
                note_off(from_mouse, mouse_note);
                mouse_note = piano->index;
                note_on(from_mouse, mouse_note, static_cast<int>(model.velocity));
            }
            return;
        }
        if (row && !e.motion) {
            selected = row->index;
            const Param& p{params[static_cast<std::size_t>(selected)]};
            if (p.type == Param::toggle || p.type == Param::choice)
                step_selected(1);
        }
    }

    void handle(const term::Event& e) {
        if (e.type == term::Event::mouse) {
            if (!help)
                mouse(e);
            return;
        }
        if (help) {
            if (e.action == term::Event::press && e.code != term::Event::other)
                help = false;
            return;
        }
        if (typing)
            key_typing(e);
        else
            key_playing(e);
    }

    void midi_message(uint8_t status, uint8_t d1, uint8_t d2) {
        switch (status & 0xf0) {
        case 0x90:
            if (d2 > 0) {
                note_on(from_midi, d1, d2);
                break;
            }
            [[fallthrough]];
        case 0x80:
            note_off(from_midi, d1);
            break;
        case 0xb0:
            if (d1 == 64) {                             // sustain pedal
                pedal = d2 >= 64;
                if (!pedal && model.hold == 0)
                    release_sustained();
            } else if (d1 == 1) {                       // modulation wheel: FM index
                model.index = static_cast<float>(d2) / 127.0f * 10.0f;
                dirty_fm = true;
            } else if (d1 == 7) {
                model.volume = static_cast<float>(d2) / 127.0f;
                dirty_volume = true;
            } else if (d1 == 123) {
                panic();
            }
            break;
        default:
            break;
        }
    }

    // --- the loop -----------------------------------------------------------------------

    void timers(steady::time_point now) {
        // Without key releases a note ends when its key has stopped repeating.
        if (!terminal.key_releases && !typing)
            for (std::size_t key{0}; key < 128; ++key)
                if (key_note[key] >= 0 && now >= key_until[key]) {
                    note_off(from_keys, key_note[key]);
                    key_note[key] = -1;
                }
        run_demo(now);
        // A MIDI device may be connected or removed at any time.
        if (use_midi && now - midi_checked > milliseconds(2000)) {
            midi_checked = now;
            if (!midi.stream) {
                if (midi.changed() && midi.open())
                    say("MIDI input: " + midi.name);
            } else if (!midi.present()) {
                const std::string gone{midi.name};
                release_source(from_midi);
                pedal = false;
                if (model.hold == 0)
                    release_sustained();
                midi.close();
                say("MIDI device removed: " + gone);
            }
        }
    }

    void draw() {
        const steady::time_point now{steady::now()};
        if (term::resized.exchange(false)) {
            terminal.update_size();
            screen.canvas.resize(terminal.cols, terminal.rows);
            terminal.put("\x1b[2J");
        }

        ui::View view;
        view.model = &model;
        view.params = &params;
        view.selected = selected;
        for (std::size_t i{0}; i < n_voices; ++i)
            view.slots[i] = SlotView::unpack(engine.slot_view[i].load(std::memory_order_relaxed));
        const uint32_t pos{engine.scope_pos.load(std::memory_order_acquire)};
        for (std::size_t i{0}; i < view.wave.size(); ++i)
            view.wave[i] = engine.scope[(pos + AudioEngine::scope_length - view.wave.size() + i) % AudioEngine::scope_length].load(std::memory_order_relaxed);
        view.peak = engine.peak.load(std::memory_order_relaxed);
        const uint32_t clipped{engine.clipped.load(std::memory_order_relaxed)};
        if (clipped != clipped_seen) {
            clipped_seen = clipped;
            clipped_at = now;
        }
        view.clipping = clipped != 0 && now - clipped_at < milliseconds(500);
        view.block_us = engine.block_us.load(std::memory_order_relaxed);
        if (now - max_read > milliseconds(3000)) {      // the largest block of the last three seconds
            shown_max_us = engine.block_us_max.exchange(0, std::memory_order_relaxed);
            max_read = now;
        }
        view.block_us_max = std::max(shown_max_us, engine.block_us_max.load(std::memory_order_relaxed));
        view.xruns = engine.xruns.load(std::memory_order_relaxed);
        view.midi = midi.name;
        view.audio = audio_name;
        view.key_releases = terminal.key_releases;
        view.demo = demo;
        view.typing = typing;
        view.prompt = prompt;
        if (typing)
            view.suggestions = suggestions();
        view.suggestion = std::clamp(suggestion, 0, std::max(static_cast<int>(view.suggestions.size()) - 1, 0));
        view.message = message;
        view.message_fresh = now - message_at < milliseconds(5000);
        view.help = help;

        screen.draw(view);
        terminal.put(screen.canvas.render(terminal.truecolor));
    }

    void run(long frames_to_show) {
        say("audio: " + audio_name);
        auto last_frame{steady::now() - milliseconds(100)};
        long frames{0};
        while (!quit && !term::terminated.load()) {
            for (const term::Event& e : terminal.read(3))
                handle(e);
            midi.poll([this](uint8_t status, uint8_t d1, uint8_t d2) { midi_message(status, d1, d2); });
            const steady::time_point now{steady::now()};
            timers(now);
            flush();
            if (now - last_frame >= milliseconds(33)) {
                draw();
                last_frame = now;
                if (frames_to_show > 0 && ++frames >= frames_to_show)
                    quit = true;
            }
        }
        send({Command::all_off});
    }
};

int main(int argc, char** argv) {
    bool with_audio{true}, with_midi{true};
    int device{-1};
    double latency_ms{10};
    long frames_to_show{0};
    for (int i{1}; i < argc; ++i) {
        const std::string_view a{argv[i]};
        if (a == "--no-audio") {
            with_audio = false;
        } else if (a == "--no-midi") {
            with_midi = false;
        } else if (a == "--list-devices") {
            Audio::list();
            return 0;
        } else if (a == "--device" && i + 1 < argc) {
            device = std::atoi(argv[++i]);
        } else if (a == "--latency" && i + 1 < argc) {
            latency_ms = std::atof(argv[++i]);
        } else if (a == "--frames" && i + 1 < argc) {
            frames_to_show = std::atol(argv[++i]);
        } else {
            std::printf("synth-tui: the synthesis engine played from a terminal\n\n"
                        "  --list-devices   list the output devices and exit\n"
                        "  --device N       use output device N instead of the default one\n"
                        "  --latency MS     latency asked of the sound system (default 10)\n"
                        "  --no-audio       render without a sound device (the display still works)\n"
                        "  --no-midi        do not open a MIDI input device (/midi opens one later)\n"
                        "  --frames N       draw N frames and exit (for tests)\n\n"
                        "Inside: ? shows the keys, / starts a command, ctrl-c leaves.\n");
            return a == "--help" || a == "-h" ? 0 : 2;
        }
    }

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        std::fprintf(stderr, "synth-tui has to be started in a terminal.\n");
        return 1;
    }

    // The sound libraries write their warnings to the standard error stream,
    // which would end on the screen. It is closed while the application runs.
    std::fflush(stderr);
    const int saved_stderr{dup(STDERR_FILENO)};
    const int null{open("/dev/null", O_WRONLY)};
    dup2(null, STDERR_FILENO);
    close(null);
    const auto restore_stderr = [saved_stderr] {
        dup2(saved_stderr, STDERR_FILENO);
        close(saved_stderr);
    };

    Audio audio;
    SilentAudio silent;
    std::string audio_name{"no sound device (--no-audio)"};
    if (with_audio) {
        std::string error;
        if (!audio.start(device, latency_ms / 1000.0, error)) {
            restore_stderr();
            std::fprintf(stderr, "The sound output could not be started: %s.\nTry --list-devices and --device N, or --no-audio.\n", error.c_str());
            return 1;
        }
        audio_name = audio.name;
    } else {
        silent.start();
    }

    static App app;
    if (!app.terminal.start()) {
        audio.stop();
        silent.stop();
        restore_stderr();
        std::fprintf(stderr, "The terminal could not be set up.\n");
        return 1;
    }
    app.use_midi = with_midi;
    app.audio = with_audio ? &audio : nullptr;
    app.audio_name = audio_name;
    app.run(frames_to_show);

    std::this_thread::sleep_for(milliseconds(80));      // the notes are released before the sound stops
    app.terminal.stop();
    app.midi.stop();
    audio.stop();
    silent.stop();
    restore_stderr();
    return 0;
}
