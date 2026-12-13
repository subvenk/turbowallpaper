#include "analysis.hpp"
#include "native.hpp"
#include "photo.hpp"

#include <mfapi.h>
#include <wincodec.h>
#include <wrl/client.h>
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

void photo_tests(const fs::path& dir) {
    using Microsoft::WRL::ComPtr;
    using turbo::check;
    const auto path = dir / L"\u5c71.TIFF";
    expect(turbo::supported_wallpaper(path) && turbo::is_photo(path), "TIFF should import case insensitively");
    expect(!turbo::supported_wallpaper(dir / L"unrelated.txt"), "Other file types should be ignored");
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
          "Open WIC for photo test");
    {
        ComPtr<IWICStream> stream;
        check(factory->CreateStream(&stream), "Create fixture stream");
        check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "Open photo fixture");
        ComPtr<IWICBitmapEncoder> encoder;
        check(factory->CreateEncoder(GUID_ContainerFormatTiff, nullptr, &encoder), "Create TIFF fixture encoder");
        check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Initialize TIFF fixture encoder");
        ComPtr<IWICBitmapFrameEncode> frame;
        check(encoder->CreateNewFrame(&frame, nullptr), "Create TIFF fixture frame");
        check(frame->Initialize(nullptr), "Initialize TIFF fixture frame");
        check(frame->SetSize(32, 16), "Set photo fixture size");
        auto format = GUID_WICPixelFormat24bppBGR;
        check(frame->SetPixelFormat(&format), "Set photo fixture color format");
        expect(format == GUID_WICPixelFormat24bppBGR, "Expected BGR fixture format");
        ComPtr<IWICMetadataQueryWriter> metadata;
        check(frame->GetMetadataQueryWriter(&metadata), "Open fixture metadata");
        PROPVARIANT orientation{};
        orientation.vt = VT_UI2;
        orientation.uiVal = 6;
        check(metadata->SetMetadataByName(L"/ifd/{ushort=274}", &orientation), "Store EXIF orientation");
        std::array<BYTE, 32 * 16 * 3> bgr{};
        for (size_t i = 0; i < bgr.size(); i += 3) {
            bgr[i + 1] = 80;
            bgr[i + (i / 3 < 32 * 8 ? 0 : 2)] = 255;
        }
        check(frame->WritePixels(16, 32 * 3, static_cast<UINT>(bgr.size()), bgr.data()), "Write fixture pixels");
        check(frame->Commit(), "Commit fixture frame");
        check(encoder->Commit(), "Commit photo fixture");
    }
    const auto photo = turbo::decode_photo(path, 16);
    expect(photo.width == 8 && photo.height == 16, "Decode bounds must account for EXIF orientation");
    expect(photo.source_width == 16 && photo.source_height == 32, "Show oriented source dimensions");
    expect(photo.pixels.size() == 8 * 16 * 4 && photo.pixels[3] == 255 &&
           photo.pixels[2] == 255 && photo.pixels[4 * 7] == 255, "Rotate and decode to opaque BGRA");

    turbo::LibraryItem item;
    item.id = 3;
    item.clip = path;
    turbo::analyze(item, dir, {});
    expect(item.width == 16 && item.height == 32 && item.codec == L"TIFF" && !item.fps && !item.duration,
           "Catalog metadata should describe a still image");
    expect(fs::file_size(item.thumbnail) > 100 && item.palette.front() != 0, "Generate photo thumbnail and palette");
    item = {};
    item.clip = dir / L"broken.png";
    std::ofstream(item.clip) << "not an image";
    bool rejected{};
    try { turbo::analyze(item, dir, {}); } catch (const std::exception&) { rejected = true; }
    expect(rejected && item.thumbnail.empty(), "Corrupt photos should not produce previews");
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
        photo_tests(dir);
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
                expect(item.width && item.height && (turbo::is_photo(item.clip) || item.duration > 0) &&
                       fs::file_size(item.thumbnail) > 100,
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
