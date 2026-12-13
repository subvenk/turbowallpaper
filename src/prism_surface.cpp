#include "prism_surface.hpp"
#include "native.hpp"
#include "photo.hpp"
#include "video_layout.hpp"

#include "prism_surface_vs.hpp"
#include "prism_surface_ps.hpp"

namespace turbo {
namespace {
using Microsoft::WRL::ComPtr;
struct View {
    SourceCrop source;
    float destination[4]{0, 0, 1, 1};
    float x{}, y{}, strength{}, invert{};
    float zoom{}, focus{}, texel_x{}, texel_y{};
};
static_assert(sizeof(View) == 64);

ComPtr<ID3D11ShaderResourceView> upload(ID3D11Device* device, const Photo& photo, bool depth = false) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = photo.width;
    desc.Height = photo.height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = depth ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    std::vector<uint8_t> grayscale;
    if (depth) {
        grayscale.resize(size_t(photo.width) * photo.height);
        for (size_t i = 0; i < grayscale.size(); ++i) grayscale[i] = photo.pixels[i * 4];
    }
    D3D11_SUBRESOURCE_DATA data{depth ? grayscale.data() : photo.pixels.data(), photo.width * (depth ? 1u : 4u), 0};
    ComPtr<ID3D11Texture2D> texture;
    check(device->CreateTexture2D(&desc, &data, &texture), "Upload wallpaper");
    ComPtr<ID3D11ShaderResourceView> view;
    check(device->CreateShaderResourceView(texture.Get(), nullptr, &view), "Read wallpaper texture");
    return view;
}
}

PrismSurface::PrismSurface(ID3D11Device* device) : device_(device) {
    device->GetImmediateContext(&context_);
    check(device->CreateVertexShader(kSurfaceVS, sizeof kSurfaceVS, nullptr, &vs_), "Create wallpaper vertex shader");
    check(device->CreatePixelShader(kSurfacePS, sizeof kSurfacePS, nullptr, &ps_), "Create wallpaper pixel shader");
    const D3D11_BUFFER_DESC buffer{sizeof(View), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
    check(device->CreateBuffer(&buffer, nullptr, &view_), "Create wallpaper constants");
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxAnisotropy = 1;
    check(device->CreateSamplerState(&sampler, &sampler_), "Create wallpaper sampler");
}

void PrismSurface::resize(unsigned width, unsigned height) {
    if (width == width_ && height == height_) return;
    if (chain_) {
        output_.Reset();
        check(chain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0), "Resize wallpaper swap chain");
    } else {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        check(device_.As(&dxgi), "Get wallpaper device");
        check(dxgi->GetAdapter(&adapter), "Get wallpaper adapter");
        check(adapter->GetParent(IID_PPV_ARGS(&factory)), "Get wallpaper factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        check(factory->CreateSwapChainForComposition(device_.Get(), &desc, nullptr, &chain_), "Create wallpaper swap chain");
    }
    ComPtr<ID3D11Texture2D> back;
    check(chain_->GetBuffer(0, IID_PPV_ARGS(&back)), "Get wallpaper buffer");
    check(device_->CreateRenderTargetView(back.Get(), nullptr, &output_), "Create wallpaper render target");
    frame_target_.Reset();
    scratch_output_.Reset();
    scratch_input_.Reset();
    width_ = width;
    height_ = height;
}

void PrismSurface::photo(const Photo& image) {
    photo_ = upload(device_.Get(), image);
    source_width_ = image.source_width;
    source_height_ = image.source_height;
}

void PrismSurface::depth(const Photo& image) { depth_ = upload(device_.Get(), image, true); }
void PrismSurface::discard_depth() noexcept { depth_.Reset(); }

void PrismSurface::grade(GradeSettings settings, const std::filesystem::path& lut) {
    if (!grade_active(settings, !lut.empty())) {
        grade_.reset();
        lut_.clear();
        scratch_input_.Reset();
        scratch_output_.Reset();
    } else {
        if (!grade_) grade_ = std::make_unique<PrismGrade>(device_.Get());
        if (lut != lut_) {
            if (lut.empty()) grade_->clear_lut();
            else grade_->load_lut(lut);
            lut_ = lut;
        }
    }
    grade_settings_ = settings;
}

void PrismSurface::frame_input() {
    if (frame_target_) return;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    check(device_->CreateTexture2D(&desc, nullptr, &texture), "Create GPU video input");
    check(texture.As(&frame_target_), "Get GPU video surface");
    check(device_->CreateShaderResourceView(texture.Get(), nullptr, &photo_), "Read GPU video input");
    source_width_ = width_;
    source_height_ = height_;
}

bool PrismSurface::draw(Fit fit, float x, float y, float strength, bool invert, float zoom, float focus) {
    if (grade_ && !scratch_output_) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width_;
        desc.Height = height_;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        check(device_->CreateTexture2D(&desc, nullptr, &texture), "Create grading input");
        check(device_->CreateShaderResourceView(texture.Get(), nullptr, &scratch_input_), "Read grading input");
        check(device_->CreateRenderTargetView(texture.Get(), nullptr, &scratch_output_), "Write grading input");
    }
    const auto screen = float(width_) / height_;
    const auto aspect = float(source_width_) / source_height_;
    View view{source_crop(aspect, screen, fit)};
    if (fit == Fit::contain) {
        if (aspect > screen) view.destination[3] = screen / aspect;
        else view.destination[2] = aspect / screen;
        view.destination[0] = (1 - view.destination[2]) / 2;
        view.destination[1] = (1 - view.destination[3]) / 2;
    }
    view.x = x;
    view.y = y;
    view.strength = depth_ ? strength : 0.f;
    view.invert = invert ? 1.f : 0.f;
    view.zoom = zoom;
    view.focus = depth_ ? focus : 0;
    view.texel_x = 1.f / width_;
    view.texel_y = 1.f / height_;
    const D3D11_VIEWPORT viewport{0, 0, float(width_), float(height_), 0, 1};
    ID3D11SamplerState* sampler = sampler_.Get();
    ID3D11ShaderResourceView* resources[]{photo_.Get(), depth_.Get()};
    ID3D11RenderTargetView* output = grade_ ? scratch_output_.Get() : output_.Get();
    ID3D11Buffer* constants = view_.Get();
    context_->UpdateSubresource(constants, 0, nullptr, &view, 0, 0);
    context_->RSSetViewports(1, &viewport);
    context_->RSSetState(nullptr);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->OMSetRenderTargets(1, &output, nullptr);
    context_->OMSetBlendState(nullptr, nullptr, ~0u);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    context_->PSSetShader(ps_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, &constants);
    context_->PSSetSamplers(0, 1, &sampler);
    context_->PSSetShaderResources(0, 2, resources);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* empty[2]{};
    context_->PSSetShaderResources(0, 2, empty);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    if (grade_) grade_->render(scratch_input_.Get(), output_.Get(), width_, height_, grade_settings_);
    return present();
}

bool PrismSurface::draw_video_frame() {
    // Frame transfer already applied the chosen fit. Grade it directly.
    if (grade_) {
        grade_->render(photo_.Get(), output_.Get(), width_, height_, grade_settings_);
    } else {
        ComPtr<ID3D11Resource> input, output;
        photo_->GetResource(&input);
        output_->GetResource(&output);
        context_->CopyResource(output.Get(), input.Get());
    }
    return present();
}

bool PrismSurface::present() {
    const auto result = chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) return false;
    check(result, "Present wallpaper");
    return true;
}
} // namespace turbo
