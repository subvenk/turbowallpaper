// Settings tabs for General, OLED care, Performance and Diagnostics. Controls
// stay native for keyboard and accessibility; the custom paint only supplies
// the dark TurboWallpaper surface. Every mutation goes through Command::policy.
enum : UINT {
    settings_tab_general_id = 720, settings_tab_care_id, settings_tab_perf_id, settings_tab_diag_id,
    settings_care_master_id = 730, settings_care_status_id, settings_care_scope_id,
    settings_care_dim_label_id, settings_care_dim_combo_id, settings_care_amount_label_id,
    settings_care_dim_slider_id, settings_care_dim_edit_id, settings_care_preview_id,
    settings_care_black_label_id, settings_care_black_combo_id, settings_care_shift_id,
    settings_care_fit_id, settings_care_reset_id,
    settings_profile_original_id = 750, settings_profile_balanced_id, settings_profile_eco_id,
    settings_profile_desc_id, settings_profile_battery_id, settings_profile_summary_id,
    settings_profile_caps_id, settings_profile_note_id, settings_profile_reset_id,
    settings_diag_summary_id = 770, settings_diag_path_id, settings_diag_resources_id,
    settings_diag_audio_id, settings_diag_copy_id, settings_diag_toggle_id,
    settings_diag_recent_id, settings_diag_history_id, settings_diag_feedback_id, settings_policy_reset_id
};
static constexpr UINT_PTR settings_slider_timer = 908;
static constexpr UINT_PTR settings_feedback_timer = 910;

inline static constexpr std::array<unsigned, 9> settings_dim_minutes{0, 1, 2, 5, 10, 15, 30, 60, 120};
inline static constexpr std::array<unsigned, 9> settings_black_minutes{0, 2, 5, 10, 15, 30, 60, 120, 240};

int settings_tab{};
std::array<HWND, 4> settings_tabs{};
HWND care_master{}, care_status{}, care_scope{}, care_dim_label{}, care_dim_combo{}, care_amount_label{};
HWND care_dim_slider{}, care_dim_edit{}, care_preview{}, care_black_label{}, care_black_combo{};
HWND care_shift{}, care_fit{}, care_reset{};
HWND profile_original{}, profile_balanced{}, profile_eco{}, profile_desc{}, profile_battery{};
HWND profile_summary{}, profile_caps{}, profile_note{}, profile_reset{}, policy_reset{};
HWND diag_summary{}, diag_path{}, diag_resources{}, diag_audio{}, diag_copy{}, diag_toggle{};
HWND diag_recent{}, diag_history{}, diag_feedback{};
std::vector<HWND> settings_panel_controls;
bool diag_history_open{};
bool diag_feedback_error{};
bool diagnostics_timer_running{};
bool care_dim_pending{};
ProfileStatus profile;
CareStatus care;
DiagnosticsData diagnostics;

bool settings_panel_control(HWND control) const {
    return std::ranges::find(settings_panel_controls, control) != settings_panel_controls.end() ||
           control == fullscreen || control == startup || control == palette_refresh;
}

bool diagnostics_page() const {
    return page == settings_id && settings_tab == 3;
}

std::wstring care_phase_text(CarePhase phase) const {
    switch (phase) {
    case CarePhase::off: return L"Off";
    case CarePhase::active: return L"Active";
    case CarePhase::dimmed: return L"Dimmed";
    case CarePhase::black: return L"Blacked out";
    }
    return L"Off";
}

std::wstring care_minutes_label(unsigned minutes, bool black) const {
    if (!minutes) return L"Off";
    if (minutes == 60) return L"1 hour";
    if (minutes == 120) return L"2 hours";
    if (black && minutes == 240) return L"4 hours";
    return std::to_wstring(minutes) + (minutes == 1 ? L" minute" : L" minutes");
}

void add_care_minute_option(HWND combo, unsigned minutes, bool black) {
    const auto label = care_minutes_label(minutes, black);
    const auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    if (index != CB_ERR)
        SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(index), static_cast<LPARAM>(minutes));
}

