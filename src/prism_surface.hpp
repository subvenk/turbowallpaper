#pragma once

#include "video.hpp"
#include "prism_grade.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace turbo {

struct Photo;

class PrismSurface {
public:
    explicit PrismSurface(ID3D11Device*);
    void resize(unsigned width, unsigned height);
    void photo(const Photo&);
    void depth(const Photo&);
    void discard_depth() noexcept;
    void frame_input();
    void grade(GradeSettings, const std::filesystem::path&);
    IDXGISurface* frame_target() const { return frame_target_.Get(); }
    IDXGISwapChain1* surface() const { return chain_.Get(); }
    bool draw(Fit, float x = 0, float y = 0, float strength = 0, bool invert = false,
              float zoom = 0, float focus = 0);
    bool draw_video_frame();

private:
    bool present();
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> chain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> output_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> photo_, depth_;
    Microsoft::WRL::ComPtr<IDXGISurface> frame_target_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> view_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> scratch_output_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> scratch_input_;
    std::unique_ptr<PrismGrade> grade_;
    GradeSettings grade_settings_;
    std::filesystem::path lut_;
    unsigned width_{}, height_{}, source_width_{}, source_height_{};
};

} // namespace turbo
