#include "playback_state.hpp"
#include "settings.hpp"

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
    environment.fullscreen = true;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::suspended, "fullscreen should suspend playback");
    require(playback_state(Intent::paused, false, true, false, environment) == Playback::paused, "manual pause should take precedence");
    environment.locked = true;
    require(suspension(environment) == L"Windows session is locked", "lock should be reported before fullscreen");
    environment.locked = false;
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::suspended, "an outstanding pause condition should block resume");
    environment.fullscreen = false;
    require(playback_state(Intent::paused, false, true, false, environment) == Playback::paused, "clearing a condition should preserve manual pause");
    require(playback_state(Intent::playing, false, true, false, environment) == Playback::playing, "clearing all conditions should allow automatic resume");
    require(playback_state(Intent::stopped, false, false, false, environment) == Playback::stopped, "automatic resume should never start a stopped clip");
    require(playback_state(Intent::stopped, false, false, true, environment) == Playback::error, "a first-use load failure should remain visible");
    require(playback_state(Intent::playing, false, true, true, environment) == Playback::playing, "a rejected replacement should keep the previous wallpaper playing");
}

void test_settings() {
    using namespace turbo;
    const auto file = std::filesystem::current_path() / (L"state-test-" + std::to_wstring(GetCurrentProcessId()) + L".txt");
    struct Cleanup {
        std::filesystem::path file;
        ~Cleanup() { std::error_code ignored; std::filesystem::remove(file, ignored); }
    } cleanup{file};

    require(load_settings(file).clip.empty(), "settings should be optional on first launch");
    Settings first{L"C:\\Wallpaper Collection\\枝.mp4", L"\\\\?\\DISPLAY#OLED #1", Fit::contain, true};
    save_settings(file, first);
    const auto loaded = load_settings(file);
    require(loaded.clip == first.clip && loaded.display_id == first.display_id &&
            loaded.fit == Fit::contain && loaded.play_on_start, "settings should preserve the original Unicode path and display");
    first.fit = Fit::fill;
    first.play_on_start = false;
    save_settings(file, first);
    const auto updated = load_settings(file);
    require(updated.fit == Fit::fill && !updated.play_on_start, "replaced settings should be read on the next launch");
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
        test_settings();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
