// Included within Gui::Impl. GUI edits and PowerShell edits share the controller.
enum : UINT {
    prism_power_id = 500, prism_bloom_id, prism_particles_id, prism_depth_id,
    prism_style_id, prism_camera_id, prism_import_id, prism_reset_id, prism_save_id,
    prism_global_id, prism_brightness_id, prism_strength_id, prism_compare_id, prism_undo_id,
    prism_redo_id, prism_overview_id, prism_color_id, prism_weather_id, prism_light_id, prism_depth_tab_id,
    prism_presets_id,
    prism_reactive_id, prism_lut_id, prism_lut_clear_id, prism_invert_id, prism_rate_id,
    prism_presets_combo_id, prism_apply_preset_id, prism_generate_id, prism_preset_name_id, prism_new_preset_id,
    prism_rename_preset_id, prism_remove_preset_id, prism_uninstall_id, prism_clear_cache_id,
    prism_detail_id = 550, prism_end_id = 580
};

static constexpr const wchar_t* prism_styles[] = {
    L"rain", L"snow", L"petals", L"fireflies", L"embers", L"dust", L"stars", L"bokeh"
};
static constexpr const wchar_t* prism_cameras[] = {
    L"still", L"cinematic", L"mouse", L"breathing", L"orbit", L"music", L"hybrid"
};

PrismSettings prism;
std::wstring prism_state, prism_error;
std::vector<std::wstring> prism_history, prism_future;
std::wstring prism_last_edit;
ULONGLONG prism_last_edit_at{};
bool prism_editing{}, prism_comparing{}, prism_overridden{}, prism_depth_running{};
static constexpr UINT_PTR depth_install_timer = 840;
DepthInstaller depth_installer;
bool depth_busy{}, removing_depth{}, depth_ready{};
HWND prism_uninstall{};
HWND prism_clear_cache{};
static constexpr UINT_PTR depth_storage_timer = 841;
DepthStorage storage;
std::future<DepthStorage> storage_task;
bool clearing_cache{}, storage_again{};
uint64_t depth_request{};
std::wstring depth_result;

// The pipe stays available during downloads. Only the initiating CLI polls its result.
std::wstring depth_action(const Request& request) {
    if (!request.id) throw std::runtime_error("Missing depth operation ID.");
    if (request.option == L"depth.progress") {
        if (request.id != depth_request) throw std::runtime_error("Depth operation is no longer available.");
        if (!depth_result.empty()) return depth_result;
        return clearing_cache || removing_depth ? L"busy" : L"busy " + std::to_wstring(depth_installer.progress());
    }
    if (depth_busy || clearing_cache || prism_depth_running)
        throw std::runtime_error("Another depth operation is in progress.");
    if (request.option != L"depth.install" && !request.enabled)
        throw std::runtime_error("Confirm removal first.");
    if (request.option == L"depth.clear-cache") {
        if (storage_task.valid()) throw std::runtime_error("Storage is being measured. Retry shortly.");
        refresh_depth_storage(true);
        if (!clearing_cache) throw std::runtime_error("Could not start cache cleanup.");
    } else {
        const bool remove = request.option == L"depth.uninstall";
        depth_ready = DepthInstaller::ready(settings_path().parent_path());
        if (depth_ready != remove) return remove ? L"AI depth is not installed." : L"AI depth is already installed.";
        manage_depth_engine(remove, true);
        if (!depth_busy) throw std::runtime_error("Could not start depth setup.");
    }
    depth_request = request.id;
    depth_result.clear();
    return L"busy";
}

bool finish_depth_request(const std::wstring& error, const wchar_t* success) {
    if (!depth_request || !depth_result.empty()) return false;
    depth_result = error.empty() ? success : L"error " + error;
    return true;
}

void refresh_depth_storage(bool clear = false) {
    if ((!clear && (page != prism_id || prism_tab != prism_depth_tab_id)) || depth_busy) return;
    if (storage_task.valid()) { storage_again = true; return; }
    const auto root = settings_path().parent_path();
    if (!SetTimer(window, depth_storage_timer, 150, nullptr)) return;
    try {
        storage_task = std::async(std::launch::async, depth_storage, root, clear);
    } catch (...) {
        KillTimer(window, depth_storage_timer);
        throw;
    }
    clearing_cache = clear;
    update_depth_button();
    InvalidateRect(window, nullptr, FALSE);
}

