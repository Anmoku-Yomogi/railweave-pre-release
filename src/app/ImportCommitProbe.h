#pragma once

#include <atomic>
#include <chrono>

namespace topodia::app {

// Only the benchmark installs a sink. With no sink these scopes never read
// the clock. A scope can cover a whole run of commands of the same kind.
class ImportCommitProbe {
    using Clock = std::chrono::steady_clock;
    using Sink = void (*)(const char*, double);
    Sink report_;
    const char* label_ = nullptr;
    Clock::time_point start_{};
public:
    inline static std::atomic<Sink> sink{nullptr};

    explicit ImportCommitProbe(const char* label = nullptr)
        : report_(sink.load(std::memory_order_relaxed)) { next(label); }
    ~ImportCommitProbe() { next(nullptr); }
    bool enabled() const { return report_ != nullptr; }
    void next(const char* label) {
        if (!report_ || label_ == label) return;
        if (label_) report_(label_, std::chrono::duration<double, std::milli>(
            Clock::now() - start_).count());
        label_ = label;
        if (label_) start_ = Clock::now();
    }
};

} // namespace topodia::app
