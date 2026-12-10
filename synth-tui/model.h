// What the user can set, and how each setting is shown and changed.
#ifndef SYNTH_TUI_MODEL_H
#define SYNTH_TUI_MODEL_H

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "engine.h"

struct Model {
    // Sound. Choices are kept as numbers, like every other setting.
    float family{f_fm};
    float ramp{0};                              // 0: ADSR_LI (table), 1: ADSR_Ramp
    float wave[2]{4, 0};                        // simple, FM carrier; position in wave_names
    float adsr[2][4]{{0.02f, 0.2f, 0.7f, 0.4f}, {0.005f, 0.8f, 0.35f, 0.6f}};
    float ratio{1.0f}, index{1.6f};
    float ring{4.0f}, mute{0.1f};

    // Effects.
    float delay_on{0}, delay_ms{280}, delay_feedback{0.4f}, delay_mix{0.3f};
    float reverb_on{1}, reverb_s{1.8f}, reverb_mix{0.22f};

    // Playing.
    float volume{0.8f};
    float octave{0};                            // the key `a` plays C4 + 12 * octave
    float velocity{100};
    float split{0};                             // 0: off, otherwise the lowest note of the upper part
    float split_family{f_string};               // voice of the notes below the split
    float hold{0};
};

inline std::string note_name(int note) {
    static const char* const names[12]{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return std::string{names[note % 12]} + std::to_string(note / 12 - 1);
}

struct Param {
    enum Type { choice, toggle, value, whole, split_note };
    enum Sync { none, wave, shape, fm, string, delay, reverb, volume };

    const char* name;
    Type type;
    float* v;
    float lo{0}, hi{1};
    bool log{false};
    const char* unit{""};
    std::vector<const char*> names{};
    Sync sync{none};
    int group{0};                               // 0: sound, 1: effects, 2: play

    std::string text() const {
        char buffer[32];
        switch (type) {
        case choice: return names[static_cast<std::size_t>(*v)];
        case toggle: return *v != 0 ? "on" : "off";
        case whole:
            std::snprintf(buffer, sizeof buffer, lo < 0 && *v != 0 ? "%+d" : "%d", static_cast<int>(*v));
            return buffer;
        case split_note: return *v == 0 ? "off" : note_name(static_cast<int>(*v));
        case value: break;
        }
        const float x{*v};
        std::snprintf(buffer, sizeof buffer, hi >= 100 ? "%.0f%s%s" : x < 0.0995f && log ? "%.3f%s%s" : "%.2f%s%s",
                      static_cast<double>(x), *unit ? " " : "", unit);
        return buffer;
    }

    // Position of the value between lo and hi, 0 to 1.
    float position() const {
        if (type == toggle)
            return *v != 0 ? 1.0f : 0.0f;
        if (type == choice)
            return names.size() > 1 ? *v / static_cast<float>(names.size() - 1) : 0.0f;
        if (type == split_note)
            return *v == 0 ? 0.0f : (*v - lo) / (hi - lo);
        return log ? std::log(*v / lo) / std::log(hi / lo) : (*v - lo) / (hi - lo);
    }

    void set_position(float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        switch (type) {
        case toggle: *v = t >= 0.5f ? 1.0f : 0.0f; break;
        case choice: *v = std::round(t * static_cast<float>(names.size() - 1)); break;
        case whole: *v = std::round(lo + t * (hi - lo)); break;
        case split_note: *v = t <= 0 ? 0.0f : std::round(lo + t * (hi - lo)); break;
        case value: *v = log ? lo * std::pow(hi / lo, t) : lo + t * (hi - lo); break;
        }
    }

    // One step up (n > 0) or down.
    void step(int n) {
        switch (type) {
        case toggle:
            *v = *v != 0 ? 0.0f : 1.0f;
            break;
        case choice: {
            const int count{static_cast<int>(names.size())};
            *v = static_cast<float>(((static_cast<int>(*v) + n) % count + count) % count);
            break;
        }
        case whole:
            *v = std::clamp(*v + static_cast<float>(n), lo, hi);
            break;
        case split_note:
            if (*v == 0)
                *v = n > 0 ? 60.0f : 0.0f;
            else
                *v = *v + static_cast<float>(n) < lo ? 0.0f : std::min(*v + static_cast<float>(n), hi);
            break;
        case value:
            set_position(position() + static_cast<float>(n) / 40.0f);
            break;
        }
    }
};

inline const std::vector<const char*> family_names{"simple", "FM", "string"};
inline const std::vector<const char*> envelope_names{"table", "ramp"};
inline const std::vector<const char*> wave_names{"sine", "square", "saw up", "saw down", "triangle"};

// The settings that apply to the selected voice, in the order in which they are shown.
inline std::vector<Param> parameters(Model& m) {
    using P = Param;
    std::vector<Param> list;
    const int family{static_cast<int>(m.family)};

    list.push_back({"voice", P::choice, &m.family, 0, 2, false, "", family_names});
    if (family != f_string) {
        float* adsr{m.adsr[family]};
        list.push_back({"envelope", P::choice, &m.ramp, 0, 1, false, "", envelope_names});
        list.push_back({family == f_fm ? "carrier" : "waveform", P::choice, &m.wave[family], 0, 4, false, "", wave_names, P::wave});
        if (family == f_fm) {
            list.push_back({"ratio", P::value, &m.ratio, 0.25f, 12, true, "", {}, P::fm});
            list.push_back({"index", P::value, &m.index, 0, 10, false, "", {}, P::fm});
        }
        list.push_back({"attack", P::value, &adsr[0], 0.005f, 4, true, "s", {}, P::shape});
        list.push_back({"decay", P::value, &adsr[1], 0.005f, 4, true, "s", {}, P::shape});
        list.push_back({"sustain", P::value, &adsr[2], 0.05f, 1, false, "", {}, P::shape});
        list.push_back({"release", P::value, &adsr[3], 0.005f, 6, true, "s", {}, P::shape});
    } else {
        list.push_back({"ring", P::value, &m.ring, 0.2f, 12, true, "s", {}, P::string});
        list.push_back({"mute", P::value, &m.mute, 0.02f, 3, true, "s", {}, P::string});
    }

    list.push_back({"delay", P::toggle, &m.delay_on, 0, 1, false, "", {}, P::delay, 1});
    list.push_back({"time", P::value, &m.delay_ms, 10, 500, true, "ms", {}, P::delay, 1});
    list.push_back({"feedback", P::value, &m.delay_feedback, 0, 0.9f, false, "", {}, P::delay, 1});
    list.push_back({"mix", P::value, &m.delay_mix, 0, 1, false, "", {}, P::delay, 1});
    list.push_back({"reverb", P::toggle, &m.reverb_on, 0, 1, false, "", {}, P::reverb, 1});
    list.push_back({"decay", P::value, &m.reverb_s, 0.2f, 8, true, "s", {}, P::reverb, 1});
    list.push_back({"mix", P::value, &m.reverb_mix, 0, 1, false, "", {}, P::reverb, 1});

    list.push_back({"volume", P::value, &m.volume, 0, 1, false, "", {}, P::volume, 2});
    list.push_back({"octave", P::whole, &m.octave, -3, 3, false, "", {}, P::none, 2});
    list.push_back({"velocity", P::whole, &m.velocity, 1, 127, false, "", {}, P::none, 2});
    list.push_back({"split at", P::split_note, &m.split, 24, 96, false, "", {}, P::none, 2});
    list.push_back({"below it", P::choice, &m.split_family, 0, 2, false, "", family_names, P::none, 2});
    list.push_back({"hold", P::toggle, &m.hold, 0, 1, false, "", {}, P::none, 2});
    return list;
}

#endif
