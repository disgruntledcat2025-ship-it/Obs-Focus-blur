#pragma once

#include <atomic>
#include <thread>

namespace ymgp {

class AudioMeter {
public:
    AudioMeter() = default;
    ~AudioMeter();

    AudioMeter(const AudioMeter &) = delete;
    AudioMeter &operator=(const AudioMeter &) = delete;

    void start();
    void stop();
    float level() const noexcept;

private:
    void run();

    std::atomic<bool> stopping_{true};
    std::atomic<float> level_{0.0f};
    std::thread worker_;
};

} // namespace ymgp
