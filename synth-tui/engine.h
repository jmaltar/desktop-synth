// The audio side of the application: one Synth with five voice types, a delay
// and a reverberator, and what the terminal thread and the audio thread
// exchange.
//
// The engine requires that none of its functions is called while a block is
// being rendered. Therefore the terminal thread never touches the engine. It
// writes commands into a lock-free queue, and the audio callback empties the
// queue before it renders a block. What the terminal shows (slots, level,
// load, waveform) travels the other way through atomic variables.
#ifndef SYNTH_TUI_ENGINE_H
#define SYNTH_TUI_ENGINE_H

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <variant>

#include "synth.h"
#include "karplus_strong.h"
#include "effect.h"

static_assert(std::is_same_v<sample_t, float>, "the application is written for sample_t = float");

inline constexpr std::size_t block_length{64};          // mono samples per rendered block
inline constexpr std::size_t max_delay{24000};          // 0.5 s

using SimpleTable = SimpleVoice<block_length, ADSR_LI>;
using SimpleRamp  = SimpleVoice<block_length, ADSR_Ramp>;
using FMTable     = FMVoice<block_length, ADSR_LI>;
using FMRamp      = FMVoice<block_length, ADSR_Ramp>;
using StringVoice = KarplusStrongVoice<block_length>;

// Position of each voice type in the list is the `kind` of a note.
using Engine = Synth<SimpleTable, SimpleRamp, FMTable, FMRamp, StringVoice>;

enum Kind : uint8_t { k_simple_table, k_simple_ramp, k_fm_table, k_fm_ramp, k_string, kind_count };
enum Family : uint8_t { f_simple, f_fm, f_string, family_count };

constexpr Family family_of(uint8_t kind) { return kind < k_fm_table ? f_simple : kind < k_string ? f_fm : f_string; }
constexpr uint8_t kind_of(uint8_t family, bool ramp) {
    return family == f_simple ? (ramp ? k_simple_ramp : k_simple_table)
         : family == f_fm     ? (ramp ? k_fm_ramp : k_fm_table)
         : k_string;
}

// Single producer, single consumer.
template <typename T, std::size_t N>
struct Queue {
    std::array<T, N> items{};
    std::atomic<std::size_t> head{0}, tail{0};

    bool push(const T& item) {
        const std::size_t t{tail.load(std::memory_order_relaxed)};
        const std::size_t next{(t + 1) % N};
        if (next == head.load(std::memory_order_acquire))
            return false;
        items[t] = item;
        tail.store(next, std::memory_order_release);
        return true;
    }

    bool pop(T& item) {
        const std::size_t h{head.load(std::memory_order_relaxed)};
        if (h == tail.load(std::memory_order_acquire))
            return false;
        item = items[h];
        head.store((h + 1) % N, std::memory_order_release);
        return true;
    }
};

struct Command {
    enum Type : uint8_t { note_on, note_off, all_off, panic, wave, fm, string, delay, reverb, volume };
    Type type{};
    uint8_t a{}, b{}, c{};
    float x{}, y{}, z{};
};

// A new envelope shape for one family. The table of ADSR_LI is computed by
// the terminal thread; the audio thread only copies the finished shape.
struct ShapeUpdate {
    std::atomic<int> pending{0};        // 0: the terminal thread may fill it, 1: the audio thread takes it
    uint8_t family{};
    ADSR_LI_Shape table{};
    ADSR_Ramp<block_length>::Shape ramp{};
};

// State of a slot as shown by the terminal, packed into 32 bits.
struct SlotView {
    int note{-1};
    uint8_t kind{};
    bool held{}, fading{};
    float level{};

    static uint32_t pack(int note, std::size_t kind, bool held, bool fading, float level) {
        const uint32_t l{static_cast<uint32_t>(std::clamp(level, 0.0f, 1.0f) * 255.0f + 0.5f)};
        return static_cast<uint32_t>(note + 1) | static_cast<uint32_t>(kind) << 8
             | static_cast<uint32_t>(held) << 11 | static_cast<uint32_t>(fading) << 12 | l << 16;
    }
    static SlotView unpack(uint32_t p) {
        return {static_cast<int>(p & 0xFF) - 1, static_cast<uint8_t>(p >> 8 & 7),
                (p >> 11 & 1) != 0, (p >> 12 & 1) != 0, static_cast<float>(p >> 16 & 0xFF) / 255.0f};
    }
};

