#include "gui.hpp"
#include "photo.hpp"
#include "prism_playback.hpp"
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
#include <mutex>
#include <map>
#include <iomanip>
#include <sstream>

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
            prism_ = load_prism(settings_.clip, &prism_override_);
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
        const auto coverage = display && !settings_.play_during_fullscreen
            ? foreground_coverage(*display) : Coverage::none;
        return {locked_, sleeping_, display_off_, !display, coverage, settings_.play_during_fullscreen};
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
        if (library_) effects_.select(library_->db(), state.current);
        const bool playing = intent_ == Intent::playing &&
            suspension(conditions(find_display(settings_.display_id))).empty();
        const auto runtime = effective_prism();
        effects_.sync(video_.get(), playing, runtime.enabled &&
            ((runtime.reactive && (runtime.particles || runtime.bloom)) ||
             (runtime.depth && runtime.camera_mode == L"music")));
        sync_prism_timer(playing, runtime);
        effects_.status(state);
        if (gui_) gui_->refresh(state);
        // Refreshing the visible page may have requested missing thumbnails.
        if (library_ && !state.importing) library_->status(state, settings_.clip);
        if (state.importing || pending_ || depth_job_.running() ||
            (intent_ == Intent::playing && (video_ || recovery_attempts_ < 3))) {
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

    PrismSettings effective_prism() const {
        if (prism_compare_) return {};
        return prism_;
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
        try { options = path_switch ? effective_prism() : load_prism(clip); }
        catch (const std::exception& e) { prism_error_ = wide(e.what()); }
        const bool processed = !native_only && !is_photo(clip) && prism_video_processing(options);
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
                            ((s.particles && s.limit && s.density && s.opacity) || s.fog || (s.reactive && s.bloom)));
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
            if (overlay_due && s.enabled && ((s.particles && s.density && s.opacity && s.limit) || s.fog)) {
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
        const auto active = prism_compare_ ? PrismSettings{} : updated;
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
        if (video_ && (!active.enabled || ((!active.particles || !active.opacity || !active.density || !active.limit) &&
                                          !active.fog))) video_->clear_particles();
        if (video_ && video_->is_photo())
            video_->render(0, 0, 0, active.invert, 0, active.enabled && active.depth ? active.depth_of_field / 100.f : 0.f);
        if (video_ && !video_->is_photo() && !pending_ &&
            video_->processed() != prism_video_processing(active) && intent_ == Intent::playing &&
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
                depth_job_.cancel();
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
        const auto* display = find_display(settings_.display_id);
        const bool can_play = intent_ == Intent::playing && suspension(conditions(display)).empty();
        try {
            if (video_) {
                video_->check_error();
                if (can_play) {
                    video_->play();
                    check_prism_throughput(*display);
                    if (!video_->is_photo() && !pending_ && !prism_compare_ && prism_error_.empty() &&
                        video_->processed() != prism_video_processing(prism_)) {
                        try { begin(settings_, *display, {}, true, false, true); }
                        catch (const std::exception& error) { prism_error_ = wide(error.what()); }
                    }
                } else {
                    video_->pause();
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
