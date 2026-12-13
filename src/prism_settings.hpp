#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace turbo {
struct PrismSettings {
    bool enabled{}, bloom{}, particles{}, depth{}, reactive{}, invert{};
    int brightness{}, contrast{}, saturation{}, temperature{}, tint{}, highlights{}, shadows{}, black_level{}, vibrance{}, wind{};
    unsigned strength{20}, fps{30}, density{45}, speed{35}, size{35}, opacity{65};
    unsigned glow{20}, turbulence{25}, limit{1024}, bloom_strength{20}, threshold{75}, vignette{};
    unsigned bloom_radius{35}, bloom_knee{50}, lut_strength{100};
    unsigned grain{}, aberration{}, sharpening{}, soft_focus{}, light_rays{}, fog{}, depth_of_field{};
    double gamma{1}, exposure{};
    std::wstring particle_style{L"rain"}, camera_mode{L"cinematic"};
    std::filesystem::path depth_map, lut;
};

void set_prism(PrismSettings&, std::wstring_view key, std::wstring_view value);
std::wstring serialize_prism(const PrismSettings&);
PrismSettings parse_prism(std::wstring_view);
}
