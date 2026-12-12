#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace turbo {

using Palette = std::array<unsigned, 5>; // dominant, primary, secondary, highlight, neutral (RRGGBB)
struct LibraryItem {
    uint64_t id{};
    std::filesystem::path clip, thumbnail;
    bool favorite{};
    unsigned width{}, height{};
    double fps{}, duration{};
    std::wstring codec, error;
    Palette palette{};
};

} // namespace turbo
