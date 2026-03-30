#include "audio.h"
#include <portaudio.h>
#include <cstring>
#ifdef __linux__
#include <fcntl.h>
#include <unistd.h>
#endif

struct Audio::Impl {
    PaStream* stream = nullptr;
    std::function<void(float*, unsigned)> render;
    double sr = 48000.0;

    static int cb(const void* /*in*/, void* out,
                  unsigned long frames,
                  const PaStreamCallbackTimeInfo* /*timeInfo*/,
                  PaStreamCallbackFlags /*flags*/,
                  void* user) {
        auto* self = reinterpret_cast<Impl*>(user);
        auto* outF = reinterpret_cast<float*>(out);
        if (self->render) self->render(outF, static_cast<unsigned>(frames));
        else std::memset(outF, 0, sizeof(float)*frames*2);
        return paContinue;
    }
};

bool Audio::start(double sample_rate,
                         unsigned frames_per_buffer,
                         std::function<void(float* out, unsigned frames)> render) {
    if (impl_) return true;
    impl_ = new Impl();
    impl_->sr = sample_rate;
    impl_->render = std::move(render);
    sr_ = sample_rate;

    PaError e;
#ifdef __linux__
    // PortAudio probes many backends on init (ALSA virtual devices, JACK, OSS…)
    // which dumps harmless but noisy warnings to stderr — silence them.
    int devnull = open("/dev/null", O_WRONLY);
    int saved_stderr = dup(STDERR_FILENO);
    dup2(devnull, STDERR_FILENO);
    e = Pa_Initialize();
    dup2(saved_stderr, STDERR_FILENO);
    close(saved_stderr);
    close(devnull);
#else
    e = Pa_Initialize();
#endif
    if (e != paNoError) { delete impl_; impl_ = nullptr; return false; }

    PaStreamParameters out{};
    out.device = Pa_GetDefaultOutputDevice();
    if (out.device == paNoDevice) { Pa_Terminate(); delete impl_; impl_ = nullptr; return false; }
    out.channelCount = 2;
    out.sampleFormat = paFloat32;
    // Request minimum viable latency: 2 periods of our buffer size.
    // defaultLowOutputLatency on Linux ALSA is typically ~46 ms; this gets it
    // down to ~2-3 ms depending on the ALSA driver.
    out.suggestedLatency = 2.0 * frames_per_buffer / sample_rate;

    e = Pa_OpenStream(&impl_->stream, nullptr, &out, sample_rate, frames_per_buffer,
                      paNoFlag, &Impl::cb, impl_);
    if (e != paNoError) { Pa_Terminate(); delete impl_; impl_ = nullptr; return false; }
    e = Pa_StartStream(impl_->stream);
    if (e != paNoError) { Pa_CloseStream(impl_->stream); Pa_Terminate(); delete impl_; impl_ = nullptr; return false; }
    return true;
}

void Audio::stop() {
    if (!impl_) return;
    if (impl_->stream) {
        Pa_StopStream(impl_->stream);
        Pa_CloseStream(impl_->stream);
    }
    Pa_Terminate();
    delete impl_;
    impl_ = nullptr;
}
