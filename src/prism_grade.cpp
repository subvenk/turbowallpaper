#include "prism_grade.hpp"
#include "native.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <locale>
#include <optional>
#include <sstream>
#include <vector>

#include "prism_grade_vs.inc"
#include "prism_grade_ps.inc"
#include "prism_extract_ps.inc"
#include "prism_blur_ps.inc"
#include "prism_composite_ps.inc"

namespace turbo {
namespace {

using Microsoft::WRL::ComPtr;
using Vector = std::array<float, 4>;

struct Constants {
    Vector adjustments, colors, range, detail, bloom, image, filter, lut_scale, lut_offset;
};

struct LutData {
    std::vector<Vector> rgb;
    std::array<float, 3> minimum{0, 0, 0}, maximum{1, 1, 1};
    UINT size{};
};

bool parse_color(std::istream& input, std::array<float, 3>& rgb) {
    for (auto& value : rgb)
        if (!(input >> value) || !std::isfinite(value) || std::abs(value) > 16.f)
            return false;
    input >> std::ws;
    return input.eof();
}

LutData parse_lut(const std::filesystem::path& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    constexpr size_t limit = 16 * 1024 * 1024;
    if (ec || !size || size > limit)
        throw std::runtime_error("Choose an existing .cube file no larger than 16 MiB.");
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot read the .cube file.");

    LutData result;
    bool minimum_seen{}, maximum_seen{};
    size_t consumed{};
    std::string line;
    while (std::getline(file, line)) {
        const auto fail = [] { throw std::runtime_error("Invalid .cube lookup table."); };
        consumed += line.size() + 1;
        if (consumed > limit || line.size() > 1024) fail();
        if (consumed == line.size() + 1 && line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
        const auto comment = line.find('#');
        if (comment != std::string::npos) line.resize(comment);
        std::istringstream fields(line);
        fields.imbue(std::locale::classic());
        std::string tag;
        if (!(fields >> tag)) continue;
        if (tag == "TITLE" && result.rgb.empty()) continue;
        if (tag == "LUT_3D_SIZE" && !result.size) {
            int length{};
            if (!(fields >> length) || (length != 17 && length != 33 && length != 65))
                throw std::runtime_error("Choose a .cube file sized 17, 33, or 65.");
            fields >> std::ws;
            if (!fields.eof()) fail();
            result.size = static_cast<UINT>(length);
            result.rgb.reserve(result.size * result.size * result.size);
            continue;
        }
        if (tag == "DOMAIN_MIN" && !minimum_seen && result.rgb.empty()) {
            if (!parse_color(fields, result.minimum)) fail();
            minimum_seen = true;
            continue;
        }
        if (tag == "DOMAIN_MAX" && !maximum_seen && result.rgb.empty()) {
            if (!parse_color(fields, result.maximum)) fail();
            maximum_seen = true;
            continue;
        }
        if (!result.size || result.rgb.size() >= result.size * result.size * result.size) fail();
        fields.clear();
        fields.seekg(0);
        std::array<float, 3> rgb{};
        if (!parse_color(fields, rgb)) fail();
        result.rgb.push_back({rgb[0], rgb[1], rgb[2], 1.f});
    }
    if (file.bad() || !result.size || result.rgb.size() != result.size * result.size * result.size)
        throw std::runtime_error("LUT data does not match the declared cube size.");
    for (size_t i = 0; i < result.minimum.size(); ++i)
        if (result.maximum[i] - result.minimum[i] < .00001f)
            throw std::runtime_error("Each LUT domain maximum must be greater than its minimum.");
    return result;
}

float cap(float value, float minimum, float maximum, float fallback = 0.f) noexcept {
    return std::isfinite(value) ? std::clamp(value, minimum, maximum) : fallback;
}

struct Surface {
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11RenderTargetView> target;
    UINT width{}, height{};
};

Surface make_surface(ID3D11Device* device, UINT width, UINT height) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.ArraySize = desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R11G11B10_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    check(device->CreateTexture2D(&desc, nullptr, &texture), "Allocate bloom texture");
    Surface result;
    result.width = width;
    result.height = height;
    check(device->CreateShaderResourceView(texture.Get(), nullptr, &result.view), "Read bloom texture");
    check(device->CreateRenderTargetView(texture.Get(), nullptr, &result.target), "Draw bloom texture");
    return result;
}

struct BloomSurfaces {
    BloomSurfaces(ID3D11Device* device, UINT w, UINT h)
        : width(w), height(h), half(make_surface(device, (w + 1) / 2, (h + 1) / 2)),
          narrow(make_surface(device, (w + 3) / 4, (h + 3) / 4)),
          scratch(make_surface(device, narrow.width, narrow.height)),
          broad(make_surface(device, (w + 7) / 8, (h + 7) / 8)),
          broad_scratch(make_surface(device, broad.width, broad.height)) {}

