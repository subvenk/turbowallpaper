#include "desktop.hpp"
#include "native.hpp"

#include <algorithm>
#include <map>
#include <tuple>

namespace turbo {
namespace {

struct Target {
    std::wstring id;
    std::wstring name;
};

std::map<std::wstring, Target> display_targets() {
    constexpr UINT flags = QDC_ONLY_ACTIVE_PATHS;
    for (int attempt = 0; attempt < 3; ++attempt) {
        UINT path_count{}, mode_count{};
        if (GetDisplayConfigBufferSizes(flags, &path_count, &mode_count) != ERROR_SUCCESS) break;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        const auto result = QueryDisplayConfig(flags, &path_count, paths.data(), &mode_count, modes.data(), nullptr);
        if (result == ERROR_INSUFFICIENT_BUFFER) continue;
        if (result != ERROR_SUCCESS) break;
        paths.resize(path_count);

        std::map<std::wstring, Target> targets;
        for (const auto& path : paths) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                             path.sourceInfo.adapterId, path.sourceInfo.id};
            DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
            target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                             path.targetInfo.adapterId, path.targetInfo.id};
            if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
                DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS && target.monitorDevicePath[0]) {
                targets.try_emplace(source.viewGdiDeviceName, Target{target.monitorDevicePath, target.monitorFriendlyDeviceName});
            }
        }
        return targets;
    }
    return {};
}

struct ShellLayer {
    HWND parent{};
    HWND icons{};
    bool raised{};
};

BOOL CALLBACK find_legacy_layer(HWND window, LPARAM data) {
    const HWND icons = FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr);
    if (!icons) return TRUE;
    const HWND layer = FindWindowExW(nullptr, window, L"WorkerW", nullptr);
    if (layer && !FindWindowExW(layer, nullptr, L"SHELLDLL_DefView", nullptr)) {
        *reinterpret_cast<ShellLayer*>(data) = {layer, icons, false};
        return FALSE;
    }
    return TRUE;
}

ShellLayer shell_layer() {
    const HWND program_manager = FindWindowW(L"Progman", nullptr);
    if (!program_manager) throw std::runtime_error("Explorer's desktop window is unavailable.");
    DWORD_PTR ignored{};
    constexpr UINT raise_desktop = 0x052C;
    const bool raised = (GetWindowLongPtrW(program_manager, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
    if (raised) {
        SendMessageTimeoutW(program_manager, raise_desktop, 0xD, 1, SMTO_ABORTIFHUNG, 500, &ignored);
        const HWND icons = FindWindowExW(program_manager, nullptr, L"SHELLDLL_DefView", nullptr);
        if (icons) return {program_manager, icons, true};
    } else {
        SendMessageTimeoutW(program_manager, raise_desktop, 0, 0, SMTO_ABORTIFHUNG, 500, &ignored);
        ShellLayer layer;
        EnumWindows(find_legacy_layer, reinterpret_cast<LPARAM>(&layer));
        if (layer.parent) return layer;
    }
    throw std::runtime_error("Could not find a wallpaper layer behind Explorer's desktop icons.");
}

LRESULT CALLBACK wallpaper_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

} // namespace

std::vector<Display> displays() {
    const auto targets = display_targets();
    std::vector<Display> result;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info)) {
            auto& output = *reinterpret_cast<std::vector<Display>*>(data);
            output.push_back({0, info.szDevice, info.szDevice, info.szDevice,
                              info.rcMonitor, (info.dwFlags & MONITORINFOF_PRIMARY) != 0, info.rcWork});
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    for (auto& display : result) {
        const auto match = targets.find(display.device);
        if (match == targets.end()) continue;
        display.id = match->second.id;
        if (!match->second.name.empty()) display.name = match->second.name;
    }
    std::ranges::sort(result, [](const Display& left, const Display& right) {
        return std::tuple(!left.primary, left.bounds.left, left.bounds.top, std::wstring_view(left.device)) <
               std::tuple(!right.primary, right.bounds.left, right.bounds.top, std::wstring_view(right.device));
    });
    for (size_t i = 0; i < result.size(); ++i) result[i].number = static_cast<unsigned>(i + 1);
    return result;
}

DesktopWindow::DesktopWindow(const Display& display) {
    const auto layer = shell_layer();
    parent_ = layer.parent;
    icons_ = layer.icons;
    raised_ = layer.raised;

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    constexpr wchar_t window_class[] = L"TurboWallpaper.Surface";
    WNDCLASSW cls{};
    cls.lpfnWndProc = wallpaper_proc;
    cls.hInstance = instance;
    cls.lpszClassName = window_class;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        check_win(FALSE, "Register wallpaper window");
    }

    const DWORD style = WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_LAYERED;
    const auto parent_awareness = GetWindowDpiAwarenessContext(parent_);
    const auto previous_awareness = parent_awareness ? SetThreadDpiAwarenessContext(parent_awareness) : nullptr;
    window_ = CreateWindowExW(style, window_class, L"", WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    const auto create_error = GetLastError();
    if (previous_awareness) SetThreadDpiAwarenessContext(previous_awareness);
    SetLastError(create_error);
    check_win(window_ != nullptr, "Create desktop wallpaper window");
    try {
        SetLastError(ERROR_SUCCESS);
        if (!SetWindowLongPtrW(window_, GWL_STYLE, WS_CHILD) && GetLastError() != ERROR_SUCCESS) {
            check_win(FALSE, "Set the wallpaper window's child style");
        }
        SetLastError(ERROR_SUCCESS);
        if (!SetParent(window_, parent_) && GetLastError() != ERROR_SUCCESS) {
            check_win(FALSE, "Attach the wallpaper window to Explorer");
        }
        if (GetParent(window_) != parent_) throw std::runtime_error("Explorer did not accept the wallpaper window.");
        check_win(SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA), "Set wallpaper opacity");
        resize(display);
    } catch (...) {
        DestroyWindow(window_);
        throw;
    }
}

DesktopWindow::~DesktopWindow() {
    if (window_) DestroyWindow(window_);
}

bool DesktopWindow::valid() const {
    return IsWindow(window_) && IsWindow(icons_) && GetParent(window_) == parent_ &&
           (!raised_ || GetParent(icons_) == parent_);
}

void DesktopWindow::resize(const Display& display) {
    POINT origin{display.bounds.left, display.bounds.top};
    SetLastError(ERROR_SUCCESS);
    if (!MapWindowPoints(nullptr, parent_, &origin, 1) && GetLastError() != ERROR_SUCCESS) {
        check_win(FALSE, "Map display to wallpaper layer");
    }
    check_win(SetWindowPos(window_, raised_ ? icons_ : HWND_TOP, origin.x, origin.y,
                          display.bounds.right - display.bounds.left, display.bounds.bottom - display.bounds.top,
                          SWP_NOACTIVATE), "Position wallpaper behind icons");
    if (raised_) {
        const HWND worker = FindWindowExW(parent_, nullptr, L"WorkerW", nullptr);
        if (worker && GetWindow(worker, GW_HWNDNEXT)) {
            check_win(SetWindowPos(worker, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE),
                      "Keep the Windows wallpaper layer below the live wallpaper");
        }
    }
}

void DesktopWindow::show(bool visible) {
    ShowWindow(window_, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
}

} // namespace turbo
