#pragma once

#include "control.hpp"
#include <string_view>

namespace turbo {

enum class Intent { stopped, paused, playing };

struct Conditions {
    bool locked{};
    bool asleep{};
    bool display_off{};
    bool display_missing{};
    bool fullscreen{};
    bool play_during_fullscreen{};
};

constexpr std::wstring_view suspension(const Conditions& conditions) {
    if (conditions.locked) return L"Windows session is locked";
    if (conditions.asleep) return L"System is sleeping";
    if (conditions.display_off) return L"Display is off";
    if (conditions.display_missing) return L"Selected display is disconnected";
    if (conditions.fullscreen && !conditions.play_during_fullscreen) return L"Fullscreen app on the selected display";
    return {};
}

constexpr Playback playback_state(Intent intent, bool loading, bool ready, bool failed, const Conditions& conditions) {
    if (loading) return Playback::loading;
    if (intent == Intent::stopped) return failed ? Playback::error : Playback::stopped;
    if (intent == Intent::paused) return Playback::paused;
    if (!suspension(conditions).empty()) return Playback::suspended;
    if (ready) return Playback::playing;
    return failed ? Playback::error : Playback::loading;
}

} // namespace turbo
