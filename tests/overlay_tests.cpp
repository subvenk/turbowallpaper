#include "overlay.hpp"
#include "native.hpp"

#include <d3d11.h>
#include <dcomp.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <vector>

namespace {
using namespace turbo;
using Microsoft::WRL::ComPtr;
constexpr Palette colors{0, 0x448aff, 0x83f2ff, 0xfffced, 0};

void render() {
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "WIC");
    ComPtr<IWICBitmap> bitmap;
    constexpr UINT width = 640, height = 360;
    check(factory->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap), "Bitmap");
    ComPtr<ID2D1Factory> d2d;
    check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()), "Factory");
    ComPtr<ID2D1RenderTarget> target;
    check(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), D2D1::RenderTargetProperties(), &target), "Preview");
    AudioFrame audio;
    audio.spectrum.fill(.75f);
    for (size_t i=0; i<audio.waveform.size(); ++i) audio.waveform[i] = std::sin(.1f*static_cast<float>(i));
    audio.bass = .8f;
    VisualSettings s;
    auto draw = [&](float alpha) {
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0u, 0.f));
        draw_visualizer(target.Get(), {0,0,width,height}, s, audio, alpha, colors);
        check(target->EndDraw(), "Preview draw");
        std::vector<UINT> pixels(width*height);
        check(bitmap->CopyPixels(nullptr, width*4, width*height*4, reinterpret_cast<BYTE*>(pixels.data())), "Read");
        UINT64 sum{};
        for (size_t i=0; i<pixels.size(); ++i) {
            const auto p = pixels[i];
            if ((p&255) > (p>>24) || ((p>>8)&255) > (p>>24) || ((p>>16)&255) > (p>>24))
                throw std::runtime_error("Non-premultiplied output.");
            if (p && (i/width < height*.8f || i/width > height*.94f || i%width < width*.14f || i%width > width*.86f))
                throw std::runtime_error("Unexpected overlay placement.");
            sum += p>>24;
        }
        return sum;
    };
    if (draw(1)) throw std::runtime_error("Disabled visualizer is visible.");
    s.enabled = true;
    for (const auto style : {L"spectrum", L"waveform"}) {
        s.style = style;
        s.bass_pulse = false;
        const auto full = draw(1);
        const auto half = draw(.5f);
        if (draw(0) || !half || half >= full) throw std::runtime_error("Invalid silence fade.");
        s.bass_pulse = true;
        if (draw(1) <= full) throw std::runtime_error("Expected a bass glow.");
    }
}

void composition() {
    ComPtr<ID3D11Device> d3d;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr,
          0, D3D11_SDK_VERSION, &d3d, nullptr, nullptr), "Create WARP device");
    ComPtr<IDXGIDevice> device;
    check(d3d.As(&device), "DXGI");
    ComPtr<IDCompositionDevice> dcomp;
    check(DCompositionCreateDevice(device.Get(), IID_PPV_ARGS(&dcomp)), "DComp");
    ComPtr<IDCompositionVisual> video;
    check(dcomp->CreateVisual(&video), "Video");
    AudioFrame audio;
    audio.spectrum.fill(.2f);
    VisualSettings s;
    s.enabled = true;
    Overlay overlay(device.Get(), dcomp.Get(), video.Get());
    overlay.present(1920, 1080, s, audio, 1, colors);
    s.position = L"top-left";
    s.style = L"waveform";
    overlay.present(1920, 1080, s, audio, .9f, colors);
    overlay.present(2560, 1440, s, audio, 1, colors);
}

} // namespace

int main(int argc, char**) {
    try {
        turbo::check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize COM");
        struct Cleanup { ~Cleanup() { CoUninitialize(); } } cleanup;
        render();
        if (argc > 1) composition();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
