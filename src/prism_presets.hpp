#pragma once

#include "prism_settings.hpp"

#include <stdexcept>
#include <string_view>
#include <utility>

namespace turbo {

struct PrismPreset {
    std::wstring_view name, particle_style;
    int brightness, contrast, saturation, temperature;
    unsigned density, particle_speed, opacity, glow, bloom, vignette;
};

inline constexpr PrismPreset prism_presets[]{
    {L"Midnight Rain", L"rain", -13, 9, -13, -26, 44, 48, 43, 7, 17, 15},
    {L"Silent Blade", L"dust", -7, 12, -100, 0, 23, 14, 33, 16, 15, 17},
    {L"Supernova", L"embers", -10, 14, 11, 17, 29, 34, 56, 40, 34, 18},
    {L"Northern Lights", L"fireflies", -8, 7, 9, -18, 25, 18, 50, 23, 22, 10},
    {L"Spring Breeze", L"petals", -3, 4, 7, 12, 20, 19, 57, 0, 8, 10},
    {L"Frozen Night", L"snow", -8, 5, -14, -20, 31, 18, 55, 8, 14, 18},
    {L"Neon Tokyo", L"rain", -16, 17, 21, -14, 37, 46, 55, 22, 32, 17},
    {L"Deep Space", L"stars", -12, 12, -10, -7, 17, 10, 42, 14, 13, 22},
    {L"Golden Dreams", L"bokeh", -3, -6, 1, 24, 14, 14, 29, 13, 16, 9},
    {L"OLED Minimal", L"dust", -16, 8, -14, 0, 10, 11, 23, 0, 0, 12},
};

inline void apply_prism_preset(PrismSettings& settings, std::wstring_view name) {
    for (const auto& preset : prism_presets) {
        if (preset.name != name) continue;
        PrismSettings next;
        next.depth = settings.depth;
        next.invert = settings.invert;
        next.strength = settings.strength;
        next.camera_mode = settings.camera_mode;
        next.depth_map = settings.depth_map;
        next.fps = settings.fps;
        next.enabled = true;
        next.particles = true;
        next.bloom = preset.bloom != 0;
        next.particle_style = preset.particle_style;
        next.brightness = preset.brightness;
        next.contrast = preset.contrast;
        next.saturation = preset.saturation;
        next.temperature = preset.temperature;
        next.density = preset.density;
        next.speed = preset.particle_speed;
        next.opacity = preset.opacity;
        next.glow = preset.glow;
        next.bloom_strength = preset.bloom;
        next.vignette = preset.vignette;
        next.reactive = settings.reactive;
        settings = std::move(next);
        return;
    }
    throw std::invalid_argument("Unknown Prism preset.");
}

} // namespace turbo