    UINT width, height;
    Surface half, narrow, scratch, broad, broad_scratch;
};

} // namespace

struct PrismGrade::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> grade, extract, blur, composite;
    ComPtr<ID3D11Buffer> settings;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11ShaderResourceView> lut;
    Vector lut_scale{}, lut_offset{};
    std::optional<BloomSurfaces> bloom;

    explicit Impl(ID3D11Device* graphics) : device(graphics) {
        if (!graphics) throw std::invalid_argument("A Direct3D device is required.");
        graphics->GetImmediateContext(&context);
        check(graphics->CreateVertexShader(prism_grade_vs, sizeof(prism_grade_vs), nullptr, &vertex),
              "Create Prism vertex shader");
        make_shader(prism_grade_ps, grade);
        make_shader(prism_extract_ps, extract);
        make_shader(prism_blur_ps, blur);
        make_shader(prism_composite_ps, composite);

        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(Constants);
        buffer.Usage = D3D11_USAGE_DEFAULT;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check(graphics->CreateBuffer(&buffer, nullptr, &settings), "Create grading settings buffer");

        D3D11_SAMPLER_DESC sampling{};
        sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampling.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampling.MaxAnisotropy = 1;
        sampling.MaxLOD = D3D11_FLOAT32_MAX;
        check(graphics->CreateSamplerState(&sampling, &sampler), "Create grading sampler");

        D3D11_RASTERIZER_DESC rasterizer{};
        rasterizer.FillMode = D3D11_FILL_SOLID;
        rasterizer.CullMode = D3D11_CULL_NONE;
        rasterizer.DepthClipEnable = TRUE;
        check(graphics->CreateRasterizerState(&rasterizer, &raster), "Create grading rasterizer");
    }

    template <size_t size>
    void make_shader(const BYTE (&data)[size], ComPtr<ID3D11PixelShader>& shader) {
        check(device->CreatePixelShader(data, size, nullptr, &shader), "Create Prism pixel shader");
    }

    void begin() {
        context->RSSetState(raster.Get());
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->OMSetBlendState(nullptr, nullptr, UINT_MAX);
        context->OMSetDepthStencilState(nullptr, 0);
        context->VSSetShader(vertex.Get(), nullptr, 0);
        context->GSSetShader(nullptr, nullptr, 0);
        context->HSSetShader(nullptr, nullptr, 0);
        context->DSSetShader(nullptr, nullptr, 0);
        context->PSSetConstantBuffers(0, 1, settings.GetAddressOf());
        context->PSSetSamplers(0, 1, sampler.GetAddressOf());
    }

    void draw(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, UINT width, UINT height,
              ID3D11PixelShader* shader, const Constants& constants,
              ID3D11ShaderResourceView* narrow = nullptr, ID3D11ShaderResourceView* broad = nullptr) {
        D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        context->RSSetViewports(1, &viewport);
        context->UpdateSubresource(settings.Get(), 0, nullptr, &constants, 0, 0);
        context->OMSetRenderTargets(1, &target, nullptr);
        context->PSSetShader(shader, nullptr, 0);
        ID3D11ShaderResourceView* resources[]{source, narrow, broad, lut.Get()};
        context->PSSetShaderResources(0, 4, resources);
        context->Draw(3, 0);
        ID3D11ShaderResourceView* empty[4]{};
        context->PSSetShaderResources(0, 4, empty);
        context->OMSetRenderTargets(0, nullptr, nullptr);
    }

    void blur_pass(ID3D11ShaderResourceView* source, const Surface& target, Constants constants, bool horizontal) {
        const float x = 1.f / target.width;
        const float y = 1.f / target.height;
        constants.filter = {horizontal ? x : 0.f, horizontal ? 0.f : y, 0, 0};
        draw(source, target.target.Get(), target.width, target.height, blur.Get(), constants);
    }
};

PrismGrade::PrismGrade(ID3D11Device* device) : impl_(std::make_unique<Impl>(device)) {}
PrismGrade::~PrismGrade() = default;

