#include "prism_settings.hpp"
#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace turbo {
namespace {
struct Integer {
    std::wstring_view key;
    unsigned PrismSettings::*member;
    unsigned min, max;
};
constexpr Integer numbers[]{
    {L"depth.strength", &PrismSettings::strength, 0, 100},
    {L"effects.fps", &PrismSettings::fps, 15, 60},
    {L"particles.density", &PrismSettings::density, 0, 100},
    {L"particles.speed", &PrismSettings::speed, 0, 100},
    {L"particles.size", &PrismSettings::size, 0, 100},
    {L"particles.opacity", &PrismSettings::opacity, 0, 100},
    {L"particles.glow", &PrismSettings::glow, 0, 100},
    {L"particles.turbulence", &PrismSettings::turbulence, 0, 100},
    {L"particles.limit", &PrismSettings::limit, 0, 8192},
    {L"bloom.intensity", &PrismSettings::bloom_strength, 0, 100},
    {L"bloom.threshold", &PrismSettings::threshold, 0, 100},
    {L"bloom.radius", &PrismSettings::bloom_radius, 0, 100},
    {L"bloom.knee", &PrismSettings::bloom_knee, 0, 100},
    {L"effects.lut-strength", &PrismSettings::lut_strength, 0, 100},
    {L"effects.vignette", &PrismSettings::vignette, 0, 100},
    {L"effects.grain", &PrismSettings::grain, 0, 100},
    {L"effects.aberration", &PrismSettings::aberration, 0, 100},
    {L"effects.sharpening", &PrismSettings::sharpening, 0, 100},
    {L"effects.soft-focus", &PrismSettings::soft_focus, 0, 100},
    {L"effects.light-rays", &PrismSettings::light_rays, 0, 100},
    {L"effects.fog", &PrismSettings::fog, 0, 100},
    {L"depth.focus", &PrismSettings::depth_of_field, 0, 100}
};
constexpr std::pair<std::wstring_view, int PrismSettings::*> signed_numbers[]{
    {L"effects.brightness", &PrismSettings::brightness}, {L"effects.contrast", &PrismSettings::contrast},
    {L"effects.saturation", &PrismSettings::saturation}, {L"effects.temperature", &PrismSettings::temperature},
    {L"effects.tint", &PrismSettings::tint}, {L"effects.highlights", &PrismSettings::highlights},
    {L"effects.shadows", &PrismSettings::shadows}, {L"effects.black-level", &PrismSettings::black_level},
    {L"effects.vibrance", &PrismSettings::vibrance},
    {L"particles.wind", &PrismSettings::wind}
};
constexpr std::pair<std::wstring_view, bool PrismSettings::*> switches[]{
    {L"effects", &PrismSettings::enabled}, {L"bloom", &PrismSettings::bloom},
    {L"particles", &PrismSettings::particles}, {L"depth", &PrismSettings::depth}
};

bool toggle(std::wstring_view value) {
    if (value == L"on") return true;
    if (value == L"off") return false;
    throw std::invalid_argument("Use on or off.");
}

template<class T> T number(std::wstring_view input, T min, T max) {
    std::wistringstream stream{std::wstring(input)};
    stream.imbue(std::locale::classic());
    T v{};
    if (!(stream >> v) || !(stream >> std::ws).eof() || !std::isfinite(double(v)) || v < min || v > max)
        throw std::invalid_argument("Value is outside the supported range.");
    return v;
}
}

void set_prism(PrismSettings& s, std::wstring_view key, std::wstring_view value) {
    for (auto [name, member] : switches) {
        if (!key.starts_with(name) || key.size() <= name.size() || key[name.size()] != L'.') continue;
        const auto action = key.substr(name.size()+1);
        if (action == L"on" || action == L"off") {
            if (!value.empty()) throw std::invalid_argument("Unexpected effect argument.");
            s.*member = toggle(action);
            return;
        }
    }
    for (auto [name, member, min, max] : numbers) {
        if (name == key) {
            const auto v = number(value, int(min), int(max));
            if (member == &PrismSettings::fps && v != 15 && v != 30 && v != 60)
                throw std::invalid_argument("Choose 15, 30 or 60 FPS.");
            s.*member = static_cast<unsigned>(v);
            return;
        }
    }
    for (auto [name, member] : signed_numbers) {
        if (name == key) {
            s.*member = number(value, -100, 100);
            return;
        }
    }
    if (key == L"effects.gamma") s.gamma = number(value, .5, 2.);
    else if (key == L"effects.exposure") s.exposure = number(value, -3., 3.);
    else if (key == L"particles.reactive") s.reactive = toggle(value);
    else if (key == L"depth.invert") s.invert = toggle(value);
    else if (key == L"depth.import" || key == L"effects.lut") {
        if (value.size() > 32767 || value.find(L'\0') != value.npos) throw std::invalid_argument("Invalid asset path.");
        auto& path = key == L"depth.import" ? s.depth_map : s.lut;
        path = value;
        if (!path.empty() && (!path.is_absolute() || path.native().starts_with(L"\\\\")))
            throw std::invalid_argument("Choose an absolute local path.");
    } else if (key == L"particles.style") {
        for (auto name : {L"rain",L"snow",L"petals",L"fireflies",L"embers",L"dust",L"stars",L"bokeh"}) {
            if (name == value) { s.particle_style = name; return; }
        }
        throw std::invalid_argument("Unknown particle style.");
    } else if (key == L"camera.mode") {
        for (auto name : {L"still",L"cinematic",L"mouse",L"breathing",L"orbit",L"music",L"hybrid"}) {
            if (name == value) { s.camera_mode = name; return; }
        }
        throw std::invalid_argument("Unknown camera mode.");
    } else throw std::invalid_argument("Unknown Prism option.");
}

std::wstring serialize_prism(const PrismSettings& s) {
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << L"1";
    for (auto [name, member] : switches) out << L' ' << name << (s.*member ? L".on" : L".off") << L" \"\"";
    for (auto [name, member, min, max] : numbers) out << L' ' << name << L' ' << s.*member;
    for (auto [name, member] : signed_numbers) out << L' ' << name << L' ' << s.*member;
    out << L" effects.gamma " << s.gamma << L" effects.exposure " << s.exposure
        << L" particles.reactive " << (s.reactive ? L"on" : L"off")
        << L" depth.invert " << (s.invert ? L"on" : L"off")
        << L" particles.style " << s.particle_style << L" camera.mode " << s.camera_mode
        << L" depth.import " << std::quoted(s.depth_map.native()) << L" effects.lut " << std::quoted(s.lut.native());
    return out.str();
}

PrismSettings parse_prism(std::wstring_view text) {
    PrismSettings s;
    if (text.empty()) return s;
    std::wistringstream stream{std::wstring(text)};
    unsigned version{};
    if (!(stream >> version) || version != 1) throw std::invalid_argument("Incompatible Prism settings.");
    while (!(stream >> std::ws).eof()) {
        std::wstring key, value;
        if (!(stream >> key >> std::quoted(value))) throw std::invalid_argument("Invalid Prism settings.");
        set_prism(s, key, value);
    }
    return s;
}
} // namespace turbo
