#include "prism_particles.hpp"
#include "native.hpp"

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "prism_particles_vs.hpp"
#include "prism_particles_ps.hpp"

namespace turbo {
namespace {

using Microsoft::WRL::ComPtr;

struct Constants {
    float inverse_width, inverse_height, time;
    std::uint32_t style;
    float size, speed, wind, turbulence;
    float opacity, glow, pulse, padding;
    float tint[3], reserved;
};
static_assert(sizeof(Constants) == 64);

float percent(unsigned value) {
    return std::min(value, 100u) * .01f;
}

float sprite_area(ParticleStyle style, float radius) {
    // Use the maximum projected quad area (including its soft edge) rather
    // than the opaque core. Rotation preserves this area.
    float shape = 1;
    switch (style) {
    case ParticleStyle::rain: shape = .26f; break;
    case ParticleStyle::snow: shape = .41f; break;
    case ParticleStyle::embers: shape = .28f; break;
    case ParticleStyle::dust: shape = .43f; break;
    case ParticleStyle::stars: shape = .48f; break;
    case ParticleStyle::bokeh: shape = 9.f; break;
    default: break;
    }
    return 4 * radius * radius * shape;
}

} // namespace

struct ParticleLayer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> compositor;
    ComPtr<IDCompositionVisual> parent, visual;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11BlendState> blend;
    ComPtr<ID3D11RasterizerState> rasterizer;
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<ID3D11RenderTargetView> target;
    unsigned width{}, height{};
    bool attached{};

    ~Impl() {
        if (attached) {
            parent->RemoveVisual(visual.Get());
            compositor->Commit();
        }
    }

    void resize(unsigned screen_width, unsigned screen_height) {
        ComPtr<IDXGIDevice> dxgi;
        check(device.As(&dxgi), "Get particle DXGI device");
        ComPtr<IDXGIAdapter> adapter;
        check(dxgi->GetAdapter(&adapter), "Get particle graphics adapter");
        ComPtr<IDXGIFactory2> factory;
        check(adapter->GetParent(IID_PPV_ARGS(&factory)), "Get particle swap chain factory");

        DXGI_SWAP_CHAIN_DESC1 desc{};
        // Soft, translucent sprites tolerate half-resolution rendering. This
        // quarters the compositor buffer allocation and clear bandwidth.
        desc.Width = (screen_width + 1) / 2;
        desc.Height = (screen_height + 1) / 2;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

        ComPtr<IDXGISwapChain1> next;
        check(factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &next),
              "Create particle composition swap chain");
        ComPtr<ID3D11Texture2D> back_buffer;
        check(next->GetBuffer(0, IID_PPV_ARGS(&back_buffer)), "Get particle back buffer");
        ComPtr<ID3D11RenderTargetView> render_target;
        check(device->CreateRenderTargetView(back_buffer.Get(), nullptr, &render_target), "Bind particle target");

        const D2D_MATRIX_3X2_F scale{float(screen_width) / desc.Width, 0, 0,
                                    float(screen_height) / desc.Height, 0, 0};
        check(visual->SetTransform(scale), "Scale particle layer to display");
        check(visual->SetContent(next.Get()), "Assign particle surface");
        chain = std::move(next);
        target = std::move(render_target);
        width = screen_width;
        height = screen_height;
    }
};

ParticleLayer::ParticleLayer(ID3D11Device* device, IDCompositionDevice* compositor, IDCompositionVisual* parent)
    : impl_(std::make_unique<Impl>()) {
    auto& p = *impl_;
    p.device = device;
    p.compositor = compositor;
    p.parent = parent;
    device->GetImmediateContext(&p.context);
    check(compositor->CreateVisual(&p.visual), "Create particle visual");
    check(device->CreateVertexShader(kParticleVS, sizeof(kParticleVS), nullptr, &p.vertex), "Load particle vertex shader");
    check(device->CreatePixelShader(kParticlePS, sizeof(kParticlePS), nullptr, &p.pixel), "Load particle pixel shader");

    D3D11_BUFFER_DESC data{};
    data.ByteWidth = sizeof(Constants);
    data.Usage = D3D11_USAGE_DEFAULT;
    data.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    check(device->CreateBuffer(&data, nullptr, &p.constants), "Create particle settings buffer");

    D3D11_BLEND_DESC blend{};
    auto& target = blend.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    check(device->CreateBlendState(&blend, &p.blend), "Create particle blend state");

    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = TRUE;
    check(device->CreateRasterizerState(&rasterizer, &p.rasterizer), "Create particle rasterizer");
}

