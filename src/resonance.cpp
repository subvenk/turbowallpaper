#include "resonance.hpp"
#include "native.hpp"
#include <algorithm>
#include <cmath>

namespace turbo {
namespace {
constexpr wchar_t global_key[] = L"visual";
Palette blend(Palette a, const Palette& b, float fraction) {
    for (size_t i=0; i<a.size(); ++i) {
        unsigned value{};
        for (unsigned shift : {0u,8u,16u}) {
            float x = float((a[i] >> shift) & 255);
            float y = float((b[i] >> shift) & 255);
            value |= unsigned(std::lround(std::lerp(x,y,fraction))) << shift;
        }
        a[i] = value;
    }
    return a;
}
}

void Resonance::recolor() {
    const auto target = visual_palette(settings_, source_);
    if (target == to_) return;
    if (!alpha_) colors_ = target;
    from_ = colors_;
    to_ = target;
    transition_ = Clock::now();
}

void Resonance::select(Catalog& db, const LibraryItem& item) noexcept {
    try {
        if (id_ != item.id) {
            key_ = L"visual:" + std::to_wstring(item.id);
            const auto custom = item.id ? db.preference(key_) : L"";
            overridden_ = !custom.empty();
            settings_ = parse_visual(overridden_ ? custom : db.preference(global_key));
            id_ = item.id;
            error_.clear();
        }
        // Keep the previous palette until analysis for the new clip finishes.
        if (item.palette != Palette{} || !item.id || !item.error.empty()) source_ = item.palette;
        recolor();
    } catch (const std::exception& e) {
        settings_ = {};
        id_ = item.id;
        error_ = wide(e.what());
    }
}

void Resonance::command(Catalog& db, const Request& r) {
    if (r.option == L"status") return;
    if (r.option == L"save") {
        if (!id_ || id_ == UINT64_MAX) throw std::runtime_error("Choose a wallpaper before saving an override.");
        db.preference(key_, serialize_visual(settings_));
        overridden_ = true;
    } else if (r.option == L"global") {
        auto restored = parse_visual(db.preference(global_key));
        if (overridden_) db.preference(key_, L"");
        overridden_ = false;
        settings_ = restored;
    } else {
        auto updated = settings_;
        set_visual_option(updated, r.option, r.value);
        db.preference(overridden_ ? key_ : global_key, serialize_visual(updated));
        settings_ = std::move(updated);
    }
    retry_ = {};
    error_.clear();
    recolor();
}

void Resonance::status(Response& response) const {
    response.visual = settings_;
    response.visual_error = error_;
    response.overridden = overridden_;
    response.visual_frames = frames_;
    response.packet_age_us = packet_age_us_;
    response.rendering = alpha_ > 0;
    response.colors = alpha_ ? colors_ : to_;
    response.audio = {};
    if (audio_) {
        response.audio = audio_->snapshot();
        if (!response.audio.error.empty()) response.visual_error = response.audio.error;
    }
}

void Resonance::reset(Video* video) {
    armed_ = false;
    timer_.reset();
    audio_.reset();
    if (video) video->clear_visualizer();
    shown_ = {};
    alpha_ = bass_ = 0;
    packet_age_us_ = 0;
    last_sound_ = {};
}

void Resonance::sync(Video* video, bool playing, bool prism_audio) noexcept {
    const bool visual = playing && video && settings_.enabled && settings_.opacity;
    if (!visual && visual_active_) {
        if (video) video->clear_visualizer();
        alpha_ = 0;
        shown_ = {};
        armed_ = false;
    }
    visual_active_ = visual;
    if (!playing || !video || (!visual && !prism_audio)) {
        if (audio_ || timer_) reset(video);
        return;
    }
    if (Clock::now() < retry_) return;
    try {
        if (!audio_) {
            timer_ = std::make_unique<Handle>(CreateWaitableTimerExW(nullptr, nullptr,
                CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS));
            check_win(bool(*timer_), "Create visualizer timer");
            audio_ = std::make_unique<AudioCapture>();
            error_.clear();
            next_ = Clock::now();
        }
        audio_->configure(settings_.bands, settings_.sensitivity, settings_.smoothing);
    } catch (const std::exception& e) {
        error_ = wide(e.what());
        retry_ = Clock::now() + std::chrono::seconds(3);
        reset(video);
    }
}

HANDLE Resonance::wake() const {
    if (!audio_ || !visual_active_) return nullptr;
    return armed_ ? timer_->get() : audio_->activity_event();
}

void Resonance::schedule() {
    using namespace std::chrono;
    const auto now = Clock::now();
    const auto interval = nanoseconds(1000000000 / settings_.fps);
    next_ += interval;
    if (next_ <= now) next_ = now + interval;
    LARGE_INTEGER when{};
    when.QuadPart = -std::max<long long>(1, duration_cast<nanoseconds>(next_-now).count()/100);
    check_win(SetWaitableTimer(timer_->get(), &when, 0, nullptr, nullptr, FALSE), "Schedule visualizer");
    armed_ = true;
}

bool Resonance::render(Video& video) noexcept {
    try {
        if (!audio_) return false;
        const auto now = Clock::now();
        auto frame = audio_->snapshot();
        packet_age_us_ = 0;
        const auto stamp = frame.silent ? 0 : frame.packet_time;
        if (!frame.silent && frame.available) {
            last_sound_ = now;
            alpha_ = 1;
            const auto elapsed = std::chrono::duration<float>(now-last_render_).count();
            bass_ = std::max(frame.bass, bass_ * std::exp(-elapsed / (.03f + settings_.decay * .008f)));
            frame.bass = bass_;
            shown_ = std::move(frame);
        } else {
            const auto silent = std::chrono::duration<float>(now-last_sound_).count();
            alpha_ = std::clamp(1.f - silent / 1.4f, 0.f, 1.f);
            if (!alpha_) {
                video.clear_visualizer();
                shown_ = std::move(frame);
                armed_ = false;
                return true;
            }
        }
        last_render_ = now;
        colors_ = blend(from_, to_, std::min(1.f, std::chrono::duration<float>(now-transition_).count()*2));
        if (video.visualize(settings_, shown_, alpha_, colors_)) {
            ++frames_;
            // Latest packet start to Present return. This excludes scan-out.
            if (stamp) {
                LARGE_INTEGER qpc, frequency;
                QueryPerformanceFrequency(&frequency);
                QueryPerformanceCounter(&qpc);
                const auto age = qpc.QuadPart * (1000000.0 / frequency.QuadPart) - stamp / 10.0;
                if (age > 0 && age < 10000000) packet_age_us_ = static_cast<unsigned>(age);
            }
        }
        schedule();
        return true;
    } catch (const std::exception& e) {
        error_ = wide(e.what());
        retry_ = Clock::now() + std::chrono::seconds(3);
        reset(&video);
        return false;
    }
}

} // namespace turbo
