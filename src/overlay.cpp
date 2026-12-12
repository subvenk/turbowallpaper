#include "overlay.hpp"
#include "native.hpp"

#include <d2d1_1.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

namespace turbo {
namespace {

using Microsoft::WRL::ComPtr;

D2D1_RECT_F placement(D2D1_RECT_F bounds, const VisualSettings& s) {
    const float w = bounds.right - bounds.left;
    const float h = bounds.bottom - bounds.top;
    const float width = w * (.01f*s.width);
    const float height = h * (.01f*s.height);
    const float margin = std::min(.02f*w, (w-width)*.5f);
    const float x = s.position.ends_with(L"-left") ? margin :
                    s.position.ends_with(L"-right") ? w-width-margin : (w-width)*.5f;
    const float y = s.position.starts_with(L"top-") ? .04f*h :
                    s.position.starts_with(L"bottom-") ? .93f*h-height : (h-height)*.5f;
    return D2D1::RectF(bounds.left+x, bounds.top+y, bounds.left+x+width, bounds.top+y+height);
}

void pulse(ID2D1RenderTarget* target, D2D1_RECT_F rect, unsigned color, float alpha) {
    D2D1_GRADIENT_STOP stops[]{{0, D2D1::ColorF(color, alpha)}, {1, D2D1::ColorF(color, 0)}};
    ComPtr<ID2D1GradientStopCollection> gradient;
    check(target->CreateGradientStopCollection(stops, 2, &gradient), "Create bass glow colors");
    ComPtr<ID2D1RadialGradientBrush> brush;
    const auto center = D2D1::Point2F((rect.left+rect.right)*.5f, (rect.top+rect.bottom)*.5f);
    const auto props = D2D1::RadialGradientBrushProperties(center, {}, (rect.right-rect.left)*.5f,
                                                         (rect.bottom-rect.top)*.5f);
    check(target->CreateRadialGradientBrush(props, gradient.Get(), &brush), "Create bass glow");
    target->FillRectangle(rect, brush.Get());
}

ComPtr<ID2D1PathGeometry> waveform(ID2D1RenderTarget* target, D2D1_RECT_F box, const AudioFrame& frame) {
    ComPtr<ID2D1Factory> factory;
    target->GetFactory(&factory);
    ComPtr<ID2D1PathGeometry> path;
    check(factory->CreatePathGeometry(&path), "Create waveform");
    ComPtr<ID2D1GeometrySink> sink;
    check(path->Open(&sink), "Open waveform path");
    const float mid = (box.top+box.bottom)*.5f;
    const float amp = (box.bottom-box.top)*.5f;
    const float dx = (box.right-box.left)/static_cast<float>(frame.waveform.size()-1);
    auto previous = D2D1::Point2F(box.left, mid-amp*frame.waveform.front());
    sink->BeginFigure(previous, D2D1_FIGURE_BEGIN_HOLLOW);
    // Quadratic segments meet at sample midpoints with matching tangents.
    for (size_t i=1; i<frame.waveform.size(); ++i) {
        const auto p = D2D1::Point2F(box.left+dx*static_cast<float>(i), mid-amp*frame.waveform[i]);
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(previous,
            D2D1::Point2F((p.x+previous.x)*.5f, (p.y+previous.y)*.5f)));
        previous = p;
    }
    sink->AddLine(previous);
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    check(sink->Close(), "Finish waveform path");
    return path;
}

} // namespace

void draw_visualizer(ID2D1RenderTarget* target, D2D1_RECT_F bounds, const VisualSettings& s,
                     const AudioFrame& frame, float alpha, const Palette& colors) {
    const auto rect = placement(bounds, s);
    const float w = rect.right-rect.left, h = rect.bottom-rect.top;
    const float opacity = std::clamp(alpha, 0.f, 1.f) * (.01f*s.opacity);
    if (!s.enabled || !opacity || w <= 0 || h <= 0) return;
    if (s.bass_pulse && frame.bass > 0)
        pulse(target, rect, colors[3], opacity * .25f * (.01f*s.intensity) * std::clamp(frame.bass, 0.f, 1.f));

    const bool wave = s.style == L"waveform";
    D2D1_GRADIENT_STOP stops[]{{0, D2D1::ColorF(colors[1])}, {.7f, D2D1::ColorF(colors[2])},
                               {1, D2D1::ColorF(wave ? colors[2] : colors[3])}};
    ComPtr<ID2D1GradientStopCollection> gradient;
    check(target->CreateGradientStopCollection(stops, 3, &gradient), "Create overlay colors");
    const float inset = std::min({w*.03f, h*.1f, 12.f});
    D2D1_RECT_F box{rect.left+inset, rect.top+inset, rect.right-inset, rect.bottom-inset};
    const auto start = D2D1::Point2F(box.left, box.bottom);
    const auto end = wave ? D2D1::Point2F(box.right, box.bottom) : D2D1::Point2F(box.left, box.top);
    ComPtr<ID2D1LinearGradientBrush> brush;
    check(target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(start, end),
                                             gradient.Get(), &brush), "Create overlay gradient");
    const float thickness = std::min(h*.25f, s.thickness * std::clamp((bounds.bottom-bounds.top)/1080.f, .3f, 1.f));
    ComPtr<ID2D1PathGeometry> path;
    if (wave) {
        box.top += thickness*.5f;
        box.bottom -= thickness*.5f;
        path = waveform(target, box, frame);
    }
    const unsigned bands = std::clamp(s.bands, 1u, static_cast<unsigned>(frame.spectrum.size()));
    const float step = (box.right-box.left)/bands;
    const float bar_width = std::max(std::min(step, 1.f), step*(1.f-.01f*s.spacing));
    // Batched translucent outlines approximate a soft halo without a full-size blur surface.
    const auto layer = [&](float expand, float strength) {
        brush->SetOpacity(opacity*strength);
        if (wave) {
            target->DrawGeometry(path.Get(), brush.Get(), thickness+2*expand);
            return;
        }
        for (unsigned i=0; i<bands; ++i) {
            const float bar_height = (box.bottom-box.top)*std::clamp(frame.spectrum[i], 0.f, 1.f);
            if (bar_height < .2f) continue;
            const auto center = box.left + (i+.5f)*step;
            const float radius = std::min(bar_width, bar_height)*.5f + expand;
            const auto bar = D2D1::RectF(center-bar_width*.5f-expand, box.bottom-bar_height-expand,
                                         center+bar_width*.5f+expand, box.bottom+expand);
            target->FillRoundedRectangle(D2D1::RoundedRect(bar, radius, radius), brush.Get());
        }
    };
    if (s.glow) {
        const float radius = wave ? inset : std::min(inset, step*.65f);
        layer(radius, .0007f*s.glow);
        layer(radius*.55f, .0012f*s.glow);
        layer(radius*.25f, .0020f*s.glow);
    }
    layer(0, 1);
}

