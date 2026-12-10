#include "gui.hpp"
#include "native.hpp"
#include "resource.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <iterator>
#include <utility>

namespace turbo {
namespace {

enum : UINT {
    choose_id = 100, display_id, fit_id, apply_id, toggle_id, stop_id, startup_id,
    tray_open_id, tray_exit_id
};

constexpr UINT tray_message = WM_APP + 21;
constexpr UINT tray_icon_id = 1;
constexpr int minimum_width = 560;
constexpr int minimum_height = 420;
constexpr wchar_t window_class[] = L"TurboWallpaper.Controls";

std::wstring playback_text(Playback playback) {
    switch (playback) {
    case Playback::stopped: return L"Stopped";
    case Playback::loading: return L"Loading video";
    case Playback::playing: return L"Playing";
    case Playback::paused: return L"Paused";
    case Playback::suspended: return L"Paused automatically";
    case Playback::error: return L"Playback unavailable";
    }
    return {};
}

bool same_displays(const std::vector<Display>& left, const std::vector<Display>& right) {
    return std::ranges::equal(left, right, [](const Display& a, const Display& b) {
        return a.number == b.number && a.id == b.id && a.name == b.name && a.primary == b.primary;
    });
}

void set_text(HWND control, const std::wstring& text) {
    const int length = GetWindowTextLengthW(control);
    if (static_cast<size_t>(length) == text.size()) {
        std::wstring current(text.size() + 1, L'\0');
        GetWindowTextW(control, current.data(), length + 1);
        current.resize(text.size());
        if (current == text) return;
    }
    SetWindowTextW(control, text.c_str());
}

} // namespace

struct Gui::Impl {
    explicit Impl(HINSTANCE app_instance, std::function<Response(const Request&)> callback)
        : instance(app_instance), execute(std::move(callback)) {}

    ~Impl() {
        if (window) {
            auto data = tray_data();
            Shell_NotifyIconW(NIM_DELETE, &data);
            DestroyWindow(window);
        }
        if (font) DeleteObject(font);
        if (title_font) DeleteObject(title_font);
    }

