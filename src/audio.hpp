#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace turbo {

// A single snapshot feeds the wallpaper and the settings preview. On silence
// or device loss the renderer can fade its last frame without polling WASAPI.
struct AudioFrame {
    std::array<float, 128> spectrum{}; // first configured bands, low to high, 0..1
    std::array<float, 512> waveform{}; // oldest to newest, -1..1
    float bass{}, level{};            // bass onset envelope and RMS level, 0..1
    bool available{}, silent{true};
    uint64_t sequence{};
    uint64_t packet_time{}; // QPC in 100 ns units, zero if unavailable
    std::wstring error;
};

// Lifetime owns one event-driven render endpoint loopback stream. Destroy on
// pause, stop or disable so the audio engine and worker can go idle.
class AudioCapture {
public:
    AudioCapture();
    ~AudioCapture();
    void configure(unsigned bands, unsigned sensitivity, unsigned smoothing);
    AudioFrame snapshot() const;
    void* activity_event() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