// An ADSR_LI envelope keeps a position in the table of its shape. When the
// shape changes while the envelope runs, the position is moved to the same
// place of the same segment of the new shape, so that it stays inside the
// table and still reaches its end.
inline void retime(ADSR_LI<block_length>& e, uint32_t a, uint32_t ad, uint32_t adr, const ADSR_LI_Shape& now) {
    const auto scale = [](uint32_t pos, uint32_t from, uint32_t to) {
        return from > 0 ? static_cast<uint32_t>(static_cast<uint64_t>(pos) * to / from) : uint32_t{0};
    };
    const uint32_t c{e.counter};
    if (c >= adr)
        e.counter = now.adr_n_samples;
    else if (c < a)
        e.counter = scale(c, a, now.a_n_samples);
    else if (c < ad)
        e.counter = now.a_n_samples + scale(c - a, ad - a, now.ad_n_samples - now.a_n_samples);
    else if (c == ad)
        e.counter = now.ad_n_samples;
    else
        e.counter = std::min(now.ad_n_samples + 1 + scale(c - ad - 1, adr - ad, now.adr_n_samples - now.ad_n_samples),
                             now.adr_n_samples);
}

struct AudioEngine {
    using clock = std::chrono::steady_clock;

    // --- touched by the audio thread only -----------------------------------
    Engine synth;
    Delay<block_length, max_delay> delay;
    Reverb<block_length> reverb;
    bool delay_on{false}, reverb_on{false};
    float reverb_decay{1.5f};
    float volume{0.8f};
    double load_sum_us{0};
    float load_max_us{0};
    uint32_t load_blocks{0};

    // --- shared ---------------------------------------------------------------
    Queue<Command, 2048> commands;
    ShapeUpdate shape_update;

    std::array<std::atomic<uint32_t>, n_voices> slot_view{};
    std::atomic<float> peak{0};                 // largest output sample, decaying
    std::atomic<uint32_t> clipped{0};           // blocks in which the limiter worked
    std::atomic<float> block_us{0};             // mean time of a rendered block
    std::atomic<float> block_us_max{0};         // largest time of a block since the terminal last read it
    std::atomic<uint32_t> xruns{0};
    std::atomic<uint64_t> blocks{0};

    static constexpr std::size_t scope_length{8192};
    std::array<std::atomic<float>, scope_length> scope{};
    std::atomic<uint32_t> scope_pos{0};

    // Renders block_length stereo frames to `out`.
    void process(float* out) {
        const clock::time_point t0{clock::now()};

        Command c;
        while (commands.pop(c))
            apply(c);
        if (shape_update.pending.load(std::memory_order_acquire) == 1) {
            take_shape();
            shape_update.pending.store(0, std::memory_order_release);
        }

        if (delay_on && reverb_on)
            synth(out, delay, reverb);
        else if (delay_on)
            synth(out, delay);
        else if (reverb_on)
            synth(out, reverb);
        else
            synth(out);

        const float us{std::chrono::duration<float, std::micro>(clock::now() - t0).count()};

        // Volume, a soft limit above 0.7, the level and the waveform for the display.
        float block_peak{0};
        bool limited{false};
        uint32_t pos{scope_pos.load(std::memory_order_relaxed)};
        for (std::size_t i{0}; i < block_length; ++i) {
            float v{out[2 * i] * volume};
            const float magnitude{std::abs(v)};
            if (magnitude > 0.7f) {
                v = std::copysign(0.7f + 0.3f * std::tanh((magnitude - 0.7f) / 0.3f), v);
                limited = true;
            }
            out[2 * i] = out[2 * i + 1] = v;
            block_peak = std::max(block_peak, std::abs(v));
            scope[pos].store(v, std::memory_order_relaxed);
            pos = (pos + 1) % scope_length;
        }
        scope_pos.store(pos, std::memory_order_release);
        peak.store(std::max(block_peak, peak.load(std::memory_order_relaxed) * 0.97f), std::memory_order_relaxed);
        if (limited)
            clipped.fetch_add(1, std::memory_order_relaxed);

        for (std::size_t i{0}; i < n_voices; ++i) {
            const auto& slot{synth.slots[i]};
            const float level{std::visit([](const auto& voice) { return static_cast<float>(voice.level()); }, synth.voices[i])};
            slot_view[i].store(SlotView::pack(slot.note, slot.kind, slot.held, slot.fading, slot.note == -1 ? 0.0f : level),
                               std::memory_order_relaxed);
        }

        load_sum_us += us;
        load_max_us = std::max(load_max_us, us);
        if (++load_blocks == 128) {
            block_us.store(static_cast<float>(load_sum_us / 128.0), std::memory_order_relaxed);
            if (load_max_us > block_us_max.load(std::memory_order_relaxed))
                block_us_max.store(load_max_us, std::memory_order_relaxed);
            load_sum_us = 0;
            load_max_us = 0;
            load_blocks = 0;
        }
        blocks.fetch_add(1, std::memory_order_relaxed);
    }

private:
    void release_all() {
        for (auto& slot : synth.slots) {
            if (slot.pending_note != -1)
                synth.note_off(slot.pending_note, slot.pending_kind);
            if (slot.note != -1 && slot.held)
                synth.note_off(slot.note, slot.kind);
        }
    }