    void initialize() {
        auto icon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_TURBOWALLPAPER));
        if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);
        const int small_width = GetSystemMetrics(SM_CXSMICON);
        const int small_height = GetSystemMetrics(SM_CYSMICON);
        const auto small_icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_TURBOWALLPAPER),
            IMAGE_ICON, small_width, small_height, LR_SHARED));
        tray_icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_TURBOWALLPAPER_TRAY),
            IMAGE_ICON, small_width, small_height, LR_SHARED));
        if (!tray_icon) tray_icon = small_icon ? small_icon : icon;

        WNDCLASSEXW cls{};
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = window_proc;
        cls.hInstance = instance;
        cls.hIcon = icon;
        cls.hIconSm = small_icon ? small_icon : icon;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        cls.lpszClassName = window_class;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            check_win(FALSE, "Register the controls window");
        }

        constexpr DWORD ex_style = WS_EX_APPWINDOW | WS_EX_CONTROLPARENT;
        constexpr DWORD style = WS_OVERLAPPEDWINDOW;
        window = CreateWindowExW(ex_style, window_class, L"TurboWallpaper", style,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                nullptr, nullptr, instance, this);
        check_win(window != nullptr, "Create the controls window");
        dpi = GetDpiForWindow(window);
        RECT bounds{0, 0, px(600), px(440)};
        AdjustWindowRectExForDpi(&bounds, style, FALSE, ex_style, dpi);
        SetWindowPos(window, nullptr, 0, 0, bounds.right - bounds.left, bounds.bottom - bounds.top,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);

        title = child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS);
        state = child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS);
        clip = child(L"STATIC", L"", SS_NOPREFIX | SS_PATHELLIPSIS);
        choose = child(L"BUTTON", L"&Choose MP4\u2026", WS_TABSTOP | BS_DEFPUSHBUTTON, choose_id);
        drop_hint = child(L"STATIC", L"You can also drop an MP4 file into this window.", SS_NOPREFIX);

        display_label = child(L"STATIC", L"Display", SS_NOPREFIX);
        display_select = child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, display_id);
        fit_label = child(L"STATIC", L"Sizing", SS_NOPREFIX);
        fit_select = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST, fit_id);
        SendMessageW(fit_select, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fill"));
        SendMessageW(fit_select, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fit"));
        SendMessageW(fit_select, CB_SETCURSEL, 0, 0);

        toggle = child(L"BUTTON", L"&Pause", WS_TABSTOP, toggle_id);
        stop = child(L"BUTTON", L"&Stop", WS_TABSTOP, stop_id);
        apply = child(L"BUTTON", L"&Apply display settings", WS_TABSTOP, apply_id);
        startup = child(L"BUTTON", L"&Launch at sign-in", WS_TABSTOP | BS_AUTOCHECKBOX, startup_id);
        error_label = child(L"STATIC", L"", SS_NOPREFIX | SS_EDITCONTROL);
        DragAcceptFiles(window, TRUE);
        change_fonts();
        layout();
        update_state();
        restore_tray();
    }

    HWND child(const wchar_t* cls, const wchar_t* label, DWORD styles, UINT id = 0) {
        const HWND control = CreateWindowExW(0, cls, label, WS_CHILD | WS_VISIBLE | styles, 0, 0, 0, 0,
                                             window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
        check_win(control != nullptr, "Create a wallpaper control");
        return control;
    }

    int px(int size) const { return MulDiv(size, dpi, USER_DEFAULT_SCREEN_DPI); }

    void change_fonts() {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return;
        HFONT new_font = CreateFontIndirectW(&metrics.lfMessageFont);
        auto heading = metrics.lfMessageFont;
        heading.lfHeight = -px(28);
        heading.lfWeight = FW_SEMIBOLD;
        HFONT new_title_font = CreateFontIndirectW(&heading);
        if (new_font) {
            for (const HWND control : {state, clip, choose, drop_hint, display_label, display_select, fit_label,
                                       fit_select, toggle, stop, apply, startup, error_label}) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(new_font), TRUE);
            }
            if (font) DeleteObject(font);
            font = new_font;
        }
        if (new_title_font) {
            SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(new_title_font), TRUE);
            if (title_font) DeleteObject(title_font);
            title_font = new_title_font;
        }
    }

    void layout() {
        if (!error_label) return;
        RECT bounds{};
        GetClientRect(window, &bounds);
        const int body = static_cast<int>(bounds.right) - px(48);
        const int fit_width = px(136);
        const int display_width = body - px(16) - fit_width;
        const auto place = [this](HWND control, int x, int y, int width, int height) {
            MoveWindow(control, x, px(y), width, px(height), TRUE);
        };
        const int left = px(24);
        place(title, left, 20, body, 38);
        place(clip, left, 65, body, 21);
        place(state, left, 92, body, 23);
        place(choose, left, 125, body, 46);
        place(drop_hint, left, 183, body, 20);
        place(display_label, left, 224, display_width, 21);
        place(display_select, left, 249, display_width, 220);
        place(fit_label, left + display_width + px(16), 224, fit_width, 21);
        place(fit_select, left + display_width + px(16), 249, fit_width, 105);
        place(toggle, left, 296, px(92), 32);
        place(stop, left + px(102), 296, px(84), 32);
        place(apply, left + body - px(170), 296, px(170), 32);
        place(startup, left, 342, body, 24);
        place(error_label, left, 375, body, 40);
    }

    void minimum_size(MINMAXINFO& info) const {
        RECT bounds{0, 0, px(minimum_width), px(minimum_height)};
        AdjustWindowRectExForDpi(&bounds, WS_OVERLAPPEDWINDOW, FALSE,
                                WS_EX_APPWINDOW | WS_EX_CONTROLPARENT, dpi);
        info.ptMinTrackSize = {bounds.right - bounds.left, bounds.bottom - bounds.top};
    }

    std::optional<unsigned> selected_display() const {
        const auto index = SendMessageW(display_select, CB_GETCURSEL, 0, 0);
        if (index < 0 || static_cast<size_t>(index) >= monitors.size()) return std::nullopt;
        return monitors[static_cast<size_t>(index)].number;
    }

    Fit selected_fit() const {
        return SendMessageW(fit_select, CB_GETCURSEL, 0, 0) == 1 ? Fit::contain : Fit::fill;
    }

    void refresh(const Response& response) {
        const auto old_choice = selected_display();
        const bool monitors_changed = !same_displays(monitors, response.displays);
        std::wstring draft_id;
        if (monitors_changed && draft && old_choice) {
            const auto selected = std::ranges::find(monitors, *old_choice, &Display::number);
            if (selected != monitors.end()) draft_id = selected->id;
        }
        if (status.clip != response.status.clip && response.status.playback != Playback::loading) action_error.clear();
        status = response.status;
        if (monitors_changed) {
            monitors = response.displays;
            SendMessageW(display_select, CB_RESETCONTENT, 0, 0);
            for (const auto& monitor : monitors) {
                auto label = std::to_wstring(monitor.number) + L" \u2013 " + monitor.name;
                if (monitor.primary) label += L" (Primary)";
                SendMessageW(display_select, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            }
        }
        if (!draft || monitors_changed) {
            auto choice = std::ranges::find(monitors, status.display.value_or(0), &Display::number);
            if (!draft_id.empty()) {
                const auto original = std::ranges::find(monitors, draft_id, &Display::id);
                if (original != monitors.end()) choice = original;
            }
            if (choice == monitors.end()) choice = monitors.begin();
            if (choice != monitors.end()) {
                SendMessageW(display_select, CB_SETCURSEL, static_cast<WPARAM>(choice - monitors.begin()), 0);
            }
        }
        if (!draft) SendMessageW(fit_select, CB_SETCURSEL, status.fit == Fit::contain ? 1 : 0, 0);
        update_state();
    }

    bool loading() const { return status.playback == Playback::loading; }
    bool can_stop() const {
        return loading() || (!status.clip.empty() && status.playback != Playback::stopped);
    }
    bool can_toggle() const { return !loading() && !status.clip.empty(); }
    bool will_pause() const {
        return status.playback == Playback::playing || status.playback == Playback::suspended;
    }

    void update_state() {
        set_text(title, playback_text(status.playback));
        set_text(state, status.reason);
        set_text(clip, status.clip.empty() ? L"No video selected" : status.clip.native());
        set_text(toggle, will_pause() ? L"&Pause" : L"&Resume");
        set_text(error_label, action_error.empty() ? status.last_error : action_error);
        EnableWindow(choose, !loading() && !monitors.empty());
        EnableWindow(display_select, !loading() && !monitors.empty());
        EnableWindow(fit_select, !loading());
        EnableWindow(toggle, can_toggle());
        EnableWindow(stop, can_stop());
        const bool changed = selected_display() != status.display || selected_fit() != status.fit;
        EnableWindow(apply, !loading() && !status.clip.empty() && selected_display().has_value() && draft && changed);
        SendMessageW(startup, BM_SETCHECK, status.launch_at_sign_in ? BST_CHECKED : BST_UNCHECKED, 0);
    }

    void issue(const Request& request) {
        action_error.clear();
        const auto response = execute(request);
        if (response.result == Result::success) {
            if (request.command == Command::set) draft = false;
            if (request.command != Command::exit) refresh(response);
        } else {
            action_error = response.error;
            update_state();
        }
    }

    void command(Command command) {
        Request request;
        request.command = command;
        issue(request);
    }

    void set_clip(const std::filesystem::path& path) {
        if (loading()) return;
        Request request;
        request.command = Command::set;
        request.clip = path;
        request.display = selected_display();
        request.fit = selected_fit();
        issue(request);
    }

    void choose_clip() {
        using Microsoft::WRL::ComPtr;
        ComPtr<IFileOpenDialog> dialog;
        check(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&dialog)), "Open file picker");
        constexpr COMDLG_FILTERSPEC types[] = {{L"MP4 video", L"*.mp4"}};
        check(dialog->SetFileTypes(static_cast<UINT>(std::size(types)), types), "Set the file picker filter");
        check(dialog->SetTitle(L"Choose a wallpaper video"), "Set the file picker title");
        check(dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST),
              "Set file picker options");
        const HRESULT result = dialog->Show(window);
        if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
        check(result, "Choose a wallpaper video");
        ComPtr<IShellItem> file;
        check(dialog->GetResult(&file), "Get the selected video");
        wchar_t* selected = nullptr;
        check(file->GetDisplayName(SIGDN_FILESYSPATH, &selected), "Read the video path");
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(selected, CoTaskMemFree);
        set_clip(path.get());
    }

    void drop_clip(HDROP files) {
        struct FinishDrop {
            HDROP files;
            ~FinishDrop() { DragFinish(files); }
        } finish{files};
        if (DragQueryFileW(files, 0xFFFFFFFF, nullptr, 0) != 1) {
            action_error = L"Drop one MP4 video at a time.";
            update_state();
            return;
        }
        const UINT size = DragQueryFileW(files, 0, nullptr, 0);
        std::wstring path(static_cast<size_t>(size) + 1, L'\0');
        if (DragQueryFileW(files, 0, path.data(), size + 1)) {
            path.resize(size);
            set_clip(path);
        }
    }

    void show() {
        if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
        else ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
    }

    NOTIFYICONDATAW tray_data() const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = tray_icon_id;
        return data;
    }

    void restore_tray() {
        auto data = tray_data();
        data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
        data.uCallbackMessage = tray_message;
        data.hIcon = tray_icon;
        wcscpy_s(data.szTip, L"TurboWallpaper");
        if (Shell_NotifyIconW(NIM_MODIFY, &data) || Shell_NotifyIconW(NIM_ADD, &data)) {
            data.uVersion = NOTIFYICON_VERSION_4;
            tray_version4 = Shell_NotifyIconW(NIM_SETVERSION, &data) != FALSE;
        }
    }

    void tray_menu(WPARAM anchor) {
        POINT point{GET_X_LPARAM(anchor), GET_Y_LPARAM(anchor)};
        if (!tray_version4 || (point.x == -1 && point.y == -1)) GetCursorPos(&point);

        const HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, tray_open_id, L"&Open TurboWallpaper");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | (can_toggle() ? 0 : MF_GRAYED), toggle_id,
                    will_pause() ? L"&Pause" : L"&Resume");
        AppendMenuW(menu, MF_STRING | (can_stop() ? 0 : MF_GRAYED), stop_id, L"&Stop");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, tray_exit_id, L"E&xit");
        SetMenuDefaultItem(menu, tray_open_id, FALSE);
        SetForegroundWindow(window);
        const UINT item = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                          point.x, point.y, window, nullptr);
        DestroyMenu(menu);
        PostMessageW(window, WM_NULL, 0, 0);
        if (item) on_command(item, 0);
    }

    void on_command(UINT id, UINT notification) {
        switch (id) {
        case choose_id: choose_clip(); break;
        case display_id:
        case fit_id:
            if (notification == CBN_SELCHANGE) {
                draft = true;
                update_state();
            }
            break;
        case apply_id:
            if (!status.clip.empty()) set_clip(status.clip);
            break;
        case toggle_id:
            if (can_toggle()) command(will_pause() ? Command::pause : Command::resume);
            break;
        case stop_id:
            if (can_stop()) command(Command::stop);
            break;
        case startup_id: {
            Request request;
            request.command = Command::startup;
            request.enabled = SendMessageW(startup, BM_GETCHECK, 0, 0) == BST_CHECKED;
            issue(request);
            break;
        }
        case tray_open_id: show(); break;
        case tray_exit_id: command(Command::exit); break;
        case IDCANCEL: ShowWindow(window, SW_HIDE); break;
        }
    }

    LRESULT on_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_SIZE: layout(); return 0;
        case WM_GETMINMAXINFO: minimum_size(*reinterpret_cast<MINMAXINFO*>(lparam)); return 0;
        case WM_DPICHANGED: {
            dpi = HIWORD(wparam);
            if (title) change_fonts();
            const auto& area = *reinterpret_cast<RECT*>(lparam);
            SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            const HDC dc = reinterpret_cast<HDC>(wparam);
            SetBkColor(dc, GetSysColor(COLOR_WINDOW));
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        case WM_COMMAND: on_command(LOWORD(wparam), HIWORD(wparam)); return 0;
        case WM_DROPFILES: drop_clip(reinterpret_cast<HDROP>(wparam)); return 0;
        case WM_CLOSE: ShowWindow(window, SW_HIDE); return 0;
        case tray_message:
            switch (LOWORD(lparam)) {
            case WM_LBUTTONDBLCLK:
            case NIN_KEYSELECT: show(); break;
            case WM_CONTEXTMENU: tray_menu(wparam); break;
            case WM_RBUTTONUP:
                if (!tray_version4) tray_menu(wparam);
                break;
            }
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            auto* self = static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return DefWindowProcW(hwnd, message, wparam, lparam);
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->window = nullptr;
            return DefWindowProcW(hwnd, message, wparam, lparam);
        }
        try {
            return self->on_message(message, wparam, lparam);
        } catch (const std::exception& error) {
            MessageBoxW(hwnd, wide(error.what()).c_str(), L"TurboWallpaper", MB_OK | MB_ICONERROR);
            return 0;
        }
    }

    HINSTANCE instance{};
    std::function<Response(const Request&)> execute;
    HWND window{};
    HICON tray_icon{};
    UINT dpi{USER_DEFAULT_SCREEN_DPI};
    HFONT font{};
    HFONT title_font{};
    Status status;
    std::vector<Display> monitors;
    std::wstring action_error;
    bool draft{};
    bool tray_version4{};
    HWND title{}, state{}, clip{}, choose{}, drop_hint{};
    HWND display_label{}, display_select{}, fit_label{}, fit_select{};
    HWND toggle{}, stop{}, apply{}, startup{}, error_label{};
};

Gui::Gui(HINSTANCE instance, std::function<Response(const Request&)> execute)
    : impl_(std::make_unique<Impl>(instance, std::move(execute))) {
    impl_->initialize();
}

Gui::~Gui() = default;

void Gui::show() { impl_->show(); }

void Gui::refresh(const Response& response) { impl_->refresh(response); }

void Gui::restore_tray() { impl_->restore_tray(); }

bool Gui::handle_message(MSG& message) {
    return IsWindowVisible(impl_->window) && IsDialogMessageW(impl_->window, &message);
}

} // namespace turbo