ParticleLayer::~ParticleLayer() = default;
IUnknown* ParticleLayer::surface() const noexcept { return impl_->chain.Get(); }

bool ParticleLayer::present(unsigned width, unsigned height, const ParticleSettings& settings,
                            double elapsed, float pulse, float fog) {
    if (!width || !height) return false;
    auto& p = *impl_;
    const bool resize = p.width != width || p.height != height;
    if (resize) p.resize(width, height);

    pulse = std::isfinite(pulse) ? std::clamp(pulse, 0.f, 1.f) : 0.f;
    const float radius = (2.5f + 17.f * percent(settings.size)) *
                         std::clamp(height / 1080.f, .6f, 2.f);
    const float viewport_area = float(width) * height;
    const auto pixel_limit = static_cast<unsigned>(std::clamp(.2f * viewport_area /
        sprite_area(settings.style, radius), 0.f, 8192.f));
    auto limit = std::min({settings.limit, 8192u, pixel_limit});
    if (settings.style == ParticleStyle::stars) limit = std::min(limit, 24u);
    const auto count = static_cast<unsigned>(limit * std::min(1.f, percent(settings.density) * (1.f + .2f * pulse)));
    const auto color = [&](unsigned shift) { return float((settings.color >> shift) & 0xff) / 255.f; };
    constexpr float clear[4]{};
    const Constants data{
        1.f / width, 1.f / height, std::isfinite(elapsed) ? static_cast<float>(std::fmod(elapsed, 256.0)) : 0.f,
        static_cast<std::uint32_t>(settings.style),
        radius, .15f + 1.85f * percent(settings.speed), std::clamp(settings.wind, -100, 100) * .01f,
        percent(settings.turbulence), percent(settings.opacity), percent(settings.glow), pulse, 0,
        {color(16), color(8), color(0)}, 0,
    };

    ID3D11Buffer* constants = p.constants.Get();
    ID3D11RenderTargetView* target = p.target.Get();
    const D3D11_VIEWPORT viewport{0, 0, float((width + 1) / 2), float((height + 1) / 2), 0, 1};
    p.context->OMSetRenderTargets(1, &target, nullptr);
    p.context->ClearRenderTargetView(target, clear);
    p.context->UpdateSubresource(constants, 0, nullptr, &data, 0, 0);
    p.context->IASetInputLayout(nullptr);
    p.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    p.context->VSSetShader(p.vertex.Get(), nullptr, 0);
    p.context->VSSetConstantBuffers(0, 1, &constants);
    p.context->GSSetShader(nullptr, nullptr, 0);
    p.context->PSSetShader(p.pixel.Get(), nullptr, 0);
    p.context->PSSetConstantBuffers(0, 1, &constants);
    p.context->RSSetState(p.rasterizer.Get());
    p.context->RSSetViewports(1, &viewport);
    p.context->OMSetBlendState(p.blend.Get(), nullptr, ~0u);
    if (fog > 0) {
        auto mist = data;
        mist.style = 8;
        mist.opacity = std::clamp(fog, 0.f, 1.f) * .26f;
        p.context->UpdateSubresource(constants, 0, nullptr, &mist, 0, 0);
        p.context->DrawInstanced(4, 1, 0, 0);
        p.context->UpdateSubresource(constants, 0, nullptr, &data, 0, 0);
    }
    if (count && settings.opacity) p.context->DrawInstanced(4, count, 0, 0);
    p.context->OMSetRenderTargets(0, nullptr, nullptr);

    const auto result = p.chain->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (result != DXGI_ERROR_WAS_STILL_DRAWING) check(result, "Present particle layer");
    if (!p.attached) {
        // The existing music visualizer remains above the particles.
        check(p.parent->AddVisual(p.visual.Get(), FALSE, nullptr), "Attach particle layer");
        p.attached = true;
    }
    if (resize) check(p.compositor->Commit(), "Commit particle layer");
    return result == S_OK;
}

} // namespace turbo
