#include "gui.hpp"
#include "gui_canvas.hpp"
#include "native.hpp"
#include "resource.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iterator>
#include <utility>

namespace turbo {
namespace {

enum : UINT {
    choose_id = 100, display_id, fit_id, apply_id, toggle_id, stop_id, startup_id,
    tray_open_id, tray_exit_id, fullscreen_id, favorite_id, palette_id,
    home_id = 200, displays_id, settings_id, nav_end, card_id = 300
};

using skyline::Box;
using skyline::rect;

struct Page {
    const wchar_t* title;
    const wchar_t* symbol;
};
constexpr Page pages[] = {
    {L"Home", L"\uE80F"},
    {L"Displays", L"\uE7F4"},
    {L"Settings", L"\uE713"}
};
static_assert(std::size(pages) == nav_end - home_id);
constexpr int max_cards = 4;

std::wstring metadata(const LibraryItem& item) {
    if (!item.error.empty()) return item.error;
    if (!item.width) return item.id ? L"Reading video details\u2026" : L"Choose a local video or drop an MP4 here.";
    const int seconds = static_cast<int>(std::round(item.duration));
    return std::format(L"{} \u00D7 {}   \u00B7   {:.0f} FPS   \u00B7   {}   \u00B7   {}:{:02}",
                       item.width, item.height, item.fps, item.codec, seconds / 60, seconds % 60);
}

constexpr UINT tray_message = WM_APP + 21;
constexpr UINT tray_icon_id = 1;
constexpr int minimum_width = 690;
constexpr int minimum_height = 480;
constexpr wchar_t window_class[] = L"TurboWallpaper.Controls";

constexpr COLORREF background = RGB(16, 18, 22);
constexpr COLORREF panel = RGB(25, 29, 36);
constexpr COLORREF field = RGB(35, 40, 52);
constexpr COLORREF border = RGB(57, 65, 81);
constexpr COLORREF text_color = RGB(242, 244, 249);
constexpr COLORREF secondary_text = RGB(174, 184, 204);
constexpr COLORREF disabled_text = RGB(137, 149, 173);
constexpr COLORREF focus_color = RGB(164, 187, 255);
constexpr COLORREF blue = RGB(68, 138, 255);
constexpr COLORREF blue_hover = RGB(101, 159, 255);
constexpr COLORREF blue_pressed = RGB(58, 118, 220);
constexpr COLORREF error_color = RGB(255, 170, 165);

void rounded_box(HDC dc, const RECT& rect, COLORREF fill, COLORREF outline, int radius) {
    const auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto old_brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, outline);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
    SelectObject(dc, old_brush);
    SelectObject(dc, old_pen);
}

void focus_outline(HDC dc, RECT rect, int inset) {
    InflateRect(&rect, -inset, -inset);
    const auto old_brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, focus_color);
    FrameRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SelectObject(dc, old_brush);
}

void select_if_changed(HWND combo, WPARAM selection) {
    if (static_cast<WPARAM>(SendMessageW(combo, CB_GETCURSEL, 0, 0)) != selection) {
        SendMessageW(combo, CB_SETCURSEL, selection, 0);
        InvalidateRect(combo, nullptr, FALSE);
    }
}

