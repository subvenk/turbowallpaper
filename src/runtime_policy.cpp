#include "runtime_policy.hpp"
#include "native.hpp"
#include "settings.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <locale>
#include <sstream>
#include <tuple>

namespace turbo {
namespace {

constexpr std::array<std::pair<int, int>, shift_cycle> shift_steps{{
    {0, 0}, {1, 0}, {1, -1}, {1, -2}, {0, -2}, {-1, -2}, {-2, -2}, {-2, -1},
    {-2, 0}, {-2, 1}, {-2, 2}, {-1, 2}, {0, 2}, {1, 2}, {2, 2}, {1, 1}
}};

constexpr uint64_t minute = 60000;

std::wstring_view profile_token(Profile profile) {
    switch (profile) {
    case Profile::original: return L"original";
    case Profile::balanced: return L"balanced";
    case Profile::eco: return L"eco";
    }
    return L"original";
}

} // namespace

ProfileLimits profile_limits(Profile profile) noexcept {
    switch (profile) {
    case Profile::balanced:
        return {30, 30, 64, 512, true, true, true, true, true, true, false};
    case Profile::eco:
        return {15, 15, 32, 128, false, false, false, false, false, false, true};
    case Profile::original:
    default:
        return {};
    }
}

std::wstring_view profile_name(Profile profile) noexcept {
    return profile_token(profile);
}

std::wstring_view power_name(PowerSource power) noexcept {
    switch (power) {
    case PowerSource::ac: return L"ac";
    case PowerSource::battery: return L"battery";
    case PowerSource::unknown: default: return L"unknown";
    }
}

EffectiveProfile resolve_profile(const PolicyPreferences& preferences, PowerSource power) noexcept {
    EffectiveProfile result;
    result.selected = preferences.profile;
    result.effective = preferences.profile;
    result.power = power;
    result.battery_override = preferences.battery_eco;
    if (preferences.battery_eco && power == PowerSource::battery) {
        result.effective = Profile::eco;
        result.reason = L"battery";
    } else if (preferences.battery_eco && power == PowerSource::unknown) {
        result.reason = L"unknown power";
    } else {
        result.reason = L"selected";
    }
    return result;
}

std::pair<int, int> shift_offset(unsigned step) noexcept {
    return shift_steps[step % shift_cycle];
}

CareDecision resolve_care(const CareSettings& settings, const CareInputs& inputs) noexcept {
    CareDecision result;
    result.shift_available = settings.shift && inputs.fill;
    if (!settings.enabled) {
        result.reason = L"disabled";
        return result;
    }
    if (!inputs.input_known) {
        result.reason = L"input unavailable";
        return result;
    }
    const uint64_t now = inputs.now_ms;
    const uint64_t last_input = std::min(inputs.last_input_ms, now);
    const uint64_t active = std::min(inputs.active_since_ms, now);
    const uint64_t recent = std::max(last_input, active);
    const uint64_t idle = now - recent;
    const uint64_t dim_at = uint64_t(settings.dim_minutes) * minute;
    const uint64_t black_at = uint64_t(settings.black_minutes) * minute;
    if (inputs.preview) result.phase = CarePhase::dimmed;
    else if (settings.black_minutes && idle >= black_at) result.phase = CarePhase::black;
    else if (settings.dim_minutes && idle >= dim_at) result.phase = CarePhase::dimmed;
    else result.phase = CarePhase::active;

    if (!inputs.eligible) {
        result.phase = CarePhase::active;
        result.reason = L"inactive";
        return result;
    }
    result.dim_percent = settings.dim_percent;
    result.dim = result.phase == CarePhase::dimmed;
    result.black = result.phase == CarePhase::black;
    result.reason = inputs.preview ? L"preview" :
                    result.phase == CarePhase::black ? L"black" :
                    result.phase == CarePhase::dimmed ? L"dim" : L"active";
    if (result.shift_available && result.phase != CarePhase::black) {
        std::tie(result.shift_x, result.shift_y) = shift_offset(inputs.shift_step);
        result.shift_active = true;
    }
    return result;
}

std::optional<uint64_t> idle_from_ticks(uint32_t now_ticks, uint32_t last_ticks) noexcept {
    const uint32_t elapsed = now_ticks - last_ticks;
    // A sample more than ~24.8 days old is ambiguous around wraparound or a
    // non-monotonic reading. Fail open rather than blacking out unexpectedly.
    if (elapsed > 0x7FFFFFFFu) return std::nullopt;
    return elapsed;
}

std::wstring validate_care(const CareSettings& s) {
    if (s.dim_minutes > 120) return L"Dim after must be off or 1\u2013120 minutes.";
    if (s.dim_percent < 10 || s.dim_percent > 80) return L"Dim amount must be 10\u201380 percent.";
    if (s.black_minutes && s.black_minutes < 2) return L"Black after must be off or 2\u2013240 minutes.";
    if (s.black_minutes > 240) return L"Black after must be off or 2\u2013240 minutes.";
    if (s.dim_minutes && s.black_minutes && s.black_minutes <= s.dim_minutes)
        return L"Black after must be longer than Dim after.";
    return {};
}

void validate_policy(const PolicyPreferences& p) {
    if (const auto error = validate_care(p.care); !error.empty()) throw std::invalid_argument(utf8(error));
}

std::wstring format_policy(const PolicyPreferences& p) {
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << L"TurboWallpaper Policy 1\n"
        << profile_token(p.profile) << L' ' << (p.battery_eco ? 1 : 0) << L' '
        << (p.care.enabled ? 1 : 0) << L' ' << p.care.dim_minutes << L' '
        << p.care.dim_percent << L' '
        << p.care.black_minutes << L' ' << (p.care.shift ? 1 : 0) << L'\n';
    return out.str();
}

PolicyPreferences parse_policy(std::wstring_view text) {
    std::wistringstream input{std::wstring(text)};
    input.imbue(std::locale::classic());
    std::wstring signature, label;
    unsigned version{};
    if (!(input >> signature >> label >> version) || signature != L"TurboWallpaper" || label != L"Policy" ||
        version != 1)
        throw std::invalid_argument("Unsupported policy file version.");
    std::wstring profile;
    unsigned battery{}, enabled{}, dim_minutes{}, dim_percent{}, black_minutes{}, shift{};
    if (!(input >> profile >> battery >> enabled >> dim_minutes >> dim_percent >> black_minutes >> shift) ||
        !(input >> std::ws).eof())
        throw std::invalid_argument("The policy file record is incomplete.");
    if (battery > 1 || enabled > 1 || shift > 1)
        throw std::invalid_argument("The policy file has an invalid switch.");
    PolicyPreferences result;
    if (profile == L"original") result.profile = Profile::original;
    else if (profile == L"balanced") result.profile = Profile::balanced;
    else if (profile == L"eco") result.profile = Profile::eco;
    else throw std::invalid_argument("The policy file has an unknown performance profile.");
    result.battery_eco = battery == 1;
    result.care.enabled = enabled == 1;
    result.care.shift = shift == 1;
    result.care.dim_minutes = dim_minutes;
    result.care.dim_percent = dim_percent;
    result.care.black_minutes = black_minutes;
    if (const auto error = validate_care(result.care); !error.empty())
        throw std::invalid_argument(utf8(error));
    return result;
}

PolicyLoad load_policy(const std::filesystem::path& path) {
    PolicyLoad result;
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) return result;
    try {
        if (!std::filesystem::is_regular_file(path, error) || error ||
            std::filesystem::file_size(path, error) > 4096 || error)
            throw std::runtime_error("The policy file is too large.");
        std::ifstream file(path, std::ios::binary);
        if (!file) throw std::runtime_error("The policy file could not be opened.");
        const std::string bytes{std::istreambuf_iterator<char>(file), {}};
        if (bytes.find('\0') != std::string::npos) throw std::runtime_error("The policy file is not text.");
        const auto text = wide(bytes);
        std::wistringstream header{text};
        header.imbue(std::locale::classic());
        std::wstring signature, label;
        unsigned version{};
        if ((header >> signature >> label >> version) && signature == L"TurboWallpaper" && label == L"Policy" &&
            version > 1) {
            result.state = PolicyFileState::newer;
            result.error = L"This policy file was saved by a newer TurboWallpaper (version " +
                std::to_wstring(version) + L").";
            return result;
        }
        result.preferences = parse_policy(text);
        result.state = PolicyFileState::loaded;
    } catch (const std::exception& failure) {
        result.preferences = {};
        result.state = PolicyFileState::malformed;
        result.error = wide(failure.what());
    }
    return result;
}

void save_policy(const std::filesystem::path& path, const PolicyPreferences& preferences) {
    validate_policy(preferences);
    std::filesystem::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L".tmp." + std::to_wstring(GetCurrentProcessId());
    try {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file << utf8(format_policy(preferences));
        file.close();
        check_win(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH),
                  "Save performance and OLED preferences");
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

std::filesystem::path policy_path() {
    return settings_path().parent_path() / L"policy.txt";
}

} // namespace turbo
