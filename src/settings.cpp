#include "settings.hpp"
#include "native.hpp"

#include <shlobj.h>
#include <appmodel.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.ApplicationModel.h>
#include <future>
#include <optional>
#include <array>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace turbo {
namespace {

constexpr wchar_t startup_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t startup_name[] = L"TurboWallpaper";

bool packaged() {
    UINT32 length{};
    return GetCurrentPackageFullName(&length, nullptr) == ERROR_INSUFFICIENT_BUFFER;
}

// A packaged executable's path changes on updates. Let Windows own startup
// registration. Wait on an MTA worker, never call WinRT get() on the GUI STA.
bool packaged_startup(std::optional<bool> requested = {}) {
    return std::async(std::launch::async, [requested] {
        using namespace winrt::Windows::ApplicationModel;
        try {
            winrt::init_apartment();
            struct Apartment { ~Apartment() { winrt::uninit_apartment(); } } apartment;
            auto task = StartupTask::GetAsync(L"TurboWallpaperStartup").get();
            if (!task) throw std::runtime_error("Windows could not find the TurboWallpaper startup task.");
            if (requested) {
                if (*requested) task.RequestEnableAsync().get();
                else task.Disable();
            }
            const auto state = task.State();
            const bool enabled = state == StartupTaskState::Enabled || state == StartupTaskState::EnabledByPolicy;
            if (requested && enabled != *requested)
                throw std::runtime_error("Windows blocked this change. Check Settings > Apps > Startup or your administrator's policy.");
            return enabled;
        } catch (const winrt::hresult_error& error) {
            throw std::runtime_error("Windows startup task: " + winrt::to_string(error.message()));
        }
    }).get();
}

std::wstring startup_command() {
    std::array<wchar_t, 32768> module{};
    const auto size = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    check_win(size > 0 && size < module.size(), "Find the installed TurboWallpaper executable");
    return L"\"" + std::wstring(module.data(), size) + L"\" --startup";
}

} // namespace

std::filesystem::path settings_path() {
    if (const auto profile = test_profile_path(); !profile.empty()) return profile / L"settings.txt";
    PWSTR folder{};
    check(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &folder), "Find local app data");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> release(folder, CoTaskMemFree);
    return std::filesystem::path(folder) / L"TurboWallpaper" / L"settings.txt";
}

std::filesystem::path test_profile_path() {
    std::wstring value(32768, L'\0');
    const auto size = GetEnvironmentVariableW(L"TURBOWALLPAPER_TEST_PROFILE", value.data(), DWORD(value.size()));
    if (!size) return {};
    if (size >= value.size()) throw std::runtime_error("The test profile path is too long.");
    value.resize(size);
    const auto path = std::filesystem::path(value).lexically_normal();
    if (!path.is_absolute() || path.native().starts_with(L"\\\\"))
        throw std::runtime_error("The test profile must be a local absolute path.");
    return path;
}

Settings load_settings(const std::filesystem::path& path) {
    if (!std::filesystem::exists(path)) return {};
    if (std::filesystem::file_size(path) > 256 * 1024) {
        throw std::runtime_error("TurboWallpaper settings are too large.");
    }
    std::ifstream file(path, std::ios::binary);
    std::string signature, clip, display, fit;
    int playback{};
    if (!std::getline(file, signature) || signature != "TurboWallpaper 1" ||
        !(file >> std::quoted(clip) >> std::quoted(display) >> fit >> playback) ||
        (fit != "fill" && fit != "contain") || (playback != 0 && playback != 1)) {
        throw std::runtime_error("TurboWallpaper settings could not be read.");
    }
    // Older settings files end after the playback field and default to pausing in fullscreen.
    bool play_during_fullscreen{};
    if (!(file >> std::ws).eof() &&
        (!(file >> play_during_fullscreen) || !(file >> std::ws).eof())) {
        throw std::runtime_error("TurboWallpaper settings could not be read.");
    }
    return {wide(clip), wide(display), fit == "fill" ? Fit::fill : Fit::contain, playback == 1, play_during_fullscreen};
}

void save_settings(const std::filesystem::path& path, const Settings& settings) {
    std::ostringstream contents;
    contents << "TurboWallpaper 1\n" << std::quoted(utf8(settings.clip.native())) << '\n'
             << std::quoted(utf8(settings.display_id)) << '\n'
             << (settings.fit == Fit::fill ? "fill" : "contain") << '\n'
             << (settings.play_on_start ? 1 : 0) << '\n'
             << settings.play_during_fullscreen << '\n';

    std::filesystem::create_directories(path.parent_path());
    auto temporary = path;
    temporary += L".tmp." + std::to_wstring(GetCurrentProcessId());
    try {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        file << contents.str();
        file.close();
        check_win(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH),
                  "Save wallpaper settings");
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
}

bool startup_enabled() {
    if (!test_profile_path().empty()) return false;
    if (packaged()) return packaged_startup();
    DWORD size{};
    return RegGetValueW(HKEY_CURRENT_USER, startup_key, startup_name, RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS;
}

void set_startup(bool enabled) {
    if (!test_profile_path().empty()) throw std::runtime_error("Sign-in startup is unavailable in a test profile.");
    if (packaged()) {
        packaged_startup(enabled);
        return;
    }
    if (enabled) {
        const auto command = startup_command();
        check(HRESULT_FROM_WIN32(RegSetKeyValueW(HKEY_CURRENT_USER, startup_key, startup_name, REG_SZ, command.c_str(),
              static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)))), "Enable launch at sign-in");
    } else {
        const auto status = RegDeleteKeyValueW(HKEY_CURRENT_USER, startup_key, startup_name);
        if (status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND) {
            check(HRESULT_FROM_WIN32(status), "Disable launch at sign-in");
        }
    }
}

} // namespace turbo
