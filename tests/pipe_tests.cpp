#include "pipe.hpp"
#include "native.hpp"
#include "prism_settings.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <utility>

namespace {

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void test_overlapping_requests() {
    using namespace std::chrono_literals;
    using namespace turbo;

    const auto name = L"TurboWallpaper.Test." + std::to_wstring(GetCurrentProcessId());
    const Handle loading(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const Handle finish_load(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    require(loading && finish_load, "create pipe test events");
    std::atomic_bool play_during_fullscreen{};
    const PipeServer server([&](const Request& request, HANDLE stopping) {
        Response response;
        response.status.playback = Playback::loading;
        if (request.command == Command::set) {
            check_win(SetEvent(loading.get()), "Signal that the first request is loading");
            const HANDLE events[]{finish_load.get(), stopping};
            require(WaitForMultipleObjects(2, events, FALSE, 8000) == WAIT_OBJECT_0, "first request was not released");
            response.status.playback = Playback::playing;
        } else if (request.command == Command::play_during_fullscreen) {
            play_during_fullscreen = request.enabled;
        } else if (request.command == Command::visualizer && request.option == L"style") {
            response.revision = 3;
            response.visual.style = request.value;
            response.visual.enabled = true;
            response.overridden = true;
            response.visual_frames = 999;
            response.audio.available = true;
            response.colors[3] = 0x345678;
        } else if (request.command == Command::prism && request.option == L"depth.import") {
            PrismSettings settings;
            set_prism(settings, request.option, request.value);
            response.revision = 4;
            response.prism_state = serialize_prism(settings);
            response.prism_path = L"photo";
            response.prism_overridden = true;
            response.prism_frames = 99;
        } else if (request.command == Command::library_list && request.offset == 42) {
            response.revision = 2;
            response.total = 43;
            response.current.id = 99;
            response.current.clip = L"C:\\Wallpapers\\[sky] rain.mp4";
            response.current.palette[1] = 0x443322;
            response.items.push_back(response.current);
        } else if (request.command == Command::policy && request.option == L"profile.status") {
            response.status.playback = Playback::playing;
            response.profile.available = true;
            response.profile.selected = Profile::balanced;
            response.profile.effective = Profile::eco;
            response.profile.battery_override = true;
            response.profile.power = PowerSource::battery;
            response.profile.reason = L"battery";
            response.profile.effects_fps_cap = 15;
            response.profile.visualizer_fps_cap = 15;
            response.profile.particle_cap = 128;
            response.care.available = true;
            response.care.enabled = true;
            response.care.phase = CarePhase::dimmed;
            response.care.dim_after_minutes = 5;
            response.care.dim_percent = 40;
            response.care.black_after_minutes = 20;
            response.care.shift_enabled = true;
            response.care.shift_active = true;
            response.care.shift_available = true;
            response.care.offset_x = 1;
            response.care.offset_y = -2;
            response.care.reason = L"dim";
        } else if (request.command == Command::policy && request.option == L"profile.set") {
            response.result = Result::failed;
            response.error = L"The policy file could not be read. Use policy reset to replace it.";
            response.profile.available = true;
            response.care.available = true;
        } else if (request.command == Command::diagnostics) {
            // A real controller with a library includes its revision and visual
            // extension before the v5 policy and diagnostics blocks.
            response.revision = 42;
            response.prism_state = serialize_prism(PrismSettings{});
            response.prism_path = L"idle";
            response.status.playback = Playback::playing;
            response.diagnostics.available = true;
            response.diagnostics.sampled_at_ms = 5000;
            response.diagnostics.uptime_ms = 4000;
            response.diagnostics.cpu_time_100ns = 123456;
            response.diagnostics.working_set_bytes = 64 * 1024 * 1024;
            response.diagnostics.private_bytes = 32 * 1024 * 1024;
            response.diagnostics.cpu_count = 8;
            response.diagnostics.playback_state = L"playing";
            response.diagnostics.suspension_code = L"none";
            response.diagnostics.fit = L"fill";
            response.diagnostics.media_kind = L"photo";
            response.diagnostics.render_path = L"photo";
            response.diagnostics.fallback = L"none";
            response.diagnostics.display_number = 2;
            response.diagnostics.width = 3840;
            response.diagnostics.height = 2160;
            response.diagnostics.source_fps = 1.0;
            response.diagnostics.rendered = 90;
            response.diagnostics.dropped = 1;
            response.diagnostics.prism_frames = 12;
            response.diagnostics.visualizer_frames = 34;
            response.diagnostics.renderer_generation = 7;
            response.diagnostics.controller_created_at = 123456789012345678ULL;
            response.diagnostics.selected_profile = L"balanced";
            response.diagnostics.effective_profile = L"eco";
            response.diagnostics.power_source = L"battery";
            response.diagnostics.care_phase = L"dimmed";
            response.diagnostics.dim_percent = 40;
            response.diagnostics.shift_x = -2;
            response.diagnostics.shift_y = 1;
            response.diagnostics.dim_after_minutes = 5;
            response.diagnostics.black_after_minutes = 20;
            response.diagnostics.shift_enabled = true;
            response.diagnostics.audio_requested = true;
            response.diagnostics.audio_active = true;
            response.diagnostics.audio_available = true;
            response.diagnostics.audio_silent = false;
            response.diagnostics.audio_rendering = true;
            response.diagnostics.effect_fps = 30;
            response.diagnostics.packet_age_us = 1800;
            response.diagnostics.events.push_back({900, DiagnosticEventCode::started});
            response.diagnostics.events.push_back({100, DiagnosticEventCode::care_dimmed});
        }
        response.status.play_during_fullscreen = play_during_fullscreen;
        return response;
    }, name);

    auto set = std::async(std::launch::async, [&] {
        Request request;
        request.command = Command::set;
        return send_request(request, false, name);
    });
    require(WaitForSingleObject(loading.get(), 3000) == WAIT_OBJECT_0, "first request did not reach the controller");

    auto quick = std::async(std::launch::async, [&] {
        Request toggle;
        toggle.command = Command::play_during_fullscreen;
        toggle.enabled = true;
        const auto updated = send_request(toggle, false, name);
        const auto status = send_request(Request{}, false, name);
        return std::pair(updated, status);
    });
    const bool quick_finished = quick.wait_for(3s) == std::future_status::ready;
    const bool set_still_loading = set.wait_for(0s) == std::future_status::timeout;
    check_win(SetEvent(finish_load.get()), "Release the first request");
    const auto first = set.get();
    const auto [updated, status] = quick.get();
    Request query;
    query.command = Command::library_list;
    query.offset = 42;
    const auto page = send_request(query, false, name);
    Request visual;
    visual.command = Command::visualizer;
    visual.option = L"style";
    visual.value = L"waveform";
    auto settings = send_request(visual, false, name);
    require(settings.visual.style == L"waveform" && settings.visual.enabled && settings.overridden &&
        settings.visual_frames == 999 && settings.audio.available && settings.colors[3] == 0x345678,
        "visualizer round trip");
    require(page.items.size() == 1 && page.total == 43 && page.items.front().id == 99 &&
        page.current.palette[1] == 0x443322 && page.current.clip == page.items.front().clip, "page round trip");
    Request depth;
    depth.command = Command::prism;
    depth.option = L"depth.import";
    depth.value = L"C:\\Wallpapers\\Depth Maps\\\u6d77.png";
    const auto prism = send_request(depth, false, name);
    require(prism.result == Result::success && prism.prism_path == L"photo" && prism.prism_overridden &&
        prism.prism_frames == 99 && parse_prism(prism.prism_state).depth_map == depth.value, "Prism round trip");
    Request policy;
    policy.command = Command::policy;
    policy.option = L"profile.status";
    const auto profile = send_request(policy, false, name);
    require(profile.result == Result::success && profile.profile.available &&
        profile.profile.selected == Profile::balanced && profile.profile.effective == Profile::eco &&
        profile.profile.battery_override && profile.profile.power == PowerSource::battery &&
        profile.profile.reason == L"battery" && profile.profile.effects_fps_cap == 15 &&
        profile.profile.particle_cap == 128, "v5 profile round trip");
    require(profile.care.available && profile.care.enabled && profile.care.phase == CarePhase::dimmed &&
        profile.care.dim_percent == 40 && profile.care.black_after_minutes == 20 &&
        profile.care.shift_active && profile.care.offset_x == 1 && profile.care.offset_y == -2 &&
        profile.care.reason == L"dim", "v5 OLED round trip");
    Request rejected;
    rejected.command = Command::policy;
    rejected.option = L"profile.set";
    rejected.value = L"eco";
    const auto rejection = send_request(rejected, false, name);
    require(rejection.result == Result::failed && rejection.profile.available &&
        rejection.care.available && rejection.error.find(L"policy reset") != std::wstring::npos,
        "failed v5 policy request must round trip under the v5 protocol");
    auto legacy = Request{};
    const auto legacy_status = send_request(legacy, false, name);
    require(legacy_status.result == Result::success && !legacy_status.profile.available,
        "legacy status must not receive v5 fields");
    Request diagnostics;
    diagnostics.command = Command::diagnostics;
    diagnostics.option = L"status";
    const auto diagnostic = send_request(diagnostics, false, name);
    require(diagnostic.result == Result::success && diagnostic.diagnostics.available,
        "diagnostics request must round trip");
    const auto& data = diagnostic.diagnostics;
    require(data.sampled_at_ms == 5000 && data.cpu_count == 8 && data.media_kind == L"photo" &&
        data.render_path == L"photo" && data.width == 3840 && data.source_fps &&
        std::abs(*data.source_fps - 1.0) < 0.01 && data.rendered == 90 && data.dropped == 1 &&
        data.renderer_generation == 7 && data.controller_created_at == 123456789012345678ULL &&
        data.selected_profile == L"balanced" &&
        data.effective_profile == L"eco" && data.shift_x == -2 && data.shift_y == 1 &&
        data.events.size() == 2 && data.events[1].code == DiagnosticEventCode::care_dimmed,
        "diagnostics fields round trip");

    require(quick_finished && set_still_loading, "toggle and status should finish while the first request is pending");
    require(updated.result == Result::success && updated.status.play_during_fullscreen,
            "the toggle should round trip through a second pipe instance");
    require(status.result == Result::success && status.status.play_during_fullscreen &&
            status.status.playback == Playback::loading, "status should see the preference and the pending load");
    require(first.result == Result::success && first.status.playback == Playback::playing,
            "the delayed request should still complete after the quick requests");
}

} // namespace

int main() {
    try {
        test_overlapping_requests();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
