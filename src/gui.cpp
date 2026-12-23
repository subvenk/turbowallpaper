#include "gui.hpp"
#include "profile_effects.hpp"
#include "depth_installer.hpp"
#include "settings.hpp"
#include "overlay.hpp"
#include <commdlg.h>
#include "gui_canvas.hpp"
#include "native.hpp"
#include "photo.hpp"
#include "prism_presets.hpp"
#include "prism_settings.hpp"
#include "resource.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <future>
#include <iterator>
#include <sstream>
#include <utility>
#include <variant>

namespace turbo {
namespace {

enum : UINT {
    choose_id = 100, display_id, fit_id, apply_id, toggle_id, stop_id, startup_id,
    tray_open_id, tray_exit_id, tray_profile_original_id, tray_profile_balanced_id, tray_profile_eco_id,
    tray_oled_id, fullscreen_id, favorite_id, palette_id,
    import_files_id, import_folder_id, search_id, sort_id, previous_id, next_id, cancel_id, library_link_id,
    edit_effects_id, scenes_id,
    home_id = 200, library_id, favorites_id, prism_id, visual_id, displays_id, settings_id, nav_end, card_id = 300
};

using skyline::Box;
using skyline::rect;

struct Page {
    const wchar_t* title;
    const wchar_t* symbol;
};
constexpr Page pages[] = {
    {L"Home", L"\uE80F"},
    {L"Library", L"\uE8F1"},
    {L"Favorites", L"\uEB51"},
    {L"Effects", L"\uE790"},
    {L"Visualizer", L"\uE9D9"},
    {L"Displays", L"\uE7F4"},
    {L"Settings", L"\uE713"}
};
static_assert(std::size(pages) == nav_end - home_id);
constexpr int max_cards = 24;

std::wstring metadata(const LibraryItem& item) {
    if (!item.error.empty()) return item.error;
    if (!item.width) return item.id ? L"Reading wallpaper details\u2026" : L"Choose or drop a local wallpaper.";
    if (!item.fps) return std::format(L"{} \u00d7 {}  \u00b7  {}", item.width, item.height, item.codec);
    const int seconds = static_cast<int>(std::round(item.duration));
    return std::format(L"{} \u00D7 {}   \u00B7   {:.0f} FPS   \u00B7   {}   \u00B7   {}:{:02}",
                       item.width, item.height, item.fps, item.codec, seconds / 60, seconds % 60);
}

constexpr UINT tray_message = WM_APP + 21;
constexpr UINT tray_icon_id = 1;
constexpr int minimum_width = 690;
constexpr int minimum_height = 480;
constexpr wchar_t window_class[] = L"TurboWallpaper.Controls";

constexpr COLORREF background = RGB(13, 16, 21);
constexpr COLORREF panel = RGB(21, 26, 34);
constexpr COLORREF field = RGB(36, 44, 56);
constexpr COLORREF border = RGB(53, 65, 82);
constexpr COLORREF text_color = RGB(239, 245, 255);
constexpr COLORREF secondary_text = RGB(168, 183, 201);
constexpr COLORREF disabled_text = RGB(137, 149, 173);
constexpr COLORREF focus_color = RGB(164, 187, 255);
constexpr COLORREF blue = RGB(104, 166, 255);
constexpr COLORREF blue_hover = RGB(142, 191, 255);
constexpr COLORREF blue_pressed = RGB(78, 143, 238);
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
    case Playback::loading: return L"Loading wallpaper";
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
    std::function<void(HomePreview)> mirror;

