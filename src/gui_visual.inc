// Included within Gui::Impl. All control changes use the same command path as
// the CLI. Audio frames are passed in by the renderer on the GUI thread.
enum : UINT {
    visual_power_id = 400, reset_id, scope_id, pulse_id, first_color_id, second_color_id,
    style_id, colors_id, fps_id, bands_id, position_id, look_id, response_id, geometry_id,
    bass_id, slider_id = 450
};

struct Slider {
    const wchar_t* label;
    const wchar_t* option;
    UINT tab;
    unsigned column, row, low, high;
    unsigned VisualSettings::*member;
    HWND control{};
};

std::array<Slider, 10> sliders{{
    {L"Sensitivity", L"sensitivity", response_id, 0, 0, 0, 100, &VisualSettings::sensitivity},
    {L"Smoothing", L"smoothing", response_id, 1, 0, 0, 100, &VisualSettings::smoothing},
    {L"Opacity", L"opacity", response_id, 0, 1, 0, 100, &VisualSettings::opacity},
    {L"Glow", L"glow", response_id, 1, 1, 0, 100, &VisualSettings::glow},
    {L"Width", L"width", geometry_id, 0, 1, 10, 100, &VisualSettings::width},
    {L"Height", L"height", geometry_id, 1, 1, 3, 50, &VisualSettings::height},
    {L"Bar spacing", L"spacing", geometry_id, 0, 2, 0, 90, &VisualSettings::spacing},
    {L"Line thickness", L"thickness", geometry_id, 1, 2, 1, 12, &VisualSettings::thickness},
    {L"Intensity", L"intensity", bass_id, 0, 1, 0, 100, &VisualSettings::intensity},
    {L"Decay", L"decay", bass_id, 1, 1, 0, 100, &VisualSettings::decay},
}};

static constexpr const wchar_t* positions[] = {
    L"top-left", L"top-center", L"top-right", L"center-left", L"center-center", L"center-right",
    L"bottom-left", L"bottom-center", L"bottom-right"
};
HWND power{}, preview{}, scope{}, reset{}, pulse{}, first_color{}, second_color{};
HWND style_combo{}, color_combo{}, fps_combo{}, bands_combo{}, position_combo{};
std::array<HWND, 4> tabs{};
std::array<COLORREF, 16> choices{};
UINT tab{look_id};
bool overridden{};
VisualSettings visual;
std::wstring visual_error;
AudioFrame audio;
float fade{};
Palette colors{};

HWND visual_combo(UINT id, std::initializer_list<const wchar_t*> labels) {
    const auto combo = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST |
                             CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL, id);
    check_win(SetWindowSubclass(combo, combo_proc, 1, reinterpret_cast<DWORD_PTR>(this)),
              "Style visualizer choices");
    for (auto label : labels) SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    select_if_changed(combo, 0);
    return combo;
}

void initialize_visual() {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES};
    check_win(InitCommonControlsEx(&controls), "Initialize the visualizer controls");
    power = child(L"BUTTON", L"Music &visualizer", WS_TABSTOP | BS_AUTOCHECKBOX, visual_power_id);
    preview = child(L"STATIC", L"Visualizer preview", SS_OWNERDRAW);
    constexpr const wchar_t* sections[] = {L"Style", L"Response", L"Layout", L"Bass pulse"};
    for (UINT i = 0; i < tabs.size(); ++i)
        tabs[i] = child(L"BUTTON", sections[i], WS_TABSTOP, look_id + i);
    style_combo = visual_combo(style_id, {L"Spectrum", L"Waveform"});
    color_combo = visual_combo(colors_id, {L"Auto", L"Monochrome", L"Custom", L"Gradient"});
    first_color = child(L"BUTTON", L"Primary", WS_TABSTOP, first_color_id);
    second_color = child(L"BUTTON", L"Secondary", WS_TABSTOP, second_color_id);
    fps_combo = visual_combo(fps_id, {L"15 FPS", L"30 FPS", L"60 FPS"});
    bands_combo = visual_combo(bands_id, {L"32", L"64", L"128"});
    position_combo = visual_combo(position_id, {L"Top left", L"Top center", L"Top right", L"Center left", L"Center",
                                               L"Center right", L"Bottom left", L"Bottom center", L"Bottom right"});
    pulse = child(L"BUTTON", L"&Bass pulse", WS_TABSTOP | BS_AUTOCHECKBOX, pulse_id);
    for (UINT i = 0; i < sliders.size(); ++i) {
        auto& slider = sliders[i];
        slider.control = child(TRACKBAR_CLASSW, slider.label, WS_TABSTOP | TBS_NOTICKS, slider_id + i);
        SendMessageW(slider.control, TBM_SETRANGE, FALSE, MAKELPARAM(slider.low, slider.high));
        SendMessageW(slider.control, TBM_SETLINESIZE, 0, 1);
    }
    reset = child(L"BUTTON", L"Reset defaults", WS_TABSTOP, reset_id);
    scope = child(L"BUTTON", L"Save for wallpaper", WS_TABSTOP, scope_id);
    sync_visual({}, true);
}