struct Overlay::Impl {
    ComPtr<IDXGIDevice> device;
    ComPtr<IDCompositionDevice> compositor;
    ComPtr<IDCompositionVisual> parent, visual;
    ComPtr<ID2D1DeviceContext> context;
    ComPtr<IDXGISwapChain1> chain;
    UINT width{}, height{};
    float left{}, top{};
    bool attached{};

    ~Impl() {
        if (attached) {
            parent->RemoveVisual(visual.Get());
            compositor->Commit();
        }
    }

    void resize(UINT w, UINT h) {
        ComPtr<IDXGIAdapter> adapter;
        check(device->GetAdapter(&adapter), "Find overlay graphics adapter");
        ComPtr<IDXGIFactory2> factory;
        check(adapter->GetParent(IID_PPV_ARGS(&factory)), "Get DXGI factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = w;
        desc.Height = h;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        ComPtr<IDXGISwapChain1> next;
        check(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &next), "Create visualizer swap chain");
        ComPtr<IDXGISurface> buffer;
        check(next->GetBuffer(0, IID_PPV_ARGS(&buffer)), "Get visualizer back buffer");
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(desc.Format, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ComPtr<ID2D1Bitmap1> bitmap;
        check(context->CreateBitmapFromDxgiSurface(buffer.Get(), &properties, &bitmap), "Bind overlay target");
        context->SetTarget(bitmap.Get());
        check(visual->SetContent(next.Get()), "Assign overlay surface");
        chain = std::move(next);
        width = w;
        height = h;
    }
};

Overlay::Overlay(IDXGIDevice* device, IDCompositionDevice* compositor, IDCompositionVisual* video)
    : impl_(std::make_unique<Impl>()) {
    auto& data = *impl_;
    data.device = device;
    data.compositor = compositor;
    data.parent = video;
    ComPtr<ID2D1Factory1> factory;
    check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&factory)), "Create Direct2D factory");
    ComPtr<ID2D1Device> renderer;
    check(factory->CreateDevice(device, &renderer), "Share video graphics device");
    check(renderer->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &data.context), "Create overlay context");
    check(compositor->CreateVisual(&data.visual), "Create overlay visual");
}

Overlay::~Overlay() = default;

bool Overlay::present(float width, float height, const VisualSettings& settings,
                      const AudioFrame& frame, float alpha, const Palette& colors) {
    auto& data = *impl_;
    // Only allocate and clear the portion of the screen occupied by the visualizer.
    const auto rect = placement({0, 0, width, height}, settings);
    const float x = std::floor(rect.left), y = std::floor(rect.top);
    const auto w = static_cast<UINT>(std::ceil(rect.right) - x);
    const auto h = static_cast<UINT>(std::ceil(rect.bottom) - y);
    const bool resize = data.width != w || data.height != h;
    const bool move = data.left != x || data.top != y;
    if (resize) data.resize(w, h);
    if (move) {
        check(data.visual->SetOffsetX(x), "Position visualizer horizontally");
        check(data.visual->SetOffsetY(y), "Position visualizer vertically");
        data.left = x;
        data.top = y;
    }
    data.context->BeginDraw();
    data.context->Clear(D2D1::ColorF(0u, 0.f));
    try {
        draw_visualizer(data.context.Get(), {-x, -y, width-x, height-y}, settings, frame, alpha, colors);
    } catch (...) {
        data.context->EndDraw();
        throw;
    }
    check(data.context->EndDraw(), "Render audio overlay");
    const auto result = data.chain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (result != DXGI_ERROR_WAS_STILL_DRAWING) check(result, "Present audio overlay");
    if (!data.attached) {
        // DirectComposition draws child visuals over their parent's content.
        check(data.parent->AddVisual(data.visual.Get(), TRUE, nullptr), "Attach audio overlay");
        data.attached = true;
    }
    if (resize || move) check(data.compositor->Commit(), "Commit overlay layout");
    return result == S_OK;
}

} // namespace turbo
