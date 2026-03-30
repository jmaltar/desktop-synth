#pragma once
#include <functional>

class Audio {
public:
    // Provide a render callback: fill 'out' with 'frames' of interleaved stereo float32
    bool start(double sample_rate,
               unsigned frames_per_buffer,
               std::function<void(float* out, unsigned frames)> render);
    void stop();
    double sample_rate() const { return sr_; }

private:
    struct Impl;
    Impl* impl_ = nullptr;
    double sr_ = 0.0;
};