void layout_visual() {
    const bool visible = page == visual_id;
    const bool look = visible && tab == look_id;
    const bool response = visible && tab == response_id;
    const bool geometry = visible && tab == geometry_id;
    const bool bass = visible && tab == bass_id;
    const int y = height - 292;
    const int column = (body + 22) / 2;
    const int w = column - 22;
    const int x2 = left + column;
    place(power, left + body - 202, 13, 202, 40, visible);
    place(preview, left, 64, body, y - 76, visible);
    const int segment = (body + 8) / 4;
    for (int i = 0; i < 4; ++i) place(tabs[i], left + i * segment, y, segment - 8, 34, visible);

    const auto combo = [&](HWND control, int x, int row, bool show) {
        place(control, x + 79, y + 47 + row * 47, w - 79, 293, show);
    };
    combo(style_combo, left, 0, look);
    combo(color_combo, x2, 0, look);
    combo(fps_combo, left, 2, response);
    combo(position_combo, left, 0, geometry);
    combo(bands_combo, x2, 0, geometry && visual.style == L"spectrum");
    place(first_color, left, y + 99, w, 35, look && (visual.color == L"custom" || visual.color == L"gradient"));
    place(second_color, x2, y + 99, w, 35, look && visual.color == L"gradient");
    place(pulse, left, y + 46, w, 38, bass);
    for (const auto& slider : sliders) {
        const bool valid = slider.member == &VisualSettings::spacing ? visual.style == L"spectrum"
                         : slider.member == &VisualSettings::thickness ? visual.style == L"waveform" : true;
        place(slider.control, slider.column ? x2 : left, y + 63 + 47 * slider.row, w, 24,
              visible && tab == slider.tab && valid);
    }
    place(reset, left + body - 297, y + 192, 126, 34, visible);
    place(scope, left + body - 163, y + 192, 163, 34, visible);
    EnableWindow(scope, current.id != 0 && !loading());
}

void sync_visual(const Response& response, bool force = false) {
    const bool changed = force || visual != response.visual || overridden != response.overridden ||
                         visual_error != response.visual_error;
    if (!changed) {
        if (colors != response.colors || audio.available != response.audio.available ||
            audio.silent != response.audio.silent) {
            colors = response.colors;
            audio = response.audio;
            if (page == visual_id) InvalidateRect(preview, nullptr, FALSE);
        }
        return;
    }
    visual = response.visual;
    overridden = response.overridden;
    visual_error = response.visual_error;
    colors = response.colors;
    audio = response.audio;
    if (!visual.enabled) fade = 0;
    check_if_changed(power, visual.enabled);
    check_if_changed(pulse, visual.bass_pulse);
    set_text(scope, overridden ? L"Use global settings" : L"Save for wallpaper");
    set_text(first_color, std::format(L"Primary   #{:06X}", visual.primary));
    set_text(second_color, std::format(L"Secondary   #{:06X}", visual.secondary));
    select_if_changed(style_combo, visual.style == L"waveform" ? 1 : 0);
    select_if_changed(color_combo, visual.color == L"auto" ? 0 : visual.color == L"monochrome" ? 1 :
                                  visual.color == L"custom" ? 2 : 3);
    select_if_changed(fps_combo, visual.fps == 15 ? 0 : visual.fps == 30 ? 1 : 2);
    select_if_changed(bands_combo, visual.bands == 32 ? 0 : visual.bands == 64 ? 1 : 2);
    select_if_changed(position_combo, std::ranges::find(positions, visual.position) - positions);
    for (const auto& slider : sliders) {
        const auto value = visual.*slider.member;
        if (SendMessageW(slider.control, TBM_GETPOS, 0, 0) != value)
            SendMessageW(slider.control, TBM_SETPOS, TRUE, value);
    }
    if (page == visual_id) {
        layout_visual();
        InvalidateRect(window, nullptr, FALSE);
        InvalidateRect(preview, nullptr, FALSE);
    }
}

