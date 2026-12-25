#pragma once
#include "prism_settings.hpp"
#include "runtime_policy.hpp"
#include "visual_settings.hpp"
#include <algorithm>

namespace turbo {

// Cap a runtime copy only. A permitted glow retains its numeric intensity.
inline void apply_visual_limits(VisualSettings& visual, const ProfileLimits& limits) noexcept {
    visual.fps = std::min(visual.fps, limits.visualizer_fps);
    visual.bands = std::min(visual.bands, limits.visualizer_bands);
    if (!limits.visualizer_glow) visual.glow = 0;
    if (!limits.bass_pulse) visual.bass_pulse = false;
}

inline void apply_prism_limits(PrismSettings& settings, const ProfileLimits& limits) noexcept {
    settings.fps = std::min(settings.fps, limits.effects_fps);
    settings.limit = std::min(settings.limit, limits.particle_cap);
    if (!limits.bloom) settings.bloom = false;
    if (!limits.fog) settings.fog = 0;
    if (!limits.light_rays) settings.light_rays = 0;
    if (!limits.depth_of_field) settings.depth_of_field = 0;
}

inline bool particle_overlay_needed(const PrismSettings& s) noexcept {
    return s.enabled && ((s.particles && s.limit && s.density && s.opacity) || s.fog);
}

inline bool prism_audio_needed(const PrismSettings& s, bool photo) noexcept {
    return s.enabled && ((s.reactive && (particle_overlay_needed(s) || s.bloom)) ||
                         (photo && s.depth && s.camera_mode == L"music"));
}

} // namespace turbo
