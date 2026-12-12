#pragma once

#include "audio.hpp"
#include "visual_settings.hpp"
#include <d2d1.h>

struct IDXGIDevice;
struct IDCompositionDevice;
struct IDCompositionVisual;

namespace turbo {

// Shared by the controls and the desktop. The caller owns BeginDraw/EndDraw.
// Bounds describe the whole video area. Alpha is the silence fade, 0..1.
void draw_visualizer(ID2D1RenderTarget* target, D2D1_RECT_F bounds, const VisualSettings& settings,
                     const AudioFrame& frame, float alpha, const Palette& colors);

class Overlay {
public:
    Overlay(IDXGIDevice* device, IDCompositionDevice* compositor, IDCompositionVisual* video);
    ~Overlay();
    void present(float width, float height, const VisualSettings& settings, const AudioFrame& frame,
                 float alpha, const Palette& colors);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
