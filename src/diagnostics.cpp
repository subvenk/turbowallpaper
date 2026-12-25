#include "diagnostics.hpp"

#include <windows.h>
#include <psapi.h>
#include <winternl.h>

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <locale>
#include <sstream>

namespace turbo {
namespace {

std::wstring number(std::optional<uint64_t> value) {
    return value ? std::to_wstring(*value) : L"null";
}

std::wstring number(std::optional<unsigned> value) {
    return value ? std::to_wstring(*value) : L"null";
}

std::wstring fixed(std::optional<double> value, int precision = 1) {
    if (!value) return L"null";
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(precision) << *value;
    return out.str();
}

std::wstring json_string(std::wstring_view value) {
    std::wstring out = L"\"";
    for (const wchar_t character : value) {
        switch (character) {
        case L'\\': out += L"\\\\"; break;
        case L'\"': out += L"\\\""; break;
        case L'\n': out += L"\\n"; break;
        case L'\r': out += L"\\r"; break;
        case L'\t': out += L"\\t"; break;
        default:
            if (character < 0x20) {
                wchar_t escape[7]{};
                swprintf_s(escape, L"\\u%04x", static_cast<unsigned>(character));
                out += escape;
            } else {
                out += character;
            }
        }
    }
    return out + L'"';
}

std::wstring yes_no(bool value) { return value ? L"yes" : L"no"; }

} // namespace

ProcessSample sample_process() {
    ProcessSample sample;
    sample.sampled_at_ms = GetTickCount64();
    sample.cpu_count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) return sample;
    const auto kernel_time = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
    const auto user_time = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
    sample.cpu_time_100ns = kernel_time + user_time;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto now_100ns = (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const auto start_100ns = (static_cast<uint64_t>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
    sample.created_at = start_100ns;
    if (now_100ns > start_100ns) sample.uptime_ms = (now_100ns - start_100ns) / 10000;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                             sizeof(counters))) {
        sample.working_set_bytes = counters.WorkingSetSize;
        sample.private_bytes = counters.PrivateUsage;
    }
    sample.valid = true;
    return sample;
}

std::optional<double> cpu_percent(const ProcessSample& previous, const ProcessSample& current) {
    if (!previous.valid || !current.valid || current.sampled_at_ms <= previous.sampled_at_ms ||
        current.cpu_time_100ns < previous.cpu_time_100ns || current.cpu_count == 0)
        return std::nullopt;
    const auto elapsed = current.sampled_at_ms - previous.sampled_at_ms;
    if (elapsed < 200 || elapsed > 60000) return std::nullopt;
    const auto cpu = current.cpu_time_100ns - previous.cpu_time_100ns;
    const double percent = static_cast<double>(cpu) * 100.0 /
        (static_cast<double>(elapsed) * 10000.0 * static_cast<double>(current.cpu_count));
    return percent;
}

std::optional<double> presentation_rate(std::optional<uint64_t> previous, std::optional<uint64_t> current,
                                        uint64_t elapsed_ms, bool same_generation) {
    if (!previous || !current || !same_generation || *current < *previous || elapsed_ms < 200) return std::nullopt;
    return static_cast<double>(*current - *previous) * 1000.0 / static_cast<double>(elapsed_ms);
}

void measure_interval(const DiagnosticsData& previous, DiagnosticsData& current) {
    current.measured_cpu_percent.reset();
    current.measured_presentation_fps.reset();
    if (!previous.available || !current.available || !previous.controller_created_at ||
        previous.controller_created_at != current.controller_created_at ||
        previous.sampled_at_ms >= current.sampled_at_ms) return;
    const auto elapsed = current.sampled_at_ms - previous.sampled_at_ms;
    if (elapsed > 10000) return;
    auto process = [](const DiagnosticsData& d) {
        return ProcessSample{true, d.sampled_at_ms, d.uptime_ms, d.cpu_time_100ns,
                             d.working_set_bytes, d.private_bytes, d.cpu_count, d.controller_created_at};
    };
    current.measured_cpu_percent = cpu_percent(process(previous), process(current));
    if (previous.playback_state == L"playing" && current.playback_state == L"playing")
        current.measured_presentation_fps = presentation_rate(previous.rendered, current.rendered,
            elapsed, previous.renderer_generation == current.renderer_generation);
}

