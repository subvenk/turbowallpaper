#include "visual_options.hpp"
#include <iostream>
#include <stdexcept>

using namespace turbo;
static void require(bool v) {
    if (!v) throw std::runtime_error("Visualizer options test failed.");
}
int main() {
    try {
        auto s = parse_visual(L"");
        require(!s.enabled && s.bands == 64 && s.fps == 30 && s.color == L"auto");
        const Palette p{1, 2, 3, 4, 5};
        require(visual_palette(s, p) == p);
        set_visual_option(s,L"on");
        set_visual_option(s,L"style",L"waveform");
        set_visual_option(s,L"color",L"#3ABCdf");
        require(visual_palette(s,p)[2] == 0x3abcdf);
        set_visual_option(s,L"gradient",L"#112233 #445566");
        set_visual_option(s,L"bass-pulse",L"on");
        set_visual_option(s,L"width",L"100");
        set_visual_option(s,L"position",L"top-left");
        require(visual_palette(s,p)[1] == 0x112233 && visual_palette(s,p)[2] == 0x445566);
        require(parse_visual(serialize_visual(s)) == s);
        require(visual_json(s).find(L"\"enabled\":true") != std::wstring::npos);
        for (auto bad : {L"v2",L"v1 on off",L"wrong"}) {
            try { parse_visual(bad); return 1; } catch (const std::invalid_argument&) {}
        }
        for (auto opt : {L"color",L"style",L"height",L"fps",L"bands",L"gradient",L"spacing",L"position"}) {
            try { set_visual_option(s,opt,L"999"); return 1; } catch (const std::invalid_argument&) {}
        }
        set_visual_option(s,L"reset");
        VisualSettings defaults;
        defaults.enabled = true;
        require(s == defaults);
        require(parse_visual(serialize_visual(s)) == defaults);
        set_visual_option(s,L"off");
        set_visual_option(s,L"opacity",L"0");
        set_visual_option(s,L"reset");
        require(s == VisualSettings{});
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what(); return 1; }
}
