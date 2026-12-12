#pragma once
#include "models.hpp"

namespace turbo {

struct VisualSettings {
    bool enabled{}, bass_pulse{};
    std::wstring style{L"spectrum"}, color{L"auto"}, position{L"bottom-center"};
    unsigned primary{0x3478FF}, secondary{0x00E5FF};
    unsigned sensitivity{65}, smoothing{75}, opacity{80}, glow{25}, fps{30}, bands{64};
    unsigned width{70}, height{12}, spacing{25}, thickness{3}, intensity{25}, decay{50};
    bool operator==(const VisualSettings&) const = default;
};

} // namespace turbo
