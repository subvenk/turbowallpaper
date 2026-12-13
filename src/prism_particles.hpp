#pragma once

#include <memory>

struct IUnknown;
struct ID3D11Device;
struct IDCompositionDevice;
struct IDCompositionVisual;

namespace turbo {

enum class ParticleStyle : unsigned { rain, snow, petals, fireflies, embers, dust, stars, bokeh };

struct ParticleSettings {
    ParticleStyle style{ParticleStyle::rain};
    unsigned density{45}, speed{35}, size{35}, opacity{65};
    unsigned turbulence{25}, glow{20}, limit{1024};
    int wind{};
    unsigned color{0xdce9ff};
};

// Owned by the wallpaper renderer. Call on its composition thread, and only
// while particles are active. The caller schedules frames and supplies elapsed
// animation time (excluding pauses) and a smoothed bass envelope in [0, 1].
class ParticleLayer {
public:
    ParticleLayer(ID3D11Device*, IDCompositionDevice*, IDCompositionVisual*);
    ~ParticleLayer();
    ParticleLayer(const ParticleLayer&) = delete;
    ParticleLayer& operator=(const ParticleLayer&) = delete;

    // A nonblocking present may skip a frame while Desktop Window Manager is busy.
    bool present(unsigned width, unsigned height, const ParticleSettings&, double elapsed,
                 float pulse = 0, float fog = 0);
    IUnknown* surface() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