    void apply(const Command& c) {
        switch (c.type) {
        case Command::note_on:
            synth.note_on(c.a, c.b, c.c);
            break;
        case Command::note_off:
            synth.note_off(c.a, c.c);
            break;
        case Command::all_off:
            release_all();
            break;
        case Command::panic: {
            release_all();
            delay.line.fill(0);
            const float mix{reverb.mix};
            reverb = Reverb<block_length>{};
            reverb.mix = mix;
            reverb.set_decay(reverb_decay);
            break;
        }
        case Command::wave: {
            const Wavetable table{static_cast<Wavetable>(c.b)};
            const auto set = [table](auto& voice) { voice.oscillator.set_table(table); };
            if (c.a == f_simple) {
                synth.configure<SimpleTable>(set);
                synth.configure<SimpleRamp>(set);
            } else if (c.a == f_fm) {
                synth.configure<FMTable>(set);
                synth.configure<FMRamp>(set);
            }
            break;
        }
        case Command::fm: {
            const auto set = [&c](auto& voice) {
                voice.ratio = c.x;
                voice.fm_index = c.y;
                voice.freq_modulator = voice.ratio * voice.freq;    // also for the notes that sound
            };
            synth.configure<FMTable>(set);
            synth.configure<FMRamp>(set);
            break;
        }
        case Command::string:
            StringVoice::ring_s = c.x;
            StringVoice::mute_s = c.y;
            break;
        case Command::delay:
            delay_on = c.a != 0;
            delay.length = std::clamp(static_cast<std::size_t>(c.x), std::size_t{1}, max_delay);
            delay.feedback = c.y;
            delay.mix = c.z;
            break;
        case Command::reverb:
            reverb_on = c.a != 0;
            if (c.x != reverb_decay) {
                reverb_decay = c.x;
                reverb.set_decay(reverb_decay);
            }
            reverb.mix = c.y;
            break;
        case Command::volume:
            volume = c.x;
            break;
        }
    }

    template <typename Table, typename Ramp>
    void take_shape(ADSR_LI_Shape& table_shape, typename ADSR_Ramp<block_length>::Shape& ramp_shape) {
        const uint32_t a{table_shape.a_n_samples}, ad{table_shape.ad_n_samples}, adr{table_shape.adr_n_samples};
        table_shape = shape_update.table;
        synth.configure<Table>([&](auto& voice) { retime(voice.envelope, a, ad, adr, table_shape); });
        ramp_shape = shape_update.ramp;     // ADSR_Ramp reads its shape only when a segment starts
    }

    void take_shape() {
        if (shape_update.family == f_simple)
            take_shape<SimpleTable, SimpleRamp>(SimpleTable::shape, SimpleRamp::shape);
        else if (shape_update.family == f_fm)
            take_shape<FMTable, FMRamp>(FMTable::carrier_shape, FMRamp::carrier_shape);
    }
};

#endif
