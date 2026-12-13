#pragma once

#include "photo.hpp"
#include <algorithm>
#include <cmath>

namespace turbo {

// Keep the unfiltered depth for focus. Only the motion field is smoothed.
struct ParallaxSample {
    uint16_t motion;
    uint16_t focus;
};
static_assert(sizeof(ParallaxSample) == 4);

inline std::vector<ParallaxSample> parallax_samples(const Photo& map) {
    const auto count = size_t(map.width) * map.height;
    std::vector<ParallaxSample> result(count);
    if (!count) return result;
    std::vector<float> field(count), temp(count);
    for (size_t i = 0; i < count; ++i)
        field[i] = static_cast<float>(map.pixels[4 * i]);

    // Two running averages per axis make a tent filter in linear time. A unit
    // step can change by at most 1/(2r+1) per texel. At maximum camera travel
    // (1.5%, 0.8%) the combined warp slope stays below 0.55, even inverted.
    auto smooth = [&](int length, int lines, int stride, int pitch, float travel) {
        const int radius = static_cast<int>(std::ceil(1.5f * length * travel));
        const float scale = 1.f / (2 * radius + 1);
        for (int pass = 0; pass < 2; ++pass) {
            for (int line = 0; line < lines; ++line) {
                const auto start = line * pitch;
                auto at = [&](int k) { return field[start + std::clamp(k, 0, length - 1) * stride]; };
                double sum = 0;
                for (int k = -radius; k <= radius; ++k) sum += at(k);
                for (int i = 0; i < length; ++i) {
                    temp[start + i * stride] = static_cast<float>(sum * scale);
                    sum += at(i + radius + 1) - at(i - radius);
                }
            }
            field.swap(temp);
        }
    };
    smooth(map.width, map.height, 1, map.width, .015f);
    smooth(map.height, map.width, map.width, 1, .008f);
    for (size_t i = 0; i < count; ++i) {
        result[i].motion = static_cast<uint16_t>(std::clamp(field[i], 0.f, 255.f) * 257.f + .5f);
        result[i].focus = static_cast<uint16_t>(map.pixels[4 * i] * 257u);
    }
    return result;
}
}