void select_care_minutes(HWND combo, unsigned minutes, bool black, size_t fixed_count) {
    LRESULT match = CB_ERR;
    const auto count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (LRESULT i = 0; i < count; ++i) {
        if (SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(i), 0) == static_cast<LRESULT>(minutes)) {
            match = i;
            break;
        }
    }
    if (match == CB_ERR) {
        add_care_minute_option(combo, minutes, black);
        if (SendMessageW(combo, CB_GETCOUNT, 0, 0) > count) match = count;
    }
    if (match != CB_ERR) select_if_changed(combo, static_cast<WPARAM>(match));
    // Keep the fixed presets plus at most the current CLI-set value. Leave an
    // open dropdown untouched until it closes so its items do not move.
    if (SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0)) return;
    for (LRESULT i = SendMessageW(combo, CB_GETCOUNT, 0, 0) - 1; i >= static_cast<LRESULT>(fixed_count); --i) {
        if (i == match) continue;
        SendMessageW(combo, CB_DELETESTRING, static_cast<WPARAM>(i), 0);
        if (i < match) --match;
    }
    if (match != CB_ERR) select_if_changed(combo, static_cast<WPARAM>(match));
}

bool care_edit_value(unsigned& value) const {
    if (GetWindowTextLengthW(care_dim_edit) > 3) return false;
    wchar_t text[8]{};
    GetWindowTextW(care_dim_edit, text, static_cast<int>(std::size(text)));
    if (!text[0]) return false;
    unsigned parsed{};
    for (const wchar_t* digit = text; *digit; ++digit) {
        if (*digit < L'0' || *digit > L'9') return false;
        parsed = parsed * 10 + static_cast<unsigned>(*digit - L'0');
    }
    if (parsed < 10 || parsed > 80) return false;
    value = parsed;
    return true;
}

void commit_care_edit(bool enter) {
    if (!care_dim_edit) return;
    unsigned value{};
    if (!care_edit_value(value)) {
        if (enter) {
            MessageBeep(MB_ICONWARNING);
            SendMessageW(care_dim_edit, EM_SETSEL, 0, -1);
            return;
        }
        set_text(care_dim_edit, std::to_wstring(care.dim_percent));
        return;
    }
    if (value != care.dim_percent || !care.available)
        policy_command(L"oled.dim-amount", std::to_wstring(value));
    // Show the controller's value, including after a rejected policy write.
    set_text(care_dim_edit, std::to_wstring(care.dim_percent));
    if (enter) SendMessageW(care_dim_edit, EM_SETSEL, 0, -1);
}

static LRESULT CALLBACK care_edit_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam,
                                       UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<Impl*>(data);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(edit, care_edit_proc, id);
    if (message == WM_GETDLGCODE) {
        UINT key = static_cast<UINT>(wparam);
        if (lparam) {
            const auto* incoming = reinterpret_cast<const MSG*>(lparam);
            if (incoming->message == WM_KEYDOWN || incoming->message == WM_KEYUP || incoming->message == WM_CHAR)
                key = static_cast<UINT>(incoming->wParam);
        }
        if (key == VK_RETURN || key == VK_ESCAPE) return DLGC_WANTMESSAGE;
    }
    if (message == WM_KEYDOWN && wparam == VK_RETURN) {
        self.commit_care_edit(true);
        return 0;
    }
    if (message == WM_KEYDOWN && wparam == VK_ESCAPE) {
        set_text(edit, std::to_wstring(self.care.dim_percent));
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return 0;
    }
    if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE)) return 0;
    return DefSubclassProc(edit, message, wparam, lparam);
}

std::wstring event_summary(const DiagnosticsData& data) const {
    std::wstring result;
    const auto count = std::min<size_t>(data.events.size(), 6);
    for (size_t i = 0; i < count; ++i) {
        const auto& event = data.events[data.events.size() - count + i];
        if (!result.empty()) result += L"   \u00b7   ";
        result += std::wstring(diagnostic_event_name(event.code));
        result += L" " + std::to_wstring(event.age_ms / 1000) + L" s ago";
    }
    return result.empty() ? L"No transitions recorded yet." : result;
}

