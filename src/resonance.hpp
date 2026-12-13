#pragma once
#include "catalog.hpp"
#include "pipe.hpp"
#include "visual_options.hpp"
#include <chrono>

namespace turbo {

// The UI thread owns composition. The capture thread publishes only data.
class Resonance {
public:
    void select(Catalog& db, const LibraryItem& item) noexcept;
    void command(Catalog& db, const Request& request);
    void sync(Video* video, bool playing, bool prism_audio = false) noexcept;
    void status(Response& response) const;
    HANDLE wake() const;
    bool render(Video& video) noexcept;
    const AudioFrame& frame() const { return shown_; }
    AudioFrame audio_frame() const { return audio_ ? audio_->snapshot() : AudioFrame{}; }
    unsigned bands() const noexcept { return settings_.bands; }
    float alpha() const { return alpha_; }
    const Palette& colors() const { return colors_; }
private:
    using Clock = std::chrono::steady_clock;
    void recolor();
    void schedule();
    void reset(Video* video);
    std::unique_ptr<AudioCapture> audio_;
    std::unique_ptr<Handle> timer_;
    VisualSettings settings_;
    uint64_t id_{UINT64_MAX}, frames_{};
    unsigned packet_age_us_{};
    bool overridden_{}, armed_{}, visual_active_{};
    std::wstring error_, key_;
    Palette source_{}, colors_{}, from_{}, to_{};
    AudioFrame shown_;
    float alpha_{}, bass_{};
    Clock::time_point next_{}, transition_{}, last_sound_{}, last_render_{}, retry_{};
};

} // namespace turbo
