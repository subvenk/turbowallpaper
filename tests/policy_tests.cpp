#include "playback_state.hpp"
#include "profile_effects.hpp"
#include "runtime_policy.hpp"
#include "native.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

using namespace turbo;

CareInputs care_inputs(uint64_t idle_ms) {
    CareInputs inputs;
    inputs.now_ms = 1000000 + idle_ms;
    inputs.last_input_ms = 1000000;
    inputs.active_since_ms = 1000000;
    inputs.eligible = true;
    inputs.fill = true;
    return inputs;
}

void test_defaults() {
    PolicyPreferences defaults;
    require(defaults.profile == Profile::original, "Original must be the default profile");
    require(!defaults.battery_eco, "Battery override must default off");
    require(!defaults.care.enabled, "OLED care must default off");
    require(defaults.care.dim_minutes == 5 && defaults.care.dim_percent == 40,
            "Default dim settings must match the plan");
    require(!defaults.care.black_minutes && !defaults.care.shift, "Blackout and shift must default off");
    require(format_policy(defaults) == L"TurboWallpaper Policy 1\noriginal 0 0 5 40 0 0\n",
            "Default policy text must be stable");
    require(format_policy(parse_policy(format_policy(defaults))) == format_policy(defaults),
            "Policy text must round trip");
    PolicyPreferences dim_off;
    dim_off.care.dim_minutes = 0;
    dim_off.care.dim_percent = 35;
    require(parse_policy(format_policy(dim_off)).care.dim_percent == 35,
            "A disabled dim timer must preserve the configured dim amount");
}

void test_care_boundaries() {
    CareSettings settings;
    settings.enabled = true;
    const uint64_t five_minutes = 5 * 60000;
    require(resolve_care(settings, care_inputs(five_minutes - 1)).phase == CarePhase::active,
            "One millisecond before the dim threshold stays active");
    auto dimmed = resolve_care(settings, care_inputs(five_minutes));
    require(dimmed.phase == CarePhase::dimmed && dimmed.dim && !dimmed.black,
            "Exact dim threshold dims");
    require(dimmed.dim_percent == 40, "Dim decision carries the configured opacity");
    require(resolve_care(settings, care_inputs(0)).phase == CarePhase::active, "Fresh input stays active");

    settings.dim_minutes = 0;
    settings.black_minutes = 20;
    require(resolve_care(settings, care_inputs(five_minutes)).phase == CarePhase::active,
            "Black-only settings do not dim");
    auto black = resolve_care(settings, care_inputs(20 * 60000));
    require(black.phase == CarePhase::black && black.black && !black.dim, "Black-only threshold blacks out");

    settings.dim_minutes = 5;
    require(resolve_care(settings, care_inputs(20 * 60000)).phase == CarePhase::black,
            "A jump past both thresholds goes directly to black");

    settings.enabled = false;
    require(resolve_care(settings, care_inputs(24 * 60000)).phase == CarePhase::off,
            "Disabled care has a fast path even when idle");

    auto unavailable = care_inputs(five_minutes);
    unavailable.input_known = false;
    require(resolve_care(settings, unavailable).phase == CarePhase::off,
            "Invalid input samples fail open");
}

void test_care_preview_and_shift() {
    CareSettings settings;
    settings.enabled = true;
    settings.shift = true;
    auto preview = care_inputs(0);
    preview.preview = true;
    const auto dimmed = resolve_care(settings, preview);
    require(dimmed.phase == CarePhase::dimmed && dimmed.reason == L"preview" && dimmed.dim,
            "Preview forces the configured tint without waiting");
    require(dimmed.shift_active && dimmed.shift_available, "Preview keeps an enabled shift");
    preview.fill = false;
    require(!resolve_care(settings, preview).shift_active, "Fit disables pixel shift");

    auto black = care_inputs(240 * 60000);
    settings.black_minutes = 240;
    require(!resolve_care(settings, black).shift_active, "Blackout does not advance visible content");

    CareInputs ineligible = care_inputs(240 * 60000);
    ineligible.eligible = false;
    const auto inactive = resolve_care(settings, ineligible);
    require(inactive.phase == CarePhase::active && !inactive.dim && !inactive.black && !inactive.shift_active,
            "Other suspension reasons leave care inactive");
}

void test_idle_ticks() {
    require(idle_from_ticks(1000, 250).value_or(0) == 750, "Ticks convert to idle milliseconds");
    require(idle_from_ticks(10, 0xFFFFFFF0u).value_or(0) == 26,
            "32-bit tick subtraction must survive wraparound");
    require(!idle_from_ticks(0, 0x80000000u).has_value(),
            "Samples older than half the tick range must fail open");
}

