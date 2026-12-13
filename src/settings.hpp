#pragma once

#include "control.hpp"

namespace turbo {

struct Settings {
    std::filesystem::path clip;
    std::wstring display_id;
    Fit fit{Fit::fill};
    bool play_on_start{};
    bool play_during_fullscreen{};
};

std::filesystem::path settings_path();
std::filesystem::path test_profile_path();
Settings load_settings(const std::filesystem::path& path);
void save_settings(const std::filesystem::path& path, const Settings& settings);

bool startup_enabled();
void set_startup(bool enabled);

} // namespace turbo
