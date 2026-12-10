#pragma once

#include "video.hpp"

namespace turbo {

struct SourceCrop {
    float left{}, top{}, right{1}, bottom{1};
};

constexpr SourceCrop source_crop(float video_aspect, float display_aspect, Fit fit) {
    SourceCrop crop;
    if (fit == Fit::contain) return crop;

    if (video_aspect > display_aspect) {
        crop.left = (1 - display_aspect / video_aspect) / 2;
        crop.right = 1 - crop.left;
    } else {
        crop.top = (1 - video_aspect / display_aspect) / 2;
        crop.bottom = 1 - crop.top;
    }
    return crop;
}

} // namespace turbo
