#pragma once

#include "visual_settings.hpp"
#include <string_view>

namespace turbo {

// Validation is shared across command-line, GUI, pipe and persisted settings.
void set_visual_option(VisualSettings& settings, std::wstring_view option, std::wstring_view value = {});
std::wstring serialize_visual(const VisualSettings& settings);
VisualSettings parse_visual(std::wstring_view text);
Palette visual_palette(const VisualSettings& settings, const Palette& source);
std::wstring visual_json(const VisualSettings& settings);

} // namespace turbo
