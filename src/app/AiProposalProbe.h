#pragma once

#include <chrono>

namespace topodia::app {

// Installed only by synchronous AI benchmarks on the calling thread.
class AiProposalProbe {
    using Clock = std::chrono::steady_clock;
    using Sink = void (*)(const char*, double);
    const char* label_ = nullptr;
    Clock::time_point start_{};
public:
    inline static thread_local Sink sink = nullptr;
    explicit AiProposalProbe(const char* label) { next(label); }
    ~AiProposalProbe() { next(nullptr); }
    void next(const char* label) {
        if (!sink) return;
        const auto now = Clock::now();
        if (label_) sink(label_, std::chrono::duration<double, std::milli>(now - start_).count());
        start_ = now;
        label_ = label;
    }
};

} // namespace topodia::app
