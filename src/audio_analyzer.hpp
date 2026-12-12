#pragma once

#include "audio.hpp"

#include <complex>

namespace turbo {

struct AudioSettings {
    unsigned bands{64}, sensitivity{65}, smoothing{75};
};

// Single producer. No device dependency or allocation in the signal path.
class AudioAnalyzer {
public:
    explicit AudioAnalyzer(unsigned sample_rate);
    void push(float mono_sample);
    bool ready() const;
    AudioFrame analyze(AudioSettings settings);
    void reset();

private:
    static constexpr size_t size = 2048;
    static constexpr size_t mask = size - 1;
    const unsigned sample_rate_;
    std::array<float, size> samples_{}, window_{};
    std::array<std::complex<float>, size / 2> roots_{};
    std::array<std::complex<float>, size> fft_{};
    std::array<unsigned, size> reversed_{};
    std::array<float, 128> smoothed_{};
    unsigned previous_bands_{};
    size_t cursor_{}, since_transform_{}, quiet_samples_{size};
    float bass_average_{}, last_low_{}, pulse_{}, refractory_{};
};

} // namespace turbo
