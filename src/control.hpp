#pragma once

#include "video.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace turbo {

enum class Command : unsigned { status, monitors, set, pause, resume, stop, gui, startup, exit, play_during_fullscreen };
enum class Playback : unsigned { stopped, loading, playing, paused, suspended, error };
enum class Result : unsigned { success, invalid, unavailable, failed };

struct Request {
    Command command{Command::status};
    std::filesystem::path clip;
    std::optional<unsigned> display;
    std::optional<Fit> fit;
    bool enabled{};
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

struct Response {
    Result result{Result::success};
    std::wstring error;
    Status status;
    std::vector<Display> displays;
};

// The CLI calls this only after parsing. A transport failure is returned as unavailable.
// start_if_missing launches TurboWallpaper.App.exe beside the CLI and waits for its pipe.
Response send_request(const Request& request, bool start_if_missing);

} // namespace turbo
