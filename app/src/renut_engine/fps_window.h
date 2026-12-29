// Port 1257 (nfsmw-nx, StevensND, 2026-12-26): the frame times an FPS counter averages: those of the last second, at most 'most' of
// them, at least one. 100 frames, as before, were 4.5 s behind at 22 fps. Checked by tools/tests/fps_window_test.cpp.
// Port 1691 (host code round, 2026-12-27): the counter keeps when each frame came and not how long it was, in a ring: a frame is one
// store, and the sum of any stretch is one subtraction. The average is made by who shows it (every frame added up all the times of the
// second and moved them along in a vector, on the render thread, shown or not).
#pragma once
#include <atomic>
#include <cstdint>

class FrameTimes {
public:
    static constexpr uint32_t kKept = 128;  // (a power of two; more than any 'most', so that the reader is never lapped by one frame)

    explicit FrameTimes(int64_t start_ns) { at_[0].store(start_ns, std::memory_order_relaxed); }

    // A frame at now_ns. One thread.
    void Add(int64_t now_ns) {
        const uint32_t n = count_.load(std::memory_order_relaxed) + 1;
        at_[n % kKept].store(now_ns, std::memory_order_relaxed);
        count_.store(n, std::memory_order_release);
    }

    struct Window {
        int frames = 0;
        double ms = 0.0;  // their length together
    };
    // Any thread. The newest frames that make a second together, at most 'most' of them (below kKept), at least one.
    Window LastSecond(uint32_t most) const {
        const uint32_t n = count_.load(std::memory_order_acquire);
        const uint32_t kept = n < most ? n : most;
        if (!kept) return {};
        const int64_t last = at_[n % kKept].load(std::memory_order_relaxed);
        int64_t length = 0;
        uint32_t k = 0;
        do {
            length = last - at_[(n - ++k) % kKept].load(std::memory_order_relaxed);
        } while (k < kept && length < 1'000'000'000);
        return {int(k), double(length) / 1e6};
    }

private:
    std::atomic<uint32_t> count_{0};
    std::atomic<int64_t> at_[kKept] = {};
};
