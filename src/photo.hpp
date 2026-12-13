#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace turbo {

struct Photo {
    unsigned width{}, height{};
    unsigned source_width{}, source_height{};
    std::wstring format;
    // Opaque BGRA rows with no padding. Size and orientation match playback.
    std::vector<uint8_t> pixels;
};

bool is_photo(const std::filesystem::path& path);
bool supported_wallpaper(const std::filesystem::path& path);

// Call from a COM-initialized thread. Limits apply after EXIF orientation.
Photo decode_photo(const std::filesystem::path& path, unsigned max_edge = 4096);

} // namespace turbo
