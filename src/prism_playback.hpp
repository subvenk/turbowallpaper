#pragma once

#include "prism_grade.hpp"
#include "prism_particles.hpp"
#include "prism_settings.hpp"

namespace turbo {
inline GradeSettings grade_settings(const PrismSettings& s) {
    if (!s.enabled) return {};
    GradeSettings g;
    g.brightness = s.brightness / 100.f;
    g.contrast = s.contrast / 100.f;
    g.saturation = s.saturation / 100.f;
    g.temperature = s.temperature / 100.f;
    g.tint = s.tint / 100.f;
    g.highlights = s.highlights / 100.f;
    g.shadows = s.shadows / 100.f;
    g.black_level = s.black_level / 100.f;
    g.vibrance = s.vibrance / 100.f;
    g.gamma = static_cast<float>(s.gamma);
    g.exposure = static_cast<float>(s.exposure);
    g.vignette = s.vignette / 100.f;
    g.grain = s.grain / 100.f;
    g.aberration = s.aberration / 100.f;
    g.sharpening = s.sharpening / 100.f;
    g.soft_focus = s.soft_focus / 100.f;
    g.light_rays = s.light_rays / 100.f;
    g.bloom = s.bloom;
    g.bloom_threshold = s.threshold / 100.f;
    g.bloom_intensity = s.bloom_strength / 100.f;
    g.bloom_radius = s.bloom_radius / 100.f;
    g.bloom_knee = s.bloom_knee / 100.f;
    g.lut_strength = s.lut_strength / 100.f;
    return g;
}
inline bool prism_video_processing(const PrismSettings& s) {
    return s.enabled && grade_active(grade_settings(s), !s.lut.empty());
}
inline ParticleSettings particle_settings(const PrismSettings& s, unsigned color) {
    constexpr std::wstring_view names[]{L"rain", L"snow", L"petals", L"fireflies", L"embers", L"dust", L"stars", L"bokeh"};
    ParticleSettings p;
    for (unsigned i = 0; i < std::size(names); ++i)
        if (s.particle_style == names[i]) p.style = static_cast<ParticleStyle>(i);
    p.density = s.density;
    p.speed = s.speed;
    p.size = s.size;
    p.opacity = s.opacity;
    p.turbulence = s.turbulence;
    p.glow = s.glow;
    p.limit = s.limit;
    p.wind = s.wind;
    if (color) p.color = color;
    return p;
}
}
