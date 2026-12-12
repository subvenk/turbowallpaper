#include "audio_analyzer.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace {
using namespace turbo;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

float tone(unsigned frequency, unsigned i, unsigned rate = 48000) {
    return static_cast<float>(std::sin(2 * std::numbers::pi * frequency * i / rate));
}

AudioFrame single(unsigned frequency, AudioSettings settings = {}, unsigned rate = 48000) {
    AudioAnalyzer analyzer(rate);
    for (unsigned i = 0; i < 2048; ++i) analyzer.push(.35f * tone(frequency, i, rate));
    require(analyzer.ready(), "full sample buffer did not become ready");
    return analyzer.analyze(settings);
}

void test_tones() {
    for (unsigned rate : {44100, 48000}) {
        for (unsigned bands : {32, 64, 128}) {
            for (unsigned hz : {94, 1000, 9000}) {
                const auto frame = single(hz, {bands, 65, 75}, rate);
                require(frame.available && !frame.silent, "audible tone flagged as silence");
                require(frame.level > .2f && frame.level < .3f, "unexpected RMS");
                require((hz == 94) == (frame.bass > .1f), "incorrect bass onset");
                const auto& bins = frame.spectrum;
                const auto peak = std::max_element(bins.begin(), bins.end());
                const float expected = std::log(hz / 32.f) / std::log(18000.f / 32.f) * bands;
                require(*peak > .65f && std::abs((peak - bins.begin()) - expected) < 2, "wrong spectrum peak");
                for (size_t i = bands; i < bins.size(); ++i) require(bins[i] == 0, "unused bands have energy");
                require(std::abs(frame.waveform.back() - .35f * tone(hz, 2047, rate)) < .001f,
                        "waveform does not end on newest sample");
            }
        }
    }
    require(single(500, {64, 25, 75}).level < single(500, {64, 85, 75}).level, "sensitivity ignored");
    const auto rough = single(12000, {64, 65, 0});
    const auto smooth = single(12000, {64, 65, 100});
    require(std::abs(smooth.waveform[1]) < std::abs(rough.waveform[1]), "waveform smoothing ignored");
}

void test_mixed_and_decay() {
    AudioAnalyzer analyzer(48000);
    AudioFrame frame;
    float max_bass = 0;
    for (unsigned i = 0; i < 48000; ++i) {
        analyzer.push(.33f * tone(94, i) + .25f * tone(750, i) + .15f * tone(6000, i));
        if (!analyzer.ready()) continue;
        frame = analyzer.analyze({});
        max_bass = std::max(max_bass, frame.bass);
    }
    require(max_bass > .3f && frame.bass < .02f, "sustained tone kept pulsing");
    for (unsigned bin : {10, 31, 52}) {
        const auto start = frame.spectrum.begin() + bin;
        require(*std::max_element(start, start + 3) > .62f, "missing component of mixed signal");
    }
    for (unsigned i = 0; i < 2048; ++i) analyzer.push(0);
    frame = analyzer.analyze({});
    require(frame.silent && frame.level == 0 && frame.bass == 0, "silence did not reset envelope");
    require(std::ranges::all_of(frame.spectrum, [](float x) { return x == 0; }), "stale spectrum");
}

void test_boundaries() {
    AudioAnalyzer analyzer(48000);
    require(!analyzer.ready(), "analyzer ready before receiving audio");
    for (unsigned i = 0; i < 1024; ++i) analyzer.push(1.e-6f);
    analyzer.push(std::numeric_limits<float>::quiet_NaN());
    require(analyzer.analyze({}).silent, "near-zero signal triggered audio");
    for (unsigned i = 0; i < 2048; ++i) analyzer.push(2.f * tone(8000, i));
    const auto clipped = analyzer.analyze({128, 100, 0});
    require(std::ranges::all_of(clipped.spectrum, [](float x) { return x >= 0 && x <= 1; }), "unbounded spectrum");
    require(std::ranges::all_of(clipped.waveform, [](float x) { return std::abs(x) <= 1; }), "unbounded waveform");
    const auto resized = analyzer.analyze({32, 65, 75});
    require(resized.spectrum[111] == 0, "stale peak after resizing");
    analyzer.reset();
    require(!analyzer.ready() && analyzer.analyze({}).silent, "stream discontinuity left old samples");
}
} // namespace

int main() {
    try {
        test_tones();
        test_mixed_and_decay();
        test_boundaries();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