void test_shift_geometry() {
    const auto first = shift_offset(0);
    require(first == std::pair(0, 0), "Pixel shift starts at the identity offset");
    int min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    for (unsigned step = 0; step < shift_cycle * 2; ++step) {
        const auto [x, y] = shift_offset(step);
        const auto [next_x, next_y] = shift_offset(step + 1);
        require(std::abs(x) <= static_cast<int>(shift_limit) && std::abs(y) <= static_cast<int>(shift_limit),
                "Shift offsets must stay inside two pixels");
        require(std::abs(x - next_x) <= 1 && std::abs(y - next_y) <= 1,
                "Each shift move, including wrap, is at most one pixel per axis");
        min_x = std::min(min_x, x); max_x = std::max(max_x, x);
        min_y = std::min(min_y, y); max_y = std::max(max_y, y);
    }
    require(min_x == -2 && max_x == 2 && min_y == -2 && max_y == 2,
            "A full cycle must cover both axes on all sides");
    require(shift_offset(shift_cycle) == shift_offset(0), "Shift cycles after 16 steps");
}

void test_profiles() {
    PolicyPreferences preferences;
    auto selected = resolve_profile(preferences, PowerSource::ac);
    require(selected.effective == Profile::original && selected.reason == L"selected", "AC uses the selection");
    const auto original = profile_limits(Profile::original);
    require(original.effects_fps == 60 && original.particle_cap == 8192 && original.bloom &&
            !original.native_video, "Original must not limit effects");
    const auto balanced = profile_limits(Profile::balanced);
    require(balanced.effects_fps == 30 && balanced.particle_cap == 512 && balanced.visualizer_bands == 64 &&
            balanced.bloom, "Balanced caps independent effects without disabling grading");
    const auto eco = profile_limits(Profile::eco);
    for (auto glow : {0u, 25u, 100u}) {
        for (auto profile : {Profile::original, Profile::balanced, Profile::eco}) {
            VisualSettings visual;
            visual.glow = glow;
            visual.fps = 60;
            visual.bands = 128;
            visual.bass_pulse = true;
            const auto limits = profile_limits(profile);
            apply_visual_limits(visual, limits);
            require(visual.glow == (profile == Profile::eco ? 0u : glow), "Preserve numeric glow outside Eco");
            require(visual.bass_pulse == (profile != Profile::eco), "Eco disables bass pulse");
            require(visual.fps == limits.visualizer_fps && visual.bands == limits.visualizer_bands,
                    "Apply visualizer caps");
        }
    }
    PrismSettings scene;
    scene.enabled = true;
    scene.fog = 60;
    require(particle_overlay_needed(scene), "Fog alone requires a layer");
    apply_prism_limits(scene, eco);
    require(!particle_overlay_needed(scene), "Eco releases fog-only layer");
    scene.particles = scene.reactive = true;
    require(particle_overlay_needed(scene) && prism_audio_needed(scene, false), "Reactive particles survive Eco");
    scene.particles = false;
    scene.depth = true;
    scene.camera_mode = L"music";
    require(prism_audio_needed(scene, true) && !prism_audio_needed(scene, false), "Music camera only on photos");
    require(eco.effects_fps == 15 && eco.particle_cap == 128 && !eco.bloom && !eco.fog &&
            !eco.light_rays && !eco.depth_of_field && eco.native_video,
            "Eco caps effects and prefers native video");

    preferences.profile = Profile::balanced;
    preferences.battery_eco = true;
    auto battery = resolve_profile(preferences, PowerSource::battery);
    require(battery.selected == Profile::balanced && battery.effective == Profile::eco &&
            battery.reason == L"battery", "Battery override applies Eco without changing the selection");
    auto ac = resolve_profile(preferences, PowerSource::ac);
    require(ac.effective == Profile::balanced && ac.reason == L"selected", "AC restores the selected profile");
    auto unknown = resolve_profile(preferences, PowerSource::unknown);
    require(unknown.effective == Profile::balanced && unknown.reason == L"unknown power",
            "Unknown power uses the selected profile");
    preferences.profile = Profile::eco;
    require(resolve_profile(preferences, PowerSource::ac).effective == Profile::eco,
            "A manual selection stays effective after the battery override");
}

void test_validation() {
    CareSettings settings;
    settings.black_minutes = 5;
    require(!validate_care(settings).empty(), "Black must be longer than dim when both are enabled");
    settings.dim_minutes = 0;
    require(validate_care(settings).empty(), "Black-only timers are valid");
    settings.black_minutes = 1;
    require(!validate_care(settings).empty(), "Black minimum is two minutes");
    settings.black_minutes = 0;
    settings.dim_percent = 9;
    require(!validate_care(settings).empty(), "Dim opacity must be at least ten percent");
    settings.dim_percent = 81;
    require(!validate_care(settings).empty(), "Dim opacity must not exceed eighty percent");
    settings.dim_percent = 80;
    settings.dim_minutes = 121;
    require(!validate_care(settings).empty(), "Dim minutes must not exceed 120");
}