void poll_depth_storage() {
    if (!storage_task.valid() || storage_task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    KillTimer(window, depth_storage_timer);
    storage = storage_task.get();
    const bool cleared = std::exchange(clearing_cache, false);
    if (cleared && !prism.depth_map.empty() && prism.depth_map.parent_path() == settings_path().parent_path() / L"depth-cache" &&
        !std::filesystem::exists(prism.depth_map) && is_photo(status.clip) && !loading()) {
        prism_command(L"effects.restore", prism_state);
        clear_prism_history();
    }
    update_depth_button();
    InvalidateRect(window, nullptr, FALSE);
    if (cleared) {
        const std::wstring error = storage.clear_failed ?
            L"Some maps could not be removed. Close any programs using them and try again." : L"";
        if (!finish_depth_request(error, L"Depth cache cleared.") && !error.empty() && IsWindowVisible(window))
            MessageBoxW(window, error.c_str(), L"Depth cache", MB_OK | MB_ICONWARNING);
    }
    if (std::exchange(storage_again, false)) refresh_depth_storage();
}

void clear_depth_cache() {
    if (storage_task.valid() || depth_busy || prism_depth_running || loading() || !storage.maps) return;
    const auto message = std::format(L"Remove {} generated depth map{} ({})?\n\n"
        L"Photos, built-in and imported maps, and the AI engine will stay in place. "
        L"Wallpapers using these maps will need them generated again.",
        storage.maps, storage.maps == 1 ? L"" : L"s", depth_size(storage.cache));
    if (MessageBoxW(window, message.c_str(), L"Clear depth cache?", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES
        && !prism_depth_running && !loading() && !storage_task.valid()) refresh_depth_storage(true);
}

void update_depth_button() {
    EnableWindow(prism_clear_cache, storage.cache && storage.maps && !storage_task.valid() && !depth_busy &&
                 !prism_depth_running && !loading());
    set_text(prism_clear_cache, clearing_cache ? L"Clearing…" : L"Clear &cache");
    EnableWindow(prism_uninstall, depth_ready && !clearing_cache && !depth_busy && !prism_depth_running && !loading());
    EnableWindow(prism_generate, !clearing_cache && !removing_depth && (depth_busy || !depth_ready || prism_depth_running ||
                 (is_photo(status.clip) && !loading())));
    set_text(prism_generate, removing_depth ? L"Uninstalling…" : depth_busy ? L"&Cancel install" :
        !depth_ready ? L"&Install AI depth" :
        prism_depth_running ? L"&Cancel generation" : L"&Generate depth");
}

void manage_depth_engine(bool remove, bool confirmed = false) {
    if (depth_busy || prism_depth_running) return;
    if (remove && !confirmed && MessageBoxW(window,
        L"Remove the local AI model and its Python runtime?\n\n"
        L"Your photos, wallpapers and saved depth maps will stay available. "
        L"Generating new maps will require another download.",
        L"Uninstall AI depth?", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    if (prism_depth_running || depth_busy) return;
    const auto root = settings_path().parent_path();
    if (!SetTimer(window, depth_install_timer, 250, nullptr))
        throw std::runtime_error("Cannot schedule depth engine updates.");
    try {
        if (remove) depth_installer.uninstall(root);
        else depth_installer.start(root);
    } catch (...) {
        KillTimer(window, depth_install_timer);
        throw;
    }
    depth_busy = true;
    removing_depth = remove;
    update_depth_button();
    InvalidateRect(window, nullptr, FALSE);
}

void poll_depth_install() {
    if (!depth_installer.running()) {
        KillTimer(window, depth_install_timer);
        depth_busy = false;
        const bool removed = std::exchange(removing_depth, false);
        depth_ready = DepthInstaller::ready(settings_path().parent_path());
        refresh_depth_storage();
        update_depth_button();
        layout_prism();
        auto error = depth_installer.error();
        if (error.empty() && depth_request && depth_result.empty() && depth_ready == removed)
            error = L"AI depth operation cancelled or incomplete.";
        if (!finish_depth_request(error, removed ? L"AI depth uninstalled." : L"AI depth installed.") &&
            !error.empty() && IsWindowVisible(window))
            MessageBoxW(window, error.c_str(), L"AI depth setup", MB_OK | MB_ICONERROR);
    }
    if (page == prism_id && prism_tab == prism_depth_tab_id) InvalidateRect(window, nullptr, FALSE);
}
UINT prism_tab{prism_overview_id};
HWND prism_power{}, prism_bloom{}, prism_particles{}, prism_depth{};
HWND prism_style{}, prism_camera{}, prism_import{}, prism_reset{}, prism_save{}, prism_global{};
HWND prism_brightness{}, prism_strength{}, prism_compare{}, prism_undo{}, prism_redo{};
HWND prism_reactive{}, prism_lut{}, prism_lut_clear{}, prism_invert{}, prism_rate{};
HWND prism_presets_combo{}, prism_apply_preset{}, prism_generate{}, prism_preset_name{};
HWND prism_new_preset{}, prism_rename_preset{}, prism_remove_preset{};
std::array<HWND, 6> prism_tabs{};
std::vector<std::wstring> prism_preset_names;

struct PrismDetail {
    const wchar_t* label;
    const wchar_t* option;
    UINT tab;
    int column, row, low, high;
    std::variant<int PrismSettings::*, unsigned PrismSettings::*, double PrismSettings::*> member;
    HWND control{};

    int position(const PrismSettings& settings) const {
        return std::visit([&](auto field) {
            using Value = std::remove_cvref_t<decltype(settings.*field)>;
            if constexpr (std::is_same_v<Value, double>) {
                return static_cast<int>(std::lround((settings.*field) * 10));
            } else return static_cast<int>(settings.*field);
        }, member);
    }

    std::wstring value(int position) const {
        return std::holds_alternative<double PrismSettings::*>(member)
            ? std::format(L"{:.1f}", position / 10.0) : std::to_wstring(position);
    }
};

std::array<PrismDetail, 21> prism_details{{
    {L"Contrast", L"effects.contrast", prism_color_id, 0, 0, -100, 100, &PrismSettings::contrast},
    {L"Saturation", L"effects.saturation", prism_color_id, 1, 0, -100, 100, &PrismSettings::saturation},
    {L"Temperature", L"effects.temperature", prism_color_id, 2, 0, -100, 100, &PrismSettings::temperature},
    {L"Exposure (EV)", L"effects.exposure", prism_color_id, 0, 1, -30, 30, &PrismSettings::exposure},
    {L"Gamma", L"effects.gamma", prism_color_id, 1, 1, 5, 20, &PrismSettings::gamma},
    {L"Vignette", L"effects.vignette", prism_color_id, 2, 1, 0, 100, &PrismSettings::vignette},
    {L"Density", L"particles.density", prism_weather_id, 0, 0, 0, 100, &PrismSettings::density},
    {L"Speed", L"particles.speed", prism_weather_id, 1, 0, 0, 100, &PrismSettings::speed},
    {L"Size", L"particles.size", prism_weather_id, 2, 0, 0, 100, &PrismSettings::size},
    {L"Opacity", L"particles.opacity", prism_weather_id, 0, 1, 0, 100, &PrismSettings::opacity},
    {L"Wind", L"particles.wind", prism_weather_id, 1, 1, -100, 100, &PrismSettings::wind},
    {L"Turbulence", L"particles.turbulence", prism_weather_id, 2, 1, 0, 100, &PrismSettings::turbulence},
    {L"Glow", L"particles.glow", prism_weather_id, 0, 2, 0, 100, &PrismSettings::glow},
    {L"Particle limit", L"particles.limit", prism_weather_id, 1, 2, 0, 8192, &PrismSettings::limit},
    {L"Intensity", L"bloom.intensity", prism_light_id, 0, 1, 0, 100, &PrismSettings::bloom_strength},
    {L"Threshold", L"bloom.threshold", prism_light_id, 1, 1, 0, 100, &PrismSettings::threshold},
    {L"Radius", L"bloom.radius", prism_light_id, 2, 1, 0, 100, &PrismSettings::bloom_radius},
    {L"Soft knee", L"bloom.knee", prism_light_id, 0, 2, 0, 100, &PrismSettings::bloom_knee},
    {L"Fog", L"effects.fog", prism_light_id, 1, 2, 0, 100, &PrismSettings::fog},
    {L"Light rays", L"effects.light-rays", prism_light_id, 2, 2, 0, 100, &PrismSettings::light_rays},
    {L"Depth of field", L"depth.focus", prism_depth_tab_id, 2, 2, 0, 100, &PrismSettings::depth_of_field}
}};

void initialize_prism() {
    depth_ready = DepthInstaller::ready(settings_path().parent_path());
    constexpr DWORD check_style = WS_TABSTOP | BS_AUTOCHECKBOX;
    prism_power = child(L"BUTTON", L"GPU &effects", check_style, prism_power_id);
    prism_bloom = child(L"BUTTON", L"&Bloom", check_style, prism_bloom_id);
    prism_particles = child(L"BUTTON", L"&Particles", check_style, prism_particles_id);
    prism_style = visual_combo(prism_style_id, {L"Rain", L"Snow", L"Petals", L"Fireflies", L"Embers",
                                                L"Dust", L"Shooting stars", L"Bokeh"});
    prism_brightness = child(TRACKBAR_CLASSW, L"Brightness", WS_TABSTOP | TBS_NOTICKS, prism_brightness_id);
    SendMessageW(prism_brightness, TBM_SETRANGEMIN, FALSE, -100);
    SendMessageW(prism_brightness, TBM_SETRANGEMAX, TRUE, 100);
    prism_depth = child(L"BUTTON", L"3D &depth", check_style, prism_depth_id);
    prism_import = child(L"BUTTON", L"&Import map", WS_TABSTOP, prism_import_id);
    prism_camera = visual_combo(prism_camera_id, {L"Still", L"Cinematic drift", L"Mouse parallax",
                                                  L"Breathing", L"Orbit", L"Music", L"Hybrid"});
    prism_strength = child(TRACKBAR_CLASSW, L"Depth strength", WS_TABSTOP | TBS_NOTICKS, prism_strength_id);
    SendMessageW(prism_strength, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    prism_reset = child(L"BUTTON", L"&Reset appearance", WS_TABSTOP, prism_reset_id);
    prism_save = child(L"BUTTON", L"&Save for wallpaper", WS_TABSTOP, prism_save_id);
    prism_global = child(L"BUTTON", L"Use &global settings", WS_TABSTOP, prism_global_id);
    prism_compare = child(L"BUTTON", L"Hold to compare", WS_TABSTOP, prism_compare_id);
    prism_undo = child(L"BUTTON", L"Undo", WS_TABSTOP, prism_undo_id);
    prism_redo = child(L"BUTTON", L"Redo", WS_TABSTOP, prism_redo_id);
    prism_reactive = child(L"BUTTON", L"&Music response", check_style, prism_reactive_id);
    prism_invert = child(L"BUTTON", L"&Invert", check_style, prism_invert_id);
    prism_lut = child(L"BUTTON", L"Import &LUT", WS_TABSTOP, prism_lut_id);
    prism_lut_clear = child(L"BUTTON", L"Clear LUT", WS_TABSTOP, prism_lut_clear_id);
    prism_rate = visual_combo(prism_rate_id, {L"15 FPS", L"30 FPS", L"60 FPS"});
    prism_presets_combo = visual_combo(prism_presets_combo_id, {});
    for (const auto& preset : prism_presets) {
        SendMessageW(prism_presets_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(preset.name.data()));
        prism_preset_names.emplace_back(preset.name);
    }
    select_if_changed(prism_presets_combo, 0);
    prism_apply_preset = child(L"BUTTON", L"Apply &preset", WS_TABSTOP, prism_apply_preset_id);
    prism_generate = child(L"BUTTON", L"&Generate depth", WS_TABSTOP, prism_generate_id);
    prism_uninstall = child(L"BUTTON", L"&Uninstall AI depth", WS_TABSTOP, prism_uninstall_id);
    prism_clear_cache = child(L"BUTTON", L"Clear &cache", WS_TABSTOP, prism_clear_cache_id);
    prism_preset_name = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, prism_preset_name_id);
    SendMessageW(prism_preset_name, EM_SETLIMITTEXT, 80, 0);
    SendMessageW(prism_preset_name, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Custom preset name"));
    prism_new_preset = child(L"BUTTON", L"Save preset", WS_TABSTOP, prism_new_preset_id);
    prism_rename_preset = child(L"BUTTON", L"Rename", WS_TABSTOP, prism_rename_preset_id);
    prism_remove_preset = child(L"BUTTON", L"Remove", WS_TABSTOP, prism_remove_preset_id);
    constexpr const wchar_t* titles[] = {L"Overview", L"Color", L"Particles", L"Lighting", L"3D Depth", L"Presets"};
    for (UINT i = 0; i < prism_tabs.size(); ++i)
        prism_tabs[i] = child(L"BUTTON", titles[i], WS_TABSTOP, prism_overview_id + i);
    for (UINT i = 0; i < prism_details.size(); ++i) {
        auto& detail = prism_details[i];
        detail.control = child(TRACKBAR_CLASSW, detail.label, WS_TABSTOP | TBS_NOTICKS, prism_detail_id + i);
        SendMessageW(detail.control, TBM_SETRANGEMIN, FALSE, detail.low);
        SendMessageW(detail.control, TBM_SETRANGEMAX, TRUE, detail.high);
    }
    check_win(SetWindowSubclass(prism_compare, prism_compare_proc, 1, reinterpret_cast<DWORD_PTR>(this)),
              "Initialize effects comparison");
    update_prism();
}

int prism_top() const { return height - 245 - (prism_tab == prism_depth_tab_id ? 50 : 0); }

void layout_prism() {
    const bool visible = page == prism_id;
    const bool photo = is_photo(status.clip);
    const bool overview = visible && prism_tab == prism_overview_id;
    const bool color = visible && prism_tab == prism_color_id;
    const bool weather = visible && prism_tab == prism_weather_id;
    const bool bloom = visible && prism_tab == prism_light_id;
    const bool depth = visible && prism_tab == prism_depth_tab_id && photo;
    const bool presets = visible && prism_tab == prism_presets_id;
    const int y = prism_top();
    const int column = (body - 20) / 2;
    const int x = left + column + 20;
    place(prism_power, left + body - 142, 13, 142, 40, visible);
    place(prism_compare, left + body - 275, 13, 125, 40, visible);
    place(prism_undo, left + body - 401, 13, 55, 40, visible);
    place(prism_redo, left + body - 338, 13, 55, 40, visible);
    const int segment = (body + 8) / static_cast<int>(prism_tabs.size());
    for (int i = 0; i < static_cast<int>(prism_tabs.size()); ++i) {
        place(prism_tabs[i], left + i * segment, y - 42, segment - 8, 32, visible);
    }
    place(prism_particles, left, y, column - 92, 36, overview);
    place(prism_bloom, overview ? left + column - 84 : left, y, 84, 36, overview || bloom);
    place(prism_style, left + 76, y + 41, column - 76, 275, overview);
    place(prism_brightness, left, y + 111, column, 24, overview);
    place(prism_depth, overview ? x : left, y, column - 126, 36, (overview && photo) || depth);
    place(prism_import, overview ? x + column - 126 : left + column - 126, y, 126, 36, (overview && photo) || depth);
    place(prism_camera, (overview ? x : left) + 76, y + 41, column - 76, 246, (overview && photo) || depth);
    place(prism_strength, overview ? x : left, y + 111, column, 24, (overview && photo) || depth);
    place(prism_reactive, left + 2 * (body + 10) / 3, y + 96, (body - 20) / 3, 38, weather);
    place(prism_lut, left, y + 100, 122, 35, color);
    place(prism_lut_clear, left + 132, y + 100, 103, 35, color);
    place(prism_rate, left + 122, y + 3, 114, 144, bloom);
    place(prism_invert, x + 157, y, column - 157, 36, depth);
    place(prism_generate, photo ? x : left, y, 148, 36, visible && prism_tab == prism_depth_tab_id);
    place(prism_uninstall, x + column - 148, photo ? y + 41 : y, 148, 36,
          visible && prism_tab == prism_depth_tab_id && depth_ready);
    place(prism_presets_combo, left, y + 10, column, 330, presets);
    place(prism_apply_preset, x, y + 10, 118, 36, presets);
    place(prism_preset_name, left + 8, y + 74, column - 16, 21, presets);
    place(prism_new_preset, x, y + 67, 91, 36, presets);
    place(prism_rename_preset, x + 99, y + 67, 68, 36, presets);
    place(prism_remove_preset, x + 175, y + 67, 68, 36, presets);
    const int detail_width = (body - 20) / 3;
    for (const auto& detail : prism_details)
        place(detail.control, left + detail.column * (detail_width + 10), y + 20 + 46 * detail.row,
              detail_width, 24, visible && prism_tab == detail.tab && (detail.tab != prism_depth_tab_id || photo));
    const int action = (body - 16) / 3;
    place(prism_clear_cache, left + body - 118, y + 149, 110, 32, visible && prism_tab == prism_depth_tab_id);
    place(prism_reset, left, height - 100, action, 35, visible);
    place(prism_save, left + action + 8, height - 100, action, 35, visible);
    place(prism_global, left + 2 * action + 16, height - 100, action, 35, visible);
}

void update_prism() {
    check_if_changed(prism_power, prism.enabled);
    check_if_changed(prism_bloom, prism.bloom);
    check_if_changed(prism_particles, prism.particles);
    check_if_changed(prism_depth, prism.depth);
    check_if_changed(prism_reactive, prism.reactive);
    check_if_changed(prism_invert, prism.invert);
    select_if_changed(prism_style, std::ranges::find(prism_styles, prism.particle_style) - prism_styles);
    select_if_changed(prism_camera, std::ranges::find(prism_cameras, prism.camera_mode) - prism_cameras);
    select_if_changed(prism_rate, prism.fps == 15 ? 0 : prism.fps == 30 ? 1 : 2);
    if (SendMessageW(prism_brightness, TBM_GETPOS, 0, 0) != prism.brightness)
        SendMessageW(prism_brightness, TBM_SETPOS, TRUE, prism.brightness);
    if (SendMessageW(prism_strength, TBM_GETPOS, 0, 0) != prism.strength)
        SendMessageW(prism_strength, TBM_SETPOS, TRUE, prism.strength);
    for (const auto& detail : prism_details) {
        const auto position = detail.position(prism);
        if (SendMessageW(detail.control, TBM_GETPOS, 0, 0) != position)
            SendMessageW(detail.control, TBM_SETPOS, TRUE, position);
    }
    EnableWindow(prism_lut_clear, !prism.lut.empty());
    EnableWindow(prism_save, current.id && !loading());
    EnableWindow(prism_global, prism_overridden && !loading());
    EnableWindow(prism_import, !loading());
    update_depth_button();
    EnableWindow(prism_undo, !prism_history.empty() && !loading());
    EnableWindow(prism_redo, !prism_future.empty() && !loading());
    EnableWindow(prism_compare, prism.enabled && status.playback == Playback::playing);
}

void clear_prism_history() {
    prism_history.clear();
    prism_future.clear();
    prism_last_edit.clear();
}

void sync_prism(const Response& response) {
    if (prism_depth_running != response.prism_depth_running) {
        prism_depth_running = response.prism_depth_running;
        if (!prism_depth_running) refresh_depth_storage();
        if (page == prism_id) InvalidateRect(window, nullptr, FALSE);
    }
    if (prism_error != response.prism_error) prism_error = response.prism_error;
    if (prism_overridden != response.prism_overridden) {
        prism_overridden = response.prism_overridden;
        if (!prism_editing) clear_prism_history();
    }
    if (prism_state == response.prism_state) return;
    if (!prism_editing) clear_prism_history();
    try {
        prism = parse_prism(response.prism_state);
    } catch (const std::exception&) {
        prism = {};
        prism_error = L"Unable to read effects settings.";
    }
    prism_state = response.prism_state;
    update_prism();
    if (page == prism_id) InvalidateRect(window, nullptr, FALSE);
}

void prism_command(std::wstring option, std::wstring value = {}) {
    Request request;
    request.command = Command::prism;
    request.option = option;
    request.value = std::move(value);
    const bool scoped = option == L"effects.save" || option == L"effects.global";
    const auto before = prism_state;
    prism_editing = true;
    issue(request);
    prism_editing = false;
    if (action_error.empty() && scoped) clear_prism_history();
    if (!scoped && before != prism_state && action_error.empty()) {
        const auto time = GetTickCount64();
        const bool slider = option == L"effects.brightness" || option == L"depth.strength" ||
            std::ranges::any_of(prism_details, [&](const auto& detail) { return option == detail.option; });
        if (!slider || prism_last_edit != option || time - prism_last_edit_at > 550) {
            if (prism_history.size() == 24) prism_history.erase(prism_history.begin());
            prism_history.push_back(before.empty() ? serialize_prism({}) : before);
        }
        prism_future.clear();
        prism_last_edit = std::move(option);
        prism_last_edit_at = time;
    }
    update_prism();
}

bool prism_detail_changed(HWND control) {
    const auto detail = std::ranges::find(prism_details, control, &PrismDetail::control);
    if (detail == prism_details.end()) return false;
    const auto position = static_cast<int>(SendMessageW(control, TBM_GETPOS, 0, 0));
    if (position != detail->position(prism))
        prism_command(detail->option, detail->value(position));
    return true;
}

void prism_restore(bool undo) {
    auto& from = undo ? prism_history : prism_future;
    auto& to = undo ? prism_future : prism_history;
    if (from.empty()) return;
    const auto before = prism_state.empty() ? serialize_prism({}) : prism_state;
    Request request;
    request.command = Command::prism;
    request.option = L"effects.restore";
    request.value = from.back();
    prism_editing = true;
    issue(request);
    prism_editing = false;
    if (action_error.empty()) {
        from.pop_back();
        to.push_back(before);
        prism_last_edit.clear();
    }
    update_prism();
}

void compare_prism(bool enabled) {
    if (enabled == prism_comparing) return;
    Request request;
    request.command = Command::prism;
    request.option = L"effects.compare";
    request.value = enabled ? L"on" : L"off";
    prism_comparing = enabled;
    const auto response = execute(request);
    if (response.result != Result::success) {
        prism_comparing = false;
        action_error = response.error;
        update_state();
    }
}

std::wstring selected_prism_preset() const {
    const auto index = SendMessageW(prism_presets_combo, CB_GETCURSEL, 0, 0);
    return index >= 0 && static_cast<size_t>(index) < prism_preset_names.size()
        ? prism_preset_names[index] : std::wstring{};
}

void load_prism_presets(const std::wstring& select = {}) {
    Request request;
    request.command = Command::prism;
    request.option = L"preset.list";
    const auto response = execute(request);
    if (response.result != Result::success || response.prism_message.empty()) return;
    const auto wanted = select.empty() ? selected_prism_preset() : select;
    prism_preset_names.clear();
    SendMessageW(prism_presets_combo, CB_RESETCONTENT, 0, 0);
    std::wistringstream names(response.prism_message);
    for (std::wstring name; std::getline(names, name);) {
        if (name.empty()) continue;
        SendMessageW(prism_presets_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        prism_preset_names.push_back(std::move(name));
    }
    const auto match = std::ranges::find(prism_preset_names, wanted);
    select_if_changed(prism_presets_combo, match == prism_preset_names.end() ? 0 : match - prism_preset_names.begin());
    update_prism_preset_buttons();
}

void update_prism_preset_buttons() const {
    const auto name = selected_prism_preset();
    const bool custom = !name.empty() &&
        std::ranges::none_of(prism_presets, [&](const auto& preset) { return preset.name == name; });
    const bool named = GetWindowTextLengthW(prism_preset_name) != 0;
    EnableWindow(prism_new_preset, named);
    EnableWindow(prism_rename_preset, custom && named);
    EnableWindow(prism_remove_preset, custom);
}

void edit_prism_preset(UINT id) {
    wchar_t name[81]{};
    GetWindowTextW(prism_preset_name, name, ARRAYSIZE(name));
    Request request;
    request.command = Command::prism;
    if (id == prism_new_preset_id) {
        request.option = L"preset.save";
        request.value = name;
    } else {
        request.value = selected_prism_preset();
        request.option = id == prism_rename_preset_id ? L"preset.rename" : L"preset.remove";
        request.query = name;
    }
    issue(request);
    if (action_error.empty()) {
        SetWindowTextW(prism_preset_name, L"");
        load_prism_presets(name);
    }
}

static LRESULT CALLBACK prism_compare_proc(HWND control, UINT msg, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR, DWORD_PTR data) {
    auto& self = *reinterpret_cast<Impl*>(data);
    switch (msg) {
    case WM_LBUTTONDOWN: self.compare_prism(true); break;
    case WM_KEYDOWN: if (wparam == VK_SPACE) self.compare_prism(true); break;
    case WM_KEYUP: if (wparam == VK_SPACE) self.compare_prism(false); break;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
    case WM_KILLFOCUS:
        self.compare_prism(false);
        break;
    case WM_NCDESTROY: RemoveWindowSubclass(control, prism_compare_proc, 1); break;
    }
    return DefSubclassProc(control, msg, wparam, lparam);
}

void choose_prism_asset(bool depth) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IFileOpenDialog> dialog;
    check(CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)),
          "Open depth map picker");
    constexpr COMDLG_FILTERSPEC depth_filter{L"Grayscale PNG", L"*.png"};
    constexpr COMDLG_FILTERSPEC lut_filter{L"3D LUT", L"*.cube"};
    check(dialog->SetFileTypes(1, depth ? &depth_filter : &lut_filter), "Set asset filter");
    check(dialog->SetTitle(depth ? L"Import a grayscale depth map" : L"Import a 3D color LUT"),
          "Set asset picker title");
    check(dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST),
          "Set depth map picker options");
    const HRESULT result = dialog->Show(window);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
    check(result, "Choose a depth map");
    ComPtr<IShellItem> file;
    check(dialog->GetResult(&file), "Read the selected depth map");
    wchar_t* path{};
    check(file->GetDisplayName(SIGDN_FILESYSPATH, &path), "Read the depth map path");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> selected(path, CoTaskMemFree);
    prism_command(depth ? L"depth.import" : L"effects.lut", selected.get());
}

void prism_action(UINT id, UINT notification) {
    if ((id == prism_preset_name_id && notification == EN_CHANGE) ||
        (id == prism_presets_combo_id && notification == CBN_SELCHANGE)) {
        update_prism_preset_buttons();
        return;
    }
    if (id == prism_style_id || id == prism_camera_id || id == prism_rate_id) {
        if (notification != CBN_SELCHANGE) return;
        const auto index = SendMessageW(GetDlgItem(window, id), CB_GETCURSEL, 0, 0);
        if (id == prism_style_id && index >= 0 && index < static_cast<LRESULT>(std::size(prism_styles)))
            prism_command(L"particles.style", prism_styles[index]);
        if (id == prism_camera_id && index >= 0 && index < static_cast<LRESULT>(std::size(prism_cameras)))
            prism_command(L"camera.mode", prism_cameras[index]);
        if (id == prism_rate_id && index >= 0 && index < 3)
            prism_command(L"effects.fps", std::to_wstring(15 << index));
        return;
    }
    if (notification != BN_CLICKED) return;
    if (id >= prism_overview_id && id <= prism_presets_id) {
        prism_tab = id;
        if (id == prism_depth_tab_id && !depth_busy) {
            depth_ready = DepthInstaller::ready(settings_path().parent_path());
            refresh_depth_storage();
            update_depth_button();
        }
        if (id == prism_presets_id) {
            load_prism_presets();
            update_prism_preset_buttons();
        }
        layout_prism();
        sync_home();
        InvalidateRect(window, nullptr, FALSE);
        for (auto control : prism_tabs) InvalidateRect(control, nullptr, FALSE);
        return;
    }
    switch (id) {
    case prism_power_id: prism_command(prism.enabled ? L"effects.off" : L"effects.on"); break;
    case prism_bloom_id: prism_command(prism.bloom ? L"bloom.off" : L"bloom.on"); break;
    case prism_particles_id: prism_command(prism.particles ? L"particles.off" : L"particles.on"); break;
    case prism_depth_id: prism_command(prism.depth ? L"depth.off" : L"depth.on"); break;
    case prism_import_id: choose_prism_asset(true); break;
    case prism_uninstall_id: manage_depth_engine(true); break;
    case prism_clear_cache_id: clear_depth_cache(); break;
    case prism_generate_id:
        if (removing_depth) break;
        if (depth_busy) depth_installer.cancel();
        else if (!depth_ready) manage_depth_engine(false);
        else prism_command(prism_depth_running ? L"depth.cancel" : L"depth.generate");
        break;
    case prism_lut_id: choose_prism_asset(false); break;
    case prism_lut_clear_id: prism_command(L"effects.lut"); break;
    case prism_reactive_id: prism_command(L"particles.reactive", prism.reactive ? L"off" : L"on"); break;
    case prism_invert_id: prism_command(L"depth.invert", prism.invert ? L"off" : L"on"); break;
    case prism_reset_id: prism_command(L"effects.reset"); break;
    case prism_save_id: prism_command(L"effects.save"); break;
    case prism_global_id: prism_command(L"effects.global"); break;
    case prism_undo_id: prism_restore(true); break;
    case prism_redo_id: prism_restore(false); break;
    case prism_apply_preset_id: {
        const auto name = selected_prism_preset();
        if (!name.empty()) prism_command(L"preset.apply", name);
        break;
    }
    case prism_new_preset_id:
    case prism_rename_preset_id:
    case prism_remove_preset_id: edit_prism_preset(id); break;
    }
}

void paint_prism(COLORREF card, COLORREF ink, COLORREF dim) {
    const float x = static_cast<float>(left);
    const float w = static_cast<float>(body);
    const float y = static_cast<float>(prism_top());
    const float column = (w - 20) / 2;
    const float x2 = x + column + 20;
    const auto scene = rect(x, 66, w, y - 118);
    canvas.box(scene, card, 14);
    if (!canvas.photo(current.thumbnail, scene, 14))
        canvas.label(L"Apply a wallpaper to preview effects", scene, 16, dim, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (prism_tab != prism_overview_id) {
        const float stride = static_cast<float>((body - 20) / 3 + 10);
        for (const auto& detail : prism_details) {
              if (prism_tab != detail.tab || (prism_tab == prism_depth_tab_id && !is_photo(status.clip))) continue;
            canvas.label(std::format(L"{}   {}", detail.label, detail.value(detail.position(prism))),
                rect(x + detail.column * stride, y + 46 * detail.row, stride - 10, 20), 14, ink);
        }
        if (prism_tab == prism_color_id && !prism.lut.empty())
            canvas.label(prism.lut.filename().native(), rect(x + 247, y + 100, w - 247, 35), 14, dim);
        if (prism_tab == prism_light_id)
            canvas.label(L"FPS", rect(x + 86, y, 36, 36), 14, ink);
        if (prism_tab == prism_presets_id) {
            const auto name_box = rect(x, y + 67, column, 36);
            canvas.box(name_box, high_contrast ? GetSysColor(COLOR_WINDOW) : field, 8);
            canvas.outline(name_box, high_contrast ? ink : GetFocus() == prism_preset_name ? focus_color : border, 8);
        }
        if (prism_tab == prism_depth_tab_id) {
            canvas.box(rect(x, y + 144, w, 42), card, 9);
            const float half = (w - 130) / 2;
            const auto engine = storage_task.valid() && !clearing_cache ? L"…" : depth_size(storage.engine);
            const auto cache = storage_task.valid() ? L"…" : depth_size(storage.cache);
            canvas.label(L"AI engine   " + engine, rect(x + 12, y + 144, half - 10, 42), 14, ink);
            canvas.label(L"Depth cache   " + cache, rect(x + 12 + half, y + 144, half - 8, 42), 14, ink);
            const auto setup = depth_busy ?
                std::format(L"Installing AI depth… {}%", depth_installer.progress()) :
                !depth_installer.error().empty() && !depth_ready ? L"Install failed. Click to retry." :
                L"155 MiB download · Runs locally";
            if (is_photo(status.clip)) {
                canvas.label(L"Camera", rect(x, y + 41, 76, 32), 14, ink);
                canvas.label(std::format(L"Depth strength   {}%", prism.strength), rect(x, y + 82, column, 27), 14, ink);
                const auto detail = prism_depth_running ? L"Generating a depth map…" :
                    prism.depth_map.empty() ? L"Generate or import a depth map." : prism.depth_map.filename().native();
                canvas.label(depth_ready ? detail : setup, rect(x2, y + 41, depth_ready ? column - 156 : column, 36), 14, dim);
            } else {
                canvas.label(depth_ready ? L"AI depth installed" : setup, rect(x + 162, y, depth_ready ? w - 318 : w - 162, 36), 14, ink);
                canvas.label(L"Apply a photo to generate or import a depth map.", rect(x, y + 41, w, 36), 14, dim);
            }
        }
        return;
    }
    canvas.label(L"Style", rect(x, y + 41, 76, 32), 14, ink);
    canvas.label(std::format(L"Brightness   {:+}", prism.brightness), rect(x, y + 82, column, 27), 14, ink);
    if (is_photo(status.clip)) {
        canvas.label(L"Camera", rect(x2, y + 41, 76, 32), 14, ink);
        canvas.label(std::format(L"Depth strength   {}%", prism.strength),
                     rect(x2, y + 82, column, 27), 14, ink);
    } else {
        canvas.label(L"Apply a photo to use depth and camera motion.", rect(x2, y + 8, column, 50), 14, dim);
    }
}
