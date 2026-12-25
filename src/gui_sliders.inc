// Shared by Effects and Visualizer. Keep the native trackbar for focus, range
// and accessibility, but draw the entire control in one Direct2D pass.
skyline::Canvas slider_canvas;
HWND slider_hot{}, dragging{}, editing{}, value_edit{}, help_window{};
double drag_position{};
int drag_x{}, drag_start{}, pending_position{};
bool pending_drag{};
bool showing_hint{};
static constexpr UINT_PTR drag_timer = 904;

void update_hint() {
    if (!error_label) return;
    const std::wstring error = !action_error.empty() ? action_error : !status.last_error.empty() ? status.last_error :
                               !policy_error.empty() ? policy_error :
                               page == prism_id && !prism_error.empty() ? prism_error :
                               !visual_error.empty() ? visual_error : library_error;
    showing_hint = error.empty() && ((page == prism_id && prism_tab != prism_presets_id) ||
                                    (page == visual_id && tab != look_id));
    if (!showing_hint) set_text(error_label,error);
    else if (editing) set_text(error_label, L"Enter " + slider_value(editing,low_of(editing),false) +
        L" to " + slider_value(editing,high_of(editing),false) + L"    ·    Enter to apply    ·    Esc to cancel");
    else if (page == prism_id && !prism.enabled)
        set_text(error_label, L"Turn on GPU effects to see changes.    ·    Click a number to type.");
    else if (page == prism_id && prism_tab == prism_weather_id && !prism.particles)
        set_text(error_label, L"Turn on Particles in Overview to see rain, snow and other effects.");
    else if (page == prism_id && prism_tab == prism_depth_tab_id && is_photo(status.clip) && !prism.depth)
        set_text(error_label, L"Turn on 3D depth and choose a moving camera to see the effect.");
    else if (page == visual_id && !visual.enabled)
        set_text(error_label, L"Turn on Music visualizer and play some audio to see changes.");
    else set_text(error_label, body < 600 ? L"Click a number to type   ·   Shift + drag for finer steps" :
        L"Hover for help    ·    Click a number to type    ·    Shift + drag for fine control    ·    Arrow keys step by one");
}

static int position_of(HWND h) { return static_cast<int>(SendMessageW(h, TBM_GETPOS, 0, 0)); }
static int low_of(HWND h) { return static_cast<int>(SendMessageW(h, TBM_GETRANGEMIN, 0, 0)); }
static int high_of(HWND h) { return static_cast<int>(SendMessageW(h, TBM_GETRANGEMAX, 0, 0)); }

const PrismDetail* detail_of(HWND h) const {
    const UINT id = GetDlgCtrlID(h);
    return id >= prism_detail_id && id < prism_detail_id + prism_details.size()
        ? &prism_details[id - prism_detail_id] : nullptr;
}

std::wstring slider_value(HWND h, int v, bool units) const {
    if (auto d = detail_of(h)) return d->value(v);
    if (!units) return std::to_wstring(v);
    if (h == prism_brightness) return std::format(L"{:+}", v);
    const UINT id = GetDlgCtrlID(h);
    const bool pixels = id >= slider_id && id < slider_id + sliders.size() &&
        sliders[id - slider_id].member == &VisualSettings::thickness;
    return std::to_wstring(v) + (pixels ? L" px" : L"%");
}