bool grade_active(const GradeSettings& s, bool has_lut) noexcept {
    return s.brightness != 0 || s.contrast != 0 || s.saturation != 0 ||
           s.temperature != 0 || s.tint != 0 || s.exposure != 0 || s.gamma != 1 ||
           s.highlights != 0 || s.shadows != 0 || s.black_level != 0 || s.vibrance != 0 ||
           s.vignette > 0 || s.grain > 0 || s.aberration > 0 || s.sharpening > 0 ||
           s.soft_focus > 0 || s.light_rays > 0 || (s.bloom && s.bloom_intensity > 0) ||
           (has_lut && s.lut_strength > 0);
}

void PrismGrade::render(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target,
                        UINT width, UINT height, const GradeSettings& s) {
    if (!source || !target || !width || !height)
        throw std::invalid_argument("Prism grading requires valid input and output surfaces.");
    auto& gpu = *impl_;
    const auto scalar = [](float f) { return cap(f, -1, 1); };
    const auto factor = [](float f) { return cap(f, 0, 1); };
    const float rays = factor(s.light_rays);
    const float intensity = s.bloom ? factor(s.bloom_intensity) : 0.f;
    Constants params{
        {std::exp2(cap(s.exposure, -3, 3)), std::exp2(scalar(s.contrast)), 1 + scalar(s.saturation), scalar(s.brightness)},
        {scalar(s.temperature), scalar(s.tint), 1.f / cap(s.gamma, .5f, 2.f, 1.f), scalar(s.vibrance)},
        {scalar(s.shadows), scalar(s.highlights), scalar(s.black_level), factor(s.vignette)},
        {factor(s.grain), factor(s.aberration), factor(s.sharpening), factor(s.soft_focus)},
        {intensity, factor(s.bloom_threshold), factor(s.bloom_radius), factor(s.bloom_knee)},
        {1.f / width, 1.f / height, rays, gpu.lut ? factor(s.lut_strength) : 0.f},
        {}, gpu.lut_scale, gpu.lut_offset
    };
    gpu.begin();
    if (intensity == 0 && rays == 0) {
        gpu.bloom.reset();
        gpu.draw(source, target, width, height, gpu.grade.Get(), params);
        return;
    }
    if (!gpu.bloom || gpu.bloom->width != width || gpu.bloom->height != height)
        gpu.bloom.emplace(gpu.device.Get(), width, height);
    const auto& passes = *gpu.bloom;
    gpu.draw(source, passes.half.target.Get(), passes.half.width, passes.half.height, gpu.extract.Get(), params);
    gpu.blur_pass(passes.half.view.Get(), passes.scratch, params, true);
    gpu.blur_pass(passes.scratch.view.Get(), passes.narrow, params, false);
    gpu.blur_pass(passes.narrow.view.Get(), passes.broad_scratch, params, true);
    gpu.blur_pass(passes.broad_scratch.view.Get(), passes.broad, params, false);
    gpu.draw(source, target, width, height, gpu.composite.Get(), params, passes.narrow.view.Get(), passes.broad.view.Get());
}

void PrismGrade::load_lut(const std::filesystem::path& path) {
    const auto data = parse_lut(path);
    D3D11_TEXTURE3D_DESC format{};
    format.Width = format.Height = format.Depth = data.size;
    format.MipLevels = 1;
    format.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    format.Usage = D3D11_USAGE_IMMUTABLE;
    format.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const auto row = static_cast<UINT>(sizeof(Vector) * data.size);
    const D3D11_SUBRESOURCE_DATA content{data.rgb.data(), row, row * data.size};
    ComPtr<ID3D11Texture3D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    check(impl_->device->CreateTexture3D(&format, &content, &texture), "Upload LUT");
    check(impl_->device->CreateShaderResourceView(texture.Get(), nullptr, &view), "Create LUT texture view");
    for (size_t i = 0; i < data.minimum.size(); ++i) {
        impl_->lut_scale[i] = 1.f / (data.maximum[i] - data.minimum[i]);
        impl_->lut_offset[i] = -data.minimum[i] * impl_->lut_scale[i];
    }
    impl_->lut_scale[3] = (data.size - 1.f) / data.size;
    impl_->lut_offset[3] = .5f / data.size;
    impl_->lut = std::move(view);
}

void validate_lut(const std::filesystem::path& path) {
    (void)parse_lut(path);
}

void PrismGrade::clear_lut() noexcept { impl_->lut.Reset(); }
bool PrismGrade::has_lut() const noexcept { return static_cast<bool>(impl_->lut); }

} // namespace turbo
