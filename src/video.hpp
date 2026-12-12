#pragma once

#include "desktop.hpp"
#include "models.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>

namespace turbo {

struct VisualSettings;
struct AudioFrame;

enum class Fit { fill, contain };

struct FrameCounts {
    std::optional<uint64_t> rendered;
    std::optional<uint64_t> dropped;
};

struct HomePreview {
    HWND window{};
    RECT bounds{};
    int radius{};
};

// Inspect the container only after a playback timeout, without starting a second decoder.
[[nodiscard]] const char* video_timeout_message(const std::filesystem::path& path);

class Video {
public:
    Video(const std::filesystem::path& path, const Display& display, Fit fit);
    ~Video();
    Video(const Video&) = delete;
    Video& operator=(const Video&) = delete;

    // Calls are made on the owning Win32 thread, with COM and Media Foundation initialized.
    [[nodiscard]] bool prepare();
    [[nodiscard]] bool valid() const;
    void check_error() const;
    void layout(const Display& display, Fit fit);
    void play();
    void pause();
    bool visualize(const VisualSettings&, const AudioFrame&, float alpha, const Palette& colors);
    void clear_visualizer() noexcept;
    void mirror(const HomePreview&) noexcept;
    [[nodiscard]] FrameCounts frames() const;
    [[nodiscard]] double position() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
