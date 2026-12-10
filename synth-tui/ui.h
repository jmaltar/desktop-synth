// Draws the screen: waveform, spectrum, slots, settings, keyboard, status and
// the command line.
#ifndef SYNTH_TUI_UI_H
#define SYNTH_TUI_UI_H

#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <string>
#include <vector>

#include "model.h"
#include "term.h"

namespace ui {

using term::Rgb;

inline constexpr Rgb accent{217, 119, 87};
inline constexpr Rgb text{232, 230, 227};
inline constexpr Rgb dim{150, 147, 140};
inline constexpr Rgb faint{98, 96, 92};
inline constexpr Rgb edge{78, 76, 73};
inline constexpr Rgb good{152, 195, 121};
inline constexpr Rgb warn{229, 192, 123};
inline constexpr Rgb bad{224, 108, 117};
inline constexpr Rgb white{240, 238, 230};
inline constexpr Rgb black{24, 23, 22};
inline constexpr Rgb family_color[3]{{97, 175, 239}, {198, 120, 221}, {152, 195, 121}};

inline Rgb kind_color(uint8_t kind) {
    const Rgb base{family_color[family_of(kind)]};
    return kind == k_simple_ramp || kind == k_fm_ramp ? term::mix(base, white, 0.35f) : base;
}

inline const char* kind_name(uint8_t kind) {
    static const char* const names[kind_count]{"simple, table", "simple, ramp", "FM, table", "FM, ramp", "string"};
    return names[kind];
}

// Computer keys that play notes, in semitones above the lowest one.
inline int key_semitone(char32_t key) {
    switch (key) {
    case 'a': return 0;  case 'w': return 1;  case 's': return 2;  case 'e': return 3;
    case 'd': return 4;  case 'f': return 5;  case 't': return 6;  case 'g': return 7;
    case 'z': case 'y': return 8;
    case 'h': return 9;  case 'u': return 10; case 'j': return 11; case 'k': return 12;
    case 'o': return 13; case 'l': return 14; case 'p': return 15;
    default: return -1;
    }
}
inline constexpr char key_labels[16]{'a', 'w', 's', 'e', 'd', 'f', 't', 'g', 'z', 'h', 'u', 'j', 'k', 'o', 'l', 'p'};

struct Suggestion {
    std::string name, arguments, what;
};

// Everything the screen shows.
struct View {
    Model* model{};
    std::vector<Param>* params{};
    int selected{0};

    std::array<SlotView, n_voices> slots{};
    std::array<float, 4096> wave{};         // the newest samples of the output, oldest first
    float peak{0};
    bool clipping{false};
    float block_us{0}, block_us_max{0};
    uint32_t xruns{0};
    std::string midi{};
    std::string audio{};
    bool key_releases{false};
    bool demo{false};

    bool typing{false};
    std::string prompt{};
    std::vector<Suggestion> suggestions{};
    int suggestion{0};
    std::string message{};
    bool message_fresh{false};
    bool help{false};
};

// Where a click lands.
struct Target {
    enum Type { piano, param, slider } type;
    int x0, y0, x1, y1;                     // x1, y1 exclusive
    int index;                              // note or position in the list of settings
};

class Screen {
public:
    term::Canvas canvas;
    std::vector<Target> targets;

    const Target* target_at(int x, int y, Target::Type type) const {
        for (auto it{targets.rbegin()}; it != targets.rend(); ++it)
            if (it->type == type && x >= it->x0 && x < it->x1 && y >= it->y0 && y < it->y1)
                return &*it;
        return nullptr;
    }

