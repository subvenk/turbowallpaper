#include "diagnostics.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

bool close(double a, double b) { return std::abs(a - b) < 0.001; }

void test_cpu_percent() {
    using namespace turbo;
    ProcessSample previous;
    previous.valid = true;
    previous.sampled_at_ms = 1000;
    previous.cpu_time_100ns = 0;
    previous.cpu_count = 4;
    ProcessSample current = previous;
    current.sampled_at_ms = 2000;
    current.cpu_time_100ns = 1000000; // 100 ms of CPU time in one second on four CPUs.
    const auto percent = cpu_percent(previous, current);
    require(percent && close(*percent, 2.5), "CPU share");
    ProcessSample backwards = current;
    backwards.cpu_time_100ns = 0;
    require(!cpu_percent(current, backwards), "CPU counters must move forward");
    backwards = previous;
    backwards.sampled_at_ms = 1100;
    require(!cpu_percent(previous, backwards), "CPU samples must be at least 200 ms apart");
    backwards = current;
    backwards.cpu_count = 0;
    require(!cpu_percent(previous, backwards), "CPU count must be known");
}

void test_presentation_rate() {
    using namespace turbo;
    const auto rate = presentation_rate(100, 160, 1000, true);
    require(rate && close(*rate, 60.0), "Presentation rate");
    require(!presentation_rate(100, 160, 1000, false), "Generation changes reset the rate");
    require(!presentation_rate(100, 90, 1000, true), "Counters must move forward");
    require(!presentation_rate(100, 160, 100, true), "Samples must be far enough apart");
    require(!presentation_rate(std::nullopt, 160, 1000, true), "Missing previous counter");
}

void test_sample_identity() {
    using namespace turbo;
    DiagnosticsData before;
    before.available = true;
    before.controller_created_at = 123456789;
    before.playback_state = L"playing";
    before.cpu_count = 4;
    before.rendered = 100;
    auto after = before;
    after.sampled_at_ms = 1000;
    after.rendered = 130;
    measure_interval(before, after);
    require(after.measured_presentation_fps == 30.0 && after.measured_cpu_percent == 0.0, "Same session");
    after.playback_state = L"paused";
    measure_interval(before, after);
    require(!after.measured_presentation_fps, "Paused samples have no presentation rate");
    after.playback_state = L"playing";
    ++after.renderer_generation;
    measure_interval(before, after);
    require(!after.measured_presentation_fps, "Do not average across pause/resume");
    after.renderer_generation = before.renderer_generation;
    ++after.controller_created_at;
    measure_interval(before, after);
    require(!after.measured_cpu_percent && !after.measured_presentation_fps, "Controller restart resets rates");
    require(safe_report_json(before).find(L"123456789") == std::wstring::npos, "Keep identity private");
}

void test_report_is_safe() {
    using namespace turbo;
    DiagnosticsData data;
    data.available = true;
    data.uptime_ms = 65000;
    data.cpu_count = 8;
    data.measured_cpu_percent = 1.5;
    data.measured_presentation_fps = 59.9;
    data.working_set_bytes = 12 * 1024 * 1024;
    data.private_bytes = 8 * 1024 * 1024;
    data.playback_state = L"playing";
    data.suspension_code = L"none";
    data.fit = L"fill";
    data.media_kind = L"video";
    data.render_path = L"native-video";
    data.fallback = L"none";
    data.width = 1920;
    data.height = 1080;
    data.selected_profile = L"original";
    data.effective_profile = L"original";
    data.power_source = L"ac";
    data.care_phase = L"active";
    data.dim_percent = 40;
    data.dim_after_minutes = 5;
    data.black_after_minutes = 20;
    data.shift_enabled = true;
    data.events.push_back({1200, DiagnosticEventCode::started});
    data.events.push_back({500, DiagnosticEventCode::care_active});
    const auto text = safe_report(data);
    require(text.find(L"TurboWallpaper diagnostics report") != std::wstring::npos, "Report header");
    require(text.find(app_version) != std::wstring::npos, "Report version");
    require(text.find(L"playback-started") != std::wstring::npos, "Report events");
    require(text.find(L"C:\\") == std::wstring::npos, "Report must not contain paths");
    require(text.find(L"Users") == std::wstring::npos, "Report must not contain profiles");
    const auto json = safe_report_json(data);
    require(json.find(L"\"schema\":\"TurboWallpaper Report 1\"") != std::wstring::npos, "Report JSON schema");
    require(json.find(L"\"controller\":\"online\"") != std::wstring::npos, "Report JSON controller");
    require(json.find(L"\"code\":\"playback-started\"") != std::wstring::npos, "Report JSON events");
    require(json.find(L"C:\\\\") == std::wstring::npos, "Report JSON must not contain paths");
}

void test_event_names() {
    using namespace turbo;
    require(diagnostic_event_name(DiagnosticEventCode::care_black) == L"care-black", "Event name");
    require(diagnostic_event_name(DiagnosticEventCode::suspended_idle_black) == L"suspended-idle-black",
            "Idle event name");
    require(!architecture_name().empty() && !windows_build().empty(), "Platform description");
}

void test_process_sample() {
    using namespace turbo;
    const auto sample = sample_process();
    require(sample.valid && sample.cpu_count > 0 && sample.sampled_at_ms > 0, "Process sample");
    require(sample.working_set_bytes > 0 && sample.private_bytes > 0, "Process memory sample");
    require(sample.uptime_ms > 0 && sample.uptime_ms <= sample.sampled_at_ms + 60000,
            "Process uptime is distinct from system boot ticks");
}

} // namespace

int main() {
    try {
        test_cpu_percent();
        test_presentation_rate();
        test_sample_identity();
        test_report_is_safe();
        test_event_names();
        test_process_sample();
        std::cout << "diagnostics tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