void initialize_settings() {
    settings_tabs = {
        child(L"BUTTON", L"&General", WS_TABSTOP, settings_tab_general_id),
        child(L"BUTTON", L"&OLED care", WS_TABSTOP, settings_tab_care_id),
        child(L"BUTTON", L"&Performance", WS_TABSTOP, settings_tab_perf_id),
        child(L"BUTTON", L"&Diagnostics", WS_TABSTOP, settings_tab_diag_id),
    };
    settings_panel_controls.push_back(settings_tabs[0]);
    settings_panel_controls.push_back(settings_tabs[1]);
    settings_panel_controls.push_back(settings_tabs[2]);
    settings_panel_controls.push_back(settings_tabs[3]);

    care_master = child(L"BUTTON", L"Enable &OLED care", WS_TABSTOP | BS_AUTOCHECKBOX, settings_care_master_id);
    care_status = child(L"STATIC", L"Off", SS_NOPREFIX, settings_care_status_id);
    care_scope = child(L"STATIC", L"Dims or blacks out this wallpaper only. It never changes monitor settings, sleep or other apps.",
                       SS_NOPREFIX, settings_care_scope_id);
    care_dim_label = child(L"STATIC", L"Dim after", SS_NOPREFIX, settings_care_dim_label_id);
    care_dim_combo = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
                           settings_care_dim_combo_id);
    care_amount_label = child(L"STATIC", L"Dim amount", SS_NOPREFIX, settings_care_amount_label_id);
    care_dim_slider = child(L"msctls_trackbar32", L"", WS_TABSTOP | TBS_HORZ | TBS_NOTICKS, settings_care_dim_slider_id);
    care_dim_edit = child(L"EDIT", L"", WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL, settings_care_dim_edit_id);
    care_preview = child(L"BUTTON", L"&Preview dimming", WS_TABSTOP, settings_care_preview_id);
    care_black_label = child(L"STATIC", L"Black after", SS_NOPREFIX, settings_care_black_label_id);
    care_black_combo = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
                             settings_care_black_combo_id);
    care_shift = child(L"BUTTON", L"Pixel &shift to reduce burn-in", WS_TABSTOP | BS_AUTOCHECKBOX, settings_care_shift_id);
    care_fit = child(L"STATIC", L"Pixel shift needs Fill sizing. Fit keeps static edges visible, so shift stays off.",
                     SS_NOPREFIX, settings_care_fit_id);
    care_reset = child(L"BUTTON", L"&Reset OLED care", WS_TABSTOP, settings_care_reset_id);

    profile_original = child(L"BUTTON", L"&Original", WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON,
                             settings_profile_original_id);
    profile_balanced = child(L"BUTTON", L"&Balanced", WS_TABSTOP | BS_AUTORADIOBUTTON, settings_profile_balanced_id);
    profile_eco = child(L"BUTTON", L"&Eco", WS_TABSTOP | BS_AUTORADIOBUTTON, settings_profile_eco_id);
    profile_desc = child(L"STATIC", L"", SS_NOPREFIX, settings_profile_desc_id);
    profile_battery = child(L"BUTTON", L"Use Eco on &battery power", WS_TABSTOP | WS_GROUP | BS_AUTOCHECKBOX,
                            settings_profile_battery_id);
    profile_summary = child(L"STATIC", L"", SS_NOPREFIX, settings_profile_summary_id);
    profile_caps = child(L"STATIC", L"", SS_NOPREFIX, settings_profile_caps_id);
    profile_note = child(L"STATIC", L"Profiles are upper limits. They never raise a lower visualizer or particle setting.",
                         SS_NOPREFIX, settings_profile_note_id);
    profile_reset = child(L"BUTTON", L"Reset &performance", WS_TABSTOP, settings_profile_reset_id);
    policy_reset = child(L"BUTTON", L"Replace policy &file", WS_TABSTOP, settings_policy_reset_id);

    diag_summary = child(L"STATIC", L"", SS_NOPREFIX, settings_diag_summary_id);
    diag_path = child(L"STATIC", L"", SS_NOPREFIX, settings_diag_path_id);
    diag_resources = child(L"STATIC", L"", SS_NOPREFIX, settings_diag_resources_id);
    diag_audio = child(L"STATIC", L"", SS_NOPREFIX, settings_diag_audio_id);
    diag_copy = child(L"BUTTON", L"&Copy safe report", WS_TABSTOP, settings_diag_copy_id);
    diag_toggle = child(L"BUTTON", L"Show &history", WS_TABSTOP, settings_diag_toggle_id);
    diag_recent = child(L"STATIC", L"", SS_NOPREFIX, settings_diag_recent_id);
    diag_history = child(L"EDIT", L"", WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
                         settings_diag_history_id);
    diag_feedback = child(L"STATIC", L"", SS_NOPREFIX | SS_ENDELLIPSIS, settings_diag_feedback_id);

    for (auto minutes : settings_dim_minutes) add_care_minute_option(care_dim_combo, minutes, false);
    for (auto minutes : settings_black_minutes) add_care_minute_option(care_black_combo, minutes, true);
    if (!SetWindowSubclass(care_dim_combo, combo_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(care_black_combo, combo_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(care_dim_edit, care_edit_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        throw std::runtime_error("Style the OLED care controls.");
    }
    SendMessageW(care_dim_slider, TBM_SETRANGE, TRUE, MAKELPARAM(10, 80));
    SendMessageW(care_dim_slider, TBM_SETTICFREQ, 10, 0);
    SendMessageW(care_dim_edit, EM_SETLIMITTEXT, 3, 0);
    SendMessageW(care_dim_edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"40"));

    for (const HWND control : {care_master, care_status, care_scope, care_dim_label, care_dim_combo,
                               care_amount_label, care_dim_slider, care_dim_edit, care_preview, care_black_label,
                               care_black_combo, care_shift, care_fit, care_reset, profile_original, profile_balanced,
                               profile_eco, profile_desc, profile_battery, profile_summary, profile_caps,
                               profile_note, profile_reset, policy_reset, diag_summary, diag_path, diag_resources,
                               diag_audio, diag_copy, diag_toggle, diag_recent, diag_history, diag_feedback}) {
        settings_panel_controls.push_back(control);
    }
}

void update_diagnostics_timer() {
    const bool active = diagnostics_page() && IsWindowVisible(window) && !IsIconic(window);
    if (active && !diagnostics_timer_running) {
        SetTimer(window, settings_slider_timer + 1, 1000, nullptr);
        diagnostics_timer_running = true;
    } else if (!active && diagnostics_timer_running) {
        KillTimer(window, settings_slider_timer + 1);
        diagnostics_timer_running = false;
    }
}

void policy_command(const wchar_t* option, std::wstring value = {}) {
    Request request;
    request.command = Command::policy;
    request.option = option;
    request.value = std::move(value);
    issue(request);
}

void commit_care_amount() {
    if (!care_dim_slider) return;
    const auto value = std::clamp(static_cast<int>(SendMessageW(care_dim_slider, TBM_GETPOS, 0, 0)), 10, 80);
    if (static_cast<unsigned>(value) != care.dim_percent || !care.available)
        policy_command(L"oled.dim-amount", std::to_wstring(value));
}

void poll_diagnostics() {
    if (!diagnostics_page()) return;
    Request request;
    request.command = Command::diagnostics;
    request.option = L"status";
    issue(request);
}

void show_diag_feedback(const wchar_t* message, bool error) {
    if (!diag_feedback) return;
    diag_feedback_error = error;
    KillTimer(window, settings_feedback_timer);
    set_text(diag_feedback, message);
    InvalidateRect(diag_feedback, nullptr, TRUE);
    if (*message) SetTimer(window, settings_feedback_timer, 4000, nullptr);
}

void copy_safe_report() {
    if (!diagnostics.available) {
        show_diag_feedback(L"Diagnostics unavailable.", true);
        return;
    }
    const auto report = safe_report(diagnostics);
    bool copied{};
    if (OpenClipboard(window)) {
        if (EmptyClipboard()) {
            const auto bytes = (report.size() + 1) * sizeof(wchar_t);
            if (auto* memory = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                if (auto* target = static_cast<wchar_t*>(GlobalLock(memory))) {
                    std::copy(report.begin(), report.end(), target);
                    target[report.size()] = L'\0';
                    GlobalUnlock(memory);
                    if (SetClipboardData(CF_UNICODETEXT, memory)) copied = true;
                    else GlobalFree(memory);
                } else {
                    GlobalFree(memory);
                }
            }
        }
        CloseClipboard();
    }
    show_diag_feedback(copied ? L"Copied safe report." : L"Copy failed.", !copied);
}

void settings_action(UINT id, UINT notification) {
    if (id >= settings_tab_general_id && id <= settings_tab_diag_id) {
        if (notification != BN_CLICKED) return;
        settings_tab = static_cast<int>(id - settings_tab_general_id);
        layout();
        update_diagnostics_timer();
        if (settings_tab == 3) poll_diagnostics();
        for (const auto tab_control : settings_tabs) InvalidateRect(tab_control, nullptr, FALSE);
        InvalidateRect(window, nullptr, FALSE);
        return;
    }
    if (id == settings_care_dim_combo_id) {
        if (notification != CBN_SELCHANGE) {
            if (notification == CBN_DROPDOWN || notification == CBN_CLOSEUP ||
                notification == CBN_SETFOCUS || notification == CBN_KILLFOCUS) {
                InvalidateRect(care_dim_combo, nullptr, FALSE);
            }
            return;
        }
        const auto index = SendMessageW(care_dim_combo, CB_GETCURSEL, 0, 0);
        if (index < 0) return;
        const auto data = SendMessageW(care_dim_combo, CB_GETITEMDATA, static_cast<WPARAM>(index), 0);
        if (data == CB_ERR || data < 0) return;
        const auto minutes = static_cast<unsigned>(data);
        policy_command(L"oled.dim-after", minutes ? std::to_wstring(minutes) : L"off");
        return;
    }
    if (id == settings_care_black_combo_id) {
        if (notification != CBN_SELCHANGE) {
            if (notification == CBN_DROPDOWN || notification == CBN_CLOSEUP ||
                notification == CBN_SETFOCUS || notification == CBN_KILLFOCUS) {
                InvalidateRect(care_black_combo, nullptr, FALSE);
            }
            return;
        }
        const auto index = SendMessageW(care_black_combo, CB_GETCURSEL, 0, 0);
        if (index < 0) return;
        const auto data = SendMessageW(care_black_combo, CB_GETITEMDATA, static_cast<WPARAM>(index), 0);
        if (data == CB_ERR || data < 0) return;
        const auto minutes = static_cast<unsigned>(data);
        policy_command(L"oled.black-after", minutes ? std::to_wstring(minutes) : L"off");
        return;
    }
    if (id == settings_care_dim_edit_id) {
        if (notification == EN_KILLFOCUS) {
            commit_care_edit(false);
        } else if (notification == EN_SETFOCUS) {
            SendMessageW(care_dim_edit, EM_SETSEL, 0, -1);
        }
        return;
    }
    if (id == settings_care_dim_slider_id) return;
    if (id == settings_care_master_id && notification == BN_CLICKED) {
        const bool checked = SendMessageW(care_master, BM_GETCHECK, 0, 0) == BST_CHECKED;
        policy_command(checked ? L"oled.on" : L"oled.off");
        return;
    }
    if (id == settings_care_preview_id && notification == BN_CLICKED) {
        policy_command(L"oled.preview");
        return;
    }
    if (id == settings_care_shift_id && notification == BN_CLICKED) {
        const bool checked = SendMessageW(care_shift, BM_GETCHECK, 0, 0) == BST_CHECKED;
        policy_command(L"oled.shift", checked ? L"on" : L"off");
        return;
    }
    if (id == settings_care_reset_id && notification == BN_CLICKED) {
        policy_command(L"oled.reset");
        return;
    }
    if (id >= settings_profile_original_id && id <= settings_profile_eco_id && notification == BN_CLICKED) {
        const wchar_t* option = id == settings_profile_original_id ? L"original" :
                                id == settings_profile_balanced_id ? L"balanced" : L"eco";
        policy_command(L"profile.set", option);
        return;
    }
    if (id == settings_profile_battery_id && notification == BN_CLICKED) {
        const bool checked = SendMessageW(profile_battery, BM_GETCHECK, 0, 0) == BST_CHECKED;
        policy_command(L"profile.battery", checked ? L"on" : L"off");
        return;
    }
    if (id == settings_profile_reset_id && notification == BN_CLICKED) {
        policy_command(L"profile.reset");
        return;
    }
    if (id == settings_policy_reset_id && notification == BN_CLICKED) {
        policy_command(L"policy.reset");
        return;
    }
    if (id == settings_diag_copy_id && notification == BN_CLICKED) {
        copy_safe_report();
        return;
    }
    if (id == settings_diag_toggle_id && notification == BN_CLICKED) {
        diag_history_open = !diag_history_open;
        set_text(diag_toggle, diag_history_open ? L"Hide &history" : L"Show &history");
        layout_settings();
        InvalidateRect(window, nullptr, FALSE);
        return;
    }
}

void layout_settings() {
    if (!care_master) return;
    const bool visible = page == settings_id;
    const int tab_total = std::min(400, body - 130);
    const int tab_width = std::max(74, tab_total / 4);
    const int tab_x = left + body - tab_width * 4;
    for (int i = 0; i < 4; ++i)
        place(settings_tabs[i], tab_x + i * tab_width, 15, tab_width - 4, 31, visible);
    const bool care_tab = visible && settings_tab == 1;
    const bool perf_tab = visible && settings_tab == 2;
    const bool diag_tab = visible && settings_tab == 3;
    const int x = left + 20;
    const int w = body - 40;
    place(care_master, x, 84, w, 34, care_tab);
    place(care_status, x, 122, w, 22, care_tab);
    place(care_scope, x, 146, w, 32, care_tab);
    place(care_dim_label, x, 186, 80, 22, care_tab);
    place(care_dim_combo, x + 84, 182, 130, 180, care_tab);
    place(care_amount_label, x, 216, 80, 22, care_tab);
    int slider_width = std::max(120, std::min(220, w - 300));
    place(care_dim_slider, x + 84, 212, slider_width, 32, care_tab);
    place(care_dim_edit, x + 92 + slider_width, 214, 50, 25, care_tab);
    place(care_preview, x + w - 154, 212, 154, 33, care_tab);
    place(care_black_label, x, 258, 90, 22, care_tab);
    place(care_black_combo, x + 94, 254, 130, 180, care_tab);
    place(care_shift, x, 292, w, 36, care_tab);
    place(care_fit, x, 330, w, 36, care_tab);
    place(care_reset, x, 372, 180, 34, care_tab);

    const int radio = (w - 12) / 3;
    place(profile_original, x, 84, radio, 34, perf_tab);
    place(profile_balanced, x + radio + 6, 84, radio, 34, perf_tab);
    place(profile_eco, x + 2 * (radio + 6), 84, radio, 34, perf_tab);
    place(profile_desc, x, 124, w, 40, perf_tab);
    place(profile_battery, x, 168, w, 36, perf_tab);
    place(profile_summary, x, 208, w, 38, perf_tab);
    place(profile_caps, x, 248, w, 38, perf_tab);
    place(profile_note, x, 290, w, 38, perf_tab);
    place(profile_reset, x, 334, 180, 34, perf_tab);
    place(policy_reset, x + 188, care_tab ? 372 : 334, 180, 34, (care_tab || perf_tab) && !policy_error.empty());

    place(diag_summary, x, 82, w, 24, diag_tab);
    place(diag_path, x, 108, w, 34, diag_tab);
    place(diag_resources, x, 144, w, 22, diag_tab);
    place(diag_audio, x, 168, w, 22, diag_tab);
    place(diag_copy, x, 196, 160, 32, diag_tab);
    place(diag_toggle, x + 168, 196, 140, 32, diag_tab);
    place(diag_feedback, x + 316, 201, std::max(40, w - 316), 22, diag_tab);
    const int history_y = 236;
    const int history_h = std::max(48, height - 59 - history_y);
    place(diag_recent, x, history_y, w, history_h, diag_tab && !diag_history_open);
    place(diag_history, x, history_y, w, history_h, diag_tab && diag_history_open);
}

void sync_settings() {
    if (!care_master) return;
    check_if_changed(care_master, care.enabled);
    check_if_changed(care_shift, care.shift_enabled);
    check_if_changed(profile_battery, profile.battery_override);
    check_if_changed(profile_original, profile.selected == Profile::original);
    check_if_changed(profile_balanced, profile.selected == Profile::balanced);
    check_if_changed(profile_eco, profile.selected == Profile::eco);
    EnableWindow(care_master, care.available);
    EnableWindow(care_shift, care.available && care.enabled);
    EnableWindow(care_dim_combo, care.available && care.enabled);
    EnableWindow(care_black_combo, care.available && care.enabled);
    EnableWindow(care_dim_slider, care.available && care.enabled);
    EnableWindow(care_dim_edit, care.available && care.enabled);
    EnableWindow(care_preview, care.available && care.enabled);
    EnableWindow(care_reset, care.available);
    EnableWindow(profile_original, profile.available);
    EnableWindow(profile_balanced, profile.available);
    EnableWindow(profile_eco, profile.available);
    EnableWindow(profile_battery, profile.available);
    EnableWindow(profile_reset, profile.available);
    EnableWindow(policy_reset, profile.available && !policy_error.empty());
    EnableWindow(diag_copy, diagnostics.available);

    select_care_minutes(care_dim_combo, care.dim_after_minutes, false, std::size(settings_dim_minutes));
    select_care_minutes(care_black_combo, care.black_after_minutes, true, std::size(settings_black_minutes));
    if (SendMessageW(care_dim_slider, TBM_GETPOS, 0, 0) != static_cast<LPARAM>(care.dim_percent))
        SendMessageW(care_dim_slider, TBM_SETPOS, TRUE, care.dim_percent);
    if (GetFocus() != care_dim_edit)
        set_text(care_dim_edit, std::to_wstring(care.dim_percent));

    std::wstring care_status_text = care.available ? (care.enabled ? L"On  \u00b7  " + care_phase_text(care.phase) :
        std::wstring(L"Off")) : std::wstring(L"Controller unavailable");
    if (care.available && care.enabled && !care.reason.empty())
        care_status_text += L"  \u00b7  " + care.reason;
    set_text(care_status, care_status_text);

    std::wstring fit = care.shift_enabled && care.available && !care.shift_available
        ? L"Pixel shift is waiting for Fill sizing. Fit keeps static edges visible, so shift is off."
        : L"Pixel shift needs Fill sizing and moves by at most one pixel at a time.";
    set_text(care_fit, fit);
    std::wstring preview_text = care.available && care.enabled ? L"&Preview dimming" : L"Turn on care to preview";
    set_text(care_preview, preview_text);

    std::wstring description;
    switch (profile.selected) {
    case Profile::original:
        description = L"Original quality: today's full effects, frame rate and particle counts.";
        break;
    case Profile::balanced:
        description = L"Balanced: lower effect frame rate and moderate particles. Video playback stays high quality when possible.";
        break;
    case Profile::eco:
        description = L"Eco: prefers native video, caps effects tightly and turns off bloom, fog, light rays and depth of field.";
        break;
    }
    set_text(profile_desc, description);
    std::wstring summary = L"Selected " + std::wstring(profile_name(profile.selected)) +
        L"  \u00b7  Effective " + std::wstring(profile_name(profile.effective)) +
        L"  \u00b7  " + std::wstring(power_name(profile.power)) + L" power";
    if (profile.battery_override) summary += L"  \u00b7  battery override on";
    if (!profile.available) summary = L"Controller unavailable.";
    set_text(profile_summary, summary);
    std::wstring caps = profile.effective == Profile::original
        ? L"No effect caps while Original is active."
        : L"Active caps: effects " + std::to_wstring(profile.effects_fps_cap) + L" FPS  \u00b7  visualizer " +
          std::to_wstring(profile.visualizer_fps_cap) + L" FPS  \u00b7  particles " +
          std::to_wstring(profile.particle_cap) + L".";
    set_text(profile_caps, caps);
    set_text(profile_note, L"Profiles are upper limits. They never raise a lower visualizer or particle setting.");

    if (!diagnostics.available) {
        set_text(diag_summary, L"Waiting for the next explicit snapshot. Diagnostics pause when you leave this tab.");
        set_text(diag_path, L"");
        set_text(diag_resources, L"");
        set_text(diag_audio, L"");
        set_text(diag_recent, L"");
        set_text(diag_history, L"");
        if (page == settings_id) {
            layout_settings();
            InvalidateRect(window, nullptr, FALSE);
        }
        return;
    }
    std::wstring summary_line = std::wstring(L"v") + app_version + L"  \u00b7  uptime " +
        std::to_wstring(diagnostics.uptime_ms / 1000) + L" s  \u00b7  " + diagnostics.playback_state;
    if (!diagnostics.suspension_code.empty() && diagnostics.suspension_code != L"none")
        summary_line += L"  \u00b7  " + diagnostics.suspension_code;
    set_text(diag_summary, summary_line);
    std::wstring path = diagnostics.render_path + L"  \u00b7  " + diagnostics.media_kind;
    if (diagnostics.width && diagnostics.height)
        path += L" " + std::to_wstring(diagnostics.width) + L"\u00d7" + std::to_wstring(diagnostics.height);
    if (diagnostics.source_fps)
        path += std::format(L"  \u00b7  source {:.1f} FPS", *diagnostics.source_fps);
    if (!diagnostics.fallback.empty() && diagnostics.fallback != L"none")
        path += L"  \u00b7  fallback " + diagnostics.fallback;
    set_text(diag_path, path);
    std::wstring resources = L"CPU ";
    resources += diagnostics.measured_cpu_percent ? std::format(L"{:.1f}%", *diagnostics.measured_cpu_percent) : L"sampling";
    resources += L"  \u00b7  working set " + std::to_wstring(diagnostics.working_set_bytes / (1024 * 1024)) +
        L" MiB  \u00b7  private " + std::to_wstring(diagnostics.private_bytes / (1024 * 1024)) + L" MiB";
    if (diagnostics.rendered) resources += L"  \u00b7  frames " + std::to_wstring(*diagnostics.rendered);
    if (diagnostics.measured_presentation_fps)
        resources += std::format(L"  \u00b7  present {:.1f} FPS", *diagnostics.measured_presentation_fps);
    set_text(diag_resources, resources);
    std::wstring audio_text = L"Audio ";
    audio_text += diagnostics.audio_available ? diagnostics.audio_silent ? L"available, silent" : L"available, active" : L"unavailable";
    audio_text += L"  \u00b7  visualizer " + std::wstring(diagnostics.audio_rendering ? L"rendering" : L"idle");
    audio_text += L"  \u00b7  care " + diagnostics.care_phase;
    set_text(diag_audio, audio_text);
    set_text(diag_recent, L"Recent transitions: " + event_summary(diagnostics));
    std::wstring history;
    for (const auto& event : diagnostics.events) {
        if (!history.empty()) history += L"\r\n";
        history += std::to_wstring(event.age_ms / 1000) + L" s ago  \u00b7  " +
            std::wstring(diagnostic_event_name(event.code));
    }
    set_text(diag_history, history);
    if (page == settings_id) {
        layout_settings();
        InvalidateRect(window, nullptr, FALSE);
    }
}

void paint_settings(COLORREF card, COLORREF ink, COLORREF dim) {
    const float x = static_cast<float>(left), w = static_cast<float>(body);
    if (settings_tab == 0) {
        canvas.box(rect(x, 66, w, 162), card, 12);
        canvas.box(rect(x + 20, 147, w - 40, 1), high_contrast ? ink : field);
        canvas.label(L"Leave off to pause when an app fills the selected display.", rect(x+20, 112, w-40, 22), 13, dim);
        canvas.label(L"Start TurboWallpaper automatically when you sign in to Windows.", rect(x+20, 192, w-40, 22), 13, dim);
        canvas.box(rect(x, 246, w, 134), card, 12);
        canvas.label(L"Wallpaper colors", rect(x + 20, 260, w - 40, 26), 17, ink, true);
        canvas.label(L"Auto color uses these shades for the music visualizer.", rect(x + 20, 287, w - 40, 24), 14, dim);
        if (current.width && !high_contrast) draw_palette(x+w-124, 332);
        return;
    }
    canvas.box(rect(x, 66, w, static_cast<float>(height - 59 - 66)), card, 12);
}