void visual_command(std::wstring option, std::wstring value = {}) {
    Request request;
    request.command = Command::visualizer;
    request.option = std::move(option);
    request.value = std::move(value);
    issue(request);
}

void choose_color(bool first) {
    CHOOSECOLORW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = window;
    dialog.Flags = CC_FULLOPEN | CC_RGBINIT;
    dialog.lpCustColors = choices.data();
    dialog.rgbResult = skyline::color(first ? visual.primary : visual.secondary);
    if (!ChooseColorW(&dialog)) return;
    const auto value = static_cast<unsigned>(skyline::color(dialog.rgbResult));
    if (visual.color == L"gradient")
        visual_command(L"gradient", std::format(L"#{:06X} #{:06X}", first ? value : visual.primary,
                                               first ? visual.secondary : value));
    else visual_command(L"color", std::format(L"#{:06X}", value));
}

void visual_action(UINT id, UINT notification) {
    if (id >= look_id && id <= bass_id) {
        tab = id;
        layout_visual();
        InvalidateRect(window, nullptr, FALSE);
        for (auto control : tabs) InvalidateRect(control, nullptr, FALSE);
        return;
    }
    if (id >= style_id && id <= position_id) {
        const auto control = GetDlgItem(window, id);
        InvalidateRect(control, nullptr, FALSE);
        if (notification != CBN_SELCHANGE) return;
        const auto n = SendMessageW(control, CB_GETCURSEL, 0, 0);
        if (n < 0) return;
        if (id == style_id) visual_command(L"style", n ? L"waveform" : L"spectrum");
        else if (id == fps_id) visual_command(L"fps", std::to_wstring(15 << n));
        else if (id == bands_id) visual_command(L"bands", std::to_wstring(32 << n));
        else if (id == position_id && n < static_cast<LRESULT>(std::size(positions))) visual_command(L"position", positions[n]);
        else if (n == 3) visual_command(L"gradient", std::format(L"#{:06X} #{:06X}", visual.primary, visual.secondary));
        else if (n == 2) visual_command(L"color", std::format(L"#{:06X}", visual.primary));
        else visual_command(L"color", n ? L"monochrome" : L"auto");
        return;
    }
    switch (id) {
    case visual_power_id: visual_command(visual.enabled ? L"off" : L"on"); break;
    case reset_id: visual_command(L"reset"); break;
    case pulse_id: visual_command(L"bass-pulse", visual.bass_pulse ? L"off" : L"on"); break;
    case scope_id: visual_command(overridden ? L"global" : L"save"); break;
    case first_color_id: choose_color(true); break;
    case second_color_id: choose_color(false); break;
    }
}

