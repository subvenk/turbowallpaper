#include "visual_options.hpp"

#include <format>
#include <sstream>
#include <stdexcept>

namespace turbo {
namespace {

struct Number {
    std::wstring_view name;
    unsigned VisualSettings::*field;
    unsigned low, high;
};

// The order is part of the v1 settings format.
constexpr Number numbers[]{
    {L"sensitivity", &VisualSettings::sensitivity, 0, 100},
    {L"smoothing", &VisualSettings::smoothing, 0, 100},
    {L"opacity", &VisualSettings::opacity, 0, 100},
    {L"glow", &VisualSettings::glow, 0, 100},
    {L"fps", &VisualSettings::fps, 15, 60},
    {L"bands", &VisualSettings::bands, 32, 128},
    {L"width", &VisualSettings::width, 10, 100},
    {L"height", &VisualSettings::height, 3, 50},
    {L"spacing", &VisualSettings::spacing, 0, 90},
    {L"thickness", &VisualSettings::thickness, 1, 12},
    {L"intensity", &VisualSettings::intensity, 0, 100},
    {L"decay", &VisualSettings::decay, 0, 100}
};

unsigned number(const Number& rule, std::wstring_view text) {
    unsigned value{};
    if (text.empty()) throw std::invalid_argument("A visualizer value is required.");
    for (wchar_t c : text) {
        if (c < L'0' || c > L'9') throw std::invalid_argument("Expected a nonnegative integer.");
        value = value*10 + static_cast<unsigned>(c-L'0');
        if (value > rule.high) break;
    }
    if (rule.field == &VisualSettings::fps && value != 15 && value != 30 && value != 60)
        throw std::invalid_argument("Choose 15, 30 or 60 FPS.");
    if (rule.field == &VisualSettings::bands && value != 32 && value != 64 && value != 128)
        throw std::invalid_argument("Choose 32, 64 or 128 bands.");
    if (value < rule.low || value > rule.high)
        throw std::invalid_argument(std::format("Expected a value from {} to {}.", rule.low, rule.high));
    return value;
}

unsigned rgb(std::wstring_view text) {
    constexpr auto error = "Expected a color like #3478FF.";
    if (text.size() != 7 || text.front() != L'#') throw std::invalid_argument(error);
    unsigned value{};
    for (wchar_t c : text.substr(1)) {
        value *= 16;
        if (c >= L'0' && c <= L'9') value += c-L'0';
        else if (c >= L'A' && c <= L'F') value += c-L'A'+10;
        else if (c >= L'a' && c <= L'f') value += c-L'a'+10;
        else throw std::invalid_argument(error);
    }
    return value;
}

bool toggle(std::wstring_view value) {
    if (value == L"on") return true;
    if (value == L"off") return false;
    throw std::invalid_argument("Expected on or off.");
}

} // namespace

void set_visual_option(VisualSettings& s, std::wstring_view option, std::wstring_view value) {
    if (option == L"on" || option == L"off" || option == L"reset") {
        if (!value.empty()) throw std::invalid_argument("Unexpected visualizer argument.");
        if (option == L"reset") {
            const bool enabled = s.enabled;
            s = VisualSettings{};
            s.enabled = enabled;
        } else {
            s.enabled = toggle(option);
        }
    } else if (option == L"bass-pulse") {
        s.bass_pulse = toggle(value);
    } else if (option == L"style") {
        if (value != L"spectrum" && value != L"waveform")
            throw std::invalid_argument("Choose spectrum or waveform.");
        s.style = value;
    } else if (option == L"position") {
        const auto split = value.find(L'-');
        const auto y = value.substr(0, split);
        const auto x = split == value.npos ? std::wstring_view{} : value.substr(split+1);
        if ((y != L"top" && y != L"center" && y != L"bottom") ||
            (x != L"left" && x != L"center" && x != L"right"))
            throw std::invalid_argument("Use top, center or bottom followed by -left, -center or -right.");
        s.position = value;
    } else if (option == L"color") {
        if (value == L"auto" || value == L"monochrome") s.color = value;
        else {
            s.primary = rgb(value);
            s.color = L"custom";
        }
    } else if (option == L"gradient") {
        if (value.size() != 15 || value[7] != L' ')
            throw std::invalid_argument("Expected two #RRGGBB colors.");
        const auto first = rgb(value.substr(0, 7));
        const auto second = rgb(value.substr(8));
        s.primary = first;
        s.secondary = second;
        s.color = L"gradient";
    } else {
        for (const auto& rule : numbers) {
            if (rule.name != option) continue;
            s.*rule.field = number(rule, value);
            return;
        }
        throw std::invalid_argument("Unknown visualizer option.");
    }
}

std::wstring serialize_visual(const VisualSettings& s) {
    auto text = std::format(L"v1 {} {} {} {} {} #{:06X} #{:06X}",
        s.enabled ? L"on" : L"off", s.bass_pulse ? L"on" : L"off",
        s.style, s.position, s.color, s.primary, s.secondary);
    for (const auto& rule : numbers) text += L" " + std::to_wstring(s.*rule.field);
    return text;
}

VisualSettings parse_visual(std::wstring_view text) {
    VisualSettings s;
    if (text.empty()) return s;
    std::wistringstream input{std::wstring(text)};
    std::wstring version, enabled, pulse, style, position, mode, first, second;
    constexpr auto error = "Invalid visualizer settings.";
    if (!(input >> version >> enabled >> pulse >> style >> position >> mode >> first >> second) || version != L"v1")
        throw std::invalid_argument(error);
    s.enabled = toggle(enabled);
    s.bass_pulse = toggle(pulse);
    set_visual_option(s, L"style", style);
    set_visual_option(s, L"position", position);
    if (mode != L"auto" && mode != L"monochrome" && mode != L"custom" && mode != L"gradient")
        throw std::invalid_argument(error);
    s.color = mode;
    s.primary = rgb(first);
    s.secondary = rgb(second);
    for (const auto& rule : numbers) {
        std::wstring value;
        if (!(input >> value)) throw std::invalid_argument(error);
        s.*rule.field = number(rule, value);
    }
    if (!(input >> std::ws).eof()) throw std::invalid_argument(error);
    return s;
}

Palette visual_palette(const VisualSettings& s, const Palette& source) {
    if (s.color == L"custom") return {s.primary, s.primary, s.primary, s.primary, s.primary};
    if (s.color == L"gradient") return {s.primary, s.primary, s.secondary, s.secondary, s.secondary};
    if (s.color == L"monochrome" || source == Palette{})
        return {0x303030, 0xd0d0d0, 0x888888, 0xf0f0f0, 0x555555};
    return source;
}

std::wstring visual_json(const VisualSettings& s) {
    // All textual members are validated enum names.
    auto json = std::format(
        LR"({{"enabled":{},"bass_pulse":{},"style":"{}","color":"{}","position":"{}","primary":"#{:06X}","secondary":"#{:06X}")",
        s.enabled, s.bass_pulse, s.style, s.color, s.position, s.primary, s.secondary);
    for (const auto& rule : numbers) json += std::format(LR"(,"{}":{})", rule.name, s.*rule.field);
    return json + L"}";
}

} // namespace turbo
