#pragma once

#include "control.hpp"
#include <string_view>

namespace turbo {

enum class Intent { stopped, paused, playing };

enum class Coverage { none, fullscreen, maximized };

// Only maximized windows get to exclude the taskbar from the coverage test.
constexpr Coverage window_coverage(const RECT& bounds, const Display& display, bool maximized) {
    const auto covers = [&](const RECT& area) {
        constexpr LONG tolerance = 2;
        return area.left < area.right && area.top < area.bottom &&
               bounds.left <= area.left + tolerance && bounds.top <= area.top + tolerance &&
               bounds.right >= area.right - tolerance && bounds.bottom >= area.bottom - tolerance;
    };
    if (covers(display.bounds)) return Coverage::fullscreen;
    if (maximized && covers(display.work_area)) return Coverage::maximized;
    return Coverage::none;
}

struct Conditions {
    bool locked{};
    bool asleep{};
    bool display_off{};
    bool display_missing{};
    Coverage coverage{Coverage::none};
    bool play_during_fullscreen{};
};

constexpr std::wstring_view suspension(const Conditions& conditions) {
    if (conditions.locked) return L"Windows session is locked";
    if (conditions.asleep) return L"System is sleeping";
    if (conditions.display_off) return L"Display is off";
    if (conditions.display_missing) return L"Selected display is disconnected";
    if (!conditions.play_during_fullscreen) {
        if (conditions.coverage == Coverage::fullscreen) return L"Fullscreen app on the selected display";
        if (conditions.coverage == Coverage::maximized) return L"Maximized app on the selected display";
    }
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
