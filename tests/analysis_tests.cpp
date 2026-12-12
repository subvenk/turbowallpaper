#include "analysis.hpp"
#include "native.hpp"

#include <mfapi.h>
#include <fstream>
#include <iostream>
#include <vector>

namespace {

namespace fs = std::filesystem;

void expect(bool ok, const char* description) {
    if (!ok) throw std::runtime_error(description);
}

void palette_tests() {
    using turbo::analysis::palette;
    std::vector<unsigned> pixels(256, 0);
    auto black = palette(pixels);
    expect(!black[0] && black[1] && black[1] < 0xffffff, "Black should have an OLED-safe fallback");
    for (auto& pixel : pixels) pixel = 0x222222;
    auto gray = palette(pixels);
    for (auto color : gray) expect(color == (color&255)*0x010101, "Monochrome input should remain neutral");
    expect(gray[1] > gray[0], "Dark foreground should be lifted");

    std::fill(pixels.begin(), pixels.end(), 0);
    std::fill_n(pixels.begin(), 48, 0x1246aa);
    std::fill_n(pixels.begin(), 8, 0xe87a40);
    auto two = palette(pixels);
    expect(two[0] == 0x1246aa, "Black bars must not dominate");
    expect((two[1]&255) > two[1]>>16, "The primary accent should be blue");
    expect((two[2]&255) < two[2]>>16, "The secondary accent should be orange");
    expect(two == palette(pixels), "Colors should be deterministic");
    pixels[0] = 0xffffff;
    expect(palette(pixels)[2] == two[2], "Filter isolated noise");
}

void cache_tests(const fs::path& dir) {
    for (auto name : {L"1.jpg", L"2.jpg", L"unrelated.jpg"}) std::ofstream(dir/name) << "test";
    fs::last_write_time(dir/L"1.jpg", fs::last_write_time(dir/L"2.jpg") - std::chrono::seconds(10));
    turbo::analysis::trim_cache(dir, 4);
    expect(!fs::exists(dir/L"1.jpg") && fs::exists(dir/L"2.jpg"), "Evict only the oldest cache entry");
    expect(fs::exists(dir/L"unrelated.jpg"), "Leave other files untouched");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        palette_tests();
        const auto dir = fs::current_path() / (L"analysis-test-" + std::to_wstring(GetCurrentProcessId()));
        expect(fs::create_directory(dir), "Create an isolated test cache");
        struct Cleanup {
            fs::path dir;
            ~Cleanup() { std::error_code ignored; fs::remove_all(dir, ignored); }
        } cleanup{dir};
        cache_tests(dir);
        turbo::check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize COM");
        turbo::check(MFStartup(MF_VERSION), "Initialize Media Foundation");
        struct Stop { ~Stop() { MFShutdown(); CoUninitialize(); } } stop;
        turbo::LibraryItem item;
        item.clip = dir/L"bad.mp4";
        std::ofstream(item.clip) << "broken";
        bool failed{};
        try { turbo::analyze(item, dir, {}); } catch (const std::exception&) { failed = true; }
        expect(failed && item.thumbnail.empty(), "Corrupt files should not produce previews");
        int errors{};
        for (int i=1; i<argc; ++i) {
            item = {};
            item.clip = fs::absolute(argv[i]);
            item.id = 10+i;
            try {
                turbo::analyze(item, dir, {});
                expect(item.width && item.height && item.duration > 0 && fs::file_size(item.thumbnail) > 100,
                       "Expected a non-empty preview and usable metadata");
                std::cout << turbo::utf8(item.codec) << " " << item.width << "x" << item.height << " "
                          << item.duration << "s " << item.fps << " fps";
                for (auto color : item.palette) std::cout << " #" << std::hex << color << std::dec;
                std::cout << std::endl;
            } catch (const std::exception& error) {
                std::cerr << i << ": " << error.what() << std::endl;
                ++errors;
            }
        }
        return errors ? 1 : 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
