// Generates two WAV files: naive square wave vs PolyBLEP square wave
// Usage: ./generate_waves
// Output: naive_square.wav, polyblep_square.wav

#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

static constexpr float SAMPLE_RATE = 48000.0f;
static constexpr float FREQ = 5000.0f;
static constexpr float DURATION = 5.0f;  // seconds
static constexpr int N_SAMPLES = static_cast<int>(SAMPLE_RATE * DURATION);

// PolyBLEP residual (same as in oscillator.cpp)
static inline float poly_blep(float t, float dt) {
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0f;
    } else if (t > 1.0f - dt) {
        t = (t - 1.0f) / dt;
        return t * t + t + t + 1.0f;
    }
    return 0.0f;
}

static void generate_naive_square(std::vector<float>& out, float freq) {
    float phase = 0.0f;
    float phase_incr = freq / SAMPLE_RATE;
    for (int i = 0; i < N_SAMPLES; ++i) {
        out[i] = (phase < 0.5f) ? 1.0f : -1.0f;
        phase += phase_incr;
        if (phase >= 1.0f) phase -= 1.0f;
    }
}

static void generate_polyblep_square(std::vector<float>& out, float freq) {
    float phase = 0.0f;
    float phase_incr = freq / SAMPLE_RATE;
    for (int i = 0; i < N_SAMPLES; ++i) {
        float y = (phase < 0.5f) ? 1.0f : -1.0f;
        y += poly_blep(phase, phase_incr);
        float t = phase + 0.5f;
        if (t >= 1.0f) t -= 1.0f;
        y -= poly_blep(t, phase_incr);
        out[i] = y;
        phase += phase_incr;
        if (phase >= 1.0f) phase -= 1.0f;
    }
}

// Minimal WAV writer (16-bit mono)
static void write_wav(const char* filename, const std::vector<float>& samples) {
    FILE* f = fopen(filename, "wb");
    if (!f) { perror(filename); return; }

    uint32_t data_size = samples.size() * 2;  // 16-bit = 2 bytes per sample
    uint32_t file_size = 36 + data_size;
    uint16_t channels = 1;
    uint32_t sr = static_cast<uint32_t>(SAMPLE_RATE);
    uint16_t bits = 16;
    uint32_t byte_rate = sr * channels * bits / 8;
    uint16_t block_align = channels * bits / 8;

    fwrite("RIFF", 1, 4, f);
    fwrite(&file_size, 4, 1, f);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f);
    uint32_t fmt_size = 16;
    fwrite(&fmt_size, 4, 1, f);
    uint16_t audio_fmt = 1;  // PCM
    fwrite(&audio_fmt, 2, 1, f);
    fwrite(&channels, 2, 1, f);
    fwrite(&sr, 4, 1, f);
    fwrite(&byte_rate, 4, 1, f);
    fwrite(&block_align, 2, 1, f);
    fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f);
    fwrite(&data_size, 4, 1, f);

    for (float s : samples) {
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        int16_t i16 = static_cast<int16_t>(s * 32767.0f);
        fwrite(&i16, 2, 1, f);
    }
    fclose(f);
}

int main() {
    std::vector<float> naive(N_SAMPLES);
    std::vector<float> polyblep(N_SAMPLES);

    generate_naive_square(naive, FREQ);
    generate_polyblep_square(polyblep, FREQ);

    write_wav("naive_square.wav", naive);
    write_wav("polyblep_square.wav", polyblep);

    printf("Generated naive_square.wav and polyblep_square.wav\n");
    printf("  Sample rate: %.0f Hz\n", SAMPLE_RATE);
    printf("  Frequency:   %.0f Hz\n", FREQ);
    printf("  Duration:    %.1f s\n", DURATION);
    printf("  Samples:     %d\n", N_SAMPLES);

    return 0;
}