bool draw_slider(HWND h, HDC dc) {
    RECT r{};
    GetClientRect(h, &r);
    const int low = low_of(h), high = high_of(h);
    if (high <= low || !slider_canvas.begin(dc, r, dpi)) return false;
    const float w = r.right * 96.f / dpi, track_height = r.bottom * 96.f / dpi;
    const bool active = h == dragging || h == slider_hot || h == editing || GetFocus() == h;
    const int value = h == dragging ? pending_position : position_of(h);
    const float x = 10 + (w - 20) * (value - low) / (high - low);
    const float y = track_height - 11;
    const auto bg = high_contrast ? GetSysColor(COLOR_WINDOW) : background;
    const auto ink = high_contrast ? GetSysColor(COLOR_WINDOWTEXT) : text_color;
    const auto accent = high_contrast ? GetSysColor(COLOR_HIGHLIGHT) : active ? blue_hover : blue;
    const auto rail_color = high_contrast ? ink : RGB(55,64,79);
    auto& c = slider_canvas;
    c.box(rect(0, 0, w, track_height), bg);
    wchar_t name[80]{};
    GetWindowTextW(h, name, 80);
    c.label(name, rect(3, 0, w - 64, 21), 13, ink, true);
    c.box(rect(w-58, 1, 56, 19), high_contrast ? bg : active ? RGB(38,64,103) : RGB(29,40,59), 6);
    if (high_contrast) c.outline(rect(w-58, 1, 56, 19), ink, 5);
    c.label(slider_value(h,value,true), rect(w-58, 0, 56, 21), 13,
            high_contrast ? ink : RGB(165,204,255), true, DWRITE_TEXT_ALIGNMENT_CENTER);
    c.box(rect(10, y-2, w-20, 4), rail_color, 2);
    const float origin = low < 0 ? 10 + (w-20)*(-low)/(high-low) : 10;
    if (origin != x) c.box(rect(std::min(x,origin), y-2, std::abs(x-origin), 4), accent, 2);
    if (low < 0) c.box(rect(origin-1, y-4, 2, 8), high_contrast ? ink : secondary_text, 1);
    if (active) c.box(rect(x-10, y-10, 20, 20), accent, 10, .22f);
    c.box(rect(x-7, y-7, 14, 14), accent, 7);
    c.box(rect(x-4, y-4, 8, 8), high_contrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : text_color, 4);
    if (GetFocus() == h) c.outline(rect(1, 1, w-2, track_height-2), high_contrast ? ink : focus_color, 6);
    return c.end();
}

void set_slider(HWND h, int value) {
    value = std::clamp(value, low_of(h), high_of(h));
    if (position_of(h) == value) return;
    SendMessageW(h, TBM_SETPOS, FALSE, value);
    SendMessageW(window, WM_HSCROLL, TB_THUMBPOSITION, reinterpret_cast<LPARAM>(h));
    InvalidateRect(h, nullptr, FALSE);
}

void flush_drag() {
    if (!dragging) return;
    KillTimer(dragging, drag_timer);
    if (std::exchange(pending_drag, false)) set_slider(dragging, pending_position);
}

void move_slider(HWND h, int x, bool fine, bool first) {
    RECT r{};
    GetClientRect(h, &r);
    const int pad = px(10), span = std::max(1, int(r.right) - 2 * pad);
    const int low = low_of(h), high = high_of(h);
    const double step = double(high - low) / span;
    if (first) {
        drag_start = position_of(h);
        const double center = pad + (drag_start - low) / step;
        drag_position = fine || std::abs(center - x) <= px(9) ? drag_start :
            low + (x - pad) * step;
    } else {
        drag_position += (x - drag_x) * (fine ? std::min(0.25, step / 5) : step);
    }
    drag_x = x;
    drag_position = std::clamp(drag_position, double(low), double(high));
    pending_position = static_cast<int>(std::lround(drag_position));
    InvalidateRect(h, nullptr, FALSE);
    // Paint at pointer speed, coalesce costly controller and SQLite updates.
    if (!pending_drag && position_of(h) != pending_position) {
        pending_drag = true;
        if (first || !SetTimer(h, drag_timer, 25, nullptr)) flush_drag();
    }
}

void finish_number(bool commit, bool focus) {
    const auto h = editing;
    if (!h) return;
    int value = position_of(h);
    if (commit) {
        wchar_t input[32]{};
        GetWindowTextW(value_edit, input, 32);
        for (auto& ch : input) if (ch == L',') ch = L'.';
        wchar_t* end{};
        auto d = detail_of(h);
        const bool decimal = d && std::holds_alternative<double PrismSettings::*>(d->member);
        const double v = std::wcstod(input, &end) * (decimal ? 10 : 1);
        if (end == input || *end || !std::isfinite(v) || v < low_of(h) || v > high_of(h) ||
            std::abs(v - std::round(v)) > .00001) {
            if (focus) {
                MessageBeep(MB_ICONWARNING);
                SendMessageW(value_edit, EM_SETSEL, 0, -1);
                return;
            }
        } else value = static_cast<int>(std::lround(v));
    }
    editing = nullptr;
    update_hint();
    ShowWindow(value_edit, SW_HIDE);
    if (focus) SetFocus(h);
    set_slider(h, value);
    InvalidateRect(h, nullptr, FALSE);
}

