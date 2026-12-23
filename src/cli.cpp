#include "control.hpp"
#include "depth_installer.hpp"
#include "settings.hpp"
#include "visual_options.hpp"
#include "prism_settings.hpp"
#include "native.hpp"

#include <algorithm>
#include <limits>
#include <iomanip>
#include <sstream>
#include <span>
#include <utility>
#include <fstream>
#include <format>

namespace {

using namespace turbo;

constexpr std::wstring_view help =
    L"TurboWallpaper for Windows\r\n"
    L"\r\n"
    L"Usage: turbowallpaper <command>\r\n"
    L"\r\n"
    L"  set <media> [--display <number>] [--fit fill|contain]\r\n"
    L"      Apply a local MP4, JPEG, PNG, BMP or TIFF.\r\n"
    L"  monitors          List the display numbers for set.\r\n"
    L"  status [--json]   Show wallpaper and playback information.\r\n"
    L"  pause             Pause the video and show the Windows background.\r\n"
    L"  resume            Resume the last selected clip.\r\n"
    L"  stop              Release playback and show the Windows background.\r\n"
    L"  gui               Open the TurboWallpaper window.\r\n"
    L"  library add <file-or-folder> | list [--json] | favorites [--json] | cancel\r\n"
    L"  library favorite <id> on|off | apply <id> | remove <id> | locate <id> <file>\r\n"
    L"  palette [--json|refresh]   Show or rebuild the current wallpaper colors.\r\n"
    L"  visualizer on|off|reset|save|global|status [--json]\r\n"
    L"  visualizer style spectrum|waveform | color auto|monochrome|#RRGGBB\r\n"
    L"  visualizer gradient #RRGGBB #RRGGBB | bass-pulse on|off\r\n"
    L"  visualizer fps 15|30|60 | bands 32|64|128 | position bottom-center\r\n"
    L"  visualizer sensitivity|smoothing|opacity|glow|intensity|decay 0..100\r\n"
    L"  visualizer width 10..100 | height 3..50 | spacing 0..90 | thickness 1..12\r\n"
    L"  effects on|off|reset|save|global|status [--json]\r\n"
    L"  effects brightness|contrast|saturation|temperature -100..100\r\n"
    L"  bloom on|off | intensity|threshold|radius 0..100\r\n"
    L"  particles on|off | style rain|snow|petals|fireflies|embers|dust|stars|bokeh\r\n"
    L"  depth generate|cancel | import <map.png> | on|off | strength 0..100 | invert on|off\r\n"
    L"  depth install              Download and verify the optional local AI engine.\r\n"
    L"  depth usage [--json]       Show engine and generated map storage.\r\n"
    L"  depth uninstall [--yes]    Remove the AI engine and retain cached maps.\r\n"
    L"  depth clear-cache [--yes]  Delete generated maps only.\r\n"
    L"  camera mode still|cinematic|mouse|breathing|orbit|music|hybrid\r\n"
    L"  preset list | apply <name> | save <name> | remove <name>\r\n"
    L"  preset rename <name> <new-name> | export <name> <file.json> | import <file.json>\r\n"
    L"  startup on|off    Set whether TurboWallpaper launches at sign-in.\r\n"
    L"  play-during-fullscreen on|off\r\n"
    L"      Keep playing behind fullscreen or maximized apps on the selected display.\r\n"
    L"  profile status [--json] | set original|balanced|eco | battery on|off | reset\r\n"
    L"  oled status [--json] | on | off | reset | preview\r\n"
    L"  oled dim-after off|1..120 | dim-amount 10..80 | black-after off|2..240\r\n"
    L"  oled shift on|off\r\n"
    L"  diagnostics [--json] | sample [--json] | report [--json]\r\n"
    L"  policy reset      Recover unreadable performance and OLED preferences.\r\n"
    L"  exit              Close TurboWallpaper.\r\n"
    L"  --help            Show usage.\r\n";

class UsageError final : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Invocation {
    Request request;
    bool show_help{};
    bool json{};
    bool detailed_status{};
};

bool is_help(std::wstring_view argument) {
    return argument == L"--help" || argument == L"-h";
}

void read_preset(Request& request, const std::filesystem::path& file) {
    if (std::filesystem::file_size(file) > 65536) throw UsageError("Preset file exceeds 64 KiB.");
    std::ifstream source(file, std::ios::binary);
    if (!source) throw UsageError("Cannot read the preset.");
    const std::string bytes{std::istreambuf_iterator<char>(source), {}};
    std::wistringstream in(wide(bytes));
    wchar_t ch{};
    unsigned version{};
    std::wstring field;
    auto expect = [&](wchar_t expected) {
        if (!(in >> ch) || ch != expected) throw UsageError("Invalid Prism preset JSON.");
    };
    auto label = [&](std::wstring_view expected) {
        in >> std::ws;
        if (in.peek() != L'"' || !(in >> std::quoted(field)) || field != expected)
            throw UsageError("Invalid Prism preset field.");
        expect(L':');
    };
    auto string = [&](std::wstring& value) {
        in >> std::ws;
        if (in.peek() != L'"' || !(in >> std::quoted(value)) ||
            std::ranges::any_of(value, [](wchar_t c) { return c < 32; }))
            throw UsageError("Invalid Prism preset value.");
    };
    expect(L'{');
    label(L"version");
    if (!(in >> version) || version != 1) throw UsageError("Incompatible preset version.");
    expect(L',');
    label(L"name");
    string(request.value);
    expect(L',');
    label(L"settings");
    string(request.query);
    expect(L'}');
    if (!(in >> std::ws).eof()) throw UsageError("Unexpected preset content.");
    parse_prism(request.query);
}

unsigned display_number(std::wstring_view value) {
    unsigned number{};
    if (value.empty()) throw UsageError("Display must be a positive number. See monitors.");
    for (const wchar_t character : value) {
        if (character < L'0' || character > L'9') {
            throw UsageError("Display must be a positive number. See monitors.");
        }
        const auto digit = static_cast<unsigned>(character - L'0');
        if (number > (std::numeric_limits<unsigned>::max() - digit) / 10) {
            throw UsageError("Display number is too large. See monitors.");
        }
        number = number * 10 + digit;
    }
    if (!number) throw UsageError("Display must be a positive number. See monitors.");
    return number;
}

unsigned policy_number(std::wstring_view value, unsigned minimum, unsigned maximum, std::wstring_view label) {
    if (value.empty()) throw UsageError(utf8(label) + " requires a whole number.");
    unsigned number{};
    for (const wchar_t character : value) {
        if (character < L'0' || character > L'9')
            throw UsageError(utf8(label) + " accepts only a whole number or off.");
        const auto digit = static_cast<unsigned>(character - L'0');
        if (number > (maximum - digit) / 10) throw UsageError(utf8(label) + " is too large.");
        number = number * 10 + digit;
    }
    if (number < minimum || number > maximum)
        throw UsageError(utf8(label) + " must be " + std::to_string(minimum) + ".." + std::to_string(maximum) + '.');
    return number;
}

bool policy_switch(std::wstring_view value, std::wstring_view label) {
    if (value == L"on") return true;
    if (value == L"off") return false;
    throw UsageError(utf8(label) + " requires on or off.");
}

void parse_set(Request& request, std::span<wchar_t*> arguments) {
    const bool literal_path = !arguments.empty() && std::wstring_view(arguments.front()) == L"--";
    if (literal_path) arguments = arguments.subspan(1);
    if (arguments.empty() || !*arguments.front() ||
        (!literal_path && std::wstring_view(arguments.front()).starts_with(L"--"))) {
        throw UsageError("set requires a clip path.");
    }
    for (size_t index = 1; index < arguments.size(); index += 2) {
        const std::wstring_view option(arguments[index]);
        if (option != L"--display" && option != L"--fit") throw UsageError("Unknown set option: " + utf8(option));
        if (index + 1 == arguments.size()) throw UsageError("Missing value for " + utf8(option) + '.');
        const std::wstring_view value(arguments[index + 1]);
        if (option == L"--display") {
            if (request.display) throw UsageError("--display can only be specified once.");
            request.display = display_number(value);
        } else {
            if (request.fit) throw UsageError("--fit can only be specified once.");
            if (value == L"fill") request.fit = Fit::fill;
            else if (value == L"contain") request.fit = Fit::contain;
            else throw UsageError("--fit must be fill or contain.");
        }
    }
    request.clip = std::filesystem::absolute(arguments.front());
}

Invocation parse(std::span<wchar_t*> arguments) {
    Invocation invocation;
    if (arguments.empty() || (arguments.size() == 1 &&
        (is_help(arguments.front()) || std::wstring_view(arguments.front()) == L"help"))) {
        invocation.show_help = true;
        return invocation;
    }
    const std::wstring_view input(arguments.front());
    if (input == L"preset") {
        if (arguments.size() == 2 && is_help(arguments[1])) { invocation.show_help = true; return invocation; }
        if (arguments.size() < 2) throw UsageError("See preset --help.");
        auto& r = invocation.request;
        r.command = Command::prism;
        const std::wstring_view action(arguments[1]);
        r.option = L"preset." + std::wstring(action);
        if (action == L"list" && arguments.size() == 2) return invocation;
        if (arguments.size() == 3 && action == L"import") read_preset(r, arguments[2]);
        else if (arguments.size() == 3 && (action == L"save" || action == L"apply" || action == L"remove"))
            r.value = arguments[2];
        else if (arguments.size() == 4 && action == L"rename") {
            r.value = arguments[2];
            r.query = arguments[3];
        } else if (arguments.size() == 4 && action == L"export") {
            r.value = arguments[2];
            r.clip = std::filesystem::absolute(arguments[3]);
        } else throw UsageError("See preset --help for accepted arguments.");
        return invocation;
    }
    if (input == L"effects" || input == L"bloom" || input == L"particles" ||
        input == L"depth" || input == L"camera") {
        if (arguments.size() == 2 && is_help(arguments[1])) { invocation.show_help = true; return invocation; }
        if (arguments.size() < 2 || arguments.size() > 3) throw UsageError("Specify an effect option and its value.");
        auto& r = invocation.request;
        r.command = Command::prism;
        r.option = std::wstring(input) + L'.' + arguments[1];
        if (r.option == L"depth.install" || r.option == L"depth.uninstall" || r.option == L"depth.clear-cache") {
            if (arguments.size() == 3) {
                if (r.option == L"depth.install" || std::wstring_view(arguments[2]) != L"--yes")
                    throw UsageError("Unexpected depth argument.");
                r.enabled = true;
            }
            r.id = (static_cast<uint64_t>(GetCurrentProcessId()) << 32) | GetTickCount();
        } else if (r.option == L"depth.usage" || r.option == L"depth.status") {
            r.option = L"depth.usage";
            invocation.json = arguments.size() == 3;
            if (invocation.json && std::wstring_view(arguments[2]) != L"--json")
                throw UsageError("Use depth usage [--json].");
        } else if (r.option == L"effects.status" || r.option == L"effects.save" ||
            r.option == L"effects.global" || r.option == L"effects.reset" ||
            r.option == L"depth.generate" || r.option == L"depth.cancel") {
            invocation.json = arguments.size() == 3 && r.option == L"effects.status" &&
                              std::wstring_view(arguments[2]) == L"--json";
            if (arguments.size() == 3 && !invocation.json) throw UsageError("Unexpected effect argument.");
        } else {
            if (arguments.size() == 3) r.value = arguments[2];
            if (!r.value.empty() && (r.option == L"depth.import" || r.option == L"effects.lut"))
                r.value = std::filesystem::absolute(r.value).native();
            try {
                PrismSettings validation;
                set_prism(validation, r.option, r.value);
            } catch (const std::invalid_argument& e) { throw UsageError(e.what()); }
        }
        return invocation;
    }
    if (input == L"visualizer") {
        auto a = arguments.subspan(1);
        if (a.empty()) throw UsageError("Specify a visualizer option or --help.");
        if (a.size() == 1 && is_help(a.front())) { invocation.show_help = true; return invocation; }
        auto& r = invocation.request;
        r.command = Command::visualizer;
        r.option = a.front();
        if (r.option == L"status" || r.option == L"global" || r.option == L"save") {
            if (a.size()==2 && r.option==L"status" && std::wstring_view(a[1])==L"--json") invocation.json=true;
            else if (a.size()!=1) throw UsageError("Unexpected visualizer argument.");
        } else {
            const bool flag = r.option == L"on" || r.option == L"off" || r.option == L"reset";
            if (a.size() != (flag ? 1 : r.option == L"gradient" ? 3 : 2)) throw UsageError("Wrong number of visualizer arguments.");
            if (!flag) r.value = a[1];
            if (a.size()==3) r.value += std::wstring(L" ") + a[2];
            VisualSettings validation;
            try { set_visual_option(validation, r.option, r.value); }
            catch (const std::invalid_argument& e) { throw UsageError(e.what()); }
        }
        return invocation;
    }
    if (input == L"profile" || input == L"oled" || input == L"policy") {
        auto a = arguments.subspan(1);
        if (a.size() == 1 && is_help(a.front())) { invocation.show_help = true; return invocation; }
        auto& r = invocation.request;
        r.command = Command::policy;
        if (input == L"policy") {
            if (a.size() != 1 || std::wstring_view(a.front()) != L"reset")
                throw UsageError("Usage: policy reset");
            r.option = L"policy.reset";
            return invocation;
        }
        if (a.empty()) throw UsageError("Run turbowallpaper " + utf8(input) + " --help for usage.");
        const std::wstring_view action(a.front());
        if (input == L"profile") {
            if (action == L"status") {
                if (a.size() == 2 && std::wstring_view(a[1]) == L"--json") invocation.json = true;
                else if (a.size() != 1) throw UsageError("Usage: profile status [--json]");
                r.option = L"profile.status";
            } else if (action == L"set" && a.size() == 2) {
                const std::wstring_view value(a[1]);
                if (value != L"original" && value != L"balanced" && value != L"eco")
                    throw UsageError("Profile must be original, balanced or eco.");
                r.option = L"profile.set";
                r.value = value;
            } else if (action == L"battery" && a.size() == 2) {
                policy_switch(a[1], L"Battery override");
                r.option = L"profile.battery";
                r.value = a[1];
            } else if (action == L"reset" && a.size() == 1) {
                r.option = L"profile.reset";
            } else {
                throw UsageError("Usage: profile status|set original|balanced|eco|battery on|off|reset");
            }
        } else {
            if (action == L"status") {
                if (a.size() == 2 && std::wstring_view(a[1]) == L"--json") invocation.json = true;
                else if (a.size() != 1) throw UsageError("Usage: oled status [--json]");
                r.option = L"oled.status";
            } else if ((action == L"on" || action == L"off" || action == L"reset" || action == L"preview") &&
                       a.size() == 1) {
                r.option = L"oled." + std::wstring(action);
            } else if ((action == L"dim-after" || action == L"black-after") && a.size() == 2) {
                const std::wstring_view value(a[1]);
                if (value != L"off") {
                    const unsigned minimum = action == L"dim-after" ? 1 : 2;
                    const unsigned maximum = action == L"dim-after" ? 120 : 240;
                    policy_number(value, minimum, maximum, action == L"dim-after" ? L"Dim after" : L"Black after");
                }
                r.option = L"oled." + std::wstring(action);
                r.value = value;
            } else if (action == L"dim-amount" && a.size() == 2) {
                policy_number(a[1], 10, 80, L"Dim amount");
                r.option = L"oled.dim-amount";
                r.value = a[1];
            } else if (action == L"shift" && a.size() == 2) {
                policy_switch(a[1], L"Pixel shift");
                r.option = L"oled.shift";
                r.value = a[1];
            } else {
                throw UsageError("Usage: oled status|on|off|reset|preview|dim-after off|1..120|"
                                 "dim-amount 10..80|black-after off|2..240|shift on|off");
            }
        }
        return invocation;
    }
    if (input == L"diagnostics") {
        auto a = arguments.subspan(1);
        if (a.size() == 1 && is_help(a.front())) { invocation.show_help = true; return invocation; }
        auto& r = invocation.request;
        r.command = Command::diagnostics;
        if (a.empty()) {
            r.option = L"status";
        } else {
            const std::wstring_view action(a.front());
            if (action == L"--json") {
                if (a.size() != 1) throw UsageError("Usage: diagnostics [--json]");
                invocation.json = true;
                r.option = L"status";
            } else if (action == L"status" || action == L"sample" || action == L"report") {
                if (a.size() == 2 && std::wstring_view(a[1]) == L"--json") invocation.json = true;
                else if (a.size() != 1) throw UsageError("Unexpected diagnostics argument.");
                r.option = std::wstring(action);
            } else {
                throw UsageError("Usage: diagnostics [status|sample|report] [--json]");
            }
        }
        return invocation;
    }
    if (input == L"library" || input == L"palette") {
        auto& r = invocation.request;
        auto a = arguments.subspan(1);
        if (a.size() == 1 && is_help(a[0])) { invocation.show_help = true; return invocation; }
        const std::wstring_view sub = a.empty() ? L"" : a.front();
        if (input == L"palette") {
            if (a.size() > 1 || (!a.empty() && sub != L"--json" && sub != L"refresh"))
                throw UsageError("Usage: palette [--json|refresh]");
            r.command = sub == L"refresh" ? Command::palette_refresh : Command::palette;
            invocation.json = sub == L"--json";
        } else if ((sub == L"list" || sub == L"favorites") &&
                   (a.size() == 1 || (a.size() == 2 && std::wstring_view(a[1]) == L"--json"))) {
            r.command = Command::library_list;
            r.enabled = sub == L"favorites";
            invocation.json = a.size() == 2;
        } else if (sub == L"add" && a.size() == 2 && *a[1]) {
            r.command = Command::library_add;
            r.clip = std::filesystem::absolute(a[1]);
        } else if (sub == L"cancel" && a.size() == 1) {
            r.command = Command::library_cancel;
        } else {
            if (a.size() < 2) throw UsageError("Run turbowallpaper library --help for usage.");
            for (auto c : std::wstring_view(a[1])) {
                if (c < '0' || c > '9' || r.id > (INT64_MAX - (c - '0')) / 10ULL)
                    throw UsageError("Invalid wallpaper ID.");
                r.id = r.id * 10 + c - '0';
            }
            if (!r.id) throw UsageError("Wallpaper ID must be positive.");
            if (sub == L"favorite" && a.size() == 3 && (std::wstring_view(a[2]) == L"on" || std::wstring_view(a[2]) == L"off")) {
                r.command = Command::library_favorite;
                r.enabled = std::wstring_view(a[2]) == L"on";
            } else if (sub == L"apply" && a.size() == 2) r.command = Command::library_apply;
            else if (sub == L"remove" && a.size() == 2) r.command = Command::library_remove;
            else if (sub == L"locate" && a.size() == 3 && *a[2]) {
                r.command = Command::library_locate;
                r.clip = std::filesystem::absolute(a[2]);
            } else throw UsageError("Invalid library command.");
        }
        return invocation;
    }
    constexpr std::pair<std::wstring_view, Command> commands[] = {
        {L"set", Command::set},
        {L"monitors", Command::monitors},
        {L"status", Command::status},
        {L"pause", Command::pause},
        {L"resume", Command::resume},
        {L"stop", Command::stop},
        {L"gui", Command::gui},
        {L"startup", Command::startup},
        {L"play-during-fullscreen", Command::play_during_fullscreen},
        {L"exit", Command::exit},
    };
    const auto command = std::ranges::find(commands, input, [](const auto& entry) { return entry.first; });
    if (command == std::end(commands)) throw UsageError("Unknown command: " + utf8(input));
    auto& request = invocation.request;
    request.command = command->second;
    if (request.command == Command::status) invocation.detailed_status = true;
    arguments = arguments.subspan(1);
    if (arguments.size() == 1 && is_help(arguments.front())) {
        invocation.show_help = true;
    } else if (request.command == Command::set) {
        parse_set(request, arguments);
    } else if (request.command == Command::startup || request.command == Command::play_during_fullscreen) {
        if (arguments.size() != 1) throw UsageError(utf8(input) + " requires on or off.");
        const std::wstring_view value(arguments.front());
        if (value != L"on" && value != L"off") throw UsageError(utf8(input) + " requires on or off.");
        request.enabled = value == L"on";
    } else if (request.command == Command::status && arguments.size() == 1 &&
               std::wstring_view(arguments.front()) == L"--json") {
        invocation.json = true;
    } else if (!arguments.empty()) {
        throw UsageError("Unexpected argument: " + utf8(arguments.front()));
    }
    if (invocation.detailed_status) request.command = Command::status_v5;
    return invocation;
}

void write_output(DWORD stream, std::wstring_view message) {
    const HANDLE handle = GetStdHandle(stream);
    if (!handle || handle == INVALID_HANDLE_VALUE) return;
    DWORD mode{}, written{};
    if (GetConsoleMode(handle, &mode)) {
        WriteConsoleW(handle, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
        return;
    }
    // Redirected output is UTF-8 without a BOM, including when consumed by a PowerShell pipeline.
    const auto bytes = utf8(message);
    WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
}

std::wstring_view playback_name(Playback playback) {
    switch (playback) {
    case Playback::stopped: return L"stopped";
    case Playback::loading: return L"loading";
    case Playback::playing: return L"playing";
    case Playback::paused: return L"paused";
    case Playback::suspended: return L"suspended";
    case Playback::error: return L"error";
    }
    return L"unknown";
}

std::wstring_view fit_name(Fit fit) {
    return fit == Fit::fill ? L"fill" : L"contain";
}

std::wstring json_string(std::wstring_view value) {
    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring result = L"\"";
    for (wchar_t character : value) {
        // Keep JSON ASCII-compatible even when a PowerShell pipeline uses a legacy code page.
        if (character < 0x20 || character > 0x7E) {
            result += L"\\u";
            result += digits[(character >> 12) & 0xF];
            result += digits[(character >> 8) & 0xF];
            result += digits[(character >> 4) & 0xF];
            result += digits[character & 0xF];
        } else {
            if (character == L'"' || character == L'\\') result += L'\\';
            result += character;
        }
    }
    result += L'"';
    return result;
}

template <typename Number>
std::wstring json_number(const std::optional<Number>& value) {
    return value ? std::to_wstring(*value) : L"null";
}

std::wstring hex_color(unsigned color) {
    std::wostringstream out;
    out << L"#" << std::hex << std::uppercase << std::setfill(L'0') << std::setw(6) << color;
    return out.str();
}

std::wstring palette_json(const LibraryItem& item) {
    if (item.palette == Palette{}) return L"null";
    static constexpr const wchar_t* names[]{L"dominant",L"primary",L"secondary",L"highlight",L"neutral"};
    std::wstring out = L"{";
    for (size_t i=0; i<item.palette.size(); ++i) {
        if (i) out += L",";
        out += json_string(names[i]) + L":" + json_string(hex_color(item.palette[i]));
    }
    return out + L"}";
}

std::wstring item_json(const LibraryItem& item) {
    return L"{\"id\":" + std::to_wstring(item.id) + L",\"clip\":" + json_string(item.clip.native()) +
        L",\"favorite\":" + (item.favorite ? L"true" : L"false") +
        L",\"width\":" + std::to_wstring(item.width) + L",\"height\":" + std::to_wstring(item.height) +
        L",\"fps\":" + std::to_wstring(item.fps) + L",\"duration\":" + std::to_wstring(item.duration) +
        L",\"codec\":" + json_string(item.codec) + L",\"error\":" + json_string(item.error) +
        L",\"palette\":" + palette_json(item) + L"}";
}

std::wstring visual_status(const Response& response) {
    auto out = visual_json(response.visual);
    out.pop_back();
    out += response.overridden ? L",\"overridden\":true" : L",\"overridden\":false";
    out += response.rendering ? L",\"rendering\":true" : L",\"rendering\":false";
    out += response.audio.available ? L",\"available\":true" : L",\"available\":false";
    out += response.audio.silent ? L",\"silent\":true" : L",\"silent\":false";
    out += L",\"frames\":" + std::to_wstring(response.visual_frames);
    out += L",\"packet_age_us\":" + (response.packet_age_us ? std::to_wstring(response.packet_age_us) : L"null");
    out += L",\"error\":" + json_string(response.visual_error);
    LibraryItem colors;
    colors.palette = response.colors;
    return out + L",\"palette\":" + palette_json(colors) + L"}";
}

std::wstring prism_status(const Response& response) {
    if (response.prism_state.empty()) return L"null";
    const auto options = parse_prism(response.prism_state);
    const auto flag = [](bool value) { return value ? L"true" : L"false"; };
    std::wstring json = L"{\"enabled\":";
    json += flag(options.enabled);
    json += L",\"bloom\":" + std::wstring(flag(options.bloom));
    json += L",\"particles\":" + std::wstring(flag(options.particles));
    json += L",\"depth\":" + std::wstring(flag(options.depth));
    json += L",\"depth_running\":" + std::wstring(flag(response.prism_depth_running));
    json += L",\"overridden\":" + std::wstring(flag(response.prism_overridden));
    json += L",\"particle_style\":" + json_string(options.particle_style);
    json += L",\"camera_mode\":" + json_string(options.camera_mode);
    json += L",\"depth_map\":" + json_string(options.depth_map.native());
    json += L",\"render_path\":" + json_string(response.prism_path);
    json += L",\"frames\":" + std::to_wstring(response.prism_frames);
    json += L",\"error\":" + json_string(response.prism_error);
    json += L",\"settings\":" + json_string(response.prism_state);
    return json + L"}";
}

const wchar_t* care_phase_name(CarePhase phase) {
    switch (phase) {
    case CarePhase::off: return L"off";
    case CarePhase::active: return L"active";
    case CarePhase::dimmed: return L"dimmed";
    case CarePhase::black: return L"black";
    }
    return L"off";
}

std::wstring profile_json(const ProfileStatus& profile) {
    if (!profile.available) return L"null";
    std::wstring json = L"{\"selected\":";
    json += json_string(profile_name(profile.selected));
    json += L",\"effective\":" + json_string(profile_name(profile.effective));
    json += profile.battery_override ? L",\"battery_override\":true" : L",\"battery_override\":false";
    json += L",\"power_source\":" + json_string(power_name(profile.power));
    json += L",\"reason\":" + json_string(profile.reason);
    json += L",\"effects_fps_cap\":" + std::to_wstring(profile.effects_fps_cap);
    json += L",\"visualizer_fps_cap\":" + std::to_wstring(profile.visualizer_fps_cap);
    json += L",\"particle_cap\":" + std::to_wstring(profile.particle_cap);
    return json + L"}";
}

std::wstring care_json(const CareStatus& care) {
    if (!care.available) return L"null";
    std::wstring json = L"{\"enabled\":";
    json += care.enabled ? L"true" : L"false";
    json += L",\"phase\":" + json_string(care_phase_name(care.phase));
    json += L",\"dim_after_minutes\":" + std::to_wstring(care.dim_after_minutes);
    json += L",\"dim_percent\":" + std::to_wstring(care.dim_percent);
    json += L",\"black_after_minutes\":" + (care.black_after_minutes ?
        std::to_wstring(care.black_after_minutes) : L"null");
    json += care.shift_enabled ? L",\"shift_enabled\":true" : L",\"shift_enabled\":false";
    json += care.shift_active ? L",\"shift_active\":true" : L",\"shift_active\":false";
    json += care.shift_available ? L",\"shift_available\":true" : L",\"shift_available\":false";
    json += L",\"offset_px\":[" + std::to_wstring(care.offset_x) + L"," + std::to_wstring(care.offset_y) + L"]";
    json += L",\"reason\":" + json_string(care.reason);
    return json + L"}";
}

std::wstring profile_text(const ProfileStatus& profile) {
    if (!profile.available) return L"Performance status is unavailable.\r\n";
    std::wstring text = L"Performance: ";
    text += std::wstring(profile_name(profile.effective));
    text += L" effective, ";
    text += std::wstring(profile_name(profile.selected));
    text += L" selected, ";
    text += std::wstring(power_name(profile.power));
    text += L" power";
    if (profile.battery_override) text += L" (battery override)";
    text += L"\r\nCaps: effects " + std::to_wstring(profile.effects_fps_cap) + L" FPS, visualizer " +
        std::to_wstring(profile.visualizer_fps_cap) + L" FPS, particles " +
        std::to_wstring(profile.particle_cap) + L"\r\n";
    return text;
}

std::wstring care_text(const CareStatus& care) {
    if (!care.available) return L"OLED care status is unavailable.\r\n";
    std::wstring text = L"OLED care: ";
    text += care.enabled ? L"on" : L"off";
    text += L"; phase " + std::wstring(care_phase_name(care.phase));
    text += L"; dim after ";
    text += care.dim_after_minutes ? std::to_wstring(care.dim_after_minutes) + L" min at " +
        std::to_wstring(care.dim_percent) + L"%" : std::wstring(L"off");
    text += L"; black after ";
    text += care.black_after_minutes ? std::to_wstring(care.black_after_minutes) + L" min" : std::wstring(L"off");
    text += L"; pixel shift ";
    if (!care.shift_enabled) text += L"off";
    else if (care.shift_active) text += L"on (" + std::to_wstring(care.offset_x) + L"," +
        std::to_wstring(care.offset_y) + L")";
    else text += L"waiting for a video";
    text += L"\r\n";
    return text;
}

std::wstring status_json(const Response& response) {
    const auto& status = response.status;
    std::wstring result = L"{\"playback\":";
    result += json_string(playback_name(status.playback));
    result += L",\"clip\":" + (status.clip.empty() ? L"null" : json_string(status.clip.native()));
    result += L",\"display\":" + json_number(status.display);
    result += L",\"fit\":" + json_string(fit_name(status.fit));
    result += status.launch_at_sign_in ? L",\"launch_at_sign_in\":true" : L",\"launch_at_sign_in\":false";
    result += status.play_during_fullscreen ? L",\"play_during_fullscreen\":true" : L",\"play_during_fullscreen\":false";
    result += L",\"reason\":" + json_string(status.reason);
    result += L",\"last_error\":" + json_string(status.last_error);
    result += L",\"frames_rendered\":" + json_number(status.frames.rendered);
    result += L",\"frames_dropped\":" + json_number(status.frames.dropped);
    result += L",\"importing\":" + std::wstring(response.importing ? L"true" : L"false");
    result += L",\"processed\":" + std::to_wstring(response.processed);
    result += L",\"library_error\":" + json_string(response.library_error);
    result += L",\"palette\":" + palette_json(response.current);
    result += L",\"visualizer\":" + visual_status(response);
    result += L",\"effects\":" + prism_status(response);
    result += L",\"profile\":" + profile_json(response.profile);
    result += L",\"oled\":" + care_json(response.care);
    result += L",\"policy_error\":" + json_string(response.policy_error);
    result += L"}\r\n";
    return result;
}

std::wstring status_text(const Response& response) {
    const auto& status = response.status;
    std::wstring result = L"Playback: ";
    result += playback_name(status.playback);
    if (!status.reason.empty()) result += L" (" + status.reason + L")";
    result += L"\r\n";
    if (!status.clip.empty()) result += L"Clip: " + status.clip.native() + L"\r\n";
    if (status.display) result += L"Display: " + std::to_wstring(*status.display) + L"\r\n";
    result += L"Fit: ";
    result += fit_name(status.fit);
    result += status.launch_at_sign_in ? L"\r\nLaunch at sign-in: on\r\n" : L"\r\nLaunch at sign-in: off\r\n";
    result += status.play_during_fullscreen ? L"Play during fullscreen or maximized apps: on\r\n" : L"Play during fullscreen or maximized apps: off\r\n";
    if (status.frames.rendered) result += L"Frames rendered: " + std::to_wstring(*status.frames.rendered) + L"\r\n";
    if (status.frames.dropped) result += L"Frames dropped: " + std::to_wstring(*status.frames.dropped) + L"\r\n";
    if (!status.last_error.empty()) result += L"Last error: " + status.last_error + L"\r\n";
    if (response.profile.available) result += profile_text(response.profile);
    if (response.care.available) result += care_text(response.care);
    if (!response.policy_error.empty()) result += L"Warning: " + response.policy_error + L"\r\n";
    return result;
}

std::wstring optional_rate(std::optional<double> value, int precision = 1) {
    if (!value) return L"null";
    std::wostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(precision) << *value;
    return out.str();
}

std::wstring optional_count(std::optional<uint64_t> value) {
    return value ? std::to_wstring(*value) : L"null";
}

std::wstring optional_fps(std::optional<double> value) {
    return value ? optional_rate(value) : L"null";
}

std::wstring diagnostics_events_json(const DiagnosticsData& diagnostics) {
    std::wstring out = L"[";
    for (size_t i = 0; i < diagnostics.events.size(); ++i) {
        if (i) out += L",";
        out += L"{\"age_ms\":" + std::to_wstring(diagnostics.events[i].age_ms) +
            L",\"code\":" + json_string(diagnostic_event_name(diagnostics.events[i].code)) + L"}";
    }
    return out + L"]";
}

std::wstring diagnostics_json(const Response& response) {
    if (!response.diagnostics.available) {
        std::wstring out = L"{\"controller\":\"offline\",\"available\":false,\"profile\":" + profile_json(response.profile) +
            L",\"oled\":" + care_json(response.care) + L",\"policy_error\":" + json_string(response.policy_error) + L"}\r\n";
        return out;
    }
    const auto& d = response.diagnostics;
    std::wstring out = L"{\"controller\":\"online\",\"available\":true";
    out += L",\"profile\":" + profile_json(response.profile);
    out += L",\"oled\":" + care_json(response.care);
    out += L",\"playback\":{\"state\":" + json_string(d.playback_state) +
        L",\"suspension\":" + json_string(d.suspension_code) +
        L",\"display\":" + std::to_wstring(d.display_number) +
        L",\"fit\":" + json_string(d.fit) +
        L",\"media\":" + json_string(d.media_kind) +
        L",\"path\":" + json_string(d.render_path) +
        L",\"fallback\":" + json_string(d.fallback) +
        L",\"width\":" + std::to_wstring(d.width) +
        L",\"height\":" + std::to_wstring(d.height) +
        L",\"source_fps\":" + optional_fps(d.source_fps) + L"}";
    out += L",\"frames\":{\"rendered\":" + optional_count(d.rendered) +
        L",\"dropped\":" + optional_count(d.dropped) +
        L",\"presentation_fps\":" + optional_rate(d.measured_presentation_fps) +
        L",\"prism\":" + std::to_wstring(d.prism_frames) +
        L",\"visualizer\":" + std::to_wstring(d.visualizer_frames) + L"}";
    out += L",\"resources\":{\"cpu_percent\":" + optional_rate(d.measured_cpu_percent) +
        L",\"working_set_mib\":" + std::to_wstring(d.working_set_bytes / (1024 * 1024)) +
        L",\"private_mib\":" + std::to_wstring(d.private_bytes / (1024 * 1024)) +
        L",\"uptime_seconds\":" + std::to_wstring(d.uptime_ms / 1000) +
        L",\"cpu_count\":" + std::to_wstring(d.cpu_count) + L"}";
    out += L",\"audio\":{\"requested\":" + std::wstring(d.audio_requested ? L"true" : L"false") +
        L",\"active\":" + (d.audio_active ? L"true" : L"false") +
        L",\"available\":" + (d.audio_available ? L"true" : L"false") +
        L",\"silent\":" + (d.audio_silent ? L"true" : L"false") +
        L",\"rendering\":" + (d.audio_rendering ? L"true" : L"false") +
        L",\"effect_fps\":" + std::to_wstring(d.effect_fps) +
        L",\"packet_age_us\":" + optional_count(d.packet_age_us ? std::optional<uint64_t>(*d.packet_age_us) :
            std::nullopt) + L"}";
    out += L",\"events\":" + diagnostics_events_json(d);
    out += L",\"policy_error\":" + json_string(response.policy_error) + L"}\r\n";
    return out;
}

std::wstring diagnostics_text(const Response& response) {
    if (!response.diagnostics.available) {
        std::wstring out = L"Diagnostics: controller offline; stored policy only.\r\n";
        out += profile_text(response.profile);
        out += care_text(response.care);
        if (!response.policy_error.empty()) out += L"Warning: " + response.policy_error + L"\r\n";
        return out;
    }
    const auto& d = response.diagnostics;
    std::wstring out = L"Diagnostics: online; uptime " + std::to_wstring(d.uptime_ms / 1000) + L" s\r\n";
    out += L"Playback: " + d.playback_state + L" (" + d.suspension_code + L"); display " +
        std::to_wstring(d.display_number) + L"; " + d.fit + L"\r\n";
    out += L"Path: " + d.render_path + L"; media " + d.media_kind;
    if (d.width && d.height) out += L" " + std::to_wstring(d.width) + L"x" + std::to_wstring(d.height);
    out += L"; source " + (d.source_fps ? optional_rate(d.source_fps) + L" fps" : std::wstring(L"fps unknown")) + L"\r\n";
    out += L"Fallback: " + d.fallback + L"\r\n";
    out += L"Frames: rendered " + optional_count(d.rendered) + L", dropped " + optional_count(d.dropped) +
        L", presentation " + (d.measured_presentation_fps ? optional_rate(d.measured_presentation_fps) + L" fps" :
            std::wstring(L"n/a")) + L"\r\n";
    out += L"Effects: Prism " + std::to_wstring(d.prism_frames) + L" frames, visualizer " +
        std::to_wstring(d.visualizer_frames) + L" frames\r\n";
    out += L"Resources: CPU " + (d.measured_cpu_percent ? optional_rate(d.measured_cpu_percent) + L"%" :
        std::wstring(L"n/a")) + L", working set " + std::to_wstring(d.working_set_bytes / (1024 * 1024)) +
        L" MiB, private " + std::to_wstring(d.private_bytes / (1024 * 1024)) + L" MiB, " +
        std::to_wstring(d.cpu_count) + L" CPUs\r\n";
    out += L"Audio: requested " + std::wstring(d.audio_requested ? L"yes" : L"no") + L", active " +
        (d.audio_active ? L"yes" : L"no") + L", available " + (d.audio_available ? L"yes" : L"no") +
        L", silent " + (d.audio_silent ? L"yes" : L"no") + L", rendering " +
        (d.audio_rendering ? L"yes" : L"no") + L", effect fps " + std::to_wstring(d.effect_fps) + L"\r\n";
    out += profile_text(response.profile);
    out += care_text(response.care);
    if (!d.events.empty()) {
        out += L"Events:\r\n";
        for (const auto& event : d.events)
            out += L"  " + std::to_wstring(event.age_ms) + L" ms " +
                std::wstring(diagnostic_event_name(event.code)) + L"\r\n";
    }
    if (!response.policy_error.empty()) out += L"Warning: " + response.policy_error + L"\r\n";
    return out;
}

DiagnosticsData offline_diagnostics(const Response& response) {
    DiagnosticsData diagnostics;
    diagnostics.selected_profile = std::wstring(profile_name(response.profile.selected));
    diagnostics.effective_profile = std::wstring(profile_name(response.profile.effective));
    diagnostics.power_source = std::wstring(power_name(response.profile.power));
    diagnostics.care_phase = response.care.enabled ? L"active" : L"off";
    diagnostics.dim_percent = response.care.dim_percent;
    diagnostics.shift_x = response.care.offset_x;
    diagnostics.shift_y = response.care.offset_y;
    diagnostics.shift_enabled = response.care.shift_enabled;
    diagnostics.dim_after_minutes = response.care.dim_after_minutes;
    diagnostics.black_after_minutes = response.care.black_after_minutes;
    return diagnostics;
}

std::wstring monitor_text(const std::vector<Display>& displays) {
    if (displays.empty()) return L"No active displays.\r\n";
    std::wstring result;
    for (const auto& display : displays) {
        const auto& bounds = display.bounds;
        result += std::to_wstring(display.number) + L"  " + display.name + L"  ";
        result += std::to_wstring(bounds.right - bounds.left) + L"x" + std::to_wstring(bounds.bottom - bounds.top);
        result += L" at (" + std::to_wstring(bounds.left) + L", " + std::to_wstring(bounds.top) + L")";
        if (display.primary) result += L"  [primary]";
        result += L"\r\n";
    }
    return result;
}

int show_depth_usage(bool json) {
    const auto root = settings_path().parent_path();
    const auto usage = depth_storage(root);
    const bool installed = DepthInstaller::ready(root);
    if (json) {
        const auto number = [](auto n) { return n ? std::to_wstring(*n) : std::wstring(L"null"); };
        write_output(STD_OUTPUT_HANDLE, std::format(
            L"{{\"installed\":{},\"engine_bytes\":{},\"cache_bytes\":{},\"cached_maps\":{}}}\r\n",
            installed, number(usage.engine), number(usage.cache),
            usage.cache ? std::to_wstring(usage.maps) : L"null"));
    } else {
        write_output(STD_OUTPUT_HANDLE, std::format(L"AI depth: {}\r\nEngine: {}\r\nDepth cache: {}{}\r\n",
            installed ? L"installed" : L"not installed", depth_size(usage.engine), depth_size(usage.cache),
            usage.cache ? std::format(L" ({} map{})", usage.maps, usage.maps == 1 ? L"" : L"s") : L""));
    }
    if (usage.engine && usage.cache) return 0;
    write_output(STD_ERROR_HANDLE, L"Could not read all depth storage locations.\r\n");
    return 1;
}

int manage_depth(Request request) {
    DWORD mode{};
    if (request.option != L"depth.install" && !request.enabled) {
        const auto input = GetStdHandle(STD_INPUT_HANDLE);
        if (!GetConsoleMode(input, &mode) || !GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode))
            throw UsageError("Use --yes to confirm this operation in a script.");
        write_output(STD_ERROR_HANDLE, request.option == L"depth.uninstall" ?
            L"Uninstall AI depth? Cached maps will be kept. [y/N] " :
            L"Delete all generated depth maps? You will need to generate them again. [y/N] ");
        wchar_t answer[32]{};
        DWORD length{};
        if (!ReadConsoleW(input, answer, 31, &length, nullptr)) return 1;
        std::wstring text(answer, length);
        text.resize(text.find_last_not_of(L" \r\n\t") + 1);
        if (_wcsicmp(text.c_str(), L"y") && _wcsicmp(text.c_str(), L"yes")) {
            write_output(STD_ERROR_HANDLE, L"Cancelled.\r\n");
            return 1;
        }
        request.enabled = true;
    }
    const bool console = GetConsoleMode(GetStdHandle(STD_ERROR_HANDLE), &mode) != FALSE;
    bool showing = false;
    for (;;) {
        const auto response = send_request(request, request.option != L"depth.progress");
        const auto& message = response.prism_message;
        if (response.result != Result::success || !message.starts_with(L"busy")) {
            if (showing) write_output(STD_ERROR_HANDLE, L"\r\n");
            if (response.result != Result::success || message.empty() || message.starts_with(L"error ")) {
                const auto error = response.result != Result::success ? response.error :
                    message.empty() ? L"Depth controller unavailable." : message.substr(6);
                write_output(STD_ERROR_HANDLE, error + L"\r\n");
                return response.result == Result::unavailable ? 3 : 1;
            }
            write_output(STD_OUTPUT_HANDLE, message + L"\r\n");
            return 0;
        }
        if (console && message.starts_with(L"busy ")) {
            write_output(STD_ERROR_HANDLE, L"\rInstalling AI depth... " + message.substr(5) + L"%");
            showing = true;
        }
        request.option = L"depth.progress";
        Sleep(400);
    }
}

int run(const Invocation& invocation) {
    if (invocation.show_help) {
        write_output(STD_OUTPUT_HANDLE, help);
        return 0;
    }

    const auto command = invocation.request.command;
    if (command == Command::prism && invocation.request.option == L"depth.usage")
        return show_depth_usage(invocation.json);
    if (command == Command::prism && invocation.request.id) return manage_depth(invocation.request);
    const bool policy_mutation = command == Command::policy &&
        !std::wstring_view(invocation.request.option).ends_with(L".status");
    const bool start = (command >= Command::library_add && command <= Command::library_cancel) ||
                       command == Command::set || command == Command::resume ||
                       command == Command::gui || command == Command::startup ||
                       command == Command::play_during_fullscreen || policy_mutation;
    Response response;
    if (invocation.detailed_status) {
        response = send_request(invocation.request, false);
        if (response.result != Result::success &&
            response.error.find(L"incompatible") != std::wstring::npos) {
            auto legacy = invocation.request;
            legacy.command = Command::status;
            auto fallback = send_request(legacy, false);
            if (fallback.result == Result::success) {
                response = std::move(fallback);
                if (!invocation.json) {
                    write_output(STD_ERROR_HANDLE,
                        L"This TurboWallpaper controller is older; status does not include performance or OLED details.\r\n");
                }
            }
        }
    } else {
        response = send_request(invocation.request, start);
    }
    if (response.result != Result::success) {
        if ((command == Command::policy || command == Command::diagnostics) &&
            response.error.find(L"incompatible") != std::wstring::npos) {
            write_output(STD_ERROR_HANDLE,
                L"Restart TurboWallpaper to use the performance, OLED and diagnostics controls.\r\n");
        } else {
            write_output(STD_ERROR_HANDLE, response.error.empty() ?
                L"TurboWallpaper request failed.\r\n" : response.error + L"\r\n");
        }
        return response.result == Result::unavailable ? 3 : 1;
    }

    switch (command) {
    case Command::policy:
        if (invocation.request.option == L"profile.status") {
            write_output(STD_OUTPUT_HANDLE, invocation.json ? profile_json(response.profile) + L"\r\n" :
                profile_text(response.profile));
        } else if (invocation.request.option == L"oled.status") {
            write_output(STD_OUTPUT_HANDLE, invocation.json ? care_json(response.care) + L"\r\n" :
                care_text(response.care));
        } else if (invocation.request.option == L"policy.reset") {
            write_output(STD_OUTPUT_HANDLE, L"Performance and OLED preferences reset.\r\n");
        } else if (invocation.request.option == L"oled.preview") {
            write_output(STD_OUTPUT_HANDLE, L"Previewing dimming for five seconds.\r\n");
        } else if (std::wstring_view(invocation.request.option).starts_with(L"profile.")) {
            write_output(STD_OUTPUT_HANDLE, profile_text(response.profile));
        } else {
            write_output(STD_OUTPUT_HANDLE, care_text(response.care));
        }
        break;
    case Command::diagnostics:
        if (invocation.request.option == L"report") {
            const auto diagnostics = response.diagnostics.available ? response.diagnostics :
                offline_diagnostics(response);
            write_output(STD_OUTPUT_HANDLE, invocation.json ? safe_report_json(diagnostics) + L"\r\n" :
                safe_report(diagnostics));
            break;
        }
        if (invocation.request.option == L"sample" && response.diagnostics.available) {
            const auto first = response.diagnostics;
            Sleep(1000);
            auto second = send_request(invocation.request, false);
            if (second.result == Result::success && second.diagnostics.available) {
                measure_interval(first, second.diagnostics);
                response = std::move(second);
            }
        }
        write_output(STD_OUTPUT_HANDLE, invocation.json ? diagnostics_json(response) :
            diagnostics_text(response));
        break;
    case Command::prism:
        if (invocation.request.option == L"preset.export") {
            std::ofstream file(invocation.request.clip, std::ios::binary);
            if (!file) throw std::runtime_error("Cannot write the requested preset file.");
            file << utf8(L"{\"version\":1, \"name\":" + json_string(invocation.request.value) +
                         L", \"settings\":" + json_string(response.prism_message) + L"}\n");
            file.close();
            if (!file) throw std::runtime_error("Cannot finish writing the preset.");
        } else if (invocation.request.option == L"preset.list") {
            write_output(STD_OUTPUT_HANDLE, response.prism_message);
        } else write_output(STD_OUTPUT_HANDLE, invocation.json ? prism_status(response) + L"\r\n" :
            L"Effects render path: " + response.prism_path + L"\r\n" +
            (response.prism_error.empty() ? L"" : response.prism_error + L"\r\n"));
        break;
    case Command::visualizer: {
        auto text = visual_status(response);
        if (!invocation.json) {
            const auto& s = response.visual;
            text = s.enabled ? L"On  " : L"Off  ";
            text += s.style + L" / " + s.color + L" / " + std::to_wstring(s.fps) + L" FPS / " + s.position;
            text += response.overridden ? L" (this wallpaper)" : L" (global)";
            if (!response.visual_error.empty()) text += L"\r\n" + response.visual_error;
        }
        write_output(STD_OUTPUT_HANDLE, text + L"\r\n");
        break;
    }
    case Command::library_list: {
        auto page = response;
        auto query = invocation.request;
        std::wstring output = invocation.json ? L"[" : L"";
        for (;;) {
            for (const auto& item : page.items) {
                if (invocation.json) {
                    if (query.offset) output += L",";
                    output += item_json(item);
                } else {
                    output += std::to_wstring(item.id) + (item.favorite ? L" * " : L"   ") + item.clip.native();
                    if (!item.error.empty()) output += L"  (" + item.error + L")";
                    output += L"\r\n";
                }
                ++query.offset;
            }
            if (query.offset >= page.total) break;
            if (page.items.empty()) throw std::runtime_error("Library page did not fit the controller response.");
            page = send_request(query, false);
            if (page.result != Result::success) throw std::runtime_error(utf8(page.error));
        }
        if (invocation.json) output += L"]\r\n";
        write_output(STD_OUTPUT_HANDLE, output);
        break;
    }
    case Command::palette:
        if (invocation.json) write_output(STD_OUTPUT_HANDLE, palette_json(response.current) + L"\r\n");
        else if (response.current.palette == Palette{}) write_output(STD_OUTPUT_HANDLE,
            response.importing ? L"Analyzing wallpaper...\r\n" : L"No palette available.\r\n");
        else for (auto c : response.current.palette) write_output(STD_OUTPUT_HANDLE, hex_color(c) + L"\r\n");
        break;
    case Command::library_add: case Command::palette_refresh:
        write_output(STD_OUTPUT_HANDLE, L"Queued. Check progress with turbowallpaper status --json.\r\n");
        break;
    case Command::library_remove: case Command::library_favorite:
    case Command::library_locate: case Command::library_cancel: break;
    case Command::monitors:
        write_output(STD_OUTPUT_HANDLE, monitor_text(response.displays));
        break;
    case Command::status:
    case Command::status_v5:
    case Command::library_apply:
    case Command::set:
    case Command::pause:
    case Command::resume:
    case Command::stop:
    case Command::startup:
    case Command::play_during_fullscreen:
        write_output(STD_OUTPUT_HANDLE, invocation.json ? status_json(response) : status_text(response));
        break;
    case Command::gui:
    case Command::exit:
        break;
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        return run(parse({argv + 1, static_cast<size_t>(argc - 1)}));
    } catch (const UsageError& error) {
        write_output(STD_ERROR_HANDLE, wide(error.what()) + L"\r\nRun turbowallpaper --help for usage.\r\n");
        return 2;
    } catch (const std::exception& error) {
        write_output(STD_ERROR_HANDLE, wide(error.what()) + L"\r\n");
        return 1;
    }
}
