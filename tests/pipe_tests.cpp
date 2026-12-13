#include "pipe.hpp"
#include "native.hpp"
#include "prism_settings.hpp"

#include <atomic>
#include <chrono>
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
