// Platform-specific clock implementation for the desktop target.
// Provides the ticks_by_far() symbol declared by the engine in synth/utils.h.
// Resolution: microseconds since the steady_clock epoch.

#include <chrono>
#include <cstdint>

uint64_t ticks_by_far() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<microseconds>(
            steady_clock::now().time_since_epoch()
        ).count()
    );
}
