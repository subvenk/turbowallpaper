#pragma once

#include "video.hpp"
#include "models.hpp"
#include "audio.hpp"
#include "runtime_policy.hpp"
#include "diagnostics.hpp"
#include "visual_settings.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace turbo {

enum class Command : unsigned {
    status, monitors, set, pause, resume, stop, gui, startup, exit, play_during_fullscreen,
    library_add, library_list, library_apply, library_favorite, library_remove, library_locate, library_cancel,
    palette, palette_refresh, visualizer, prism,
    policy, diagnostics, status_v5
};
enum class Playback : unsigned { stopped, loading, playing, paused, suspended, error };
enum class Result : unsigned { success, invalid, unavailable, failed };

struct Request {
    Command command{Command::status};
    std::filesystem::path clip;
    std::optional<unsigned> display;
    std::optional<Fit> fit;
    bool enabled{};
    uint64_t id{};
    std::wstring query, sort, option, value;
    unsigned offset{}, limit{32};
};

struct Status {
    Playback playback{Playback::stopped};
    std::filesystem::path clip;
    std::optional<unsigned> display;
    Fit fit{Fit::fill};
    bool launch_at_sign_in{};
    bool play_during_fullscreen{};
    std::wstring reason;
    std::wstring last_error;
    FrameCounts frames;
};

struct ProfileStatus {
    bool available{};
    Profile selected{Profile::original};
    Profile effective{Profile::original};
    bool battery_override{};
    PowerSource power{PowerSource::unknown};
    std::wstring reason;
    unsigned effects_fps_cap{60};
    unsigned visualizer_fps_cap{60};
    unsigned particle_cap{8192};
};

struct CareStatus {
    bool available{};
    bool enabled{};
    CarePhase phase{CarePhase::off};
    unsigned dim_after_minutes{5};
    unsigned dim_percent{40};
    unsigned black_after_minutes{};
    bool shift_enabled{};
    bool shift_active{};
    bool shift_available{};
    int offset_x{};
    int offset_y{};
    std::wstring reason;
};

struct Response {
    Result result{Result::success};
    std::wstring error;
    Status status;
    std::vector<Display> displays;
    LibraryItem current;
    std::vector<LibraryItem> items;
    unsigned total{}, processed{};
    uint64_t revision{};
    bool importing{};
    std::wstring library_error;
    VisualSettings visual;
    AudioFrame audio;
    Palette colors{};
    std::wstring visual_error;
    bool overridden{}, rendering{};
    uint64_t visual_frames{};
    unsigned packet_age_us{};
    std::wstring prism_state, prism_error, prism_path, prism_message;
    bool prism_overridden{};
    bool prism_depth_running{};
    uint64_t prism_frames{};
    ProfileStatus profile;
    CareStatus care;
    DiagnosticsData diagnostics;
    std::wstring policy_error;
};

// The CLI calls this only after parsing. A transport failure is returned as unavailable.
// start_if_missing launches TurboWallpaper.App.exe beside the CLI and waits for its pipe.
Response send_request(const Request& request, bool start_if_missing);

} // namespace turbo
