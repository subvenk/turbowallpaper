#include "gui.hpp"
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
#include <cwchar>
#include <mutex>

namespace turbo {
namespace {

constexpr UINT command_message = WM_APP + 1;
constexpr UINT_PTR playback_timer = 1;
constexpr UINT_PTR exit_timer = 2;
constexpr ULONGLONG load_timeout = 8000;

Response failure(Result result, std::wstring error) {
    Response response;
    response.result = result;
    response.error = std::move(error);
    return response;
}

bool fullscreen_on(const Display& display) {
    const HWND foreground = GetForegroundWindow();
    if (!foreground || foreground == GetShellWindow() || IsIconic(foreground)) return false;
    // Maximized windows can cover the entire monitor when the taskbar auto-hides.
    if (IsZoomed(foreground) && (GetWindowLongPtrW(foreground, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;
    wchar_t cls[64]{};
    GetClassNameW(foreground, cls, static_cast<int>(std::size(cls)));
    const std::wstring_view class_name(cls);
    if (class_name == L"Progman" || class_name == L"WorkerW" || class_name == L"Shell_TrayWnd" ||
        class_name == L"Shell_SecondaryTrayWnd") return false;
    DWORD cloaked{};
    if (SUCCEEDED(DwmGetWindowAttribute(foreground, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(foreground, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds))) &&
        !GetWindowRect(foreground, &bounds)) return false;
    constexpr LONG tolerance = 2;
    const auto& target = display.bounds;
    return bounds.left <= target.left + tolerance && bounds.top <= target.top + tolerance &&
           bounds.right >= target.right - tolerance && bounds.bottom >= target.bottom - tolerance;
}

std::filesystem::path local_clip(const std::filesystem::path& path) {
    const auto prefix = path.native();
    if (!path.is_absolute() || prefix.starts_with(L"\\\\") || GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE) {
        throw std::runtime_error("Choose an MP4 file on a local drive.");
    }
    if (_wcsicmp(path.extension().c_str(), L".mp4") != 0) throw std::runtime_error("Choose an H.264 MP4 video.");
    if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("The selected MP4 file could not be found.");
    return path.lexically_normal();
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
            library_ = std::make_unique<Library>(path_.parent_path(), settings_.clip);
            library_->install_scenes(instance_);
        } catch (const std::exception& error) {
            library_error_ = wide(error.what());
        }
        try {
            startup_ = startup_enabled();
        } catch (const std::exception& error) {
            last_error_ = wide(error.what());
        }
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
            if (const auto event = effects_.wake(); event && video_) {
                const auto signal = MsgWaitForMultipleObjectsEx(1, &event, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (signal == WAIT_OBJECT_0) {
                    if (effects_.render(*video_) && gui_)
                        gui_->preview(effects_.frame(), effects_.alpha(), effects_.colors());
                }
                if (signal == WAIT_FAILED) return 1;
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
    };

    const Display* find_display(std::wstring_view id) const {
        if (id.empty()) return displays_.empty() ? nullptr : &displays_.front();
        const auto found = std::ranges::find(displays_, id, &Display::id);
        return found == displays_.end() ? nullptr : &*found;
    }

    Conditions conditions(const Display* display) const {
        return {locked_, sleeping_, display_off_, !display, display && fullscreen_on(*display),
                settings_.play_during_fullscreen};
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
        if (include_frames && video_) status.frames = video_->frames();
        return result;
    }

    void refresh() {
        auto state = snapshot();
        if (library_) effects_.select(library_->db(), state.current);
        effects_.sync(video_.get(), intent_ == Intent::playing &&
            suspension(conditions(find_display(settings_.display_id))).empty());
        effects_.status(state);
        if (gui_) gui_->refresh(state);
        // Refreshing the visible page may have requested missing thumbnails.
        if (library_ && !state.importing) library_->status(state, settings_.clip);
        if (state.importing || pending_ || (intent_ == Intent::playing && (video_ || recovery_attempts_ < 3))) {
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

    void begin(Settings settings, const Display& display, Completion done, bool restore) {
        auto video = std::make_unique<Video>(local_clip(settings.clip), display, settings.fit);
        pending_.emplace(Pending{std::move(video), std::move(settings), std::move(done), GetTickCount64() + load_timeout, restore});
        last_error_.clear();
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
                if (video_) video_->pause();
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
                recovery_attempts_ = 0;
                tick();
                break;
            case Command::stop:
                cancel_pending();
                change_intent(Intent::stopped);
                video_.reset();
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
        }
        refresh();
        effects_.status(result);
        if (done) done(result);
        return result;
    }

    void tick() {
        const auto now = GetTickCount64();
        if (pending_) {
            try {
                const auto* display = find_display(pending_->settings.display_id);
                if (!display || !pending_->video->valid()) throw std::runtime_error("The desktop changed while loading the wallpaper.");
                if (pending_->video->prepare()) {
                    pending_->video->layout(*display, pending_->settings.fit);
                    const bool suspended = !suspension(conditions(display)).empty();
                    if (suspended) pending_->video->pause();
                    if (!pending_->restore) save_settings(path_, pending_->settings);
                    if (!suspended) pending_->video->play();
                    auto done = std::move(pending_->completed);
                    settings_ = std::move(pending_->settings);
                    video_ = std::move(pending_->video);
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
        const auto* display = find_display(settings_.display_id);
        const bool can_play = intent_ == Intent::playing && suspension(conditions(display)).empty();
        try {
            if (video_) {
                video_->check_error();
                if (can_play) video_->play();
                else video_->pause();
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
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_DEVICECHANGE:
        case WM_SETTINGCHANGE:
            desktop_changed();
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wparam == WTS_SESSION_LOCK || wparam == WTS_SESSION_UNLOCK) {
                locked_ = wparam == WTS_SESSION_LOCK;
                tick();
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wparam == PBT_APMSUSPEND) sleeping_ = true;
            if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) sleeping_ = false;
            if (wparam == PBT_POWERSETTINGCHANGE) {
                const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lparam);
                if (setting && setting->PowerSetting == GUID_SESSION_DISPLAY_STATUS && setting->DataLength == sizeof(DWORD)) {
                    display_off_ = setting->Data[0] == 0;
                }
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
    std::optional<Pending> pending_;
    Intent intent_{Intent::stopped};
    std::wstring last_error_;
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
