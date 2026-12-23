#include "playback_state.hpp"
#include "settings.hpp"
#include "video_layout.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void test_playback() {
    using namespace turbo;
    Conditions environment;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::playing, "ready video should play");
    environment.coverage = Coverage::fullscreen;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::suspended, "fullscreen should suspend playback");
    require(playback_state(Intent::paused, false, true, false, environment) == Playback::paused, "manual pause should take precedence");
    environment.locked = true;
    require(suspension(environment) == L"Windows session is locked", "lock should be reported before fullscreen");
    environment.locked = false;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::suspended, "an outstanding pause condition should block resume");
    environment.play_during_fullscreen = true;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::playing,
            "allowing fullscreen playback should clear fullscreen suspension");
    require(playback_state(Intent::paused, false, true, false, environment) == Playback::paused,
            "allowing fullscreen playback should preserve a manual pause");
    environment.display_off = true;
    require(suspension(environment) == L"Display is off", "fullscreen preference should preserve display-off suspension");
    environment.display_off = false;
    environment.display_missing = true;
    require(playback_state(Intent::playing, false, false, false, environment) == Playback::suspended,
            "fullscreen override should not resume a disconnected display");
    environment.asleep = true;
    environment.display_missing = false;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::suspended,
            "reconnecting while asleep should not resume playback");
    environment.asleep = false;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::playing,
            "wake with the display reconnected should resume active playback");
    environment.play_during_fullscreen = false;
    environment.coverage = Coverage::none;
    require(playback_state(Intent::paused, false, true, false, environment) == Playback::paused, "clearing a condition should preserve manual pause");
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::playing, "clearing all conditions should allow automatic resume");
    require(playback_state(Intent::stopped, false, false, false, environment) == Playback::stopped, "automatic resume should never start a stopped clip");
    require(playback_state(Intent::stopped, false, false, true, environment) == Playback::error, "a first-use load failure should remain visible");
    require(playback_state(Intent::playing, false, true, true, environment) == Playback::playing, "a rejected replacement should keep the previous wallpaper playing");
}

void test_window_coverage() {
    using namespace turbo;
    Display display{};
    display.bounds = {0, 0, 1920, 1080};
    display.work_area = {0, 0, 1920, 1040};
    require(window_coverage(display.work_area, display, true) == Coverage::maximized,
            "maximized browser with bottom taskbar");
    require(window_coverage(display.work_area, display, false) == Coverage::none, "manually sized window");
    require(window_coverage({0, 0, 960, 1040}, display, true) == Coverage::none, "partial coverage");
    require(window_coverage({1, 1, 1919, 1079}, display, false) == Coverage::fullscreen, "F11");
    require(window_coverage({-1920, 0, 0, 1080}, display, true) == Coverage::none, "other monitor");
    display.bounds = {-1920, 0, 0, 1080};
    display.work_area = {-1872, 0, 0, 1080};
    require(window_coverage({-1871, 0, -1, 1079}, display, true) == Coverage::maximized,
            "left taskbar on negative-coordinate display");
    display.work_area = display.bounds;
    require(window_coverage(display.bounds, display, true) == Coverage::fullscreen, "auto-hidden taskbar");
    Conditions state;
    state.coverage = Coverage::maximized;
    require(suspension(state) == L"Maximized app on the selected display", "maximized reason");
    require(playback_state(Intent::playing, false, true, false, state) == Playback::suspended, "maximize pauses");
    state.play_during_fullscreen = true;
    require(playback_state(Intent::playing, false, true, false, state) == Playback::playing, "override resumes");
    state.coverage = Coverage::none;
    state.play_during_fullscreen = false;
    require(playback_state(Intent::playing, false, true, false, state) == Playback::playing, "restore resumes");
    require(playback_state(Intent::paused, false, true, false, state) == Playback::paused, "manual pause wins");
}

void test_video_crop() {
    using namespace turbo;
    const auto matching = source_crop(2, 2, Fit::fill);
    require(matching.left == 0 && matching.top == 0 && matching.right == 1 && matching.bottom == 1,
            "matching aspect ratios should use the full source frame");
    const auto wide = source_crop(2, 1, Fit::fill);
    require(wide.left == 0.25f && wide.right == 0.75f && wide.top == 0 && wide.bottom == 1,
            "fill should crop a wider source equally from both sides");
    const auto tall = source_crop(1, 2, Fit::fill);
    require(tall.top == 0.25f && tall.bottom == 0.75f && tall.left == 0 && tall.right == 1,
            "fill should crop a taller source equally from top and bottom");
    const auto fit = source_crop(1, 2, Fit::contain);
    require(fit.left == 0 && fit.top == 0 && fit.right == 1 && fit.bottom == 1,
            "fit should keep the entire source frame");
}

void test_settings() {
    using namespace turbo;
    const auto file = std::filesystem::current_path() / (L"state-test-" + std::to_wstring(GetCurrentProcessId()) + L".txt");
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup() { std::error_code ignored; std::filesystem::remove(file, ignored); }
    } cleanup{file};

    const auto defaults = load_settings(file);
    require(defaults.clip.empty() && !defaults.play_during_fullscreen, "fullscreen playback should be opt-in on first launch");
    std::ofstream(file, std::ios::binary) << "TurboWallpaper 1\n\"clip.mp4\"\n\"display\"\ncontain\n1\n";
    const auto legacy = load_settings(file);
    require(legacy.clip == L"clip.mp4" && legacy.display_id == L"display" && legacy.fit == Fit::contain &&
            legacy.play_on_start && !legacy.play_during_fullscreen, "legacy settings should keep their fullscreen behavior");

    Settings first{L"C:\\Wallpaper Collection\\枝.mp4", L"\\\\?\\DISPLAY#OLED #1", Fit::contain, true, true};
    save_settings(file, first);
    const auto loaded = load_settings(file);
    require(loaded.clip == first.clip && loaded.display_id == first.display_id &&
            loaded.fit == Fit::contain && loaded.play_on_start && loaded.play_during_fullscreen,
            "settings should preserve the original Unicode path, display, and playback preferences");
    first.fit = Fit::fill;
    first.play_on_start = false;
    first.play_during_fullscreen = false;
    save_settings(file, first);
    const auto updated = load_settings(file);
    require(updated.fit == Fit::fill && !updated.play_on_start && !updated.play_during_fullscreen,
            "replaced settings should be read on the next launch");
    std::ofstream(file, std::ios::trunc) << "invalid";
    bool rejected{};
    try {
        load_settings(file);
    } catch (const std::exception&) {
        rejected = true;
    }
    require(rejected, "corrupt settings should raise an error");
}

} // namespace

int main() {
    try {
        test_playback();
        test_window_coverage();
        test_video_crop();
        test_settings();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