std::wstring_view diagnostic_event_name(DiagnosticEventCode code) noexcept {
    switch (code) {
    case DiagnosticEventCode::none: return L"none";
    case DiagnosticEventCode::started: return L"playback-started";
    case DiagnosticEventCode::paused: return L"playback-paused";
    case DiagnosticEventCode::stopped: return L"playback-stopped";
    case DiagnosticEventCode::suspended_fullscreen: return L"suspended-fullscreen";
    case DiagnosticEventCode::suspended_maximized: return L"suspended-maximized";
    case DiagnosticEventCode::suspended_locked: return L"suspended-locked";
    case DiagnosticEventCode::suspended_sleep: return L"suspended-sleep";
    case DiagnosticEventCode::suspended_display_off: return L"suspended-display-off";
    case DiagnosticEventCode::suspended_display_missing: return L"suspended-display-missing";
    case DiagnosticEventCode::suspended_idle_black: return L"suspended-idle-black";
    case DiagnosticEventCode::resumed: return L"playback-resumed";
    case DiagnosticEventCode::playback_error: return L"playback-error";
    case DiagnosticEventCode::native_fallback: return L"native-fallback";
    case DiagnosticEventCode::care_dimmed: return L"care-dimmed";
    case DiagnosticEventCode::care_black: return L"care-black";
    case DiagnosticEventCode::care_active: return L"care-active";
    case DiagnosticEventCode::audio_unavailable: return L"audio-unavailable";
    case DiagnosticEventCode::power_ac: return L"power-ac";
    case DiagnosticEventCode::power_battery: return L"power-battery";
    case DiagnosticEventCode::policy_reloaded: return L"policy-reloaded";
    case DiagnosticEventCode::import_completed: return L"import-completed";
    }
    return L"none";
}

std::wstring windows_build() {
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    const auto module = GetModuleHandleW(L"ntdll.dll");
    const auto function = module ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(module, "RtlGetVersion")) : nullptr;
    RTL_OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (function && function(&version) == 0) return std::to_wstring(version.dwBuildNumber);
    return L"unknown";
}

std::wstring architecture_name() {
#if defined(_M_ARM64)
    return L"arm64";
#elif defined(_WIN64)
    return L"x64";
#else
    return L"x86";
#endif
}

std::wstring safe_report(const DiagnosticsData& diagnostics) {
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << L"TurboWallpaper diagnostics report\r\n";
    out << L"Schema: TurboWallpaper Report 1\r\n";
    out << L"App: " << app_version << L" (" << architecture_name() << L")\r\n";
    out << L"Windows build: " << windows_build() << L"\r\n";
    out << L"Controller: " << (diagnostics.available ? L"online" : L"offline") << L"\r\n";
    if (diagnostics.available) {
        out << L"Playback: " << (diagnostics.playback_state.empty() ? L"unknown" : diagnostics.playback_state)
            << L" (" << (diagnostics.suspension_code.empty() ? L"none" : diagnostics.suspension_code) << L")\r\n";
        out << L"Display: " << diagnostics.display_number << L"; fit " << diagnostics.fit
            << L"; path " << diagnostics.render_path << L"; media " << diagnostics.media_kind;
        if (diagnostics.width && diagnostics.height)
            out << L" " << diagnostics.width << L"x" << diagnostics.height;
        out << L"; source " << fixed(diagnostics.source_fps) << L" fps\r\n";
        out << L"Fallback: " << (diagnostics.fallback.empty() ? L"none" : diagnostics.fallback) << L"\r\n";
        out << L"Frames: rendered " << number(diagnostics.rendered) << L"; dropped " << number(diagnostics.dropped)
            << L"; presentation " << fixed(diagnostics.measured_presentation_fps) << L" fps\r\n";
        out << L"Effects: Prism " << diagnostics.prism_frames << L" frames; visualizer "
            << diagnostics.visualizer_frames << L" frames\r\n";
        out << L"Resources: CPU " << fixed(diagnostics.measured_cpu_percent) << L"%; working set "
            << diagnostics.working_set_bytes / (1024 * 1024) << L" MiB; private "
            << diagnostics.private_bytes / (1024 * 1024) << L" MiB; uptime "
            << diagnostics.uptime_ms / 1000 << L" s\r\n";
        out << L"Audio: requested " << yes_no(diagnostics.audio_requested) << L"; active "
            << yes_no(diagnostics.audio_active) << L"; available " << yes_no(diagnostics.audio_available)
            << L"; silent " << yes_no(diagnostics.audio_silent) << L"; rendering "
            << yes_no(diagnostics.audio_rendering) << L"; packet age "
            << number(diagnostics.packet_age_us) << L" us\r\n";
    }
    out << L"Policy: " << diagnostics.selected_profile << L" selected; " << diagnostics.effective_profile
        << L" effective; " << diagnostics.power_source << L" power\r\n";
    out << L"OLED care: " << diagnostics.care_phase << L"; dim " << diagnostics.dim_percent
        << L"%; shift " << (diagnostics.shift_enabled ? L"on" : L"off") << L" ("
        << diagnostics.shift_x << L"," << diagnostics.shift_y << L")\r\n";
    out << L"Events:\r\n";
    for (const auto& event : diagnostics.events)
        out << L"  " << event.age_ms << L" ms " << diagnostic_event_name(event.code) << L"\r\n";
    return out.str();
}