void paint_visual(COLORREF ink, COLORREF dim) {
    const float x = static_cast<float>(left);
    const float y = static_cast<float>(height - 292);
    const float w = static_cast<float>((body + 22) / 2 - 22);
    const float x2 = x + w + 22;
    if (tab == look_id) {
        canvas.label(L"Style", rect(x, y + 47, 75, 36), 14, ink);
        canvas.label(L"Colors", rect(x2, y + 47, 75, 36), 14, ink);
        if (visual.color == L"auto" || visual.color == L"monochrome") {
            canvas.label(visual.color == L"auto" ? L"Wallpaper palette" : L"Neutral palette",
                         rect(x, y + 99, w, 35), 14, ink);
            for (int i = 0; i < 5; ++i) {
                auto swatch = rect(x2 + i * 40.f, y + 103, 30, 26);
                canvas.box(swatch, skyline::color(colors[i]), 7);
                canvas.outline(swatch, high_contrast ? ink : border, 7);
            }
        }
        canvas.label(L"Reacts to Windows playback on your default device. No audio is saved.",
                     rect(x, y + 143, w * 2 + 22, 32), 14, dim);
    } else if (tab == geometry_id) {
        canvas.label(L"Position", rect(x, y + 47, 75, 36), 14, ink);
        if (visual.style == L"spectrum") canvas.label(L"Bands", rect(x2, y + 47, 75, 36), 14, ink);
    } else if (tab == response_id) {
        canvas.label(L"Frame rate", rect(x, y + 141, 75, 36), 14, ink);
        canvas.label(L"30 FPS balances motion and power.", rect(x2, y + 141, w, 36), 13, dim);
    } else if (tab == bass_id) {
        canvas.label(L"Adds a soft glow on low beats.", rect(x2, y + 47, w, 36), 14, dim);
    }
    for (const auto& slider : sliders) {
        if (slider.tab != tab || !(GetWindowLongW(slider.control, GWL_STYLE) & WS_VISIBLE)) continue;
        const float sx = slider.column ? x2 : x;
        const float sy = y + 44 + 47.f * slider.row;
        canvas.label(slider.label, rect(sx, sy, w - 60, 20), 13, ink);
        const auto suffix = slider.member == &VisualSettings::thickness ? L" px" : L"%";
        canvas.label(std::to_wstring(visual.*slider.member) + suffix, rect(sx + w - 60, sy, 60, 20), 13,
                     dim, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    canvas.label(overridden ? L"Editing this wallpaper" : L"Editing global settings",
                 rect(x, y + 192, static_cast<float>(body - 305), 34), 14, dim);
}

void paint_preview(const DRAWITEMSTRUCT& item) {
    if (!canvas.begin(item.hDC, item.rcItem, dpi)) return;
    const float w = static_cast<float>(item.rcItem.right - item.rcItem.left) * 96.f / dpi;
    const float h = static_cast<float>(item.rcItem.bottom - item.rcItem.top) * 96.f / dpi;
    auto area = rect(0, 0, w, h);
    canvas.box(area, high_contrast ? GetSysColor(COLOR_WINDOW) : background);
    if (!canvas.photo(current.thumbnail, area, 12))
        canvas.box(area, high_contrast ? GetSysColor(COLOR_WINDOW) : panel, 12);
    if (visual.enabled && status.playback == Playback::playing && fade > 0) {
        try {
            draw_visualizer(canvas.target(), area, visual, audio, fade, colors);
        } catch (const std::exception& e) {
            visual_error = wide(e.what());
        }
    }
    const auto info = !visual.enabled ? L"Visualizer off" :
                      status.playback != Playback::playing ? L"Play a wallpaper to preview" :
                      !audio.available ? L"Waiting for audio device" :
                      audio.silent ? L"Listening for audio" : L"Live preview";
    const float size = 23.f + 7.f * static_cast<float>(wcslen(info));
    canvas.box(rect(12, 12, size, 27), high_contrast ? GetSysColor(COLOR_WINDOW) : background, 8, .9f);
    canvas.label(info, rect(20, 12, size - 15, 27), 13, high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : text_color);
    if (!canvas.end()) InvalidateRect(preview, nullptr, FALSE);
}

void preview_frame(const AudioFrame& frame, float alpha, const Palette& palette) noexcept {
    if (page != visual_id || !IsWindowVisible(window) || IsIconic(window)) return;
    try {
        const bool changed = frame.available != audio.available || frame.silent != audio.silent ||
                             fade != alpha || colors != palette;
        fade = alpha;
        audio = frame;
        colors = palette;
        if (alpha || changed) InvalidateRect(preview, nullptr, FALSE);
    } catch (...) {
        fade = 0;
    }
}

LRESULT paint_slider(const NMCUSTOMDRAW& item) {
    if (item.dwDrawStage == CDDS_PREPAINT) {
        FillRect(item.hdc, &item.rc, background_brush);
        if (GetFocus() == item.hdr.hwndFrom) focus_outline(item.hdc, item.rc, px(1));
        return CDRF_NOTIFYITEMDRAW;
    }
    if (item.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    if (item.dwItemSpec == TBCD_CHANNEL) {
        RECT thumb{};
        SendMessageW(item.hdr.hwndFrom, TBM_GETTHUMBRECT, 0, reinterpret_cast<LPARAM>(&thumb));
        const auto middle = (thumb.bottom + thumb.top) / 2;
        const auto end = (thumb.left + thumb.right) / 2;
        rounded_box(item.hdc, {item.rc.left, middle - px(2), item.rc.right, middle + px(2)}, border, border, px(4));
        rounded_box(item.hdc, {item.rc.left, middle - px(2), end, middle + px(2)}, blue, blue, px(4));
    } else if (item.dwItemSpec == TBCD_THUMB) {
        auto middle = (item.rc.bottom + item.rc.top) / 2;
        auto center = (item.rc.left + item.rc.right) / 2;
        rounded_box(item.hdc, {center - px(7), middle - px(7), center + px(7), middle + px(7)},
                    text_color, blue, px(14));
    }
    return CDRF_SKIPDEFAULT;
}