void test_storage() {
    const auto root = std::filesystem::current_path() /
        (L"policy-test-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    struct Cleanup {
        std::filesystem::path root;
        ~Cleanup() { std::error_code ignored; std::filesystem::remove_all(root, ignored); }
    } cleanup{root};
    std::filesystem::create_directories(root);
    const auto file = root / L"policy.txt";

    require(load_policy(file).state == PolicyFileState::missing, "A missing policy file means safe defaults");
    require(!std::filesystem::exists(file), "Reading a missing policy must not create it");

    PolicyPreferences value;
    value.profile = Profile::eco;
    value.battery_eco = true;
    value.care = {true, 7, 55, 30, true};
    save_policy(file, value);
    const auto loaded = load_policy(file);
    require(loaded.state == PolicyFileState::loaded && loaded.preferences == value,
            "Policy preferences must survive a restart");

    std::ofstream(file, std::ios::trunc) << "TurboWallpaper Policy 1\nbalanced 0 1 30 40 20 0\n";
    const auto malformed = load_policy(file);
    require(malformed.state == PolicyFileState::malformed && malformed.preferences == PolicyPreferences{},
            "Contradictory timers must fall back to safe defaults");
    require(std::filesystem::file_size(file) > 0, "A malformed policy file must be preserved");

    std::ofstream(file, std::ios::trunc) << "TurboWallpaper Policy 2\noriginal 0 0 5 40 0 0\n";
    const auto newer = load_policy(file);
    require(newer.state == PolicyFileState::newer && newer.preferences == PolicyPreferences{},
            "A newer policy file is preserved and reported separately from malformed data");
    require(newer.error.find(L"newer") != std::wstring::npos && newer.error.find(L"2") != std::wstring::npos,
            "A newer policy warning names the unsupported version");
    require(std::filesystem::file_size(file) > 0, "A newer policy file must be preserved");

    std::ofstream(file, std::ios::trunc) << "TurboWallpaper Policy 1\noriginal 0 0 5 40 0\n";
    require(load_policy(file).state == PolicyFileState::malformed, "Truncated records are rejected");

    std::ofstream(file, std::ios::trunc) << "TurboWallpaper Policy 1\noriginal 2 0 5 40 0 0\n";
    require(load_policy(file).state == PolicyFileState::malformed, "Non-boolean switches are rejected");

    // A write failure must keep the previous valid file.
    const auto previous = format_policy(value);
    bool failed{};
    try { save_policy(root, value); } catch (const std::exception&) { failed = true; }
    require(failed, "Saving to an unusable path must raise an error");
    save_policy(file, value);
    std::ifstream existing(file, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(existing), {}};
    require(bytes == utf8(previous), "A reported write failure must not corrupt the previous policy");
}

void test_idle_black_state() {
    Conditions conditions;
    conditions.idle_black = true;
    require(suspension(conditions) == L"Wallpaper blacked out while idle",
            "Idle blackout reports its own suspension reason");
    require(playback_state(Intent::playing, false, true, false, conditions) == Playback::suspended,
            "Idle blackout suspends an otherwise playing clip");
    conditions.locked = true;
    require(suspension(conditions) == L"Windows session is locked", "Lock stays more important than idle black");
    conditions.locked = false;
    conditions.coverage = Coverage::fullscreen;
    require(suspension(conditions) == L"Fullscreen app on the selected display",
            "Fullscreen suspension stays ahead of idle black");
    conditions.coverage = Coverage::maximized;
    require(suspension(conditions) == L"Maximized app on the selected display", "Maximized outranks idle");
    conditions.play_during_fullscreen = true;
    require(suspension(conditions) == L"Wallpaper blacked out while idle",
            "The fullscreen override only bypasses fullscreen");
    require(playback_state(Intent::paused, false, true, false, conditions) == Playback::paused,
            "Manual pause stays dominant");
    require(needs_playback_tick(Intent::paused, true, false, true), "Watch for input during paused blackout");
    require(!needs_playback_tick(Intent::paused, true, true, false), "Stop watching when the frame is revealed");
    require(!needs_playback_tick(Intent::stopped, true, true, true), "Stop cancels the wake check");
    require(playback_state(Intent::stopped, false, false, false, conditions) == Playback::stopped,
            "Idle blackout never starts a stopped clip");
}

} // namespace

int main() {
    try {
        test_defaults();
        test_care_boundaries();
        test_care_preview_and_shift();
        test_idle_ticks();
        test_shift_geometry();
        test_profiles();
        test_validation();
        test_storage();
        test_idle_black_state();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
