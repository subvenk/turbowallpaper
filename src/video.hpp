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
struct ParticleSettings;
struct GradeSettings;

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
    Video(const std::filesystem::path& path, const Display& display, Fit fit, bool processed = false);
    ~Video();
    Video(const Video&) = delete;
    Video& operator=(const Video&) = delete;

    // Calls are made on the owning Win32 thread, with COM and Media Foundation initialized.
    [[nodiscard]] bool prepare();
    [[nodiscard]] bool valid() const;
    void check_error() const;
    void layout(const Display& display, Fit fit);
    void play();
    void pause(bool keep_visible = false);
    // Care changes only touch the composition tree: one commit, no content draw.
    // Returns false when the opaque cover could not be established.
    bool care(bool dim, unsigned dim_percent, bool black, bool shift, int shift_x, int shift_y);
    std::wstring_view care_error() const noexcept;
    [[nodiscard]] unsigned width() const noexcept;
    [[nodiscard]] unsigned height() const noexcept;
    [[nodiscard]] std::optional<double> source_fps() const noexcept;
    bool visualize(const VisualSettings&, const AudioFrame&, float alpha, const Palette& colors);
    void clear_visualizer() noexcept;
    void mirror(const HomePreview&) noexcept;
    void depth_map(const std::filesystem::path&);
    bool render(float x = 0, float y = 0, float strength = 0, bool invert = false,
                float zoom = 0, float focus = 0);
    bool is_photo() const noexcept;
    bool processed() const noexcept;
    std::wstring_view prism_error() const noexcept;
    void grade(const GradeSettings&, const std::filesystem::path&);
    bool particles(const ParticleSettings&, double elapsed, float bass, float fog = 0);
    void clear_particles() noexcept;
    void seek(double);
    [[nodiscard]] FrameCounts frames() const;
    [[nodiscard]] double position() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
