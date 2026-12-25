#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace turbo {

// v0.5.0 device-local policy. This type never contains derived limits,
// timestamps, metrics or window state, and it is safe to test without Win32.
enum class Profile : unsigned { original = 0, balanced = 1, eco = 2 };
enum class PowerSource : unsigned { unknown = 0, ac = 1, battery = 2 };
enum class CarePhase : unsigned { off = 0, active = 1, dimmed = 2, black = 3 };

struct CareSettings {
    bool enabled{};
    unsigned dim_minutes{5};
    unsigned dim_percent{40};
    unsigned black_minutes{}; // zero means off
    bool shift{};
    bool operator==(const CareSettings&) const = default;
};

struct PolicyPreferences {
    Profile profile{Profile::original};
    bool battery_eco{};
    CareSettings care;
    bool operator==(const PolicyPreferences&) const = default;
};

struct EffectiveProfile {
    Profile selected{Profile::original};
    Profile effective{Profile::original};
    bool battery_override{};
    PowerSource power{PowerSource::unknown};
    std::wstring_view reason{L"selected"};
};

struct ProfileLimits {
    unsigned effects_fps{60};
    unsigned visualizer_fps{60};
    unsigned visualizer_bands{128};
    unsigned particle_cap{8192};
    bool bloom{true};
    bool fog{true};
    bool light_rays{true};
    bool depth_of_field{true};
    bool visualizer_glow{true};
    bool bass_pulse{true};
    // Eco keeps native video untouched and bypasses graded frame-server processing.
    bool native_video{};
};

ProfileLimits profile_limits(Profile profile) noexcept;
std::wstring_view profile_name(Profile profile) noexcept;
std::wstring_view power_name(PowerSource power) noexcept;
EffectiveProfile resolve_profile(const PolicyPreferences& preferences, PowerSource power) noexcept;

// Immutable observations for one policy pass. Timestamps are monotonic
// milliseconds; the caller converts GetLastInputInfo once. No Win32 inside.
struct CareInputs {
    uint64_t now_ms{};
    uint64_t last_input_ms{};
    uint64_t active_since_ms{};
    unsigned shift_step{};
    bool input_known{true};
    bool eligible{true};
    bool fill{};
    bool preview{};
};

struct CareDecision {
    CarePhase phase{CarePhase::off};
    unsigned dim_percent{};
    bool dim{};
    bool black{};
    int shift_x{};
    int shift_y{};
    bool shift_active{};
    bool shift_available{};
    std::wstring_view reason{L"disabled"};
    bool operator==(const CareDecision&) const = default;
};

constexpr unsigned shift_cycle = 16;
constexpr unsigned shift_limit = 2;
// Deterministic perimeter walk. Consecutive steps, including the wrap from 15
// to 0, move at most one pixel per axis and stay inside the +/-2 square.
std::pair<int, int> shift_offset(unsigned step) noexcept;
CareDecision resolve_care(const CareSettings& settings, const CareInputs& inputs) noexcept;

// Converts GetLastInputInfo/GetTickCount 32-bit ticks to idle milliseconds.
// Unsigned subtraction handles the 49.7-day wraparound. Samples older than half
// the range are treated as unavailable so care fails open.
std::optional<uint64_t> idle_from_ticks(uint32_t now_ticks, uint32_t last_ticks) noexcept;

// Validation returns a specific message and leaves the previous settings intact.
std::wstring validate_care(const CareSettings& settings);
void validate_policy(const PolicyPreferences& preferences);

std::wstring format_policy(const PolicyPreferences& preferences);
PolicyPreferences parse_policy(std::wstring_view text);

enum class PolicyFileState { missing, loaded, malformed, newer };
struct PolicyLoad {
    PolicyPreferences preferences;
    PolicyFileState state{PolicyFileState::missing};
    std::wstring error;
};

// Bounded (4 KiB) read. A malformed or newer file keeps its bytes on disk and
// returns safe defaults plus a recoverable warning.
PolicyLoad load_policy(const std::filesystem::path& path);
void save_policy(const std::filesystem::path& path, const PolicyPreferences& preferences);
std::filesystem::path policy_path();

} // namespace turbo