    void draw(const View& v) {
        targets.clear();
        canvas.clear();
        const int W{canvas.w}, H{canvas.h};

        if (W < 76 || H < 24) {
            canvas.text(1, 0, "✻ synth", accent, true);
            canvas.text(1, 2, "The window is too small.", text);
            canvas.text(1, 3, "It needs 76 columns and 24 rows; this one has " + std::to_string(W) + " x " + std::to_string(H) + ".", dim);
            return;
        }

        // Rows that are left after the smallest layout go, in this order, to
        // the frame of the command line, the second row of slots, the line of
        // hints, and the waveform.
        int extra{H - 24};
        const bool prompt_box{extra >= 2};
        extra -= prompt_box ? 2 : 0;
        const int slot_rows{extra >= 1 ? 2 : 1};
        extra -= slot_rows - 1;
        const bool hints{extra >= 1};
        extra -= hints ? 1 : 0;
        const int scope_rows{2 + std::min(extra, 7)};

        int y{0};
        header(v, W);
        y += 1;
        scope(v, 0, y, W * 3 / 5, scope_rows + 2);
        spectrum(v, W * 3 / 5, y, W - W * 3 / 5, scope_rows + 2);
        y += scope_rows + 2;
        slots(v, 0, y, W, slot_rows + 2);
        y += slot_rows + 2;
        settings(v, 0, y, W, 11);
        y += 11;
        keyboard(v, y, W);
        y += 3;
        status(v, y, W);
        y += 1;
        const int prompt_y{y};
        prompt(v, y, W, prompt_box);
        y += prompt_box ? 3 : 1;
        if (hints)
            hint_line(y, W);

        if (v.typing && !v.suggestions.empty())
            suggestions(v, prompt_y, W);
        if (v.help)
            help(W, H);
    }

private:
    std::array<float, 256> bars_{};
    float scope_gain_{1};

    // -----------------------------------------------------------------------

    void header(const View& v, int W) {
        const std::string info{"float · 48 kHz · block " + std::to_string(block_length) + " · " + std::to_string(n_voices)
                               + " slots · " + std::to_string(kind_count) + " voice types"};
        const int width{term::Canvas::width_of(info)};
        int x{canvas.text(1, 0, "✻", accent, true)};
        x = canvas.text(x + 1, 0, "synth", text, true);
        for (const char* subtitle : {"· a portable, real-time safe C++ engine, played from the terminal", "· played from the terminal"})
            if (x + 1 + term::Canvas::width_of(subtitle) < W - width - 3) {
                x = canvas.text(x + 1, 0, subtitle, dim);
                break;
            }
        if (W - width - 1 > x + 1)
            canvas.text(W - width - 1, 0, info, faint);
        (void)v;
    }

    // The waveform, drawn with the eight dots of the braille characters.
    void scope(const View& v, int x, int y, int w, int h) {
        canvas.box(x, y, w, h, "waveform", edge, dim);
        const int cols{w - 2}, rows{h - 2};
        const int dots_x{cols * 2}, dots_y{rows * 4};
        const int window{768};
        const int n{static_cast<int>(v.wave.size())};

        // Start at the newest rising zero crossing, so that the picture stands still.
        int start{n - window - 1};
        for (int i{n - window - 1}; i > n - window - 2048 && i > 0; --i)
            if (v.wave[static_cast<std::size_t>(i - 1)] < 0 && v.wave[static_cast<std::size_t>(i)] >= 0) {
                start = i;
                break;
            }

        float largest{0};
        for (int i{0}; i < window; ++i)
            largest = std::max(largest, std::abs(v.wave[static_cast<std::size_t>(start + i)]));
        const float wanted{0.9f / std::max(largest, 0.02f)};
        scope_gain_ += (wanted - scope_gain_) * (wanted < scope_gain_ ? 0.6f : 0.1f);

        std::vector<uint8_t> cells(static_cast<std::size_t>(cols * rows), 0);
        const auto dot = [&](int dx, int dy) {
            if (dx < 0 || dy < 0 || dx >= dots_x || dy >= dots_y)
                return;
            static constexpr uint8_t bit[4][2]{{0x01, 0x08}, {0x02, 0x10}, {0x04, 0x20}, {0x40, 0x80}};
            cells[static_cast<std::size_t>(dy / 4 * cols + dx / 2)] |= bit[dy % 4][dx % 2];
        };
        const auto row_of = [&](float sample) {
            const float t{0.5f - 0.5f * std::clamp(sample * scope_gain_, -1.0f, 1.0f)};
            return static_cast<int>(t * static_cast<float>(dots_y - 1) + 0.5f);
        };

        int previous{row_of(v.wave[static_cast<std::size_t>(start)])};
        for (int dx{0}; dx < dots_x; ++dx) {
            const int from{start + dx * window / dots_x}, to{std::max(from + 1, start + (dx + 1) * window / dots_x)};
            float lowest{1}, highest{-1};
            for (int i{from}; i < to; ++i) {
                lowest = std::min(lowest, v.wave[static_cast<std::size_t>(i)]);
                highest = std::max(highest, v.wave[static_cast<std::size_t>(i)]);
            }
            int top{row_of(highest)}, bottom{row_of(lowest)};
            top = std::min(top, previous);
            bottom = std::max(bottom, previous);
            for (int dy{top}; dy <= bottom; ++dy)
                dot(dx, dy);
            previous = row_of(v.wave[static_cast<std::size_t>(to - 1)]);
        }

        static constexpr Rgb stops[4]{{217, 119, 87}, {224, 108, 150}, {198, 120, 221}, {97, 175, 239}};
        const bool silent{largest < 1e-5f};
        for (int row{0}; row < rows; ++row)
            for (int col{0}; col < cols; ++col) {
                const uint8_t bits{cells[static_cast<std::size_t>(row * cols + col)]};
                if (bits)
                    canvas.set(x + 1 + col, y + 1 + row, static_cast<char32_t>(0x2800 + bits),
                               silent ? faint : term::gradient(stops, 4, static_cast<float>(col) / static_cast<float>(cols - 1)));
            }
    }