    void sync_home() const {
        if (!mirror) return;
        if ((page != home_id && page != prism_id) || high_contrast || !window || !IsWindowVisible(window) ||
            IsIconic(window) || GetForegroundWindow() != window) {
            mirror({});
            return;
        }
        const int top = page == prism_id ? 66 : home_top;
        const int bottom = page == prism_id ? prism_top() - 52 : top + hero;
        mirror({window, {px(left), px(top), px(left + body), px(bottom)}, px(12)});
    }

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
        choose = child(L"BUTTON", L"&Choose wallpaper", WS_TABSTOP, choose_id);
        toggle = child(L"BUTTON", L"&Pause", WS_TABSTOP, toggle_id);
        stop = child(L"BUTTON", L"S&top", WS_TABSTOP, stop_id);
        favorite = child(L"BUTTON", L"&Favorite", WS_TABSTOP, favorite_id);
        edit_effects = child(L"BUTTON", L"&Edit effects", WS_TABSTOP, edit_effects_id);
        scenes = child(L"BUTTON", L"&Built-in", WS_TABSTOP, scenes_id);
        import_files = child(L"BUTTON", L"&Import files", WS_TABSTOP, import_files_id);
        import_folder = child(L"BUTTON", L"Add &folder", WS_TABSTOP, import_folder_id);
        search = child(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, search_id);
        SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search wallpapers"));
        SendMessageW(search, EM_SETLIMITTEXT, 256, 0);
        sort = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
                     sort_id);
        if (!SetWindowSubclass(sort, combo_proc, 1, reinterpret_cast<DWORD_PTR>(this)))
            throw std::runtime_error("Style the sorting control.");
        for (auto option : {L"Recently used", L"Name", L"Date added", L"Built-in"})
            SendMessageW(sort, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(option));
        select_if_changed(sort, 0);
        view_all = child(L"BUTTON", L"View &library", WS_TABSTOP, library_link_id);
        previous = child(L"BUTTON", L"Previous", WS_TABSTOP, previous_id);
        next = child(L"BUTTON", L"Next", WS_TABSTOP, next_id);
        cancel = child(L"BUTTON", L"Cancel import", WS_TABSTOP, cancel_id);
        for (UINT i = 0; i < cards.size(); ++i) {
            cards[i] = child(L"BUTTON", L"", WS_TABSTOP | BS_NOTIFY | BS_MULTILINE, card_id + i);
            check_win(SetWindowSubclass(cards[i], card_proc, 1, reinterpret_cast<DWORD_PTR>(this)),
                      "Prepare library card");
        }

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
        fullscreen = child(L"BUTTON", L"&Keep playing in fullscreen or maximized apps",
                           WS_TABSTOP | BS_AUTOCHECKBOX, fullscreen_id);
        startup = child(L"BUTTON", L"&Launch at sign-in", WS_TABSTOP | BS_AUTOCHECKBOX, startup_id);
        palette_refresh = child(L"BUTTON", L"Refresh &palette", WS_TABSTOP, palette_id);
        initialize_visual();
        initialize_prism();
        initialize_sliders();
        initialize_settings();
        error_label = child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS);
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
        wcscpy_s(metrics.lfMessageFont.lfFaceName, skyline::ui_fonts().text);
        metrics.lfMessageFont.lfHeight = -px(14);
        HFONT new_font = CreateFontIndirectW(&metrics.lfMessageFont);
        auto heading = metrics.lfMessageFont;
        heading.lfHeight = -px(26);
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
        for (const HWND combo : {display_select, fit_select, sort, style_combo, color_combo, fps_combo, bands_combo,
                                 position_combo, prism_style, prism_camera, prism_rate, prism_presets_combo,
                                 care_dim_combo, care_black_combo}) {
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

    bool in_library() const { return page == library_id || page == favorites_id; }

    int capacity() const { return in_library() ? columns * rows : columns; }

#include "gui_visual.inc"
#include "gui_prism.inc"
#include "gui_sliders.inc"
#include "gui_settings.inc"

    static constexpr int home_top = 84;
    int nav_y(int index) const {
        const int step = height < 548 ? 35 : 46;
        if (index == settings_id - home_id) return height - (height < 548 ? 78 : 92);
        return 82 + step * index + (index >= 3 ? 17 : 0);
    }

    void position_cards() {
        const bool grid = in_library();
        const int count = std::min(static_cast<int>(items.size()), capacity());
        const int w = (body + 14) / columns;
        const int h = grid ? (height - 227) / rows : height - hero - 259;
        const int y = grid ? 130 : hero + 206;
        for (int i = 0; i < max_cards; ++i) {
            const bool visible = (page == home_id || grid) && i < count;
            if (visible) set_text(cards[i], items[i].clip.filename().native() + L"\n" + metadata(items[i]));
            place(cards[i], left + (i % columns) * w, y + (i / columns) * h, w - 14, h - 14, visible);
        }
        place(import_files, left + body - 123, 17, 123, 36, grid);
        place(import_folder, left + body - 248, 17, 116, 36, grid);
        place(search, left + 40, 79, body - 236, 23, grid);
        place(sort, left + body - 168, 71, 168, 188, grid);
        place(previous, left + body - 174, height - 99, 94, 33, grid);
        place(next, left + body - 72, height - 99, 72, 33, grid);
        EnableWindow(previous, offset > 0);
        EnableWindow(next, offset + items.size() < total);
        place(view_all, left + body - 111, hero + 164, 111, 33, page == home_id);
        place(scenes, left + body - 211, hero + 164, 96, 33, page == home_id && !showing_scenes);
        place(cancel, 12, height - 131, rail - 24, 33, importing);
    }
    void layout() {
        if (!error_label) return;
        if (editing) finish_number(false, false);
        RECT bounds{};
        GetClientRect(window, &bounds);
        width = MulDiv(bounds.right, USER_DEFAULT_SCREEN_DPI, dpi);
        height = MulDiv(bounds.bottom, USER_DEFAULT_SCREEN_DPI, dpi);
        const bool compact = width < 900;
        rail = compact ? 154 : 204;
        left = rail + (compact ? 16 : 30);
        body = width - left - (left - rail);
        const int old_capacity = capacity();
        columns = std::clamp(body / 235, 2, 4);
        rows = std::clamp((height - 227) / 155, 1, 6);
        hero = height - 273 - std::clamp(height / 5, 84, 192);
        for (int i = 0; i < static_cast<int>(nav.size()); ++i)
            place(nav[i], 10, nav_y(i), rail - 20, height < 548 ? 32 : 40);
        const bool home = page == home_id;
        const int y = hero + home_top + 14;
        place(clip, left, 13, body - 204, 35, home);
        place(reason, left, 49, body - 196, 22, home);
        place(choose, left + body - 182, 21, 182, 40, home);
        const int button = body < 600 ? 87 : 108;
        place(toggle, left, y, button, 38, home);
        place(stop, left + button + 8, y, button, 38, home);
        place(favorite, left + 2 * button + 16, y, 122, 38, home);
        place(edit_effects, left + body - 134, y, 134, 38, home);

        const bool displays = page == displays_id;
        const int field_width = body - 180;
        const int controls = height - 248;
        place(display_label, left + 24, controls + 12, field_width, 22, displays);
        place(display_select, left + 24, controls + 39, field_width, 228, displays);
        place(fit_label, left + body - 140, controls + 12, 116, 22, displays);
        place(fit_select, left + body - 140, controls + 39, 116, 112, displays);
        place(apply, left + 24, controls + 124, 200, 38, displays);
        const bool preferences = page == settings_id && settings_tab == 0;
        place(fullscreen, left + 20, 77, body - 40, 39, preferences);
        place(startup, left + 20, 157, body - 40, 39, preferences);
        place(palette_refresh, left + 20, 323, 164, 38, preferences);
        layout_visual();
        layout_prism();
        layout_settings();
        update_hint();
        place(error_label, left, height - 59, body, 20);
        if (capacity() != old_capacity && IsWindowVisible(window)) {
            offset -= offset % capacity();
            reload();
        }
        else position_cards();
        sync_home();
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
        const float brand = rail < 180 ? 42.f : 58.f;
        canvas.label(L"TurboWallpaper", rect(brand, 17, side - brand - 4, 36), rail < 180 ? 14 : 17, ink, true);
        canvas.box(rect(17, 68, side - 34, 1), line);
        canvas.box(rect(17, float(nav_y(3) - 11), side - 34, 1), line);
        if (page != home_id)
            canvas.label(pages[page - home_id].title, rect(x, 12, w, 44), 26, ink, true);
        if (page == home_id) {
            const float image_height = static_cast<float>(hero);
            const auto scene = rect(x, home_top, w, image_height);
            canvas.box(scene, card, 12);
            if (!canvas.photo(current.thumbnail, scene, 12)) {
                canvas.outline(scene, line, 12);
                canvas.glyph(L"\uE91B", rect(x, home_top + image_height / 2 - 35, w, 34), 29, dim);
                canvas.label(status.clip.empty() ? L"Drop a photo or video here, or try a built-in scene" : L"Preview unavailable",
                             rect(x, home_top + image_height / 2 + 3, w, 26), 16, dim, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            if (current.width && !high_contrast && body >= 615) draw_palette(x+w-254, image_height+108);
            canvas.box(rect(x, image_height + 151, w, 1), line);
            canvas.label(showing_scenes ? L"Built-in wallpapers" : L"Recently used",
                         rect(x, image_height + 164, w - 211, 33), 17, ink, true);
            if (items.empty())
                canvas.label(L"Your recent wallpapers will appear here.", rect(x, image_height + 206, w, 36), 15, dim);
        } else if (in_library()) {
            canvas.box(rect(x, 71, w - 182, 37), high_contrast ? bg : field, 8);
            canvas.outline(rect(x, 71, w - 182, 37), high_contrast ? ink : GetFocus() == search ? focus_color : border, 8);
            canvas.glyph(L"\uE721", rect(x + 10, 71, 21, 37), 15, dim);
            if (items.empty()) {
                const float middle = (h - 225) / 2 + 120;
                canvas.glyph(page == favorites_id ? L"\uEB51" : L"\uE8B7", rect(x, middle - 52, w, 38), 34, dim);
                canvas.label(GetWindowTextLengthW(search) ? L"No matches. Try a different search."
                    : page == favorites_id ? L"Select the heart on a wallpaper to save it here." : L"Import a folder or drop photos and videos here.",
                    rect(x, middle, w, 36), 16, dim, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
            auto count = total ? std::format(L"{}\u2013{} of {}", offset + 1, offset + items.size(), total) : L"0 wallpapers";
            if (total && w >= 575) count += L"     \u00B7     Double-click to apply, right-click for options";
            canvas.label(count, rect(x, h - 99, w - 184, 33), 13, dim);
        } else if (page == prism_id) {
            paint_prism(card, ink, dim);
        } else if (page == visual_id) {
            paint_visual(ink, dim);
        } else if (page == displays_id) {
            const float top = h - 248;
            canvas.box(rect(x, 66, w, top - 82), card, 12);
            bool has_preview = false;
            if (const auto number = selected_display()) {
                const auto& r = std::ranges::find(monitors, *number, &Display::number)->bounds;
                if (r.right > r.left && r.bottom > r.top) {
                    const float aspect = float(r.right - r.left) / float(r.bottom - r.top);
                    const float ph = std::min(top - 110, (w - 28) / aspect);
                    const auto screen = rect(x + (w - ph * aspect) / 2, (top + 50 - ph) / 2, ph * aspect, ph);
                    canvas.box(screen, RGB(0,0,0), 4);
                    has_preview = canvas.photo(current.thumbnail, screen, 4, selected_fit() == Fit::contain);
                    canvas.outline(screen, line, 4);
                }
            }
            if (!has_preview)
                canvas.label(L"Display preview unavailable", rect(x, 66, w, top - 82), 15, dim, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            canvas.box(rect(x, top, w, 180), card, 12);
            canvas.label(selected_fit() == Fit::fill ? L"Fill covers your display and crops the edges if needed."
                                                    : L"Fit keeps the entire frame visible.",
                         rect(x + 24, top + 80, w - 48, 32), 15, dim);
        } else if (page == settings_id) {
            paint_settings(card, ink, dim);
        }

        if (importing) canvas.label(processed ? std::format(L"Processed {}", processed) : L"Reading files\u2026", rect(17, h - 161, side - 32, 28),
                                    13, dim, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        canvas.box(rect(0, h - 36, full, 1), line);
        const COLORREF lamp = high_contrast ? ink : status.playback == Playback::playing ? RGB(91, 218, 169)
                                    : status.playback == Playback::error ? error_color : focus_color;
        canvas.box(rect(19, h - 22, 8, 8), lamp, 4);
        auto summary = playback_text(status.playback);
        if (!status.reason.empty()) summary += L"  \u00B7  " + status.reason;
        if (profile.available && profile.effective != profile.selected)
            summary += L"  \u00B7  " + std::wstring(profile_name(profile.effective)) + L" profile";
        if (care.available && care.enabled && care.phase != CarePhase::active && care.phase != CarePhase::off)
            summary += L"  \u00B7  " + care_phase_text(care.phase);
        canvas.label(summary, rect(36, h - 36, full - 224, 36), 13, dim);
        auto output = status.display ? L"Display " + std::to_wstring(*status.display) : L"No display";
        output += status.fit == Fit::fill ? L"   /   Fill" : L"   /   Fit";
        canvas.label(output, rect(full - 181, h - 36, 160, 36), 13, dim, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (!canvas.end()) InvalidateRect(window, nullptr, FALSE);
        const int size = rail < 180 ? 32 : 44;
        if (header_icon) DrawIconEx(dc, px(rail < 180 ? 6 : 10), px(35 - size/2), header_icon, px(size), px(size), 0, nullptr, DI_NORMAL);
    }

    void draw_palette(float x, float y) {
        for (int i = 0; i < 5; ++i) {
            const auto swatch = rect(x + 21.f * i, y, 18, 18);
            canvas.box(swatch, skyline::color(current.palette[i]), 5);
            canvas.outline(swatch, border, 5);
        }
    }

    LRESULT color_static(HDC dc, HWND control) const {
        if (high_contrast) {
            SetBkColor(dc, GetSysColor(COLOR_WINDOW));
            SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
        }
        const bool in_panel = control == display_label || control == fit_label || settings_panel_control(control);
        COLORREF ink = text_color;
        if (control == reason) ink = secondary_text;
        if (control == error_label) ink = showing_hint ? secondary_text : error_color;
        if (control == diag_feedback) ink = diag_feedback_error ? error_color : secondary_text;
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
        const bool checkbox = control == fullscreen || control == startup || control == pulse || control == power ||
                              control == care_master || control == care_shift || control == profile_battery;
        const bool prism_switch = control == prism_power || control == prism_bloom || control == prism_particles ||
                                  control == prism_depth || control == prism_reactive || control == prism_invert;
        const bool radio = id >= settings_profile_original_id && id <= settings_profile_eco_id;
        const bool thumbnail = id >= card_id && id - card_id < items.size();
        const float w = static_cast<float>(item.rc.right - item.rc.left) * 96.f / dpi;
        const float h = static_cast<float>(item.rc.bottom - item.rc.top) * 96.f / dpi;
        wchar_t caption[128]{};
        GetWindowTextW(control, caption, ARRAYSIZE(caption));
        std::wstring label(caption);
        std::erase(label, L'&');
        if (!canvas.begin(item.hdc, item.rc, dpi)) return false;
        const bool on_panel = nav_button || control == cancel || (checkbox && page != visual_id) ||
            control == apply || control == palette_refresh || settings_panel_control(control);
        canvas.box(rect(0, 0, w, h), on_panel ? panel : background);
        if (nav_button) {
            const bool selected = page == id;
            if (selected || hovered || pressed)
                canvas.box(rect(0, 0, w, h), selected ? RGB(29, 49, 76) : field, 7);
            const auto color = selected ? blue_hover : hovered ? text_color : secondary_text;
            canvas.glyph(pages[id - home_id].symbol, rect(10, 0, 22, h), 17, color);
            canvas.label(label, rect(42, 0, w - 44, h), 15, color, selected);
        } else if (id >= settings_tab_general_id && id <= settings_tab_diag_id) {
            const bool selected = id == settings_tab_general_id + settings_tab;
            if (hovered || pressed) canvas.box(rect(0, 0, w, h - 2), field, 6);
            canvas.label(label, rect(0, 0, w, h - 3), w < 87 ? 13 : 14, selected ? blue_hover :
                         hovered ? text_color : secondary_text, selected, DWRITE_TEXT_ALIGNMENT_CENTER);
            canvas.box(rect(0, h - (selected ? 3.f : 1.f), w, selected ? 3.f : 1.f),
                       selected ? blue : field, 1);
        } else if ((id >= look_id && id <= bass_id) || (id >= prism_overview_id && id <= prism_presets_id)) {
            const bool selected = id == tab || id == prism_tab;
            if (hovered || pressed) canvas.box(rect(0, 0, w, h-2), field, 6);
            canvas.label(label, rect(0, 0, w, h-3), w < 87 ? 13 : 14, selected ? blue_hover :
                         hovered ? text_color : secondary_text, selected, DWRITE_TEXT_ALIGNMENT_CENTER);
            canvas.box(rect(0, h-(selected ? 3.f : 1.f), w, selected ? 3.f : 1.f), selected ? blue : field, 1);
        } else if (radio) {
            const bool selected = (state & BST_CHECKED) != 0;
            const COLORREF ink = enabled ? text_color : disabled_text;
            canvas.label(label, rect(30, 0, w - 30, h), 15, ink);
            canvas.box(rect(4, h / 2 - 9, 18, 18), selected ? blue : field, 9);
            canvas.outline(rect(4, h / 2 - 9, 18, 18), selected ? blue_hover : border, 9);
            if (selected) canvas.box(rect(9, h / 2 - 4, 8, 8), background, 4);
        } else if (checkbox) {
            canvas.label(label, rect(0, 0, w - 62, h), 15, text_color);
            canvas.box(rect(w - 46, h / 2 - 11, 42, 22), checked ? hovered ? blue_hover : blue : hovered ? border : field, 11);
            canvas.outline(rect(w - 46, h / 2 - 11, 42, 22), checked ? blue_hover : disabled_text, 11);
            canvas.box(rect(w - (checked ? 22 : 42), h / 2 - 7, 14, 14), checked ? background : text_color, 7);
        } else if (thumbnail) {
            const auto& entry = items[id - card_id];
            const bool active = entry.id == current.id;
            const float info = h < 116 || (page == home_id && entry.error.empty()) ? 30.f : 48.f;
            const auto art = rect(2, 2, w - 4, h - info - 4);
            canvas.box(art, panel, 8);
            if (!canvas.photo(entry.thumbnail, art, 8))
                canvas.glyph(L"\uE91B", art, 19, secondary_text);
            if (active || hovered)
                canvas.outline(art, active ? blue : secondary_text, 8, 2);
            if (active) {
                canvas.box(rect(9, 9, 23, 23), blue, 12);
                canvas.glyph(L"\uE73E", rect(9, 9, 23, 23), 13, background);
            }
            if (entry.favorite) {
                canvas.box(rect(w - 34, 7, 26, 26), background, 13, .85f);
                canvas.glyph(L"\uEB52", rect(w - 34, 7, 26, 26), 13, text_color);
            }
            canvas.label(entry.clip.stem().native(), rect(3, h - info + 2, w - 6, 24), 14,
                         !entry.error.empty() ? error_color : active ? blue_hover : text_color, true);
            if (info > 31)
                canvas.label(metadata(entry), rect(3, h - 23, w - 6, 19), 12, entry.error.empty() ? secondary_text : error_color);
        } else if (control == scenes || control == view_all) {
            if (hovered || pressed) canvas.box(rect(1, 1, w-2, h-2), field, 6);
            canvas.label(label, rect(4,0,w-25,h), 14, blue_hover, true, DWRITE_TEXT_ALIGNMENT_CENTER);
            canvas.glyph(L"\uE76C", rect(w-23,0,20,h), 11, blue_hover);
        } else {
            const bool primary = enabled && (control == choose || control == apply || control == import_files ||
                                             control == care_preview);
            const COLORREF fill = primary ? pressed ? blue_pressed : hovered ? blue_hover : blue
                                          : pressed ? panel : hovered ? border : field;
            const COLORREF ink = !enabled ? disabled_text : primary ? background : text_color;
            canvas.box(rect(1, 1, w - 2, h - 2), fill, 7);
            if (!primary && (hovered || checked)) canvas.outline(rect(1, 1, w - 2, h - 2), checked ? blue : disabled_text, 7);
            if (prism_switch) {
                canvas.box(rect(9, h / 2 - 6, 12, 12), checked ? blue : panel, 3);
                canvas.outline(rect(9, h / 2 - 6, 12, 12), checked ? blue_hover : secondary_text, 3);
                if (checked) canvas.glyph(L"\uE73E", rect(9, h / 2 - 6, 12, 12), 10, background);
            }
            const wchar_t* icon = control == choose || control == import_files ? L"\uE710" :
                control == edit_effects ? L"\uE790" : control == import_folder ? L"\uE8B7" : control == stop ? L"\uE71A"
                : control == toggle ? will_pause() ? L"\uE769" : L"\uE768"
                : control == favorite ? current.favorite ? L"\uEB52" : L"\uEB51" : nullptr;
            if (control == first_color || control == second_color) {
                const auto sample = skyline::color(control == first_color ? visual.primary : visual.secondary);
                canvas.box(rect(12, h / 2 - 8, 16, 16), sample, 8);
            }
            const bool show_icon = icon && w >= 108;
            if (show_icon) canvas.glyph(icon, rect(9, 0, 20, h), 14, control == favorite && current.favorite ? RGB(255,142,160) : ink);
            const float inset = prism_switch || show_icon ? 29.f : 6.f;
            canvas.label(label, rect(inset, 0, w - inset - 6, h),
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
        FillRect(dc, &box, (combo == sort || page == visual_id || page == prism_id) ? background_brush : panel_brush);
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

    static LRESULT CALLBACK card_proc(HWND card, UINT message, WPARAM wparam, LPARAM lparam,
                                     UINT_PTR id, DWORD_PTR data) {
        auto& self = *reinterpret_cast<Impl*>(data);
        if (message == WM_NCDESTROY) RemoveWindowSubclass(card, card_proc, id);
        // Keep native keyboard and accessibility activation. The first click in
        // Library only selects a card, so browsing never replaces playback.
        if (message == WM_LBUTTONUP && self.in_library()) {
            self.selecting = true;
            const auto result = DefSubclassProc(card, message, wparam, lparam);
            self.selecting = false;
            return result;
        }
        return DefSubclassProc(card, message, wparam, lparam);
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
        total = 0;
        if (page == home_id || in_library()) {
            Request request;
            request.command = Command::library_list;
            request.sort = L"applied";
            request.limit = capacity();
            if (in_library()) {
                wchar_t query[257]{};
                GetWindowTextW(search, query, ARRAYSIZE(query));
                request.query = query;
                request.enabled = page == favorites_id;
                request.offset = offset;
                const auto index = SendMessageW(sort, CB_GETCURSEL, 0, 0);
                request.sort = index == 3 ? L"built-in" : index == 2 ? L"added" : index == 1 ? L"name" : L"recent";
            }
            auto response = execute(request);
            showing_scenes = page == home_id && response.result == Result::success && !response.total;
            if (showing_scenes) {
                request.sort = L"built-in";
                response = execute(request);
            }
            if (response.result == Result::success && request.offset && request.offset >= response.total) {
                offset = response.total ? ((response.total - 1) / request.limit) * request.limit : 0;
                request.offset = offset;
                response = execute(request);
            }
            if (response.result == Result::success) {
                items = std::move(response.items);
                total = response.total;
            } else {
                action_error = response.error;
            }
        }
        position_cards();
        InvalidateRect(window, nullptr, FALSE);
        for (auto button : cards) InvalidateRect(button, nullptr, FALSE);
    }

    void navigate(UINT id) {
        page = id;
        refresh_depth_storage();
        offset = 0;
        if (in_library() && GetWindowTextLengthW(search)) SetWindowTextW(search, L"");
        reload();
        layout();
        update_diagnostics_timer();
        for (const auto control : nav) InvalidateRect(control, nullptr, FALSE);
        SetFocus(nav[page - home_id]);
    }
    void sync(const Response& response) {
        const bool changed = revision != response.revision || current.id != response.current.id ||
                             current.thumbnail != response.current.thumbnail;
        const bool progress = importing != response.importing || processed != response.processed;
        importing = response.importing;
        processed = response.processed;
        library_error = response.library_error;
        current = response.current;
        revision = response.revision;
        if (changed && IsWindowVisible(window)) reload();
        else if (progress) position_cards();
        if (progress || changed || response.status.playback != status.playback || response.status.reason != status.reason ||
            status.display != response.status.display || status.fit != response.status.fit)
            InvalidateRect(window, nullptr, FALSE);
    }

    void refresh(const Response& response) {
        sync_home();
        if (response.status.playback != status.playback || current.id != response.current.id ||
            current.thumbnail != response.current.thumbnail || response.colors != colors ||
            response.audio.available != audio.available || response.audio.silent != audio.silent) {
            colors = response.colors;
            audio = response.audio;
            if (response.status.playback != Playback::playing) fade = 0;
            InvalidateRect(preview, nullptr, FALSE);
        }
        if (status.clip != response.status.clip) clear_prism_history();
        sync(response);
        sync_visual(response);
        sync_prism(response);
        if (response.profile.available) {
            profile = response.profile;
            policy_error = response.policy_error;
        }
        if (response.care.available) care = response.care;
        if (response.diagnostics.available) diagnostics = response.diagnostics;
        sync_settings();
        const auto old_choice = selected_display();
        const bool monitors_changed = !same_displays(monitors, response.displays);
        std::wstring draft_id;
        if (monitors_changed && draft && old_choice) {
            const auto selected = std::ranges::find(monitors, *old_choice, &Display::number);
            if (selected != monitors.end()) draft_id = selected->id;
        }
        if (status.clip != response.status.clip && response.status.playback != Playback::loading) action_error.clear();
        const bool media_type_changed = is_photo(status.clip) != is_photo(response.status.clip);
        status = response.status;
        if (page == prism_id && media_type_changed) layout_prism();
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
        set_text(clip, status.clip.empty() ? L"Your desktop" : status.clip.stem().native());
        set_text(toggle, will_pause() ? L"&Pause" : L"&Resume");
        update_hint();
        EnableWindow(scope, current.id != 0 && !loading());
        update_prism();
        set_text(favorite, current.favorite ? L"Un&favorite" : L"&Favorite");
        EnableWindow(favorite, current.id != 0 && !loading());
        EnableWindow(palette_refresh, current.id != 0 && !loading());
        EnableWindow(choose, !loading() && !monitors.empty());
        EnableWindow(edit_effects, !loading() && !status.clip.empty());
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
            if (request.command == Command::visualizer) sync_visual(response, true);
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

    void import_path(const std::filesystem::path& path) {
        Request request;
        request.command = Command::library_add;
        request.clip = path;
        issue(request);
    }

    void choose_clip(UINT action = choose_id, uint64_t id = 0) {
        using Microsoft::WRL::ComPtr;
        const bool folder = action == import_folder_id;
        const bool multiple = action == import_files_id;
        ComPtr<IFileOpenDialog> dialog;
        check(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(&dialog)), "Open file picker");
        constexpr COMDLG_FILTERSPEC types[] = {
            {L"Wallpapers", L"*.mp4;*.jpg;*.jpeg;*.png;*.bmp;*.tiff;*.tif"},
            {L"MP4 videos", L"*.mp4"},
            {L"Photos", L"*.jpg;*.jpeg;*.png;*.bmp;*.tiff;*.tif"}
        };
        if (!folder) check(dialog->SetFileTypes(static_cast<UINT>(std::size(types)), types), "Set file picker filter");
        check(dialog->SetTitle(folder ? L"Import a wallpaper folder" : multiple ? L"Import wallpapers" :
                              id ? L"Locate wallpaper" : L"Choose a wallpaper"), "Set the file picker title");
        check(dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST |
                                (multiple ? FOS_ALLOWMULTISELECT : 0) | (folder ? FOS_PICKFOLDERS : 0)),
              "Set file picker options");
        const HRESULT result = dialog->Show(window);
        if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
        check(result, "Choose a wallpaper");
        ComPtr<IShellItemArray> selection;
        check(dialog->GetResults(&selection), "Get the selected files");
        DWORD count{};
        check(selection->GetCount(&count), "Read the number of selected files");
        for (DWORD i = 0; i < count; ++i) {
            ComPtr<IShellItem> file;
            check(selection->GetItemAt(i, &file), "Get the selected file");
            wchar_t* selected = nullptr;
            check(file->GetDisplayName(SIGDN_FILESYSPATH, &selected), "Read the file path");
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(selected, CoTaskMemFree);
            if (folder || multiple) import_path(path.get());
            else if (id) {
                Request request;
                request.command = Command::library_locate;
                request.id = id;
                request.clip = path.get();
                issue(request);
            } else set_clip(path.get());
        }
        if (folder || multiple) navigate(library_id);
    }

    void drop_clip(HDROP files) {
        struct FinishDrop {
            HDROP files;
            ~FinishDrop() { DragFinish(files); }
        } finish{files};
        const UINT count = DragQueryFileW(files, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            const UINT size = DragQueryFileW(files, i, nullptr, 0);
            std::wstring path(static_cast<size_t>(size) + 1, L'\0');
            if (!DragQueryFileW(files, i, path.data(), size + 1)) continue;
            path.resize(size);
            if (count == 1 && !in_library() && !std::filesystem::is_directory(path)) {
                set_clip(path);
                return;
            }
            import_path(path);
        }
        navigate(library_id);
    }

    void options(HWND card, LibraryItem entry, POINT point) {
        if (point.x == -1 && point.y == -1) {
            RECT r{};
            GetWindowRect(card, &r);
            point = {(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        }
        const HMENU menu = CreatePopupMenu();
        if (!menu) return;
        enum : UINT { use = 1, mark, reveal, locate, remove };
        AppendMenuW(menu, MF_STRING, use, L"&Apply wallpaper");
        AppendMenuW(menu, MF_STRING, mark, entry.favorite ? L"Remove from &favorites" : L"Add to &favorites");
        AppendMenuW(menu, MF_STRING, reveal, L"Show in File &Explorer");
        AppendMenuW(menu, MF_STRING, locate, L"&Locate file\u2026");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, remove, L"&Remove from library");
        SetMenuDefaultItem(menu, use, FALSE);
        const UINT action = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                            point.x, point.y, window, nullptr);
        DestroyMenu(menu);
        Request request;
        request.id = entry.id;
        switch (action) {
        case use: set_clip(entry.clip); return;
        case mark: request.command = Command::library_favorite; request.enabled = !entry.favorite; break;
        case reveal: {
            PIDLIST_ABSOLUTE pidl{};
            check(SHParseDisplayName(entry.clip.c_str(), nullptr, &pidl, 0, nullptr), "Find this file in Explorer");
            const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
            CoTaskMemFree(pidl);
            check(hr, "Reveal this file in Explorer");
            return;
        }
        case locate: choose_clip(choose_id, entry.id); return;
        case remove: request.command = Command::library_remove; break;
        default: return;
        }
        issue(request);
    }

    void show() {
        refresh_depth_storage();
        reload();
        update_state();
        if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
        else ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
        update_diagnostics_timer();
        if (diagnostics_page()) poll_diagnostics();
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
        swprintf_s(data.szTip, L"TurboWallpaper v%ls", app_version);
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
        const HMENU profile_menu = CreatePopupMenu();
        if (profile_menu) {
            const UINT enabled = profile.available ? 0 : MF_GRAYED;
            AppendMenuW(profile_menu, MF_STRING | enabled |
                (profile.selected == Profile::original ? MF_CHECKED : 0), tray_profile_original_id, L"&Original");
            AppendMenuW(profile_menu, MF_STRING | enabled |
                (profile.selected == Profile::balanced ? MF_CHECKED : 0), tray_profile_balanced_id, L"&Balanced");
            AppendMenuW(profile_menu, MF_STRING | enabled |
                (profile.selected == Profile::eco ? MF_CHECKED : 0), tray_profile_eco_id, L"&Eco");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(profile_menu), L"&Performance profile");
        }
        AppendMenuW(menu, MF_STRING | (care.available ? 0 : MF_GRAYED) |
                    (care.enabled ? MF_CHECKED : 0), tray_oled_id, L"OLED &care");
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
        if (id >= settings_tab_general_id && id <= settings_policy_reset_id) {
            settings_action(id, notification);
            return;
        }
        if (id >= prism_power_id && id < prism_end_id) {
            prism_action(id, notification);
            return;
        }
        if (id >= visual_power_id && id < slider_id) {
            visual_action(id, notification);
            return;
        }
        if (id >= home_id && id < nav_end) {
            navigate(id);
            return;
        }
        if (id >= card_id && id - card_id < items.size()) {
            if (!loading() && ((!selecting && notification == BN_CLICKED) || (in_library() && notification == BN_DBLCLK)))
                set_clip(items[id - card_id].clip);
            return;
        }
        switch (id) {
        case search_id:
            if (notification == EN_CHANGE) {
                offset = 0;
                reload();
            } else if (notification == EN_SETFOCUS || notification == EN_KILLFOCUS)
                InvalidateRect(window, nullptr, FALSE);
            return;
        case sort_id:
            InvalidateRect(sort, nullptr, FALSE);
            if (notification == CBN_SELCHANGE) {
                offset = 0;
                reload();
            }
            return;
        case edit_effects_id: navigate(prism_id); return;
        case scenes_id:
        case library_link_id:
            select_if_changed(sort, id == scenes_id ? 3 : 0);
            navigate(library_id);
            return;
        case import_folder_id:
        case import_files_id: choose_clip(id); return;
        case cancel_id: command(Command::library_cancel); return;
        case next_id:
            if (offset + items.size() < total) {
                offset += capacity();
                reload();
            }
            return;
        case previous_id:
            offset -= std::min(offset, static_cast<unsigned>(capacity()));
            reload();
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
        case tray_profile_original_id: policy_command(L"profile.set", L"original"); break;
        case tray_profile_balanced_id: policy_command(L"profile.set", L"balanced"); break;
        case tray_profile_eco_id: policy_command(L"profile.set", L"eco"); break;
        case tray_oled_id: policy_command(care.enabled ? L"oled.off" : L"oled.on"); break;
        case tray_open_id: show(); break;
        case tray_exit_id: command(Command::exit); break;
        case IDCANCEL: ShowWindow(window, SW_HIDE); break;
        }
    }

    LRESULT on_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                compare_prism(false);
                if (mirror) mirror({});
            }
            else sync_home();
            break;
        case WM_SHOWWINDOW:
            if (!wparam && mirror) mirror({});
            if (!wparam) { canvas.release(); slider_canvas.release(); }
            update_diagnostics_timer();
            break;
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED) layout();
            else if (mirror) mirror({});
            update_diagnostics_timer();
            return 0;
        case WM_GETMINMAXINFO: minimum_size(*reinterpret_cast<MINMAXINFO*>(lparam)); return 0;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED: update_theme(); break;
        case WM_DPICHANGED: {
            dpi = HIWORD(wparam);
            if (help_window) SendMessageW(help_window, TTM_SETMAXTIPWIDTH, 0, px(330));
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
        case WM_MOUSEWHEEL:
            if (in_library()) {
                on_command(GET_WHEEL_DELTA_WPARAM(wparam) > 0 ? previous_id : next_id, BN_CLICKED);
                return 0;
            }
            break;
        case WM_CONTEXTMENU: {
            const auto card = reinterpret_cast<HWND>(wparam);
            const UINT id = GetDlgCtrlID(card);
            if (id < card_id || id - card_id >= items.size()) break;
            options(card, items[id - card_id], {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            return 0;
        }
        case WM_CTLCOLOREDIT:
            if (!high_contrast) {
                const auto dc = reinterpret_cast<HDC>(wparam);
                SetBkColor(dc, field);
                SetTextColor(dc, text_color);
                return reinterpret_cast<LRESULT>(field_brush);
            }
            break;
        case WM_CTLCOLORLISTBOX:
            if (!high_contrast) {
                const auto dc = reinterpret_cast<HDC>(wparam);
                SetBkColor(dc, field);
                SetTextColor(dc, text_color);
                return reinterpret_cast<LRESULT>(field_brush);
            }
            break;
        case WM_HSCROLL: {
            const auto control = reinterpret_cast<HWND>(lparam);
            if (control == care_dim_slider) {
                const auto value = static_cast<int>(SendMessageW(control, TBM_GETPOS, 0, 0));
                if (GetFocus() != care_dim_edit) set_text(care_dim_edit, std::to_wstring(value));
                const auto code = LOWORD(wparam);
                if (code == TB_THUMBTRACK) {
                    care_dim_pending = true;
                    SetTimer(window, settings_slider_timer, 200, nullptr);
                } else if (code == TB_ENDTRACK) {
                    KillTimer(window, settings_slider_timer);
                    care_dim_pending = false;
                    commit_care_amount();
                } else if (!care_dim_pending) {
                    commit_care_amount();
                }
                return 0;
            }
            if (prism_detail_changed(control)) return 0;
            if (control == prism_brightness || control == prism_strength) {
                const auto value = SendMessageW(control, TBM_GETPOS, 0, 0);
                if (control == prism_brightness && value != prism.brightness)
                    prism_command(L"effects.brightness", std::to_wstring(value));
                if (control == prism_strength && value != prism.strength)
                    prism_command(L"depth.strength", std::to_wstring(value));
                return 0;
            }
            for (const auto& slider : sliders) {
                if (reinterpret_cast<HWND>(lparam) != slider.control) continue;
                const auto value = static_cast<unsigned>(SendMessageW(slider.control, TBM_GETPOS, 0, 0));
                if (value != visual.*slider.member) visual_command(slider.option, std::to_wstring(value));
                return 0;
            }
            break;
        }
        case WM_MEASUREITEM: {
            auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lparam);
            if (item.CtlType != ODT_COMBOBOX) break;
            item.itemHeight = px(29);
            return TRUE;
        }
        case WM_DRAWITEM: {
            const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lparam);
            if (item.hwndItem == preview) { paint_preview(item); return TRUE; }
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
        case WM_TIMER:
            if (wparam == settings_slider_timer) {
                if (care_dim_pending) {
                    care_dim_pending = false;
                    KillTimer(window, settings_slider_timer);
                    commit_care_amount();
                }
                return 0;
            }
            if (wparam == settings_slider_timer + 1) { poll_diagnostics(); return 0; }
            if (wparam == settings_feedback_timer) {
                KillTimer(window, settings_feedback_timer);
                diag_feedback_error = false;
                set_text(diag_feedback, L"");
                return 0;
            }
            if (wparam == depth_storage_timer) { poll_depth_storage(); return 0; }
            if (wparam == depth_install_timer) { poll_depth_install(); return 0; }
            break;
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
    std::wstring policy_error;
    bool draft{};
    bool tray_version4{};
    bool high_contrast{};
    skyline::Canvas canvas;
    int width{}, height{}, rail{}, left{}, body{}, hero{}, columns{};
    UINT page{home_id};
    bool showing_scenes{};
    int rows{1};
    unsigned offset{}, total{}, processed{};
    bool importing{}, selecting{};
    HWND search{}, sort{}, previous{}, next{}, view_all{}, cancel{}, import_files{}, import_folder{}, edit_effects{}, scenes{};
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

Gui::Gui(HINSTANCE instance, std::function<Response(const Request&)> execute,
         std::function<void(HomePreview)> mirror)
    : impl_(std::make_unique<Impl>(instance, std::move(execute))) {
    impl_->mirror = std::move(mirror);
    impl_->initialize();
}

Gui::~Gui() = default;

void Gui::preview(const AudioFrame& frame, float alpha, const Palette& colors) noexcept {
    impl_->preview_frame(frame, alpha, colors);
}

void Gui::show() { impl_->show(); }

std::wstring Gui::depth_action(const Request& request) { return impl_->depth_action(request); }

bool Gui::depth_busy() const { return impl_->depth_busy || impl_->clearing_cache; }

void Gui::refresh(const Response& response) { impl_->refresh(response); }

void Gui::restore_tray() { impl_->restore_tray(); }

bool Gui::handle_message(MSG& message) {
    return IsWindowVisible(impl_->window) && IsDialogMessageW(impl_->window, &message);
}

} // namespace turbo