std::wstring safe_report_json(const DiagnosticsData& diagnostics) {
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << L"{\"schema\":\"TurboWallpaper Report 1\"";
    out << L",\"app_version\":" << json_string(app_version);
    out << L",\"architecture\":" << json_string(architecture_name());
    out << L",\"windows_build\":" << json_string(windows_build());
    out << L",\"controller\":" << json_string(diagnostics.available ? L"online" : L"offline");
    out << L",\"playback\":{\"state\":" << json_string(diagnostics.playback_state)
        << L",\"suspension\":" << json_string(diagnostics.suspension_code)
        << L",\"display\":" << diagnostics.display_number
        << L",\"fit\":" << json_string(diagnostics.fit)
        << L",\"path\":" << json_string(diagnostics.render_path)
        << L",\"media\":" << json_string(diagnostics.media_kind)
        << L",\"width\":" << diagnostics.width << L",\"height\":" << diagnostics.height
        << L",\"source_fps\":" << fixed(diagnostics.source_fps)
        << L",\"fallback\":" << json_string(diagnostics.fallback) << L"}";
    out << L",\"frames\":{\"rendered\":" << number(diagnostics.rendered)
        << L",\"dropped\":" << number(diagnostics.dropped)
        << L",\"presentation_fps\":" << fixed(diagnostics.measured_presentation_fps)
        << L",\"prism\":" << diagnostics.prism_frames
        << L",\"visualizer\":" << diagnostics.visualizer_frames << L"}";
    out << L",\"resources\":{\"cpu_percent\":" << fixed(diagnostics.measured_cpu_percent)
        << L",\"working_set_mib\":" << diagnostics.working_set_bytes / (1024 * 1024)
        << L",\"private_mib\":" << diagnostics.private_bytes / (1024 * 1024)
        << L",\"uptime_seconds\":" << diagnostics.uptime_ms / 1000
        << L",\"cpu_count\":" << diagnostics.cpu_count << L"}";
    out << L",\"audio\":{\"requested\":" << (diagnostics.audio_requested ? L"true" : L"false")
        << L",\"active\":" << (diagnostics.audio_active ? L"true" : L"false")
        << L",\"available\":" << (diagnostics.audio_available ? L"true" : L"false")
        << L",\"silent\":" << (diagnostics.audio_silent ? L"true" : L"false")
        << L",\"rendering\":" << (diagnostics.audio_rendering ? L"true" : L"false")
        << L",\"effect_fps\":" << diagnostics.effect_fps
        << L",\"packet_age_us\":" << number(diagnostics.packet_age_us) << L"}";
    out << L",\"policy\":{\"selected\":" << json_string(diagnostics.selected_profile)
        << L",\"effective\":" << json_string(diagnostics.effective_profile)
        << L",\"power\":" << json_string(diagnostics.power_source)
        << L",\"care_phase\":" << json_string(diagnostics.care_phase)
        << L",\"dim_percent\":" << diagnostics.dim_percent
        << L",\"shift_enabled\":" << (diagnostics.shift_enabled ? L"true" : L"false")
        << L",\"shift_x\":" << diagnostics.shift_x
        << L",\"shift_y\":" << diagnostics.shift_y << L"}";
    out << L",\"events\":[";
    for (size_t i = 0; i < diagnostics.events.size(); ++i) {
        if (i) out << L',';
        out << L"{\"age_ms\":" << diagnostics.events[i].age_ms
            << L",\"code\":" << json_string(diagnostic_event_name(diagnostics.events[i].code)) << L"}";
    }
    out << L"]}";
    return out.str();
}

} // namespace turbo