    static void fft(std::vector<std::complex<float>>& a) {
        const std::size_t n{a.size()};
        for (std::size_t i{1}, j{0}; i < n; ++i) {
            std::size_t bit{n >> 1};
            for (; j & bit; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
                std::swap(a[i], a[j]);
        }
        for (std::size_t length{2}; length <= n; length <<= 1) {
            const float angle{-2 * std::numbers::pi_v<float> / static_cast<float>(length)};
            const std::complex<float> root{std::cos(angle), std::sin(angle)};
            for (std::size_t i{0}; i < n; i += length) {
                std::complex<float> w{1};
                for (std::size_t k{0}; k < length / 2; ++k) {
                    const std::complex<float> even{a[i + k]}, odd{a[i + k + length / 2] * w};
                    a[i + k] = even + odd;
                    a[i + k + length / 2] = even - odd;
                    w *= root;
                }
            }
        }
    }

    // The spectrum from 30 Hz to 20 kHz on a logarithmic frequency axis.
    void spectrum(const View& v, int x, int y, int w, int h) {
        canvas.box(x, y, w, h, "spectrum", edge, dim);
        const int cols{std::min(w - 2, 256)}, rows{h - 2};
        constexpr std::size_t n{2048};
        std::vector<std::complex<float>> a(n);
        float mean{0};                                  // a constant part would fill the lowest bars
        for (std::size_t i{0}; i < n; ++i)
            mean += v.wave[v.wave.size() - n + i];
        mean /= static_cast<float>(n);
        for (std::size_t i{0}; i < n; ++i) {
            const float hann{0.5f - 0.5f * std::cos(2 * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(n - 1))};
            a[i] = (v.wave[v.wave.size() - n + i] - mean) * hann;
        }
        fft(a);

        static constexpr Rgb stops[5]{{97, 175, 239}, {86, 182, 194}, {152, 195, 121}, {229, 192, 123}, {217, 119, 87}};
        const float lowest_hz{30}, highest_hz{20000};
        for (int col{0}; col < cols; ++col) {
            const float f0{lowest_hz * std::pow(highest_hz / lowest_hz, static_cast<float>(col) / static_cast<float>(cols))};
            const float f1{lowest_hz * std::pow(highest_hz / lowest_hz, static_cast<float>(col + 1) / static_cast<float>(cols))};
            const std::size_t b0{static_cast<std::size_t>(f0 / 48000.0f * n)};
            const std::size_t b1{std::max(b0 + 1, static_cast<std::size_t>(f1 / 48000.0f * n))};
            float magnitude{0};
            for (std::size_t b{b0}; b < b1 && b < n / 2; ++b)
                magnitude = std::max(magnitude, std::abs(a[b]));
            const float db{20 * std::log10(magnitude / (n / 4.0f) + 1e-9f)};
            const float level{std::clamp((db + 72.0f) / 66.0f, 0.0f, 1.0f)};
            float& bar{bars_[static_cast<std::size_t>(col)]};
            bar = std::max(level, bar - 0.05f);

            const int eighths{static_cast<int>(bar * static_cast<float>(rows * 8) + 0.5f)};
            const Rgb color{term::gradient(stops, 5, static_cast<float>(col) / static_cast<float>(cols - 1))};
            for (int row{0}; row < rows; ++row) {
                const int filled{std::clamp(eighths - (rows - 1 - row) * 8, 0, 8)};
                if (filled > 0)
                    canvas.set(x + 1 + col, y + 1 + row, static_cast<char32_t>(0x2580 + filled),
                               term::mix(term::mix(color, black, 0.45f), color, bar));
            }
        }
    }

    // One cell per slot: the note, colored by its voice type, and its level.
    void slots(const View& v, int x, int y, int w, int h) {
        int in_use{0};
        for (const SlotView& s : v.slots)
            in_use += s.note != -1;
        canvas.box(x, y, w, h, "slots  " + std::to_string(in_use) + " of " + std::to_string(n_voices), edge, dim);

        const int rows{h - 2};
        const int per_row{n_voices / rows};
        const int cell{(w - 2) / per_row};
        for (int i{0}; i < n_voices; ++i) {
            const SlotView& s{v.slots[static_cast<std::size_t>(i)]};
            const int cx{x + 1 + (i % per_row) * cell + (w - 2 - per_row * cell) / 2}, cy{y + 1 + i / per_row};
            if (s.note == -1) {
                canvas.text(cx + 1, cy, "·", faint);
                continue;
            }
            const Rgb color{s.fading ? bad : kind_color(s.kind)};
            const Rgb shown{s.held ? color : term::mix(color, black, 0.35f)};
            const int name_end{canvas.text(cx + (cell >= 6 ? 1 : 0), cy, note_name(s.note), shown, s.held, cell - 1)};
            const int bar{cell - 6};
            if (bar >= 2) {
                const int eighths{static_cast<int>(s.level * static_cast<float>(bar * 8) + 0.5f)};
                for (int k{0}; k < bar; ++k) {
                    const int filled{std::clamp(eighths - k * 8, 0, 8)};
                    canvas.set(cx + 5 + k, cy, filled ? static_cast<char32_t>(0x2590 - filled) : U'·', filled ? shown : edge);
                }
            } else if (name_end < cx + cell - 1) {
                canvas.set(cx + cell - 1, cy, s.held ? U'●' : U'○', shown);
            }
        }
    }

    // Three frames with the settings; the selected one is marked.
    void settings(const View& v, int x, int y, int w, int h) {
        static const char* const titles[3]{"sound", "effects", "play"};
        const int group_of_selected{(*v.params)[static_cast<std::size_t>(v.selected)].group};
        const int widths[3]{w / 3, w / 3, w - 2 * (w / 3)};
        int bx{x};
        for (int group{0}; group < 3; ++group) {
            const int bw{widths[group]};
            const bool active{group == group_of_selected};
            std::string title{titles[group]};
            if (group == 0)
                title += std::string{"  "} + kind_name(kind_of(static_cast<uint8_t>(v.model->family), v.model->ramp != 0));
            canvas.box(bx, y, bw, h, title, active ? accent : edge, active ? accent : dim);

            int row{0};
            for (std::size_t i{0}; i < v.params->size(); ++i) {
                const Param& p{(*v.params)[i]};
                if (p.group != group)
                    continue;
                const int r{row++};
                const int py{y + 1 + r};
                if (py >= y + h - 1)
                    break;
                const bool selected{static_cast<int>(i) == v.selected};
                const Rgb color{group == 0 ? family_color[static_cast<int>(v.model->family)]
                              : group == 1 ? (r < 4 ? warn : Rgb{86, 182, 194})       // delay, reverb
                              : accent};
                if (selected) {
                    for (int col{bx + 1}; col < bx + bw - 1; ++col)
                        canvas.set_bg(col, py, Rgb{48, 44, 42});
                    canvas.text(bx + 1, py, "▸", accent, true);
                }
                canvas.text(bx + 3, py, p.name, selected ? text : dim, selected, 9);
                const bool off{p.type == Param::toggle && *p.v == 0};
                canvas.text(bx + 12, py, p.text(), off ? faint : selected ? white : text, selected, 9);

                const int sx{bx + 21}, sw{bx + bw - 2 - sx};
                if (sw >= 3 && (p.type == Param::value || p.type == Param::whole || p.type == Param::split_note)) {
                    const int filled{static_cast<int>(p.position() * static_cast<float>(sw - 1) + 0.5f)};
                    for (int k{0}; k < sw; ++k)
                        canvas.set(sx + k, py, k < filled ? U'━' : k == filled ? U'●' : U'─',
                                   k <= filled ? (selected ? color : term::mix(color, black, 0.3f)) : edge);
                    targets.push_back({Target::slider, sx, py, sx + sw, py + 1, static_cast<int>(i)});
                } else if (sw >= 3 && p.type == Param::choice) {
                    const int count{static_cast<int>(p.names.size())};
                    for (int k{0}; k < count && k < sw; ++k)
                        canvas.set(sx + k, py, k == static_cast<int>(*p.v) ? U'◆' : U'◇',
                                   k == static_cast<int>(*p.v) ? color : edge);
                } else if (sw >= 3 && p.type == Param::toggle) {
                    canvas.text(sx, py, off ? "○" : "●", off ? edge : color);
                }
                targets.push_back({Target::param, bx + 1, py, sx, py + 1, static_cast<int>(i)});
            }
            bx += bw;
        }
    }

    static bool is_black(int note) {
        const int s{note % 12};
        return s == 1 || s == 3 || s == 6 || s == 8 || s == 10;
    }

    // A piano of three rows. Keys that sound have the color of their voice type.
    void keyboard(const View& v, int y, int W) {
        const int base{60 + 12 * static_cast<int>(v.model->octave)};
        const int n_white{std::min((W - 2) / 3, 52)};
        int first{base - 12};
        while (first + n_white * 12 / 7 > 126)
            first -= 12;
        first = std::max(first, 0);
        const int left{(W - 3 * n_white) / 2};

        // Loudest sounding voice of every note.
        struct Lit { float level{-1}; uint8_t kind{}; bool held{}; };
        std::array<Lit, 128> lit{};
        for (const SlotView& s : v.slots)
            if (s.note >= 0 && s.note < 128 && (s.held || s.level > lit[static_cast<std::size_t>(s.note)].level))
                lit[static_cast<std::size_t>(s.note)] = {s.held ? 2.0f : s.level, s.kind, s.held};
        const auto key_color = [&](int note, Rgb idle) {
            const Lit& l{lit[static_cast<std::size_t>(note)]};
            if (l.level < 0)
                return idle;
            const Rgb color{kind_color(l.kind)};
            return l.held ? color : term::mix(idle, color, 0.25f + 0.5f * std::min(l.level, 1.0f));
        };
        const auto label = [&](int note) -> char {
            return note >= base && note < base + 16 ? key_labels[note - base] : 0;
        };

        static constexpr int white_semitone[7]{0, 2, 4, 5, 7, 9, 11};
        bool split_marked{v.model->split == 0};
        for (int i{0}; i < n_white; ++i) {
            const int note{first + 12 * (i / 7) + white_semitone[i % 7]};
            if (note > 127)
                break;
            const int x{left + 3 * i};
            const Rgb idle{i % 2 ? Rgb{222, 219, 210} : white};
            const Rgb color{key_color(note, idle)};
            for (int row{0}; row < 3; ++row)
                for (int col{0}; col < 3; ++col) {
                    canvas.set(x + col, y + row, U' ', black);
                    canvas.set_bg(x + col, y + row, color);
                }
            if (const char l{label(note)})
                canvas.set(x + 1, y + 2, static_cast<char32_t>(l), Rgb{40, 38, 36}, true);
            else if (note % 12 == 0)
                canvas.text(x, y + 2, note_name(note), Rgb{150, 146, 138});
            if (!split_marked && note >= static_cast<int>(v.model->split)) {
                canvas.set(x, y + 2, U'▏', accent, true);       // the upper part starts here
                split_marked = true;
            }
            targets.push_back({Target::piano, x, y, x + 3, y + 3, note});
        }
        for (int i{0}; i + 1 < n_white; ++i) {
            const int below{first + 12 * (i / 7) + white_semitone[i % 7]};
            if (i % 7 == 2 || i % 7 == 6 || below + 1 > 127)
                continue;                               // no black key between E and F, B and C
            const int note{below + 1};
            const int x{left + 3 * i + 2};
            const Rgb color{key_color(note, black)};
            for (int row{0}; row < 2; ++row)
                for (int col{0}; col < 2; ++col) {
                    canvas.set(x + col, y + row, U' ', white);
                    canvas.set_bg(x + col, y + row, color);
                }
            if (const char l{label(note)})
                canvas.set(x, y + 1, static_cast<char32_t>(l), lit[static_cast<std::size_t>(note)].level < 0 ? Rgb{190, 186, 178} : black, true);
            targets.push_back({Target::piano, x, y, x + 2, y + 2, note});
        }
    }

    void status(const View& v, int y, int W) {
        const float period_us{static_cast<float>(block_length) / 48000.0f * 1e6f};
        const float load{v.block_us / period_us * 100.0f};
        char buffer[96];

        // Level of the output.
        int x{1};
        const int meter{12};
        const float level{std::clamp((20 * std::log10(v.peak + 1e-6f) + 48.0f) / 48.0f, 0.0f, 1.0f)};
        static constexpr Rgb stops[3]{{152, 195, 121}, {229, 192, 123}, {224, 108, 117}};
        for (int k{0}; k < meter; ++k) {
            const bool on{static_cast<float>(k) < level * static_cast<float>(meter)};
            canvas.set(x + k, y, on ? U'▮' : U'▯', on ? term::gradient(stops, 3, static_cast<float>(k) / static_cast<float>(meter - 1)) : edge);
        }
        x += meter + 1;
        if (v.clipping)
            x = badge(x, y, "LIMIT", bad) + 1;

        std::snprintf(buffer, sizeof buffer, "%.1f%%", static_cast<double>(load));
        x = canvas.text(x, y, "load ", dim);
        x = canvas.text(x, y, buffer, load < 50 ? good : load < 85 ? warn : bad, true);
        std::snprintf(buffer, sizeof buffer, " %.0f µs of %.0f, max %.0f", static_cast<double>(v.block_us),
                      static_cast<double>(period_us), static_cast<double>(v.block_us_max));
        x = canvas.text(x, y, buffer, faint);
        x = canvas.text(x + 2, y, "xruns ", dim);
        x = canvas.text(x, y, std::to_string(v.xruns), v.xruns ? warn : text);
        x = canvas.text(x + 2, y, "midi ", dim);
        x = canvas.text(x, y, v.midi.empty() ? "none" : v.midi, v.midi.empty() ? faint : good, false, 22);
        if (v.model->hold != 0)
            x = badge(x + 2, y, "HOLD", accent);
        if (v.demo)
            x = badge(x + 2, y, "DEMO", family_color[f_fm]);
        const std::string keys{v.key_releases ? "keys: press + release" : "keys: timed notes"};
        if (W - term::Canvas::width_of(keys) - 1 > x + 1)
            canvas.text(W - term::Canvas::width_of(keys) - 1, y, keys, faint);
    }

    int badge(int x, int y, std::string_view label, Rgb color) {
        canvas.set(x, y, U' ', black);
        canvas.set_bg(x, y, color);
        const int end{canvas.text(x + 1, y, label, black, true)};
        for (int col{x + 1}; col <= end; ++col)
            canvas.set_bg(col, y, color);
        canvas.set(end, y, U' ', black);
        return end + 1;
    }

    void prompt(const View& v, int y, int W, bool boxed) {
        const Rgb frame{v.typing ? accent : edge};
        int x{1}, row{y};
        if (boxed) {
            canvas.box(0, y, W, 3, "", frame, frame);
            x = 2;
            row = y + 1;
        }
        x = canvas.text(x, row, ">", v.typing ? accent : dim, true) + 1;
        if (v.typing) {
            x = canvas.text(x, row, v.prompt, text, false, W - x - 3);
            canvas.set(x, row, U' ', text);
            canvas.set_bg(x, row, text);                // the cursor
        } else if (!v.message.empty() && v.message_fresh) {
            x = canvas.text(x, row, "●", accent);
            canvas.text(x + 1, row, v.message, text, false, W - x - 4);
        } else {
            canvas.text(x, row, "Play with  a w s e d f t g z h u j k  ·  /  commands  ·  ?  help", faint, false, W - x - 3);
        }
    }

    void hint_line(int y, int W) {
        static const char* const parts[][2]{{"↑↓", "select"}, {"←→", "change"}, {"1-8", "presets"}, {"space", "hold"},
                                            {"x c", "octave"}, {"m", "demo"}, {"esc", "silence"}, {"ctrl-c", "quit"}};
        int x{2};
        for (const auto& part : parts) {
            if (x + term::Canvas::width_of(part[0]) + term::Canvas::width_of(part[1]) + 4 > W)
                break;
            if (x > 2)
                x = canvas.text(x, y, "·", edge) + 1;
            x = canvas.text(x, y, part[0], dim, true);
            x = canvas.text(x + 1, y, part[1], faint) + 1;
        }
    }

    // The commands that match what is typed, above the command line.
    void suggestions(const View& v, int prompt_y, int W) {
        const int count{std::min(static_cast<int>(v.suggestions.size()), 8)};
        const int first{std::clamp(v.suggestion - count + 1, 0, static_cast<int>(v.suggestions.size()) - count)};
        const int width{std::min(W - 2, 78)}, height{count + 2};
        const int x{1}, y{prompt_y - height};
        canvas.fill(x, y, width, height, Rgb{30, 28, 27});
        canvas.box(x, y, width, height, "commands", edge, dim);
        for (int row{0}; row < count; ++row) {
            const Suggestion& s{v.suggestions[static_cast<std::size_t>(first + row)]};
            const bool selected{first + row == v.suggestion};
            if (selected)
                for (int col{x + 1}; col < x + width - 1; ++col)
                    canvas.set_bg(col, y + 1 + row, Rgb{58, 50, 46});
            int tx{canvas.text(x + 2, y + 1 + row, s.name, selected ? accent : text, selected)};
            tx = canvas.text(tx + 1, y + 1 + row, s.arguments, dim, false, 26);
            canvas.text(std::max(tx + 2, x + 36), y + 1 + row, s.what, selected ? text : faint, false, x + width - 2 - std::max(tx + 2, x + 36));
        }
    }

    void help(int W, int H) {
        static const char* const lines[][2]{
            {"a w s e d f t g z h u j k o l p", "play notes, from C upwards (z or y)"},
            {"x  c  ·  PgDn  PgUp", "octave down and up"},
            {"space", "hold the notes (sustain)"},
            {"esc", "release everything, clear the effects"},
            {"↑ ↓  ·  tab", "select a setting, jump to the next frame"},
            {"← →  ·  shift ← →", "change it, in small or large steps"},
            {"1 ... 8", "presets: e-piano, bell, brass, organ, pad, lead, pluck, harp"},
            {"m", "start and stop the demo (three voice types at once)"},
            {"/  or  enter", "type a command; tab completes it"},
            {"mouse", "click the piano, click or scroll a setting"},
            {"ctrl-c", "quit"},
            {"", ""},
            {"/voice simple|fm|string", "voice type of new notes"},
            {"/env table|ramp", "ADSR_LI or ADSR_Ramp"},
            {"/adsr 0.01 0.3 0.6 0.5", "attack, decay, sustain, release"},
            {"/split C4 string", "notes below C4 play another voice type"},
            {"/delay 250 0.4 0.3  ·  /reverb 2 0.3", "effects (or: on, off)"},
        };
        const int count{static_cast<int>(std::size(lines))};
        const int width{std::min(W - 4, 84)}, height{count + 4};
        const int x{(W - width) / 2}, y{std::max(0, (H - height) / 2)};
        canvas.fill(x, y, width, height, Rgb{30, 28, 27});
        canvas.box(x, y, width, height, "help", accent, accent);
        for (int i{0}; i < count; ++i) {
            canvas.text(x + 3, y + 2 + i, lines[i][0], text, true, 38);
            canvas.text(x + 42, y + 2 + i, lines[i][1], dim, false, width - 45);
        }
        canvas.text(x + width - 22, y + height - 1, " any key closes ", faint);
    }
};

}   // namespace ui

#endif