void check_if_changed(HWND checkbox, bool checked) {
    const WPARAM desired = checked ? BST_CHECKED : BST_UNCHECKED;
    if (static_cast<WPARAM>(SendMessageW(checkbox, BM_GETCHECK, 0, 0)) != desired) {
        SendMessageW(checkbox, BM_SETCHECK, desired, 0);
    }
}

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
        if (header_icon) DestroyIcon(header_icon);
        if (background_brush) DeleteObject(background_brush);
        if (panel_brush) DeleteObject(panel_brush);
        if (field_brush) DeleteObject(field_brush);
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
        cls.lpszClassName = window_class;
        if (!RegisterClassExW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            check_win(FALSE, "Register the controls window");
        }

        constexpr DWORD ex_style = WS_EX_APPWINDOW | WS_EX_CONTROLPARENT;
        constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        background_brush = CreateSolidBrush(background);
        panel_brush = CreateSolidBrush(panel);
        field_brush = CreateSolidBrush(field);
        if (!background_brush || !panel_brush || !field_brush) {
            throw std::runtime_error("Create the controls window palette.");
        }
        window = CreateWindowExW(ex_style, window_class, L"TurboWallpaper", style,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                nullptr, nullptr, instance, this);
        check_win(window != nullptr, "Create the controls window");
        dpi = GetDpiForWindow(window);
        RECT bounds{0, 0, px(1100), px(720)};
        AdjustWindowRectExForDpi(&bounds, style, FALSE, ex_style, dpi);
        MONITORINFO monitor{sizeof(MONITORINFO)};
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
        const auto& work = monitor.rcWork;
        const auto initial_width = std::min(bounds.right - bounds.left, work.right - work.left);
        const auto initial_height = std::min(bounds.bottom - bounds.top, work.bottom - work.top);
        SetWindowPos(window, nullptr, work.left + (work.right - work.left - initial_width) / 2,
                     work.top + (work.bottom - work.top - initial_height) / 2, initial_width, initial_height, SWP_NOACTIVATE | SWP_NOZORDER);

        for (UINT i = 0; i < nav.size(); ++i)
            nav[i] = child(L"BUTTON", pages[i].title, WS_TABSTOP, home_id + i);
        clip = child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS);
        reason = child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS);
        choose = child(L"BUTTON", L"&Choose video", WS_TABSTOP, choose_id);
        toggle = child(L"BUTTON", L"&Pause", WS_TABSTOP, toggle_id);
        stop = child(L"BUTTON", L"S&top", WS_TABSTOP, stop_id);
        favorite = child(L"BUTTON", L"&Favorite", WS_TABSTOP, favorite_id);
        for (UINT i = 0; i < cards.size(); ++i)
            cards[i] = child(L"BUTTON", L"", WS_TABSTOP, card_id + i);

        constexpr DWORD combo_style = WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS;
        display_label = child(L"STATIC", L"&Display", 0);
        display_select = child(L"COMBOBOX", L"", combo_style | WS_VSCROLL, display_id);
        fit_label = child(L"STATIC", L"Si&zing", 0);
        fit_select = child(L"COMBOBOX", L"", combo_style, fit_id);
        if (!SetWindowSubclass(display_select, combo_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
            !SetWindowSubclass(fit_select, combo_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            throw std::runtime_error("Style the wallpaper controls.");
        }
        SendMessageW(fit_select, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fill"));
        SendMessageW(fit_select, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fit"));
        select_if_changed(fit_select, 0);

        apply = child(L"BUTTON", L"&Apply display settings", WS_TABSTOP, apply_id);
        fullscreen = child(L"BUTTON", L"&Keep playing during fullscreen apps",
                           WS_TABSTOP | BS_AUTOCHECKBOX, fullscreen_id);
        startup = child(L"BUTTON", L"&Launch at sign-in", WS_TABSTOP | BS_AUTOCHECKBOX, startup_id);
        palette_refresh = child(L"BUTTON", L"Refresh &palette", WS_TABSTOP, palette_id);
        error_label = child(L"STATIC", L"", SS_NOPREFIX | SS_EDITCONTROL);
        DragAcceptFiles(window, TRUE);
        update_theme();
        change_fonts();
        layout();
        update_state();
        restore_tray();
    }

    HWND child(const wchar_t* cls, const wchar_t* label, DWORD styles, UINT id = 0) {
        const HWND control = CreateWindowExW(0, cls, label, WS_CHILD | styles, 0, 0, 0, 0,
                                             window, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), instance, nullptr);
        check_win(control != nullptr, "Create a wallpaper control");
        return control;
    }

    int px(int size) const { return MulDiv(size, dpi, USER_DEFAULT_SCREEN_DPI); }

    void update_theme() {
        HIGHCONTRASTW settings{};
        settings.cbSize = sizeof(settings);
        high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) &&
                        (settings.dwFlags & HCF_HIGHCONTRASTON) != 0;
        const BOOL dark = !high_contrast;
        const COLORREF caption = dark ? background : DWMWA_COLOR_DEFAULT;
        const COLORREF caption_text = dark ? text_color : DWMWA_COLOR_DEFAULT;
        DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
        DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &caption_text, sizeof(caption_text));
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_FRAME);
    }

    void change_fonts() {
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) return;
        wcscpy_s(metrics.lfMessageFont.lfFaceName, L"Segoe UI Variable");
        metrics.lfMessageFont.lfHeight = -px(15);
        HFONT new_font = CreateFontIndirectW(&metrics.lfMessageFont);
        auto heading = metrics.lfMessageFont;
        heading.lfHeight = -px(22);
        heading.lfWeight = FW_SEMIBOLD;
        HFONT new_title_font = CreateFontIndirectW(&heading);
        if (new_font) {
            for (HWND control = GetWindow(window, GW_CHILD); control; control = GetWindow(control, GW_HWNDNEXT)) {
                SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(new_font), TRUE);
            }
            if (font) DeleteObject(font);
            font = new_font;
        }
        if (new_title_font) {
            SendMessageW(clip, WM_SETFONT, reinterpret_cast<WPARAM>(new_title_font), TRUE);
            if (title_font) DeleteObject(title_font);
            title_font = new_title_font;
        }
        for (const HWND combo : {display_select, fit_select}) {
            SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), px(31));
            SendMessageW(combo, CB_SETITEMHEIGHT, 0, px(29));
        }
        if (header_icon) DestroyIcon(header_icon);
        header_icon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_TURBOWALLPAPER),
            IMAGE_ICON, px(56), px(56), 0));
    }

    void place(HWND control, int x, int y, int w, int h, bool visible = true) const {
        const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE |
            (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW | SWP_NOSIZE | SWP_NOMOVE);
        SetWindowPos(control, nullptr, px(x), px(y), px(x + w) - px(x), px(y + h) - px(y), flags);
    }

    void position_cards() {
        const int count = std::min(static_cast<int>(items.size()), columns);
        const int w = (body + 14) / columns;
        for (int i = 0; i < max_cards; ++i) {
            const bool visible = page == home_id && i < count;
            if (visible) set_text(cards[i], items[i].clip.filename().native() + L"\n" + metadata(items[i]));
            place(cards[i], left + i * w, hero + 242, w - 14, height - hero - 309, visible);
        }
    }

    void layout() {
        if (!error_label) return;
        RECT bounds{};
        GetClientRect(window, &bounds);
        width = MulDiv(bounds.right, USER_DEFAULT_SCREEN_DPI, dpi);
        height = MulDiv(bounds.bottom, USER_DEFAULT_SCREEN_DPI, dpi);
        const bool compact = width < 900;
        rail = compact ? 154 : 210;
        left = rail + (compact ? 16 : 30);
        body = width - left - (left - rail);
        const int old_columns = columns;
        columns = std::clamp(body / 235, 2, 4);
        hero = std::max(92, height - 309 - std::clamp(height / 5, 76, 182));
        for (int i = 0; i < static_cast<int>(nav.size()); ++i)
            place(nav[i], 12, 124 + 51 * i, rail - 24, 44);
        const bool home = page == home_id;
        const int y = hero + 84;
        place(clip, left, y, body - (body < 600 ? 0 : 150), 30, home);
        place(reason, left, y + 33, body, 22, home);
        const int button = std::min(120, (body - 165) / 3);
        place(choose, left, y + 65, 141, 38, home);
        place(toggle, left + 149, y + 65, button, 38, home);
        place(stop, left + 157 + button, y + 65, button, 38, home);
        place(favorite, left + body - button, y + 65, button, 38, home);

        const bool displays = page == displays_id;
        const int field_width = body - 180;
        place(display_label, left + 24, 96, field_width, 22, displays);
        place(display_select, left + 24, 125, field_width, 228, displays);
        place(fit_label, left + body - 140, 96, 116, 22, displays);
        place(fit_select, left + body - 140, 125, 116, 112, displays);
        place(apply, left + 24, 218, 200, 38, displays);
        const bool preferences = page == settings_id;
        place(fullscreen, left + 20, 89, body - 40, 44, preferences);
        place(startup, left + 20, 166, body - 40, 44, preferences);
        place(palette_refresh, left + 20, 295, 164, 38, preferences);
        place(error_label, left, height - 59, body, 20);
        if (columns != old_columns && IsWindowVisible(window)) reload();
        else position_cards();
        InvalidateRect(window, nullptr, FALSE);
    }

    void paint_background(HDC dc) {
        RECT bounds{};
        GetClientRect(window, &bounds);
        if (!canvas.begin(dc, bounds, dpi)) {
            FillRect(dc, &bounds, high_contrast ? GetSysColorBrush(COLOR_WINDOW) : background_brush);
            return;
        }
        const COLORREF bg = high_contrast ? GetSysColor(COLOR_WINDOW) : background;
        const COLORREF card = high_contrast ? bg : panel;
        const COLORREF ink = high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : text_color;
        const COLORREF dim = high_contrast ? ink : secondary_text;
        const COLORREF line = high_contrast ? ink : field;
        const float x = static_cast<float>(left), w = static_cast<float>(body), h = static_cast<float>(height);
        const float full = static_cast<float>(width), side = static_cast<float>(rail);
        canvas.box(rect(0, 0, full, h), bg);
        canvas.box(rect(0, 0, side, h - 36), card);
        canvas.box(rect(side - 1, 0, 1, h - 36), line);
        canvas.label(L"TurboWallpaper", rect(5, 74, side - 10, 28), rail < 180 ? 16 : 19, ink, true,
                     DWRITE_TEXT_ALIGNMENT_CENTER);
        canvas.label(pages[page - home_id].title, rect(x, 12, w, 44), 26, ink, true);
        if (page == home_id) {
            const float preview = static_cast<float>(hero);
            const auto scene = rect(x, 66, w, preview);
            canvas.box(scene, card, 14);
            if (!canvas.photo(current.thumbnail, scene, 14)) {
                canvas.outline(scene, line, 14);
                canvas.glyph(L"\uE714", rect(x, 66 + preview / 2 - 35, w, 34), 29, dim);
                canvas.label(status.clip.empty() ? L"Drop a video to set your wallpaper" : L"Preview unavailable",
                             rect(x, 66 + preview / 2 + 3, w, 26), 16, dim, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            if (current.width && !high_contrast) {
                const float dx = w < 600 ? x + w - 121 : x + w - 107;
                const float dy = w < 600 ? preview + 32 : preview + 90;
                if (w < 600) canvas.box(rect(dx - 8, dy - 5, 121, 28), background, 14, .9f);
                for (int i = 0; i < 5; ++i) {
                    Box swatch = rect(dx + 22.f * i, dy, 17, 17);
                    canvas.box(swatch, skyline::color(current.palette[i]), 8.5f);
                    canvas.outline(swatch, border, 8.5f);
                }
            }
            canvas.label(L"Recently used", rect(x, preview + 201, w, 30), 17, ink, true);
            if (items.empty())
                canvas.label(L"Applied videos will appear here.", rect(x, preview + 242, w, 36), 15, dim);
        } else if (page == displays_id) {
            canvas.box(rect(x, 66, w, 216), card, 13);
            canvas.label(selected_fit() == Fit::fill ? L"Fill crops the video to cover your display."
                                                    : L"Fit keeps the entire frame visible.",
                         rect(x + 24, 170, w - 48, 32), 15, dim);
            canvas.label(L"Selection also applies to the next video you choose.", rect(x, 300, w, 30), 14, dim);
        } else if (page == settings_id) {
            canvas.box(rect(x, 66, w, 166), card, 13);
            canvas.box(rect(x + 20, 149, w - 40, 1), line);
            canvas.box(rect(x, 248, w, 109), card, 13);
            canvas.label(L"Resample colors from the selected video.", rect(x + 20, 260, w - 40, 28), 15, dim);
        }

        canvas.box(rect(0, h - 36, full, 1), line);
        const COLORREF lamp = high_contrast ? ink : status.playback == Playback::playing ? RGB(91, 218, 169)
                                    : status.playback == Playback::error ? error_color : focus_color;
        canvas.box(rect(19, h - 22, 8, 8), lamp, 4);
        auto summary = playback_text(status.playback);
        if (!status.reason.empty()) summary += L"  \u00B7  " + status.reason;
        canvas.label(summary, rect(36, h - 36, full - 224, 36), 13, dim);
        auto output = status.display ? L"Display " + std::to_wstring(*status.display) : L"No display";
        output += status.fit == Fit::fill ? L"   /   Fill" : L"   /   Fit";
        canvas.label(output, rect(full - 181, h - 36, 160, 36), 13, dim, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (!canvas.end()) InvalidateRect(window, nullptr, FALSE);
        if (header_icon) DrawIconEx(dc, px((rail - 56) / 2), px(16), header_icon, px(56), px(56), 0, nullptr, DI_NORMAL);
    }

    LRESULT color_static(HDC dc, HWND control) const {
        if (high_contrast) {
            SetBkColor(dc, GetSysColor(COLOR_WINDOW));
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        const bool in_panel = control == display_label || control == fit_label;
        COLORREF ink = text_color;
        if (control == reason) ink = secondary_text;
        if (control == error_label) ink = error_color;
        SetBkColor(dc, in_panel ? panel : background);
        SetTextColor(dc, ink);
        return reinterpret_cast<LRESULT>(in_panel ? panel_brush : background_brush);
    }

    bool draw_button(const NMCUSTOMDRAW& item) {
        const HWND control = item.hdr.hwndFrom;
        const UINT id = GetDlgCtrlID(control);
        const auto state = SendMessageW(control, BM_GETSTATE, 0, 0);
        const bool enabled = IsWindowEnabled(control) != FALSE;
        const bool hovered = enabled && (item.uItemState & CDIS_HOT);
        const bool pressed = enabled && (state & BST_PUSHED);
        const bool checked = (state & BST_CHECKED) != 0;
        const bool nav_button = id >= home_id && id < nav_end;
        const bool checkbox = control == fullscreen || control == startup;
        const bool thumbnail = id >= card_id && id - card_id < items.size();
        const float w = static_cast<float>(item.rc.right - item.rc.left) * 96.f / dpi;
        const float h = static_cast<float>(item.rc.bottom - item.rc.top) * 96.f / dpi;
        wchar_t caption[128]{};
        GetWindowTextW(control, caption, ARRAYSIZE(caption));
        std::wstring label(caption);
        std::erase(label, L'&');
        if (!canvas.begin(item.hdc, item.rc, dpi)) return false;
        const bool on_panel = nav_button || checkbox || control == apply || control == palette_refresh;
        canvas.box(rect(0, 0, w, h), on_panel ? panel : background);
        if (nav_button) {
            const bool selected = page == id;
            if (selected || hovered || pressed)
                canvas.box(rect(0, 0, w, h), selected ? RGB(32, 53, 85) : field, 9);
            if (selected) canvas.box(rect(0, 11, 3, h - 22), blue, 1.5f);
            canvas.glyph(pages[id - home_id].symbol, rect(11, 0, 22, h), 17, selected ? blue_hover : secondary_text);
            canvas.label(label, rect(43, 0, w - 44, h), 15, selected || hovered ? text_color : secondary_text, selected);
        } else if (checkbox) {
            canvas.label(label, rect(0, 0, w - 62, h), 15, text_color);
            canvas.box(rect(w - 46, h / 2 - 11, 42, 22), checked ? hovered ? blue_hover : blue : hovered ? border : field, 11);
            canvas.outline(rect(w - 46, h / 2 - 11, 42, 22), checked ? blue_hover : disabled_text, 11);
            canvas.box(rect(w - (checked ? 22 : 42), h / 2 - 7, 14, 14), checked ? background : text_color, 7);
        } else if (thumbnail) {
            const auto& entry = items[id - card_id];
            const bool active = entry.id == current.id;
            const float info = h < 109 ? 31.f : 48.f;
            canvas.box(rect(1, 1, w - 2, h - 2), hovered ? field : panel, 10);
            if (!canvas.photo(entry.thumbnail, rect(2, 2, w - 4, h - info - 3), 9))
                canvas.glyph(L"\uE714", rect(0, 1, w, h - info - 2), 19, secondary_text);
            if (entry.favorite) {
                canvas.box(rect(w - 34, 7, 26, 26), background, 13, .85f);
                canvas.glyph(L"\uEB52", rect(w - 34, 7, 26, 26), 13, text_color);
            }
            if (active || hovered) canvas.outline(rect(1, 1, w - 2, h - 2), active ? blue : disabled_text, 10, 2);
            canvas.label(entry.clip.stem().native(), rect(11, h - info + 1, w - 22, 24), 14, text_color, true);
            if (info > 31)
                canvas.label(metadata(entry), rect(11, h - 24, w - 22, 19), 12, entry.error.empty() ? secondary_text : error_color);
        } else {
            const bool primary = enabled && (control == choose || control == apply);
            const COLORREF fill = primary ? pressed ? blue_pressed : hovered ? blue_hover : blue
                                          : pressed ? panel : hovered ? border : field;
            const COLORREF ink = !enabled ? disabled_text : primary ? background : text_color;
            canvas.box(rect(1, 1, w - 2, h - 2), fill, 8);
            if (!primary) canvas.outline(rect(1, 1, w - 2, h - 2), border, 8);
            const wchar_t* icon = control == choose ? L"\uE8E5" : control == stop ? L"\uE71A"
                : control == toggle ? will_pause() ? L"\uE769" : L"\uE768"
                : control == favorite ? current.favorite ? L"\uEB52" : L"\uEB51" : nullptr;
            const bool show_icon = icon && w >= 108;
            if (show_icon) canvas.glyph(icon, rect(9, 0, 20, h), 14, ink);
            canvas.label(label, rect(show_icon ? 29.f : 6.f, 0, w - (show_icon ? 38.f : 12.f), h),
                         14, ink, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        if (GetFocus() == control) canvas.outline(rect(3, 3, w - 6, h - 6), text_color, 6, 2);
        return canvas.end();
    }

    void draw_combo_text(HDC dc, HWND combo, RECT text_rect, LRESULT index, COLORREF ink) const {
        const auto length = SendMessageW(combo, CB_GETLBTEXTLEN, static_cast<WPARAM>(index), 0);
        std::wstring label;
        if (length != CB_ERR) {
            label.resize(static_cast<size_t>(length) + 1);
            SendMessageW(combo, CB_GETLBTEXT, static_cast<WPARAM>(index), reinterpret_cast<LPARAM>(label.data()));
            label.resize(static_cast<size_t>(length));
        } else if (combo == display_select) {
            label = L"No display connected";
        }
        const auto old_font = SelectObject(dc, font);
        SetTextColor(dc, ink);
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, label.c_str(), static_cast<int>(label.size()), &text_rect,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old_font);
    }

    void draw_combo_item(const DRAWITEMSTRUCT& item) const {
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        const bool enabled = (item.itemState & ODS_DISABLED) == 0;
        COLORREF ink = enabled ? text_color : disabled_text;
        const auto dc = item.hDC;
        if (high_contrast) {
            ink = GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : enabled ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT);
            FillRect(dc, &item.rcItem, GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
        } else if (selected) {
            SetBkColor(dc, blue);
            ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &item.rcItem, nullptr, 0, nullptr);
        } else {
            FillRect(dc, &item.rcItem, field_brush);
        }
        auto text_rect = item.rcItem;
        text_rect.left += px(10);
        text_rect.right -= px(10);
        const auto index = item.itemID == static_cast<UINT>(-1) ? CB_ERR : static_cast<LRESULT>(item.itemID);
        draw_combo_text(dc, item.hwndItem, text_rect, index, ink);
        if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT)) {
            auto focus_rect = item.rcItem;
            if (high_contrast) DrawFocusRect(dc, &focus_rect);
            else focus_outline(dc, focus_rect, px(2));
        }
    }

    void paint_combo(HWND combo, HDC dc) const {
        RECT box{};
        GetClientRect(combo, &box);
        const bool enabled = IsWindowEnabled(combo) != FALSE;
        const bool focused = GetFocus() == combo || SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0);
        FillRect(dc, &box, panel_brush);
        rounded_box(dc, box, field, focused ? focus_color : border, px(9));
        RECT text_rect{box.left + px(12), box.top, box.right - px(29), box.bottom};
        draw_combo_text(dc, combo, text_rect, SendMessageW(combo, CB_GETCURSEL, 0, 0),
                        enabled ? text_color : disabled_text);
        const auto old_pen = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCPenColor(dc, enabled ? text_color : disabled_text);
        const long x = box.right - px(17);
        const long y = (box.top + box.bottom) / 2;
        const POINT arrow[] = {{x - px(4), y - px(2)}, {x, y + px(2)}, {x + px(4), y - px(2)}};
        Polyline(dc, arrow, ARRAYSIZE(arrow));
        SelectObject(dc, old_pen);
        if (focused) focus_outline(dc, box, px(2));
    }

    static LRESULT CALLBACK combo_proc(HWND combo, UINT message, WPARAM wparam, LPARAM lparam,
                                       UINT_PTR id, DWORD_PTR data) {
        const auto& self = *reinterpret_cast<Impl*>(data);
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(combo, combo_proc, id);
        } else if (!self.high_contrast) {
            if (message == WM_PAINT) {
                PAINTSTRUCT paint{};
                if (wparam) self.paint_combo(combo, reinterpret_cast<HDC>(wparam));
                else {
                    const auto dc = BeginPaint(combo, &paint);
                    self.paint_combo(combo, dc);
                    EndPaint(combo, &paint);
                }
                return 0;
            }
            if (message == WM_PRINTCLIENT) {
                self.paint_combo(combo, reinterpret_cast<HDC>(wparam));
                return 0;
            }
            if (message == WM_ERASEBKGND) return 1;
            if (message == WM_NCPAINT) return 0;
        }
        return DefSubclassProc(combo, message, wparam, lparam);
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

    void reload() {
        items.clear();
        canvas.clear_stills();
        if (page == home_id) {
            Request request;
            request.command = Command::library_list;
            request.sort = L"applied";
            request.limit = columns;
            auto response = execute(request);
            if (response.result == Result::success) items = std::move(response.items);
            else action_error = response.error;
        }
        position_cards();
        InvalidateRect(window, nullptr, FALSE);
        for (auto button : cards) InvalidateRect(button, nullptr, FALSE);
    }

    void sync(const Response& response) {
        const bool changed = revision != response.revision || current.id != response.current.id ||
                             current.thumbnail != response.current.thumbnail;
        library_error = response.library_error;
        current = response.current;
        revision = response.revision;
        if (changed && IsWindowVisible(window)) reload();
        if (changed || response.status.playback != status.playback || response.status.reason != status.reason ||
            status.display != response.status.display || status.fit != response.status.fit)
            InvalidateRect(window, nullptr, FALSE);
    }

    void refresh(const Response& response) {
        sync(response);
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
                select_if_changed(display_select, static_cast<WPARAM>(choice - monitors.begin()));
            }
        }
        if (!draft) select_if_changed(fit_select, status.fit == Fit::contain ? 1 : 0);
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
        set_text(reason, status.reason.empty() ? metadata(current) : status.reason);
        set_text(clip, status.clip.empty() ? L"No video selected" : status.clip.filename().native());
        set_text(toggle, will_pause() ? L"&Pause" : L"&Resume");
        set_text(error_label, !action_error.empty() ? action_error : !status.last_error.empty() ? status.last_error : library_error);
        set_text(favorite, current.favorite ? L"Un&favorite" : L"&Favorite");
        EnableWindow(favorite, current.id != 0 && !loading());
        EnableWindow(palette_refresh, current.id != 0 && !loading());
        EnableWindow(choose, !loading() && !monitors.empty());
        EnableWindow(display_select, !loading() && !monitors.empty());
        EnableWindow(fit_select, !loading());
        EnableWindow(toggle, can_toggle());
        EnableWindow(stop, can_stop());
        const bool changed = selected_display() != status.display || selected_fit() != status.fit;
        EnableWindow(apply, !loading() && !status.clip.empty() && selected_display().has_value() && draft && changed);
        check_if_changed(fullscreen, status.play_during_fullscreen);
        check_if_changed(startup, status.launch_at_sign_in);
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
        reload();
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
        if (id >= home_id && id < nav_end) {
            page = id;
            reload();
            layout();
            for (const auto control : nav) InvalidateRect(control, nullptr, FALSE);
            return;
        }
        if (id >= card_id && id - card_id < items.size()) {
            if (!loading()) set_clip(items[id - card_id].clip);
            return;
        }
        if (id == favorite_id) {
            Request request;
            request.command = Command::library_favorite;
            request.id = current.id;
            request.enabled = !current.favorite;
            issue(request);
            return;
        }
        if (id == palette_id) {
            command(Command::palette_refresh);
            return;
        }
        switch (id) {
        case choose_id: choose_clip(); break;
        case display_id:
        case fit_id:
            if (notification == CBN_SELCHANGE || notification == CBN_DROPDOWN ||
                notification == CBN_CLOSEUP || notification == CBN_SETFOCUS || notification == CBN_KILLFOCUS) {
                InvalidateRect(id == display_id ? display_select : fit_select, nullptr, FALSE);
            }
            if (notification == CBN_SELCHANGE) {
                InvalidateRect(window, nullptr, FALSE);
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
        case startup_id:
        case fullscreen_id: {
            const bool at_sign_in = id == startup_id;
            Request request;
            request.command = at_sign_in ? Command::startup : Command::play_during_fullscreen;
            request.enabled = SendMessageW(at_sign_in ? startup : fullscreen, BM_GETCHECK, 0, 0) == BST_CHECKED;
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
        case WM_SHOWWINDOW:
            if (!wparam) canvas.release();
            break;
        case WM_SIZE: if (wparam != SIZE_MINIMIZED) layout(); return 0;
        case WM_GETMINMAXINFO: minimum_size(*reinterpret_cast<MINMAXINFO*>(lparam)); return 0;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED: update_theme(); break;
        case WM_DPICHANGED: {
            dpi = HIWORD(wparam);
            if (clip) change_fonts();
            const auto& area = *reinterpret_cast<RECT*>(lparam);
            SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            paint_background(dc);
            EndPaint(window, &paint);
            return 0;
        }
        case WM_PRINTCLIENT: paint_background(reinterpret_cast<HDC>(wparam)); return 0;
        case WM_CTLCOLORSTATIC:
            return color_static(reinterpret_cast<HDC>(wparam), reinterpret_cast<HWND>(lparam));
        case WM_CTLCOLORLISTBOX:
            if (!high_contrast) {
                const auto dc = reinterpret_cast<HDC>(wparam);
                SetBkColor(dc, field);
                SetTextColor(dc, text_color);
                return reinterpret_cast<LRESULT>(field_brush);
            }
            break;
        case WM_MEASUREITEM: {
            auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
            if (item.CtlType != ODT_COMBOBOX) break;
            item.itemHeight = px(29);
            return TRUE;
        }
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (item.CtlType != ODT_COMBOBOX) break;
            draw_combo_item(item);
            return TRUE;
        }
        case WM_NOTIFY: {
            const auto& notice = *reinterpret_cast<NMHDR*>(lparam);
            if (high_contrast || notice.code != NM_CUSTOMDRAW) break;
            wchar_t cls[32]{};
            GetClassNameW(notice.hwndFrom, cls, ARRAYSIZE(cls));
            if (_wcsicmp(cls, L"Button") != 0) break;
            const auto& item = *reinterpret_cast<NMCUSTOMDRAW*>(lparam);
            if (item.dwDrawStage != CDDS_PREPAINT) break;
            if (draw_button(item)) return CDRF_SKIPDEFAULT;
            break;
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
    HICON header_icon{};
    UINT dpi{USER_DEFAULT_SCREEN_DPI};
    HFONT font{};
    HFONT title_font{};
    HBRUSH background_brush{}, panel_brush{}, field_brush{};
    Status status;
    std::vector<Display> monitors;
    std::wstring action_error;
    bool draft{};
    bool tray_version4{};
    bool high_contrast{};
    skyline::Canvas canvas;
    int width{}, height{}, rail{}, left{}, body{}, hero{}, columns{};
    UINT page{home_id};
    std::array<HWND, std::size(pages)> nav{};
    std::array<HWND, max_cards> cards{};
    LibraryItem current;
    std::vector<LibraryItem> items;
    uint64_t revision{};
    std::wstring library_error;
    HWND clip{}, reason{}, choose{}, favorite{}, palette_refresh{};
    HWND display_label{}, display_select{}, fit_label{}, fit_select{};
    HWND toggle{}, stop{}, apply{}, fullscreen{}, startup{}, error_label{};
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