static LRESULT CALLBACK number_proc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    auto& ui = *reinterpret_cast<Impl*>(data);
    if (msg == WM_GETDLGCODE && (w == VK_RETURN || w == VK_ESCAPE)) return DLGC_WANTMESSAGE;
    if (msg == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) {
        ui.finish_number(w == VK_RETURN, true);
        return 0;
    }
    if (msg == WM_CHAR && (w == VK_RETURN || w == VK_ESCAPE)) return 0;
    if (msg == WM_KILLFOCUS) ui.finish_number(true, false);
    return DefSubclassProc(h,msg,w,l);
}

void edit_number(HWND h) {
    RECT r{};
    GetWindowRect(h,&r);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&r), 2);
    editing = h;
    update_hint();
    SetWindowTextW(value_edit, slider_value(h, position_of(h), false).c_str());
    SetWindowPos(value_edit, HWND_TOP, r.right-px(60), r.top, px(60), px(23), SWP_SHOWWINDOW);
    SetFocus(value_edit);
    SendMessageW(value_edit, EM_SETSEL, 0, -1);
}

static LRESULT CALLBACK slider_proc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR data) {
    auto& ui = *reinterpret_cast<Impl*>(data);
    switch (msg) {
    case WM_SETCURSOR: {
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(h,&p);
        RECT r{}; GetClientRect(h,&r);
        SetCursor(LoadCursorW(nullptr, p.y >= ui.px(22) ? IDC_HAND :
            p.x >= r.right - ui.px(61) ? IDC_IBEAM : IDC_ARROW));
        return TRUE;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: case WM_PRINT: {
        PAINTSTRUCT ps{};
        HDC dc = msg == WM_PAINT ? BeginPaint(h,&ps) : reinterpret_cast<HDC>(w);
        if (dc && !ui.draw_slider(h,dc)) DefSubclassProc(h,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(dc),PRF_CLIENT);
        if (msg == WM_PAINT) EndPaint(h,&ps);
        return 0;
    }
    case WM_GETDLGCODE:
        if (w == VK_RETURN || w == VK_F2 || (w == VK_ESCAPE && h == ui.dragging)) return DLGC_WANTMESSAGE;
        return DLGC_WANTARROWS;
    case WM_KEYDOWN: {
        const int v = position_of(h);
        switch (w) {
        case VK_F2: case VK_RETURN: ui.edit_number(h); return 0;
        case VK_LEFT: case VK_DOWN: ui.set_slider(h,v-1); return 0;
        case VK_RIGHT: case VK_UP: ui.set_slider(h,v+1); return 0;
        case VK_HOME: ui.set_slider(h,low_of(h)); return 0;
        case VK_END: ui.set_slider(h,high_of(h)); return 0;
        case VK_PRIOR: ui.set_slider(h,v+10); return 0;
        case VK_NEXT: ui.set_slider(h,v-10); return 0;
        case VK_ESCAPE:
            if (h == ui.dragging) { ui.pending_position = ui.drag_start; ui.pending_drag = true; ReleaseCapture(); }
            return 0;
        }
        break;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        SetFocus(h);
        RECT r{}; GetClientRect(h,&r);
        if (GET_Y_LPARAM(l) < ui.px(22)) {
            if (GET_X_LPARAM(l) >= r.right-ui.px(61)) ui.edit_number(h);
            return 0;
        }
        SetCapture(h);
        SendMessageW(ui.help_window,TTM_POP,0,0);
        ui.prism_last_edit.clear();
        ui.dragging = h;
        ui.move_slider(h,GET_X_LPARAM(l),w & MK_SHIFT,true);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (h == ui.dragging) ui.move_slider(h,GET_X_LPARAM(l),w & MK_SHIFT,false);
        else if (ui.slider_hot != h) {
            ui.slider_hot = h;
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,h,0};
            TrackMouseEvent(&track);
            InvalidateRect(h,nullptr,FALSE);
        }
        return 0;
    case WM_MOUSELEAVE:
        if (ui.slider_hot == h) ui.slider_hot = nullptr;
        InvalidateRect(h,nullptr,FALSE);
        return 0;
    case WM_LBUTTONUP:
        if (ui.dragging == h) {
            ui.move_slider(h,GET_X_LPARAM(l),w & MK_SHIFT,false);
            ReleaseCapture();
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (ui.dragging == h) {
            ui.flush_drag();
            ui.dragging = nullptr;
            InvalidateRect(h,nullptr,FALSE);
        }
        return 0;
    case WM_TIMER: if (w == drag_timer) { ui.flush_drag(); return 0; } break;
    case WM_SETFOCUS: case WM_KILLFOCUS: case TBM_SETPOS: {
        const auto result = DefSubclassProc(h,msg,msg == TBM_SETPOS ? FALSE : w,l);
        InvalidateRect(h,nullptr,FALSE);
        return result;
    }
    case WM_MOUSEWHEEL: return 0;
    case WM_CANCELMODE:
        if (h == ui.dragging) ReleaseCapture();
        break;
    }
    return DefSubclassProc(h,msg,w,l);
}

void add_help(HWND h, const wchar_t* text) {
    TOOLINFOW tool{sizeof(tool)};
    tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tool.hwnd = window;
    tool.uId = reinterpret_cast<UINT_PTR>(h);
    tool.lpszText = const_cast<wchar_t*>(text);
    SendMessageW(help_window, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
}

void initialize_sliders() {
    value_edit = child(L"EDIT", L"", ES_CENTER | ES_AUTOHSCROLL | WS_BORDER | WS_CLIPSIBLINGS);
    SendMessageW(value_edit, EM_SETLIMITTEXT, 12, 0);
    check_win(SetWindowSubclass(value_edit,number_proc,1,reinterpret_cast<DWORD_PTR>(this)), "Create value editor");
    help_window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0,0,0,0,window,nullptr,instance,nullptr);
    check_win(help_window != nullptr, "Create setting tips");
    SendMessageW(help_window, TTM_SETMAXTIPWIDTH, 0, px(330));
    SendMessageW(help_window, TTM_SETDELAYTIME, TTDT_INITIAL, 550);
    SendMessageW(help_window, TTM_SETDELAYTIME, TTDT_AUTOPOP, 12000);
    auto slider = [&](HWND h, const wchar_t* tip) {
        SetWindowLongPtrW(h, GWL_STYLE, GetWindowLongPtrW(h,GWL_STYLE) | WS_CLIPSIBLINGS);
        check_win(SetWindowSubclass(h,slider_proc,1,reinterpret_cast<DWORD_PTR>(this)), "Configure slider");
        add_help(h,tip);
    };
    slider(prism_brightness,L"Lighten or darken the whole wallpaper. Zero keeps its original brightness.\nClick the number to type a value. Hold Shift while dragging for fine control.");
    slider(prism_strength,L"Choose how far the foreground moves relative to the background. Start around 20% for natural motion.");
    static constexpr const wchar_t* tips[] = {
        L"Increase the difference between light and dark areas. Lower it for a softer image.",
        L"Make colors more vivid or turn them down for a muted look.",
        L"Move left for cooler blues or right for warmer golden tones.",
        L"Adjust how much light reaches the image. +1 EV doubles the light and −1 EV halves it.",
        L"Adjust the middle shades without changing pure black or white. Start at 1.0.",
        L"Darken the corners to draw attention to the center.",
        L"Add more particles to the scene, up to the particle limit.",
        L"Change how quickly the particles travel.",
        L"Make individual particles smaller or larger.",
        L"Lower this to make the particles more transparent.",
        L"Blow particles left or right. Zero means no sideways wind.",
        L"Add irregular movement, like gusts of wind.",
        L"Add a halo around each particle.",
        L"Cap how many particles can appear at once. Lower this to reduce GPU work.",
        L"Make the glow around bright areas stronger or softer.",
        L"Choose which areas glow. Raise this to keep the glow on only the brightest spots.",
        L"Control how far the glow spreads from bright areas.",
        L"Smooth the transition into glow. Raise it if the glow starts too abruptly.",
        L"Add a layer of mist over the scene.",
        L"Add soft beams of light to the wallpaper.",
        L"Blur distant areas using the depth map. Zero keeps everything sharp."
    };
    static_assert(std::size(tips) == std::tuple_size_v<decltype(prism_details)>);
    for (size_t i=0; i<prism_details.size(); ++i) slider(prism_details[i].control,tips[i]);
    static constexpr const wchar_t* audio_tips[] = {
        L"Raise this if the visualizer barely moves during quiet music.",
        L"Higher values soften sudden changes. Lower values follow beats more closely.",
        L"Lower this to see more of the wallpaper through the visualizer.",
        L"Add a soft halo around the bars or waveform.",
        L"Set how much of the screen the visualizer spans.",
        L"Set the maximum height of the bars or waveform.",
        L"Change the gap between spectrum bars.",
        L"Change the width of the waveform line in pixels.",
        L"Set how bright the bass glow gets on a beat.",
        L"Set how long the glow lingers after each bass beat."
    };
    static_assert(std::size(audio_tips) == std::tuple_size_v<decltype(sliders)>);
    for (size_t i=0; i<sliders.size(); ++i) slider(sliders[i].control,audio_tips[i]);
    add_help(choose,L"Apply a photo or video now. To import several at once, open Library.");
    add_help(edit_effects,L"Adjust lighting, color, particles and motion for your wallpaper.");
    add_help(scenes,L"Browse wallpapers included with TurboWallpaper.");
    add_help(apply,L"Use this display and fit for this wallpaper and the next one you choose.");
    add_help(prism_power,L"Turn all wallpaper effects on or off without losing your settings.");
    add_help(prism_bloom,L"Give bright objects a soft glow. Adjust it in Lighting.");
    add_help(prism_lut,L"Load a .cube color preset to change the colors of your wallpaper.");
    add_help(prism_particles,L"Add moving details like rain, snow or flower petals.");
    add_help(prism_depth,L"Use a depth map to move near objects more than distant ones. Open 3D Depth to get started.");
    add_help(prism_camera,L"Choose how a photo moves. Mouse parallax follows your pointer. Cinematic drift moves by itself.");
    add_help(prism_invert,L"Swap near and far if the background moves more than the foreground.");
    add_help(prism_import,L"Choose a grayscale PNG that matches your photo. Lighter areas are closer.");
    add_help(prism_generate,L"Generate a depth map from a photo on this PC. First-time setup downloads the optional AI engine.");
    add_help(prism_reactive,L"Let sounds from your Windows output influence the effects. No microphone is used.");
    add_help(prism_save,L"Keep these effects for this wallpaper only.");
    add_help(prism_global,L"Remove this wallpaper’s custom settings and use your shared settings.");
    add_help(prism_rate,L"Choose how often effects update. Try 30 FPS for a balance of smoothness and power use.");
    add_help(prism_reset,L"Reset the look of your wallpaper while keeping your depth map and effect switches.");
    add_help(prism_clear_cache,L"Free disk space by removing generated depth maps. You can generate them again later.");
    add_help(prism_uninstall,L"Remove the AI model and its tools. Your existing depth maps will keep working.");
    add_help(color_combo,L"Auto picks colors from the wallpaper. Choose Custom or Gradient to pick your own.");
    add_help(bands_combo,L"More bands show more detail in the music. Fewer bands make wider bars.");
    add_help(fps_combo,L"How often the visualizer moves. Choose 15 FPS to save power or 60 FPS for smoother motion.");
    add_help(style_combo,L"Spectrum shows low to high sounds as bars. Waveform draws the sound as a moving line.");
    add_help(palette_refresh,L"Sample the wallpaper again to pick a new set of matching colors.");
    add_help(pulse,L"Add a pulse of light that follows low notes and kick drums.");
    add_help(power,L"Show music from your default Windows audio output. Audio stays on this PC.");
    add_help(fit_select,L"Fill covers the screen and may crop edges. Fit shows the whole image and may leave borders.");
    add_help(fullscreen,L"Keep playing behind fullscreen or maximized apps, even when the taskbar is visible.");
    add_help(startup,L"Start TurboWallpaper automatically when you sign in to Windows.");
}
