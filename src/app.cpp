#include "gui.hpp"
#include "photo.hpp"
#include "prism_playback.hpp"
#include "profile_effects.hpp"
#include "prism_presets.hpp"
#include "prism_depth.hpp"
#include "library.hpp"
#include "resonance.hpp"
#include "native.hpp"
#include "pipe.hpp"
#include "playback_state.hpp"
#include "settings.hpp"

#include <dwmapi.h>
#include <mfapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <deque>
#include <mutex>
#include <map>
#include <iomanip>
#include <sstream>

namespace turbo {
namespace {

constexpr UINT command_message = WM_APP + 1;
constexpr UINT_PTR playback_timer = 1;
constexpr UINT_PTR exit_timer = 2;
constexpr UINT_PTR power_timer = 3;
constexpr ULONGLONG load_timeout = 8000;

Response failure(Result result, std::wstring error) {
    Response response;
    response.result = result;
    response.error = std::move(error);
    return response;
}

Coverage foreground_coverage(const Display& display) {
    const HWND foreground = GetForegroundWindow();
    if (!foreground || foreground == GetShellWindow() || !IsWindowVisible(foreground) || IsIconic(foreground))
        return Coverage::none;
    DWORD owner{};
    if (!GetWindowThreadProcessId(foreground, &owner) || owner == GetCurrentProcessId())
        return Coverage::none; // Keep the live preview moving in our own maximized controls.
    wchar_t cls[64]{};
    GetClassNameW(foreground, cls, static_cast<int>(std::size(cls)));
    const std::wstring_view class_name(cls);
    if (class_name == L"Progman" || class_name == L"WorkerW" || class_name == L"Shell_TrayWnd" ||
        class_name == L"Shell_SecondaryTrayWnd") return Coverage::none;
    DWORD cloaked{};
    if (SUCCEEDED(DwmGetWindowAttribute(foreground, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return Coverage::none;
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(foreground, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(foreground, &bounds)) return Coverage::none;
    return window_coverage(bounds, display, IsZoomed(foreground) != FALSE);
}

std::filesystem::path local_clip(const std::filesystem::path& path) {
    const auto prefix = path.native();
    if (!path.is_absolute() || prefix.starts_with(L"\\\\") || GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE) {
        throw std::runtime_error("Choose a wallpaper on a local drive.");
    }
    if (!supported_wallpaper(path)) throw std::runtime_error("Choose an MP4, JPEG, PNG, BMP or TIFF.");
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("The selected wallpaper could not be found.");
    return path.lexically_normal();
}

unsigned policy_number(std::wstring_view value, unsigned minimum, unsigned maximum, const wchar_t* label) {
    if (value.empty()) throw std::invalid_argument(utf8(std::wstring(L"Enter a value for ") + label + L'.'));
    unsigned number{};
    for (const wchar_t character : value) {
        if (character < L'0' || character > L'9')
            throw std::invalid_argument(utf8(std::wstring(label) + L" must be a whole number."));
        const auto digit = static_cast<unsigned>(character - L'0');
        if (number > (maximum - digit) / 10)
            throw std::invalid_argument(utf8(std::wstring(label) + L" is too large."));
        number = number * 10 + digit;
    }
    if (number < minimum || number > maximum)
        throw std::invalid_argument(utf8(std::wstring(label) + L" must be " + std::to_wstring(minimum) + L"\u2013" +
                                     std::to_wstring(maximum) + L'.'));
    return number;
}

Profile parse_profile(std::wstring_view value) {
    if (value == L"original") return Profile::original;
    if (value == L"balanced") return Profile::balanced;
    if (value == L"eco") return Profile::eco;
    throw std::invalid_argument("Choose original, balanced or eco.");
}

bool policy_switch(std::wstring_view value) {
    if (value == L"on") return true;
    if (value == L"off") return false;
    throw std::invalid_argument("Use on or off.");
}

PowerSource current_power_source() {
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status)) return PowerSource::unknown;
    if (status.ACLineStatus == 1) return PowerSource::ac;
    if (status.ACLineStatus == 0) return PowerSource::battery;
    return PowerSource::unknown;
}

std::wstring_view playback_token(Playback playback) {
    switch (playback) {
    case Playback::stopped: return L"stopped";
    case Playback::loading: return L"loading";
    case Playback::playing: return L"playing";
    case Playback::paused: return L"paused";
    case Playback::suspended: return L"suspended";
    case Playback::error: return L"error";
    }
    return L"unknown";
}

std::wstring suspension_code(const Conditions& conditions) {
    if (conditions.locked) return L"locked";
    if (conditions.asleep) return L"sleep";
    if (conditions.display_off) return L"display-off";
    if (conditions.display_missing) return L"display-missing";
    if (!conditions.play_during_fullscreen) {
        if (conditions.coverage == Coverage::fullscreen) return L"fullscreen";
        if (conditions.coverage == Coverage::maximized) return L"maximized";
    }
    if (conditions.idle_black) return L"idle-black";
    return L"none";
}

std::wstring_view care_token(CarePhase phase) {
    switch (phase) {
    case CarePhase::off: return L"off";
    case CarePhase::active: return L"active";
    case CarePhase::dimmed: return L"dimmed";
    case CarePhase::black: return L"black";
    }
    return L"off";
}

class App {
public:
    explicit App(HINSTANCE instance) : instance_(instance), path_(settings_path()), displays_(displays()),
        taskbar_created_(RegisterWindowMessageW(L"TaskbarCreated")) {
        try {
            settings_ = load_settings(path_);
        } catch (const std::exception& error) {
            last_error_ = wide(error.what());
        }
        try {
            const auto policy = load_policy(policy_path());
            policy_ = policy.preferences;
            if (policy.state == PolicyFileState::malformed)
                policy_error_ = L"Your performance and OLED preferences could not be read. Safe defaults are active; "
                                L"use policy reset to replace the file. " + policy.error;
            else if (policy.state == PolicyFileState::newer)
                policy_error_ = policy.error +
                                L" Safe defaults are active; use policy reset to replace the file.";
        } catch (const std::exception& error) {
            policy_error_ = L"Your performance and OLED preferences could not be read. " + wide(error.what());
        }
        try {
            library_ = std::make_unique<Library>(path_.parent_path(), settings_.clip);
            library_->install_scenes(instance_);
            prism_ = load_prism(settings_.clip, &prism_override_);
        } catch (const std::exception& error) {
            library_error_ = wide(error.what());
        }
        try {
            startup_ = startup_enabled();
        } catch (const std::exception& error) {
            last_error_ = wide(error.what());
        }
        power_source_ = current_power_source();
        update_policy_state();
        WNDCLASSW cls{};
        cls.lpfnWndProc = window_proc;
        cls.hInstance = instance_;
        cls.lpszClassName = L"TurboWallpaper.Controller";
        check_win(RegisterClassW(&cls) != 0, "Register TurboWallpaper controller");
        window_ = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0,
                                  nullptr, nullptr, instance_, this);
        check_win(window_ != nullptr, "Start TurboWallpaper controller");
    }

    ~App() {
        pipe_.reset();
        gui_.reset();
        pending_.reset();
        video_.reset();
        if (power_) UnregisterPowerSettingNotification(power_);
        if (window_) {
            WTSUnRegisterSessionNotification(window_);
            DestroyWindow(window_);
        }
    }

    int run(bool show, bool at_sign_in) {
        gui_ = std::make_unique<Gui>(instance_,
            [this](const Request& request) { return execute(request, {}); },
            [this](HomePreview view) { if (video_) video_->mirror(view); });
        WTSRegisterSessionNotification(window_, NOTIFY_FOR_THIS_SESSION);
        power_ = RegisterPowerSettingNotification(window_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
        pipe_ = std::make_unique<PipeServer>([this](const Request& request, HANDLE stopping) {
            return submit(request, stopping);
        });
        if (at_sign_in && startup_ && settings_.play_on_start && !settings_.clip.empty()) {
            intent_ = Intent::playing;
            tick();
        }
        refresh();
        if (show) gui_->show();
        MSG message{};
        for (;;) {
            HANDLE events[2]{};
            const auto audio = video_ ? effects_.wake() : nullptr;
            DWORD count{};
            if (audio) events[count++] = audio;
            if (prism_timer_) events[count++] = prism_timer_->get();
            if (count) {
                const auto signal = MsgWaitForMultipleObjectsEx(count, events, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (signal == WAIT_FAILED) return 1;
                if (signal < WAIT_OBJECT_0 + count) {
                    if (events[signal - WAIT_OBJECT_0] == audio) {
                        if (effects_.render(*video_) && gui_)
                            gui_->preview(effects_.frame(), effects_.alpha(), effects_.colors());
                    } else render_prism();
                }
                if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) continue;
                if (message.message == WM_QUIT) break;
            } else {
                const auto result = GetMessageW(&message, nullptr, 0, 0);
                if (result < 0) return 1;
                if (!result) break;
            }
            if (gui_->handle_message(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return static_cast<int>(message.wParam);
    }

private:
    using Completion = std::function<void(Response)>;

    struct Job {
        explicit Job(const Request& request) : request(request), done(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
        Request request;
        Response response;
        Handle done;
    };

    struct Pending {
        std::unique_ptr<Video> video;
        Settings settings;
        Completion completed;
        ULONGLONG expires{};
        bool restore{};
        bool path_switch{};
    };

    const Display* find_display(std::wstring_view id) const {
        if (id.empty()) return displays_.empty() ? nullptr : &displays_.front();
        const auto found = std::ranges::find(displays_, id, &Display::id);
        return found == displays_.end() ? nullptr : &*found;
    }

    Conditions conditions(const Display* display) const {
        const auto coverage = display && !settings_.play_during_fullscreen && !locked_ && !sleeping_ && !display_off_
            ? foreground_coverage(*display) : Coverage::none;
        return {locked_, sleeping_, display_off_, !display, coverage,
                settings_.play_during_fullscreen, care_decision_.black};
    }

    void update_policy_state() {
        const auto previous = profile_state_.effective;
        profile_state_ = resolve_profile(policy_, power_source_);
        effects_.apply_limits(profile_limits(profile_state_.effective));
        if (previous != profile_state_.effective && (video_ || pending_)) profile_dirty_ = true;
        if (policy_.care.enabled && !care_started_) {
            reset_care_grace();
            care_started_ = true;
        } else if (!policy_.care.enabled) {
            care_started_ = false;
            care_preview_until_ = 0;
        }
        if (!policy_.care.enabled) {
            care_decision_ = {};
            care_decision_.dim_percent = policy_.care.dim_percent;
            care_decision_.shift_available = policy_.care.shift;
        } else if (care_decision_.phase == CarePhase::off) {
            care_decision_.phase = CarePhase::active;
            care_decision_.reason = L"active";
            care_decision_.dim_percent = policy_.care.dim_percent;
            care_decision_.shift_available = policy_.care.shift && settings_.fit == Fit::fill;
        }
        if (!policy_.care.shift) {
            care_shift_step_ = 0;
            care_shift_accum_ms_ = 0;
        }
        if (profile_dirty_ && video_ && !pending_) apply_profile_change();
    }

    void reset_care_grace() {
        const auto now = GetTickCount64();
        care_last_input_ms_ = now;
        care_active_since_ms_ = now;
        care_check_at_ = 0;
        care_input_initialized_ = false;
        care_input_known_ = true;
        care_shift_step_ = 0;
        care_shift_accum_ms_ = 0;
        care_last_tick_ms_ = now;
    }

    void update_care() {
        const auto now = GetTickCount64();
        if (!policy_.care.enabled) {
            if (care_decision_.phase != CarePhase::off) {
                care_decision_ = {};
                care_decision_.dim_percent = policy_.care.dim_percent;
                apply_care();
            }
            care_preview_until_ = 0;
            care_was_black_ = false;
            return;
        }
        if (!video_) {
            care_decision_ = {};
            care_decision_.phase = CarePhase::active;
            care_decision_.dim_percent = policy_.care.dim_percent;
            care_decision_.reason = L"waiting for wallpaper";
            apply_care();
            return;
        }
        if (care_preview_until_ && now >= care_preview_until_) care_preview_until_ = 0;
        const bool preview = care_preview_until_ > now;
        const auto* display = find_display(settings_.display_id);
        const bool hard_blocked = !external_suspension(conditions(display)).empty();
        const bool eligible = intent_ == Intent::playing && !hard_blocked;

        bool activity{};
        if ((eligible || care_decision_.black) && now >= care_check_at_) {
            LASTINPUTINFO input{sizeof(input), 0};
            if (GetLastInputInfo(&input)) {
                if (const auto idle = idle_from_ticks(GetTickCount(), input.dwTime)) {
                    const auto last = now >= *idle ? now - *idle : 0;
                    if (care_input_initialized_ &&
                        (last > care_last_input_ms_ + 1500 || last + 1500 < care_last_input_ms_))
                        activity = true;
                    care_last_input_ms_ = last;
                    care_input_initialized_ = true;
                    care_input_known_ = true;
                } else {
                    care_input_known_ = false;
                }
            } else {
                care_input_known_ = false;
            }
            care_check_at_ = care_decision_.phase == CarePhase::active ? now + 1000 : now + 250;
        }

        if (!eligible) {
            // Manual pause, lock, sleep, display-off and fullscreen keep the
            // current tint frozen. A blackout still watches for input so a
            // paused frame can be revealed without starting playback.
            if (care_decision_.black && (activity || !care_input_known_)) {
                care_decision_ = {};
                care_decision_.phase = CarePhase::active;
                care_decision_.dim_percent = policy_.care.dim_percent;
                care_decision_.reason = L"activity";
                apply_care();
            }
            return;
        }

        const auto elapsed = now - care_last_tick_ms_;
        if (care_decision_.phase != CarePhase::black) {
            care_shift_accum_ms_ += std::min<uint64_t>(elapsed, 1000);
            if (care_shift_accum_ms_ >= 60000) {
                care_shift_step_ = (care_shift_step_ + 1) % shift_cycle;
                care_shift_accum_ms_ = 0;
            }
        } else {
            care_shift_accum_ms_ = 0;
        }
        care_last_tick_ms_ = now;

        CareInputs input;
        input.now_ms = now;
        input.last_input_ms = care_last_input_ms_;
        input.active_since_ms = care_active_since_ms_;
        input.shift_step = care_shift_step_;
        input.input_known = care_input_known_;
        input.eligible = true;
        input.fill = settings_.fit == Fit::fill;
        input.preview = preview;
        auto next = resolve_care(policy_.care, input);
        if (care_failed_ && (next.dim || next.black || next.shift_active)) {
            next = {};
            next.phase = CarePhase::active;
            next.dim_percent = policy_.care.dim_percent;
            next.reason = L"care unavailable";
        }
        care_decision_ = next;
        apply_care();
    }

    void apply_care() {
        if (!video_) {
            care_applied_valid_ = false;
            return;
        }
        const bool dim = policy_.care.enabled && care_decision_.phase == CarePhase::dimmed;
        const bool black = policy_.care.enabled && care_decision_.phase == CarePhase::black && !care_failed_;
        const bool shift = policy_.care.enabled && policy_.care.shift && care_decision_.shift_active &&
            settings_.fit == Fit::fill && !black;
        const auto x = shift ? care_decision_.shift_x : 0;
        const auto y = shift ? care_decision_.shift_y : 0;
        if (care_applied_valid_ && care_applied_dim_ == dim && care_applied_black_ == black &&
            care_applied_shift_ == shift && care_applied_percent_ == care_decision_.dim_percent &&
            care_applied_x_ == x && care_applied_y_ == y)
            return;
        if (!video_->care(dim, care_decision_.dim_percent, black, shift, x, y)) {
            care_failed_ = true;
            care_decision_ = {};
            care_decision_.phase = CarePhase::active;
            care_decision_.dim_percent = policy_.care.dim_percent;
            care_decision_.reason = L"care unavailable";
            care_was_black_ = false;
            // Best-effort reset of any earlier tint or shift, then latch the
            // failure until a configuration, surface or scene change instead
            // of retrying every tick.
            video_->care(false, policy_.care.dim_percent, false, false, 0, 0);
            care_applied_valid_ = true;
            care_applied_dim_ = care_applied_black_ = care_applied_shift_ = false;
            care_applied_percent_ = care_decision_.dim_percent;
            care_applied_x_ = care_applied_y_ = 0;
            return;
        }
        care_applied_valid_ = true;
        care_applied_dim_ = dim;
        care_applied_black_ = black;
        care_applied_shift_ = shift;
        care_applied_percent_ = care_decision_.dim_percent;
        care_applied_x_ = x;
        care_applied_y_ = y;
        if (black) care_was_black_ = true;
    }

    void attach_policy(Response& result) const {
        auto& profile = result.profile;
        const auto limits = profile_limits(profile_state_.effective);
        profile.available = true;
        profile.selected = profile_state_.selected;
        profile.effective = profile_state_.effective;
        profile.battery_override = profile_state_.battery_override;
        profile.power = profile_state_.power;
        profile.reason = profile_state_.reason;
        profile.effects_fps_cap = limits.effects_fps;
        profile.visualizer_fps_cap = limits.visualizer_fps;
        profile.particle_cap = limits.particle_cap;
        auto& care = result.care;
        care.available = true;
        care.enabled = policy_.care.enabled;
        care.phase = policy_.care.enabled ? care_decision_.phase : CarePhase::off;
        care.dim_after_minutes = policy_.care.dim_minutes;
        care.dim_percent = policy_.care.dim_percent;
        care.black_after_minutes = policy_.care.black_minutes;
        care.shift_enabled = policy_.care.shift;
        care.shift_active = policy_.care.enabled && care_decision_.shift_active;
        care.shift_available = policy_.care.shift && settings_.fit == Fit::fill;
        care.offset_x = care_decision_.shift_x;
        care.offset_y = care_decision_.shift_y;
        care.reason = policy_.care.enabled ? std::wstring(care_decision_.reason) : L"disabled";
        result.policy_error = policy_error_;
    }

    void diagnostic_event(DiagnosticEventCode code) {
        const auto now = GetTickCount64();
        if (!diagnostic_events_.empty() && diagnostic_events_.back().code == code) {
            diagnostic_events_.back().at_ms = now;
            return;
        }
        if (diagnostic_events_.size() >= 32) diagnostic_events_.pop_front();
        diagnostic_events_.push_back({now, code});
    }

    void attach_diagnostics(Response& result) {
        const auto sample = sample_process();
        auto& diagnostics = result.diagnostics;
        diagnostics.available = true;
        diagnostics.controller_created_at = sample.created_at;
        diagnostics.sampled_at_ms = sample.sampled_at_ms;
        diagnostics.uptime_ms = sample.uptime_ms;
        diagnostics.cpu_time_100ns = sample.cpu_time_100ns;
        diagnostics.working_set_bytes = sample.working_set_bytes;
        diagnostics.private_bytes = sample.private_bytes;
        diagnostics.cpu_count = sample.cpu_count;
        const auto* display = find_display(settings_.display_id);
        const auto conditions_now = conditions(display);
        diagnostics.playback_state = std::wstring(playback_token(result.status.playback));
        diagnostics.suspension_code = suspension_code(conditions_now);
        diagnostics.fit = settings_.fit == Fit::fill ? L"fill" : L"contain";
        diagnostics.display_number = result.status.display.value_or(0);
        diagnostics.media_kind = !video_ ? L"none" : video_->is_photo() ? L"photo" : L"video";
        diagnostics.render_path = !video_ ? L"idle" : video_->is_photo() ? L"photo" :
            video_->processed() ? L"processed-video" : L"native-video";
        diagnostics.width = video_ ? video_->width() : 0;
        diagnostics.height = video_ ? video_->height() : 0;
        if (video_) diagnostics.source_fps = video_->source_fps();
        diagnostics.rendered = result.status.frames.rendered;
        diagnostics.dropped = result.status.frames.dropped;
        diagnostics.prism_frames = result.prism_frames;
        diagnostics.visualizer_frames = result.visual_frames;
        diagnostics.renderer_generation = renderer_generation_;
        diagnostics.selected_profile = std::wstring(profile_name(profile_state_.selected));
        diagnostics.effective_profile = std::wstring(profile_name(profile_state_.effective));
        diagnostics.power_source = std::wstring(power_name(profile_state_.power));
        diagnostics.care_phase = std::wstring(care_token(result.care.phase));
        diagnostics.dim_percent = result.care.dim_percent;
        diagnostics.shift_x = result.care.offset_x;
        diagnostics.shift_y = result.care.offset_y;
        diagnostics.shift_enabled = result.care.shift_enabled;
        diagnostics.dim_after_minutes = policy_.care.dim_minutes;
        diagnostics.black_after_minutes = policy_.care.black_minutes;
        diagnostics.audio_requested = effects_.capture_requested();
        diagnostics.audio_active = effects_.capturing();
        diagnostics.audio_available = result.audio.available;
        diagnostics.audio_silent = result.audio.silent;
        diagnostics.audio_rendering = result.rendering;
        diagnostics.effect_fps = effects_.effective_fps();
        if (result.audio.available && result.packet_age_us) diagnostics.packet_age_us = result.packet_age_us;
        diagnostics.fallback = !result.prism_error.empty() &&
                result.prism_error.find(L"native") != std::wstring::npos ? L"native-fallback" :
            video_ && (!video_->care_error().empty() || care_failed_) ? L"care-cover" : L"none";
        const auto now = sample.sampled_at_ms;
        for (const auto& mark : diagnostic_events_) {
            DiagnosticEvent event;
            event.age_ms = now > mark.at_ms ? now - mark.at_ms : 0;
            event.code = mark.code;
            diagnostics.events.push_back(event);
        }
        if (last_diagnostics_) measure_interval(*last_diagnostics_, diagnostics);
        last_diagnostics_ = diagnostics;
        result.diagnostics = std::move(diagnostics);
    }

    void note_runtime_transitions() {
        const auto* display = find_display(settings_.display_id);
        const auto code = suspension_code(conditions(display));
        if (last_suspension_code_ != code) {
            if (code == L"locked") diagnostic_event(DiagnosticEventCode::suspended_locked);
            else if (code == L"sleep") diagnostic_event(DiagnosticEventCode::suspended_sleep);
            else if (code == L"display-off") diagnostic_event(DiagnosticEventCode::suspended_display_off);
            else if (code == L"display-missing") diagnostic_event(DiagnosticEventCode::suspended_display_missing);
            else if (code == L"fullscreen") diagnostic_event(DiagnosticEventCode::suspended_fullscreen);
            else if (code == L"maximized") diagnostic_event(DiagnosticEventCode::suspended_maximized);
            else if (code == L"idle-black") diagnostic_event(DiagnosticEventCode::suspended_idle_black);
            else if (last_suspension_code_ != L"none" && last_suspension_code_ != L"initial")
                diagnostic_event(DiagnosticEventCode::resumed);
            last_suspension_code_ = code;
        }
        const auto phase = policy_.care.enabled ? care_decision_.phase : CarePhase::off;
        if (phase != last_care_phase_) {
            if (phase == CarePhase::dimmed) diagnostic_event(DiagnosticEventCode::care_dimmed);
            else if (phase == CarePhase::black) diagnostic_event(DiagnosticEventCode::care_black);
            else if (phase == CarePhase::active && last_care_phase_ != CarePhase::off)
                diagnostic_event(DiagnosticEventCode::care_active);
            last_care_phase_ = phase;
        }
    }

    void update_policy(const Request& request) {
        const auto& option = request.option;
        if (option == L"profile.status" || option == L"oled.status") return;
        if (!policy_error_.empty() && option != L"policy.reset")
            throw std::runtime_error("The policy file could not be read. Use policy reset to replace it before changing "
                                     "performance or OLED settings.");
        auto candidate = policy_;
        if (option == L"profile.set") {
            candidate.profile = parse_profile(request.value);
        } else if (option == L"profile.battery") {
            const bool enabled = policy_switch(request.value);
            // Read the current source when enabling the override so a stale
            // startup sample or a missed notification cannot delay Eco.
            if (enabled) update_power_source();
            candidate.battery_eco = enabled;
        } else if (option == L"profile.reset") {
            candidate.profile = Profile::original;
            candidate.battery_eco = false;
        } else if (option == L"policy.reset") {
            save_policy(policy_path(), PolicyPreferences{});
            policy_ = {};
            policy_error_.clear();
            care_preview_until_ = 0;
            care_failed_ = false;
            update_policy_state();
            update_care();
            if (video_) apply_care();
            return;
        } else if (option == L"oled.on" || option == L"oled.off") {
            if (!request.value.empty()) throw std::invalid_argument("Unexpected OLED argument.");
            candidate.care.enabled = option == L"oled.on";
        } else if (option == L"oled.dim-after") {
            candidate.care.dim_minutes = request.value == L"off" ? 0 :
                policy_number(request.value, 1, 120, L"Dim after");
        } else if (option == L"oled.dim-amount") {
            candidate.care.dim_percent = policy_number(request.value, 10, 80, L"Dim amount");
        } else if (option == L"oled.black-after") {
            candidate.care.black_minutes = request.value == L"off" ? 0 :
                policy_number(request.value, 2, 240, L"Black after");
        } else if (option == L"oled.shift") {
            candidate.care.shift = policy_switch(request.value);
        } else if (option == L"oled.reset") {
            candidate.care = {};
        } else if (option == L"oled.preview") {
            if (!request.value.empty()) throw std::invalid_argument("Unexpected OLED argument.");
            if (!policy_.care.enabled) throw std::runtime_error("Turn on OLED care before previewing dimming.");
            care_preview_until_ = GetTickCount64() + 5000;
            update_care();
            return;
        } else {
            throw std::invalid_argument("Unknown performance or OLED option.");
        }
        validate_policy(candidate);
        if (candidate != policy_) save_policy(policy_path(), candidate);
        policy_ = candidate;
        policy_error_.clear();
        care_failed_ = false;
        if (!policy_.care.enabled) care_preview_until_ = 0;
        update_policy_state();
        update_care();
        if (video_) apply_care();
    }

    Response snapshot(bool include_frames = false) const {
        Response result;
        result.displays = displays_;
        auto& status = result.status;
        const auto& settings = pending_ ? pending_->settings : settings_;
        const auto* display = find_display(settings.display_id);
        const auto blocked = conditions(display);
        status.playback = playback_state(intent_, pending_.has_value(), video_ != nullptr, !last_error_.empty(), blocked);
        status.clip = settings.clip;
        if (display) status.display = display->number;
        status.fit = settings.fit;
        status.launch_at_sign_in = startup_;
        status.play_during_fullscreen = settings_.play_during_fullscreen;
        if (status.playback == Playback::suspended) status.reason = suspension(blocked);
        status.last_error = last_error_;
        if (library_) library_->status(result, settings_.clip);
        else result.library_error = library_error_;
        effects_.status(result);
        result.prism_state = serialize_prism(prism_);
        result.prism_overridden = prism_override_;
        result.prism_error = !prism_error_.empty() ? prism_error_ :
                             video_ ? std::wstring(video_->prism_error()) : L"";
        result.prism_path = !video_ ? L"idle" : video_->is_photo() ? L"photo" :
                            video_->processed() ? L"processed-video" : L"native-video";
        result.prism_frames = prism_frames_;
        result.prism_depth_running = depth_job_.running();
        if (include_frames && video_) status.frames = video_->frames();
        return result;
    }

    void refresh() {
        auto state = snapshot();
        attach_policy(state);
        if (library_) effects_.select(library_->db(), state.current);
        const bool playing = intent_ == Intent::playing &&
            suspension(conditions(find_display(settings_.display_id))).empty();
        // Invalidate rate samples even if a pause and resume happen between polls.
        if (playing != was_playing_) {
            ++renderer_generation_;
            was_playing_ = playing;
        }
        const auto runtime = effective_prism();
        effects_.sync(video_.get(), playing, prism_audio_needed(runtime, video_ && video_->is_photo()));
        sync_prism_timer(playing, runtime);
        effects_.status(state);
        if (gui_) gui_->refresh(state);
        // Refreshing the visible page may have requested missing thumbnails.
        if (library_ && !state.importing) library_->status(state, settings_.clip);
        if (state.importing || pending_ || depth_job_.running() ||
            needs_playback_tick(intent_, video_ != nullptr, recovery_attempts_ < 3, care_decision_.black)) {
            if (!timer_running_) {
                SetTimer(window_, playback_timer, 250, nullptr);
                timer_running_ = true;
            }
        } else if (timer_running_) {
            KillTimer(window_, playback_timer);
            timer_running_ = false;
        }
    }

    Response submit(const Request& request, HANDLE stopping) {
        auto job = std::make_shared<Job>(request);
        check_win(static_cast<bool>(job->done), "Create command completion event");
        {
            std::lock_guard guard(queue_mutex_);
            jobs_.push_back(job);
        }
        check_win(PostMessageW(window_, command_message, 0, 0), "Send command to the wallpaper controller");
        const HANDLE events[]{job->done.get(), stopping};
        if (WaitForMultipleObjects(2, events, FALSE, 14000) != WAIT_OBJECT_0) {
            return failure(Result::unavailable, L"TurboWallpaper did not finish the command.");
        }
        return job->response;
    }

    void run_jobs() {
        std::vector<std::shared_ptr<Job>> jobs;
        {
            std::lock_guard guard(queue_mutex_);
            jobs.swap(jobs_);
        }
        for (const auto& job : jobs) {
            execute(job->request, [job](Response response) {
                job->response = std::move(response);
                SetEvent(job->done.get());
            });
        }
    }

    PrismSettings restored_prism(const std::wstring& value) const {
        auto settings = parse_prism(value);
        // Cache eviction and manual clears must not break a saved wallpaper or undo.
        std::error_code ec;
        if (settings.depth_map.parent_path() == path_.parent_path() / L"depth-cache" &&
            !std::filesystem::exists(settings.depth_map, ec) && !ec) {
            settings.depth_map.clear();
            settings.depth = false;
        }
        return settings;
    }

    PrismSettings load_prism(const std::filesystem::path& clip, bool* overridden = nullptr) {
        if (!library_) return {};
        const auto id = clip.empty() ? 0 : library_->db().lookup(clip).id;
        const auto per = id ? library_->db().preference(L"prism:" + std::to_wstring(id)) : L"";
        if (overridden) *overridden = !per.empty();
        return restored_prism(per.empty() ? library_->db().preference(L"prism") : per);
    }

    PrismSettings limited_prism(PrismSettings settings) const {
        apply_prism_limits(settings, profile_limits(profile_state_.effective));
        return settings;
    }

    PrismSettings effective_prism() const {
        if (prism_compare_) return {};
        return limited_prism(prism_);
    }

    bool wants_processed(const PrismSettings& settings) const {
        return !profile_limits(profile_state_.effective).native_video && prism_video_processing(settings);
    }

    void apply_profile_change() {
        if (!video_ || pending_) return;
        if (intent_ != Intent::playing || !suspension(conditions(find_display(settings_.display_id))).empty())
            return;
        profile_dirty_ = false;
        const auto active = effective_prism();
        // There will be no further overlay presents to erase a fog-only layer in Eco.
        if (!particle_overlay_needed(active)) video_->clear_particles();
        if (video_->is_photo()) {
            video_->grade(grade_settings(active), active.enabled ? active.lut : std::filesystem::path{});
            video_->render(0, 0, 0, active.invert, 0,
                active.enabled && active.depth ? active.depth_of_field / 100.f : 0.f);
            return;
        }
        const bool desired = wants_processed(active);
        if (video_->processed() == desired) {
            if (video_->processed())
                video_->grade(grade_settings(active), active.enabled ? active.lut : std::filesystem::path{});
            return;
        }
        try {
            if (const auto* display = find_display(settings_.display_id))
                begin(settings_, *display, {}, true, false, true);
        } catch (const std::exception& error) {
            prism_error_ = L"Using the current video path. " + wide(error.what());
            diagnostic_event(DiagnosticEventCode::native_fallback);
        }
    }

    bool update_power_source() {
        const auto next = current_power_source();
        if (next == power_source_) return false;
        power_source_ = next;
        diagnostic_event(next == PowerSource::battery ? DiagnosticEventCode::power_battery :
                         next == PowerSource::ac ? DiagnosticEventCode::power_ac : DiagnosticEventCode::none);
        return true;
    }

    void refresh_power() {
        power_check_at_ = 0;
        if (!update_power_source()) return;
        update_policy_state();
        refresh();
    }

    void configure_prism(Video& video, const PrismSettings& settings) {
        if (video.is_photo() && settings.enabled && settings.depth)
            video.depth_map(settings.depth_map);
        video.grade(grade_settings(settings), settings.enabled ? settings.lut : std::filesystem::path{});
    }

    void begin(Settings settings, const Display& display, Completion done, bool restore,
               bool native_only = false, bool path_switch = false) {
        const auto clip = local_clip(settings.clip);
        if (!native_only) prism_error_.clear();
        if (depth_job_.running() && depth_job_.source() != clip) depth_job_.cancel();
        PrismSettings options;
        try { options = path_switch ? effective_prism() : limited_prism(load_prism(clip)); }
        catch (const std::exception& e) { prism_error_ = wide(e.what()); }
        const bool processed = !native_only && !is_photo(clip) && wants_processed(options);
        std::unique_ptr<Video> video;
        try {
            video = std::make_unique<Video>(clip, display, settings.fit, processed);
            configure_prism(*video, options);
        } catch (const std::exception& e) {
            if (path_switch) throw;
            prism_error_ = wide(e.what());
            if (processed) video = std::make_unique<Video>(clip, display, settings.fit);
            else if (!video) throw;
        }
        pending_.emplace(Pending{std::move(video), std::move(settings), std::move(done),
                                 GetTickCount64() + load_timeout, restore, path_switch});
        last_error_.clear();
    }

    void sync_prism_timer(bool playing, const PrismSettings& s) {
        const bool motion = s.enabled && ((s.depth && s.camera_mode != L"still" && video_ && video_->is_photo()) ||
                            particle_overlay_needed(s) || (s.reactive && s.bloom));
        const unsigned interval = playing && video_ && !prism_failed_ && (motion || video_->processed())
            ? (video_->processed() ? 8u : (1000u + s.fps / 2) / s.fps) : 0;
        if (interval == prism_interval_) return;
        prism_timer_.reset();
        prism_interval_ = 0;
        prism_last_ = std::chrono::steady_clock::now();
        prism_overlay_at_ = prism_last_;
        if (!interval) return;
        auto timer = std::make_unique<Handle>(CreateWaitableTimerExW(nullptr, nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
        LARGE_INTEGER soon{};
        soon.QuadPart = -10000;
        if (!*timer || !SetWaitableTimer(timer->get(), &soon, static_cast<LONG>(interval), nullptr, nullptr, FALSE)) {
            prism_error_ = L"Could not schedule GPU wallpaper frames.";
            prism_failed_ = true;
            return;
        }
        prism_timer_ = std::move(timer);
        prism_interval_ = interval;
    }

    void render_prism() {
        const auto s = effective_prism();
        if (!video_ || intent_ != Intent::playing || prism_failed_ ||
            !suspension(conditions(find_display(settings_.display_id))).empty()) return;
        const auto now = std::chrono::steady_clock::now();
        prism_time_ += std::min(std::chrono::duration<double>(now - prism_last_).count(), .1);
        prism_last_ = now;
        try {
            const auto frame = s.reactive || s.camera_mode == L"music" ? effects_.audio_frame() : AudioFrame{};
            const float previous_bass = prism_bass_;
            prism_bass_ = .88f * prism_bass_ + .12f * (frame.silent ? 0.f : frame.bass);
            if (prism_bass_ < .001f) prism_bass_ = 0;
            const bool bloom_moved = s.enabled && s.reactive && s.bloom &&
                                     std::abs(prism_bass_ - previous_bass) > .0002f;
            if (bloom_moved) {
                auto grade = grade_settings(s);
                grade.bloom_intensity = std::min(1.f, grade.bloom_intensity * (1.f + .35f * prism_bass_));
                video_->grade(grade, s.lut);
            }
            const float phase = static_cast<float>(prism_time_ * (6.283185307 / 45.));
            float x{}, y{}, zoom{};
            if (video_->is_photo() && s.enabled && s.depth && s.camera_mode != L"still") {
                x = .015f * std::sin(phase);
                y = .008f * std::sin(phase * 2);
                if (s.camera_mode == L"orbit") y = .008f * std::cos(phase);
                if (s.camera_mode == L"breathing") {
                    zoom = .018f * (1 + std::sin(phase));
                    x = 0;
                    y = 0;
                }
                if (s.camera_mode == L"music") {
                    x *= prism_bass_;
                    y *= prism_bass_;
                }
                if (s.camera_mode == L"mouse" || s.camera_mode == L"hybrid") {
                    POINT mouse{};
                    const auto* display = find_display(settings_.display_id);
                    if (display && GetCursorPos(&mouse)) {
                        const auto& r = display->bounds;
                        const auto horizontal = std::clamp(2.f * (mouse.x-r.left)/(r.right-r.left)-1.f,-1.f,1.f);
                        const auto vertical = std::clamp(2.f * (mouse.y-r.top)/(r.bottom-r.top)-1.f,-1.f,1.f);
                        const bool hybrid = s.camera_mode == L"hybrid";
                        prism_x_ = .85f * prism_x_ + .15f * (.015f * horizontal + (hybrid ? x/2 : 0));
                        prism_y_ = .85f * prism_y_ + .15f * (.008f * vertical + (hybrid ? y/2 : 0));
                        x = std::clamp(prism_x_, -.015f, .015f);
                        y = std::clamp(prism_y_, -.008f, .008f);
                    }
                }
            }
            bool presented{};
            if (video_->processed() || (video_->is_photo() && (bloom_moved || (s.enabled && s.depth &&
                s.camera_mode != L"still" && (s.camera_mode != L"mouse" ||
                std::abs(x-prism_draw_x_) + std::abs(y-prism_draw_y_) > .00008f))))) {
                presented = video_->render(x, y, s.strength / 100.f, s.invert, zoom, s.depth_of_field / 100.f);
                if (presented) { prism_draw_x_ = x; prism_draw_y_ = y; }
            }
            const bool overlay_due = now >= prism_overlay_at_;
            if (overlay_due && particle_overlay_needed(s)) {
                const auto frame_duration = std::chrono::nanoseconds(1000000000 / s.fps);
                prism_overlay_at_ = std::max(prism_overlay_at_ + frame_duration, now + frame_duration/2);
                auto particles = particle_settings(s, effects_.colors()[1]);
                if (!s.particles) particles.density = 0;
                if (s.reactive && !frame.silent) {
                    const auto count = effects_.bands();
                    const auto mid = frame.spectrum[count/2];
                    const auto treble = frame.spectrum[count*4/5];
                    particles.wind = std::min(100, particles.wind + int(mid * 18.f));
                    particles.glow = std::min(100u, particles.glow + unsigned(treble * 14.f));
                }
                presented |= video_->particles(particles, prism_time_, s.reactive ? prism_bass_ : 0.f, s.fog / 100.f);
            }
            if (presented) ++prism_frames_;
        } catch (const std::exception& e) {
            prism_error_ = wide(e.what());
            prism_failed_ = true;
            video_->clear_particles();
            if (video_->processed() && !pending_) {
                if (const auto* display = find_display(settings_.display_id))
                    begin(settings_, *display, {}, true, true, true);
            }
            sync_prism_timer(false, s);
        }
    }

    void check_prism_throughput(const Display& display) {
        if (!video_->processed()) {
            prism_measure_at_ = 0;
            prism_drop_windows_ = 0;
            return;
        }
        const auto now = GetTickCount64();
        if (now < prism_measure_at_) return;
        const auto count = video_->frames();
        if (prism_measure_at_ && count.rendered && count.dropped &&
            *count.rendered >= prism_last_presented_ && *count.dropped >= prism_last_dropped_) {
            const auto presented = *count.rendered - prism_last_presented_;
            const auto dropped = *count.dropped - prism_last_dropped_;
            if (presented + dropped > 20 && dropped * 100 > (presented + dropped) * 8)
                ++prism_drop_windows_;
            else prism_drop_windows_ = 0;
        } else prism_drop_windows_ = 0;
        prism_measure_at_ = now + (prism_measure_at_ ? 1000 : 2500);
        prism_last_presented_ = count.rendered.value_or(0);
        prism_last_dropped_ = count.dropped.value_or(0);
        if (prism_drop_windows_ >= 3 && !pending_) {
            try {
                begin(settings_, display, {}, true, true, true);
                prism_error_ = L"Using native video playback because grading could not keep up.";
                diagnostic_event(DiagnosticEventCode::native_fallback);
            } catch (const std::exception& error) {
                // Keep presenting the current stream if the replacement cannot open.
                prism_error_ = L"Native playback unavailable. " + wide(error.what());
            }
            prism_measure_at_ = 0;
            prism_drop_windows_ = 0;
        }
    }

    void update_prism(const Request& request) {
        const auto& option = request.option;
        if (option == L"depth.install" || option == L"depth.uninstall" ||
            option == L"depth.clear-cache" || option == L"depth.progress") {
            if (option != L"depth.progress" && (depth_job_.running() || pending_))
                throw std::runtime_error("Wait for loading or depth generation to finish first.");
            prism_message_ = gui_->depth_action(request);
            return;
        }
        if (!library_) throw std::runtime_error("Prism settings are unavailable.");
        if (option == L"effects.status") return;
        auto& db = library_->db();
        const auto item = settings_.clip.empty() ? LibraryItem{} : db.lookup(settings_.clip);
        const auto key = L"prism:" + std::to_wstring(item.id);
        auto updated = prism_;
        auto scope = prism_override_;
        if (option == L"depth.cancel") {
            depth_job_.cancel();
            return;
        }
        if (option == L"depth.generate") {
            if (gui_->depth_busy()) throw std::runtime_error("Wait for depth storage management to finish.");
            if (pending_ || !item.id) throw std::runtime_error("Choose a photo and wait for it to load.");
            const auto cached = depth_job_.begin(path_.parent_path(), settings_.clip);
            if (!cached.empty()) use_generated_depth(cached);
            return;
        }
        if (option.starts_with(L"preset.")) {
            std::map<std::wstring, std::wstring> presets;
            std::wistringstream stored(db.preference(L"prism-presets"));
            for (std::wstring name, settings; stored >> std::quoted(name) >> std::quoted(settings);)
                presets.emplace(std::move(name), std::move(settings));
            if (option == L"preset.list") {
                prism_message_.clear();
                for (const auto& preset : prism_presets) prism_message_ += std::wstring(preset.name) + L"\n";
                for (const auto& [name, settings] : presets) prism_message_ += name + L"\n";
                return;
            }
            const auto& name = request.value;
            if (name.empty() || name.size() > 80 || name.find_first_of(L"\r\n\t") != name.npos)
                throw std::invalid_argument("Use a preset name of 1–80 characters.");
            if (option == L"preset.apply") {
                if (const auto entry = presets.find(name); entry != presets.end()) {
                    updated = parse_prism(entry->second);
                    updated.depth_map = prism_.depth_map;
                } else apply_prism_preset(updated, name);
            } else if (option == L"preset.export") {
                if (const auto entry = presets.find(name); entry != presets.end())
                    prism_message_ = entry->second;
                else {
                    PrismSettings standalone;
                    apply_prism_preset(standalone, name);
                    prism_message_ = serialize_prism(standalone);
                }
                return;
            } else {
                if (std::ranges::any_of(prism_presets, [&](const auto& preset) { return preset.name == name; }))
                    throw std::invalid_argument("Choose a name distinct from the built-in presets.");
                if (option == L"preset.remove") presets.erase(name);
                else if (option == L"preset.rename") {
                    const auto target = request.query;
                    if (target.empty() || target.size() > 80 || target.find_first_of(L"\r\n\t") != target.npos ||
                        presets.contains(target) ||
                        std::ranges::any_of(prism_presets, [&](const auto& preset) { return preset.name == target; }))
                        throw std::invalid_argument("Choose an unused preset name.");
                    auto entry = presets.extract(name);
                    if (entry.empty()) throw std::invalid_argument("Custom preset was not found.");
                    entry.key() = target;
                    presets.insert(std::move(entry));
                } else if (option == L"preset.save" || option == L"preset.import") {
                    if (presets.size() >= 128 && !presets.contains(name))
                        throw std::runtime_error("Remove an existing preset before saving another.");
                    auto saved = option == L"preset.import" ? parse_prism(request.query) : prism_;
                    // Presets are portable. Asset paths belong to the wallpaper.
                    saved.depth_map.clear();
                    saved.lut.clear();
                    presets[name] = serialize_prism(saved);
                } else throw std::invalid_argument("Unknown preset command.");
                std::wostringstream serialized;
                for (const auto& [label, settings] : presets)
                    serialized << std::quoted(label) << L' ' << std::quoted(settings) << L' ';
                db.preference(L"prism-presets", serialized.str());
                return;
            }
        } else if (option == L"effects.compare") {
            if (request.value != L"on" && request.value != L"off") throw std::invalid_argument("Use on or off.");
            prism_compare_ = request.value == L"on";
        } else if (option == L"effects.save") {
            if (!item.id) throw std::runtime_error("Choose a wallpaper first.");
            scope = true;
        } else if (option == L"effects.global") {
            scope = false;
            updated = restored_prism(db.preference(L"prism"));
        } else if (option == L"effects.restore") {
            updated = restored_prism(request.value);
        } else if (option == L"effects.reset") {
            updated = {};
            updated.enabled = prism_.enabled;
            updated.particles = prism_.particles;
            updated.bloom = prism_.bloom;
            updated.depth = prism_.depth;
            updated.depth_map = prism_.depth_map;
        } else {
            set_prism(updated, option, request.value);
            if (option == L"effects.lut" && !updated.lut.empty()) {
                if (GetDriveTypeW(updated.lut.root_path().c_str()) == DRIVE_REMOTE)
                    throw std::runtime_error("Choose a LUT on a local drive.");
                validate_lut(updated.lut);
            }
            if (option == L"depth.import") {
                if (!is_photo(settings_.clip)) throw std::runtime_error("Select a photo before importing depth.");
                if (!item.id || !video_ || pending_) throw std::runtime_error("Open the photo before importing depth.");
                if (!updated.depth_map.empty() && GetDriveTypeW(updated.depth_map.root_path().c_str()) == DRIVE_REMOTE)
                    throw std::runtime_error("Choose a depth map on a local drive.");
                scope = true;
            }
        }
        const auto active = prism_compare_ ? PrismSettings{} : limited_prism(updated);
        if (video_ && video_->is_photo()) {
            if (active.depth_map != effective_prism().depth_map || (active.depth && !prism_.depth) ||
                option == L"depth.import") video_->depth_map(updated.depth_map);
            video_->grade(grade_settings(active), active.enabled ? active.lut : std::filesystem::path{});
        }
        if (option != L"effects.compare") {
            if (option == L"effects.global" && item.id) db.preference(key, L"");
            else db.preference(scope ? key : L"prism", serialize_prism(updated));
            prism_ = std::move(updated);
            prism_override_ = scope;
        }
        prism_failed_ = false;
        prism_error_.clear();
        if (video_ && !particle_overlay_needed(active)) video_->clear_particles();
        if (video_ && video_->is_photo())
            video_->render(0, 0, 0, active.invert, 0, active.enabled && active.depth ? active.depth_of_field / 100.f : 0.f);
        if (video_ && !video_->is_photo() && !pending_ &&
            video_->processed() != wants_processed(active) && intent_ == Intent::playing &&
            !(video_->processed() && option == L"effects.compare")) {
            if (const auto* display = find_display(settings_.display_id))
                begin(settings_, *display, {}, true, false, true);
        } else if (video_) video_->grade(grade_settings(active), active.enabled ? active.lut : std::filesystem::path{});
    }

    void use_generated_depth(const std::filesystem::path& map) {
        if (!library_ || !is_photo(settings_.clip)) return;
        const auto item = library_->db().lookup(settings_.clip);
        if (!item.id) return;
        auto updated = prism_;
        updated.depth_map = map;
        updated.enabled = updated.depth = true;
        if (video_ && video_->is_photo()) video_->depth_map(map);
        library_->db().preference(L"prism:" + std::to_wstring(item.id), serialize_prism(updated));
        prism_ = std::move(updated);
        prism_override_ = true;
        prism_error_.clear();
    }

    void cancel_pending() {
        if (!pending_) return;
        auto done = std::move(pending_->completed);
        pending_.reset();
        if (done) done(failure(Result::failed, L"The wallpaper change was canceled."));
    }

    void change_intent(Intent next) {
        auto updated = settings_;
        updated.play_on_start = next == Intent::playing;
        if (!updated.clip.empty() && updated.play_on_start != settings_.play_on_start) save_settings(path_, updated);
        settings_ = std::move(updated);
        intent_ = next;
    }

    Response execute(const Request& request, Completion done) {
        Response result;
        try {
            switch (request.command) {
            case Command::policy:
                update_policy(request);
                refresh();
                result = snapshot(true);
                attach_policy(result);
                if (done) done(result);
                return result;
            case Command::status_v5:
                result = snapshot(true);
                attach_policy(result);
                if (done) done(result);
                return result;
            case Command::diagnostics:
                result = snapshot(true);
                attach_policy(result);
                attach_diagnostics(result);
                if (done) done(result);
                return result;
            case Command::prism:
                prism_message_.clear();
                update_prism(request);
                refresh();
                result = snapshot();
                result.prism_message = std::move(prism_message_);
                if (done) done(result);
                return result;
            case Command::visualizer:
                if (!library_) throw std::runtime_error("Visual settings unavailable.");
                effects_.select(library_->db(), snapshot().current);
                effects_.command(library_->db(), request);
                refresh();
                result = snapshot();
                if (done) done(result);
                return result;
            case Command::library_apply: {
                if (!library_) throw std::runtime_error("Library unavailable.");
                auto apply = request;
                apply.command = Command::set;
                apply.clip = library_->db().find(request.id).clip;
                return execute(apply, std::move(done));
            }
            case Command::library_add: case Command::library_list: case Command::library_cancel:
            case Command::library_remove: case Command::library_locate: case Command::library_favorite:
            case Command::palette: case Command::palette_refresh: {
                result = snapshot();
                try {
                    if (!library_) throw std::runtime_error(utf8(library_error_));
                    library_->execute(request, result, settings_.clip);
                } catch (const std::exception& e) {
                    result.result = Result::failed;
                    result.error = wide(e.what());
                }
                // The GUI also issues page queries while refreshing. Never re-enter it here.
                if (result.importing && !timer_running_) {
                    SetTimer(window_, playback_timer, 250, nullptr);
                    timer_running_ = true;
                }
                if (request.command != Command::library_list && request.command != Command::palette)
                    PostMessageW(window_, WM_APP + 2, 0, 0);
                if (done) done(result);
                return result;
            }
            case Command::status:
                result = snapshot(true);
                if (done) done(result);
                return result;
            case Command::monitors:
                result = snapshot();
                if (done) done(result);
                return result;
            case Command::set: {
                if (pending_) throw std::runtime_error("Finish the current wallpaper change first.");
                const Display* display = find_display(settings_.display_id);
                if (request.display) {
                    const auto selected = std::ranges::find(displays_, *request.display, &Display::number);
                    display = selected == displays_.end() ? nullptr : &*selected;
                }
                if (!display) throw std::runtime_error("Select a connected display with --display or the display picker.");
                auto updated = settings_;
                updated.clip = local_clip(request.clip);
                updated.display_id = display->id;
                updated.fit = request.fit.value_or(updated.fit);
                updated.play_on_start = true;
                begin(std::move(updated), *display, done, false);
                refresh();
                return snapshot();
            }
            case Command::pause:
                cancel_pending();
                if (settings_.clip.empty()) throw std::runtime_error("Choose a wallpaper before pausing.");
                change_intent(Intent::paused);
                if (video_) video_->pause(care_decision_.black || care_was_black_);
                break;
            case Command::resume:
                if (settings_.clip.empty()) throw std::runtime_error("Choose a wallpaper before resuming.");
                if (pending_) throw std::runtime_error("Finish the current wallpaper change first.");
                if (!video_ && find_display(settings_.display_id)) {
                    auto updated = settings_;
                    updated.play_on_start = true;
                    begin(std::move(updated), *find_display(settings_.display_id), done, false);
                    refresh();
                    return snapshot();
                }
                change_intent(Intent::playing);
                reset_care_grace();
                care_was_black_ = false;
                recovery_attempts_ = 0;
                tick();
                break;
            case Command::stop:
                cancel_pending();
                depth_job_.cancel();
                change_intent(Intent::stopped);
                video_.reset();
                ++renderer_generation_;
                care_decision_ = {};
                care_applied_valid_ = false;
                care_was_black_ = false;
                last_error_.clear();
                break;
            case Command::gui: gui_->show(); break;
            case Command::startup:
                set_startup(request.enabled);
                startup_ = request.enabled;
                break;
            case Command::play_during_fullscreen: {
                if (request.enabled == settings_.play_during_fullscreen) break;
                auto updated = settings_;
                updated.play_during_fullscreen = request.enabled;
                save_settings(path_, updated);
                settings_ = std::move(updated);
                if (pending_) pending_->settings.play_during_fullscreen = request.enabled;
                tick();
                break;
            }
            case Command::exit:
                cancel_pending();
                effects_.sync(video_.get(), false);
                video_.reset();
                ++renderer_generation_;
                care_decision_ = {};
                care_applied_valid_ = false;
                care_was_black_ = false;
                intent_ = Intent::stopped;
                KillTimer(window_, playback_timer);
                SetTimer(window_, exit_timer, 250, nullptr);
                if (done) done(snapshot());
                return snapshot();
            }
            result = snapshot();
        } catch (const std::exception& error) {
            result = snapshot();
            result.result = Result::failed;
            result.error = wide(error.what());
            // v5 replies always carry the policy block so the client decodes
            // the failure under the same protocol as the request.
            if (request.command >= Command::policy) attach_policy(result);
        }
        refresh();
        effects_.status(result);
        if (done) done(result);
        return result;
    }

    void tick() {
        const auto now = GetTickCount64();
        if (depth_job_.running()) {
            try {
                const auto generated = depth_job_.poll();
                if (!generated.empty() && depth_job_.source() == settings_.clip) use_generated_depth(generated);
            } catch (const std::exception& e) { prism_error_ = wide(e.what()); }
        }
        if (pending_) {
            try {
                const auto* display = find_display(pending_->settings.display_id);
                if (!display || !pending_->video->valid()) throw std::runtime_error("The desktop changed while loading the wallpaper.");
                if (pending_->video->prepare()) {
                    if (pending_->path_switch && video_) pending_->video->seek(video_->position());
                    pending_->video->layout(*display, pending_->settings.fit);
                    const bool suspended = !suspension(conditions(display)).empty();
                    if (suspended) pending_->video->pause();
                    auto next = prism_;
                    auto next_override = prism_override_;
                    if (!pending_->path_switch) {
                        try { next = load_prism(pending_->settings.clip, &next_override); }
                        catch (const std::exception& e) {
                            prism_error_ = wide(e.what());
                            next = {};
                            next_override = false;
                        }
                    }
                    if (!pending_->restore) save_settings(path_, pending_->settings);
                    if (!suspended) pending_->video->play();
                    auto done = std::move(pending_->completed);
                    settings_ = std::move(pending_->settings);
                    if (!pending_->path_switch) {
                        prism_ = std::move(next);
                        prism_override_ = next_override;
                        prism_compare_ = prism_failed_ = false;
                    }
                    if (pending_->path_switch && !pending_->video->processed()) prism_failed_ = false;
                    video_ = std::move(pending_->video);
                    ++renderer_generation_;
                    care_applied_valid_ = false;
                    care_failed_ = false;
                    if (!pending_->path_switch) reset_care_grace();
                    prism_measure_at_ = 0;
                    prism_drop_windows_ = 0;
                    if (library_ && !pending_->restore) library_->applied(settings_.clip);
                    pending_.reset();
                    intent_ = Intent::playing;
                    last_error_.clear();
                    recovery_attempts_ = 0;
                    if (library_) effects_.select(library_->db(), snapshot().current);
                    if (done) done(snapshot());
                } else if (now >= pending_->expires) {
                    throw std::runtime_error(video_timeout_message(pending_->settings.clip));
                }
            } catch (const std::exception& error) {
                if (pending_ && pending_->video && pending_->video->processed() && !pending_->path_switch) {
                    const auto* display = find_display(pending_->settings.display_id);
                    if (display) {
                        try {
                            auto settings = pending_->settings;
                            auto done = pending_->completed;
                            const auto restore = pending_->restore;
                            begin(std::move(settings), *display, std::move(done), restore, true);
                            prism_error_ = L"Using native playback. " + wide(error.what());
                            diagnostic_event(DiagnosticEventCode::native_fallback);
                            refresh();
                            return;
                        } catch (...) {
                            // Return the original error and keep the active wallpaper.
                        }
                    }
                }
                if (!pending_) {
                    last_error_ = wide(error.what());
                    refresh();
                    return;
                }
                if (pending_->path_switch) {
                    prism_error_ = wide(error.what());
                    pending_.reset();
                    refresh();
                    return;
                }
                auto done = std::move(pending_->completed);
                last_error_ = wide(error.what());
                if (pending_->restore) retry_at_ = now + 2000;
                pending_.reset();
                if (done) {
                    auto result = snapshot();
                    result.result = Result::failed;
                    result.error = last_error_;
                    done(std::move(result));
                }
            }
        }

        if (video_ && !video_->valid()) video_.reset();
        update_care();
        if (video_ && profile_dirty_ && !pending_) apply_profile_change();
        note_runtime_transitions();
        const auto* display = find_display(settings_.display_id);
        const auto current_conditions = conditions(display);
        const bool can_play = intent_ == Intent::playing && suspension(current_conditions).empty();
        try {
            if (video_) {
                video_->check_error();
                if (can_play) {
                    video_->play();
                    care_was_black_ = false;
                    check_prism_throughput(*display);
                    if (!video_->is_photo() && !pending_ && !prism_compare_ && prism_error_.empty() &&
                        video_->processed() != wants_processed(effective_prism())) {
                        try { begin(settings_, *display, {}, true, false, true); }
                        catch (const std::exception& error) { prism_error_ = wide(error.what()); }
                    }
                } else {
                    const bool hard_blocked = !external_suspension(current_conditions).empty();
                    video_->pause(care_decision_.black || (intent_ == Intent::paused && care_was_black_ && !hard_blocked));
                    prism_measure_at_ = 0;
                    prism_drop_windows_ = 0;
                }
            } else if (!pending_ && display && can_play && now >= retry_at_ && recovery_attempts_ < 3) {
                ++recovery_attempts_;
                begin(settings_, *display, {}, true);
            }
        } catch (const std::exception& error) {
            last_error_ = wide(error.what());
            retry_at_ = now + 2000;
            video_.reset();
        }
        refresh();
    }

    void desktop_changed() {
        const auto next = displays();
        const auto* selected = find_display(settings_.display_id);
        const auto previous_device = selected ? selected->device : std::wstring{};
        displays_ = next;
        const auto* display = find_display(settings_.display_id);
        recovery_attempts_ = 0;
        retry_at_ = 0;
        if (video_ && (!display || !video_->valid() || display->device != previous_device)) video_.reset();
        care_failed_ = false;
        care_applied_valid_ = false;
        if (video_ && display) video_->layout(*display, settings_.fit);
        tick();
    }

    LRESULT message(UINT kind, WPARAM wparam, LPARAM lparam) {
        if (taskbar_created_ && kind == taskbar_created_) {
            if (gui_) gui_->restore_tray();
            desktop_changed();
            return 0;
        }
        switch (kind) {
        case command_message: run_jobs(); return 0;
        case WM_APP + 2: refresh(); return 0;
        case WM_TIMER:
            if (wparam == exit_timer) PostQuitMessage(0);
            else if (wparam == playback_timer) tick();
            else if (wparam == power_timer) {
                KillTimer(window_, power_timer);
                refresh_power();
            }
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_DEVICECHANGE:
        case WM_SETTINGCHANGE:
            if (kind == WM_DISPLAYCHANGE) reset_care_grace();
            desktop_changed();
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wparam == WTS_SESSION_LOCK || wparam == WTS_SESSION_UNLOCK) {
                locked_ = wparam == WTS_SESSION_LOCK;
                if (!locked_) reset_care_grace();
                tick();
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wparam == PBT_APMSUSPEND) sleeping_ = true;
            if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) {
                sleeping_ = false;
                reset_care_grace();
            }
            if (wparam == PBT_POWERSETTINGCHANGE) {
                const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lparam);
                if (setting && setting->PowerSetting == GUID_SESSION_DISPLAY_STATUS && setting->DataLength == sizeof(DWORD)) {
                    display_off_ = setting->Data[0] == 0;
                    if (!display_off_) reset_care_grace();
                }
            }
            // AC/battery changes can arrive in bursts. Read once after a short
            // debounce instead of querying power from the render path.
            if (wparam == PBT_APMPOWERSTATUSCHANGE || wparam == PBT_APMRESUMEAUTOMATIC ||
                wparam == PBT_APMRESUMESUSPEND) {
                power_check_at_ = GetTickCount64() + 1000;
                SetTimer(window_, power_timer, 1000, nullptr);
            }
            tick();
            return TRUE;
        case WM_ENDSESSION:
            if (wparam) PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(window_, kind, wparam, lparam);
    }

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->window_ = window;
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(window, message, wparam, lparam);
        try {
            return self->message(message, wparam, lparam);
        } catch (const std::exception& error) {
            self->last_error_ = wide(error.what());
            self->video_.reset();
            return DefWindowProcW(window, message, wparam, lparam);
        }
    }

    HINSTANCE instance_;
    std::filesystem::path path_;
    Settings settings_;
    std::unique_ptr<Library> library_;
    std::wstring library_error_;
    std::vector<Display> displays_;
    UINT taskbar_created_;
    HWND window_{};
    HPOWERNOTIFY power_{};
    std::mutex queue_mutex_;
    std::vector<std::shared_ptr<Job>> jobs_;
    std::unique_ptr<PipeServer> pipe_;
    std::unique_ptr<Gui> gui_;
    std::unique_ptr<Video> video_;
    Resonance effects_;
    PrismSettings prism_;
    DepthJob depth_job_;
    std::wstring prism_error_, prism_message_;
    bool prism_override_{}, prism_compare_{}, prism_failed_{};
    unsigned prism_interval_{};
    std::unique_ptr<Handle> prism_timer_;
    std::chrono::steady_clock::time_point prism_last_{}, prism_overlay_at_{};
    uint64_t prism_frames_{};
    ULONGLONG prism_measure_at_{};
    uint64_t prism_last_dropped_{}, prism_last_presented_{};
    unsigned prism_drop_windows_{};
    double prism_time_{};
    float prism_x_{}, prism_y_{}, prism_bass_{}, prism_draw_x_{}, prism_draw_y_{};
    std::optional<Pending> pending_;
    Intent intent_{Intent::stopped};
    std::wstring last_error_;
    PolicyPreferences policy_;
    EffectiveProfile profile_state_;
    CareDecision care_decision_;
    PowerSource power_source_{PowerSource::unknown};
    std::wstring policy_error_;
    ULONGLONG care_preview_until_{};
    ULONGLONG power_check_at_{};
    struct EventMark { uint64_t at_ms{}; DiagnosticEventCode code{DiagnosticEventCode::none}; };
    std::deque<EventMark> diagnostic_events_;
    std::optional<DiagnosticsData> last_diagnostics_;
    uint64_t renderer_generation_{};
    bool was_playing_{};
    std::wstring last_suspension_code_{L"none"};
    CarePhase last_care_phase_{CarePhase::off};
    uint64_t care_last_input_ms_{}, care_active_since_ms_{}, care_check_at_{};
    uint64_t care_shift_accum_ms_{}, care_last_tick_ms_{};
    unsigned care_shift_step_{};
    bool profile_dirty_{};
    bool care_started_{}, care_input_initialized_{}, care_input_known_{true};
    bool care_was_black_{}, care_failed_{};
    bool care_applied_valid_{}, care_applied_dim_{}, care_applied_black_{}, care_applied_shift_{};
    unsigned care_applied_percent_{};
    int care_applied_x_{}, care_applied_y_{};
    bool startup_{}, locked_{}, sleeping_{}, display_off_{}, timer_running_{};
    unsigned recovery_attempts_{};
    ULONGLONG retry_at_{};
};

} // namespace
} // namespace turbo

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR argument, int) {
    using namespace turbo;
    const std::wstring_view mode(argument);
    const bool show = mode.empty();
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const HRESULT media = SUCCEEDED(com) ? MFStartup(MF_VERSION) : com;
    int code{};
    try {
        auto lock = claim_controller();
        if (lock) {
            check(media, "Initialize Windows Media Foundation");
            App app(instance);
            code = app.run(show, mode == L"--startup");
        } else if (show) {
            Request request;
            request.command = Command::gui;
            const auto opened = send_request(request, true);
            if (opened.result != Result::success) throw std::runtime_error(utf8(opened.error));
        }
    } catch (const std::exception& error) {
        const auto message = wide(error.what());
        if (show) MessageBoxW(nullptr, message.c_str(), L"TurboWallpaper", MB_OK | MB_ICONERROR);
        else OutputDebugStringW(message.c_str());
        code = 1;
    }
    if (SUCCEEDED(media)) MFShutdown();
    if (SUCCEEDED(com)) CoUninitialize();
    return code;
}
