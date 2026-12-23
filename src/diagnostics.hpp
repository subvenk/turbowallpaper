#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace turbo {

inline constexpr wchar_t app_version[] = L"0.5.0-rc.1";

// Enumerated transitions only. The ring never stores filenames, window titles,
// input details or raw error text.
enum class DiagnosticEventCode : unsigned {
    none = 0,
    started,
    paused,
    stopped,
    suspended_fullscreen,
    suspended_maximized,
    suspended_locked,
    suspended_sleep,
    suspended_display_off,
    suspended_display_missing,
    suspended_idle_black,
    resumed,
    playback_error,
    native_fallback,
    care_dimmed,
    care_black,
    care_active,
    audio_unavailable,
    power_ac,
    power_battery,
    policy_reloaded,
    import_completed
};

struct DiagnosticEvent {
    uint64_t age_ms{};
    DiagnosticEventCode code{DiagnosticEventCode::none};
};

struct ProcessSample {
    bool valid{};
    uint64_t sampled_at_ms{};
    uint64_t uptime_ms{};
    uint64_t cpu_time_100ns{};
    uint64_t working_set_bytes{};
    uint64_t private_bytes{};
    unsigned cpu_count{};
    uint64_t created_at{};
};

// One explicit diagnostics observation. Routine status never carries this
// structure, and no background sampler fills it.
struct DiagnosticsData {
    bool available{};
    uint64_t sampled_at_ms{};
    uint64_t uptime_ms{};
    uint64_t cpu_time_100ns{};
    uint64_t working_set_bytes{};
    uint64_t private_bytes{};
    unsigned cpu_count{};
    std::optional<double> measured_cpu_percent;
    std::optional<double> measured_presentation_fps;

    unsigned width{}, height{};
    std::optional<double> source_fps;
    std::optional<uint64_t> rendered;
    std::optional<uint64_t> dropped;
    uint64_t prism_frames{};
    uint64_t visualizer_frames{};
    uint64_t renderer_generation{};
    // Internal sample identity only. Excluded from reports and CLI output.
    uint64_t controller_created_at{};

    std::wstring playback_state;
    std::wstring suspension_code;
    std::wstring fit;
    std::wstring media_kind;
    std::wstring render_path;
    std::wstring fallback;
    unsigned display_number{};

    std::wstring selected_profile;
    std::wstring effective_profile;
    std::wstring power_source;
    std::wstring care_phase;
    unsigned dim_percent{};
    int shift_x{}, shift_y{};
    unsigned dim_after_minutes{}, black_after_minutes{};
    bool shift_enabled{};

    bool audio_requested{};
    bool audio_active{};
    bool audio_available{};
    bool audio_silent{};
    bool audio_rendering{};
    unsigned effect_fps{};
    std::optional<unsigned> packet_age_us;

    std::vector<DiagnosticEvent> events;
};

[[nodiscard]] ProcessSample sample_process();
void measure_interval(const DiagnosticsData& previous, DiagnosticsData& current);
[[nodiscard]] std::optional<double> cpu_percent(const ProcessSample& previous,
                                                const ProcessSample& current);
[[nodiscard]] std::optional<double> presentation_rate(std::optional<uint64_t> previous,
                                                      std::optional<uint64_t> current,
                                                      uint64_t elapsed_ms,
                                                      bool same_generation);
[[nodiscard]] std::wstring_view diagnostic_event_name(DiagnosticEventCode code) noexcept;
[[nodiscard]] std::wstring windows_build();
[[nodiscard]] std::wstring architecture_name();
[[nodiscard]] std::wstring safe_report(const DiagnosticsData& diagnostics);
[[nodiscard]] std::wstring safe_report_json(const DiagnosticsData& diagnostics);

} // namespace turbo
