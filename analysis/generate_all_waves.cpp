// Generates naive + polyblep WAV pairs for frequencies 100 Hz to 20 kHz, step 100 Hz
// Output: waves/naive_XXXXX.wav, waves/polyblep_XXXXX.wav

#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <sys/stat.h>

static constexpr float SAMPLE_RATE = 48000.0f;
static constexpr float DURATION = 5.0f;
static constexpr int N_SAMPLES = static_cast<int>(SAMPLE_RATE * DURATION);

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

static void generate_naive(std::vector<float>& out, float freq) {
    out.resize(N_SAMPLES);
    float phase = 0.0f;
    float phase_incr = freq / SAMPLE_RATE;
    for (int i = 0; i < N_SAMPLES; ++i) {
        out[i] = (phase < 0.5f) ? 1.0f : -1.0f;
        phase += phase_incr;
        if (phase >= 1.0f) phase -= 1.0f;
    }
}

static void generate_polyblep(std::vector<float>& out, float freq) {
    out.resize(N_SAMPLES);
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

static void write_wav(const char* filename, const std::vector<float>& samples) {
    FILE* f = fopen(filename, "wb");
    if (!f) { perror(filename); return; }

    uint32_t data_size = samples.size() * 2;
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
    uint16_t audio_fmt = 1;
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
    mkdir("waves", 0755);

    std::vector<float> naive;
    std::vector<float> polyblep;

    for (int freq = 100; freq <= 20000; freq += 100) {
        generate_naive(naive, static_cast<float>(freq));
        generate_polyblep(polyblep, static_cast<float>(freq));

        char name_n[64], name_p[64];
        snprintf(name_n, sizeof(name_n), "waves/naive_%05d.wav", freq);
        snprintf(name_p, sizeof(name_p), "waves/polyblep_%05d.wav", freq);

        write_wav(name_n, naive);
        write_wav(name_p, polyblep);

        if (freq % 1000 == 0)
            printf("  %d Hz\n", freq);
    }

    printf("Done. 200 pairs in waves/\n");
    return 0;
}
