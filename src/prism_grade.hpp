#pragma once

#include <windows.h>
#include <filesystem>
#include <memory>

struct ID3D11Device;
struct ID3D11RenderTargetView;
struct ID3D11ShaderResourceView;

namespace turbo {

struct GradeSettings {
    // Signed adjustments use [-1, 1]. Exposure uses stops and gamma is an exponent control.
    float brightness{}, contrast{}, saturation{}, temperature{}, tint{};
    float exposure{}, gamma{1.f}, highlights{}, shadows{}, black_level{}, vibrance{};
    float vignette{}, grain{}, aberration{}, sharpening{}, soft_focus{}, light_rays{};
    bool bloom{};
    float bloom_intensity{.20f}, bloom_threshold{.75f}, bloom_radius{.35f}, bloom_knee{.50f};
    float lut_strength{1.f};

    bool operator==(const GradeSettings&) const = default;
};

// The media controller can keep using the native presentation path when
// the current settings do not modify any pixels.
[[nodiscard]] bool grade_active(const GradeSettings& settings, bool has_lut = false) noexcept;
void validate_lut(const std::filesystem::path&);

class PrismGrade {
public:
    explicit PrismGrade(ID3D11Device*);
    ~PrismGrade();

    PrismGrade(const PrismGrade&) = delete;
    PrismGrade& operator=(const PrismGrade&) = delete;

    // Source and destination must be different resources. Both expect SDR
    // sRGB-encoded RGB in UNORM views. Restores the resource bindings to empty.
    void render(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target,
                UINT width, UINT height, const GradeSettings& settings);

    // Load a new LUT atomically. An invalid replacement leaves the old one intact.
    void load_lut(const std::filesystem::path& path);
    void clear_lut() noexcept;
    [[nodiscard]] bool has_lut() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
