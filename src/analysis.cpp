#include "analysis.hpp"
#include "native.hpp"
#include "photo.hpp"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace turbo {
namespace fs = std::filesystem;
namespace {

using Microsoft::WRL::ComPtr;

// Oklab keeps the distance used by k-means close to perceived color difference.
// Its lightness axis also lets us lift dark accents without adding a hue.
struct Lab {
    double l{}, a{}, b{};
    double chroma() const { return std::hypot(a, b); }
    double distance(Lab c) const {
        return (l-c.l)*(l-c.l) + (a-c.a)*(a-c.a) + (b-c.b)*(b-c.b);
    }
    Lab& operator+=(Lab c) {
        l += c.l; a += c.a; b += c.b;
        return *this;
    }
    Lab mean(size_t n) const {
        const auto w = 1.0 / static_cast<double>(n);
        return {l*w, a*w, b*w};
    }
    unsigned rgb(double min_l) const {
        auto cube = [](double v) { return v*v*v; };
        auto channel = [](double x) {
            x = std::clamp(x, 0., 1.);
            return static_cast<unsigned>(std::round(255*(x <= .0031308 ? x*12.92 : 1.055*std::pow(x, 1./2.4)-.055)));
        };
        const double v = std::max(min_l, l);
        const double x = cube(v + .39633778*a + .21580376*b);
        const double y = cube(v - .10556135*a - .06385417*b);
        const double z = cube(v - .08948418*a - 1.29148555*b);
        return (channel(4.07674166*x - 3.30771159*y + .23096993*z) << 16)
             | (channel(-1.268438*x + 2.6097574*y - .3413194*z) << 8)
             | channel(-.00419609*x - .70341861*y + 1.7076147*z);
    }
};

Lab perceptual(unsigned rgb) {
    static const auto linear = [] {
        std::array<double, 256> lut{};
        for (unsigned i = 0; i < lut.size(); ++i) {
            const double x = i / 255.;
            lut[i] = x <= .04045 ? x/12.92 : std::pow((x+.055)/1.055, 2.4);
        }
        return lut;
    }();
    const auto r = linear[(rgb >> 16)&255], g = linear[(rgb >> 8)&255], b = linear[rgb&255];
    const double x = std::cbrt(.41222147*r + .53633254*g + .05144599*b);
    const double y = std::cbrt(.2119035*r + .68069955*g + .10739696*b);
    const double z = std::cbrt(.08830246*r + .28171884*g + .6299787*b);
    return {.21045426*x + .79361779*y - .00407205*z,
            1.9779985*x - 2.42859221*y + .45059371*z,
            .02590404*x + .78277177*y - .80867577*z};
}

void canceled(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Analysis canceled.");
}

struct Frame {
    unsigned width{}, height{};
    std::vector<BYTE> bgr;
    double score{-1};
};

// Copy only the reduced preview while the MF buffer is locked. A small uniform
// grid from every sampled frame goes into a single wallpaper-wide palette.
Frame preview(IMFSample* sample, IMFMediaType* type, std::vector<unsigned>& colors) {
    GUID format{};
    check(type->GetGUID(MF_MT_SUBTYPE, &format), "Read pixel format");
    if (format != MFVideoFormat_RGB32) throw std::runtime_error("Unexpected preview pixel format.");
    UINT32 width{}, height{};
    check(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height), "Read thumbnail dimensions");
    if (!width || !height || width > 16384 || height > 16384) throw std::runtime_error("Invalid video size.");
    ComPtr<IMFMediaBuffer> buffer;
    check(sample->ConvertToContiguousBuffer(&buffer), "Read video sample");
    BYTE* top{};
    LONG stride{};
    ComPtr<IMF2DBuffer> image;
    if (SUCCEEDED(buffer.As(&image))) {
        check(image->Lock2D(&top, &stride), "Map video frame");
    } else {
        DWORD size{};
        check(buffer->Lock(&top, nullptr, &size), "Map video pixels");
        stride = static_cast<LONG>(MFGetAttributeUINT32(type, MF_MT_DEFAULT_STRIDE, 0u - width*4));
        if (std::abs(static_cast<int64_t>(stride)) * height > size) {
            buffer->Unlock();
            throw std::runtime_error("Incomplete video frame.");
        }
        if (stride < 0) top -= static_cast<ptrdiff_t>(height-1)*stride;
    }
    struct Unlock {
        IMFMediaBuffer* buffer;
        IMF2DBuffer* image;
        ~Unlock() { if (image) image->Unlock2D(); else buffer->Unlock(); }
    } unlock{buffer.Get(), image.Get()};

    if (!top || std::abs(static_cast<int64_t>(stride)) < width*4) throw std::runtime_error("Invalid preview stride.");
    const double scale = std::min({1., 1280./width, 800./height});
    Frame frame;
    frame.width = std::max(1u, static_cast<unsigned>(std::round(width*scale)));
    frame.height = std::max(1u, static_cast<unsigned>(std::round(height*scale)));
    frame.bgr.resize(frame.width*frame.height*3);
    double sum{}, squared{};
    unsigned count{};
    for (unsigned y=0; y<frame.height; ++y) {
        auto row = top + static_cast<ptrdiff_t>(y*height/frame.height)*stride;
        auto dest = frame.bgr.data() + y*frame.width*3;
        for (unsigned x=0; x<frame.width; ++x) {
            auto p = row + (x*width/frame.width)*4;
            std::copy_n(p, 3, dest + x*3);
            if (y%10 || x%10) continue;
            colors.push_back((p[2]<<16) | (p[1]<<8) | p[0]);
            const double v = (.2126*p[2] + .7152*p[1] + .0722*p[0])/255;
            sum += v;
            squared += v*v;
            ++count;
        }
    }
    // Favor detailed frames over fades or blank title cards.
    const double mean = sum/count;
    frame.score = squared/count - mean*mean + .1*mean*(1-mean);
    return frame;
}

void encode(Frame& frame, const fs::path& path) {
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "Open WIC");
    ComPtr<IWICStream> stream;
    check(factory->CreateStream(&stream), "Create preview stream");
    check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "Open preview file");
    ComPtr<IWICBitmapEncoder> encoder;
    check(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder), "Open JPEG encoder");
    check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Start JPEG encoder");
    ComPtr<IWICBitmapFrameEncode> output;
    ComPtr<IPropertyBag2> options;
    check(encoder->CreateNewFrame(&output, &options), "Create JPEG frame");
    wchar_t name[] = L"ImageQuality";
    PROPBAG2 property{};
    property.pstrName = name;
    VARIANT quality{};
    quality.vt = VT_R4;
    quality.fltVal = .9f;
    check(options->Write(1, &property, &quality), "Set preview quality");
    check(output->Initialize(options.Get()), "Configure JPEG frame");
    check(output->SetSize(frame.width, frame.height), "Set preview size");
    auto format = GUID_WICPixelFormat24bppBGR;
    check(output->SetPixelFormat(&format), "Set preview color format");
    if (format != GUID_WICPixelFormat24bppBGR) throw std::runtime_error("Unsupported JPEG pixel format.");
    check(output->WritePixels(frame.height, frame.width*3, static_cast<UINT>(frame.bgr.size()),
                              frame.bgr.data()), "Write preview pixels");
    check(output->Commit(), "Encode preview");
    check(encoder->Commit(), "Save preview");
}

void save_preview(LibraryItem& item, Frame& frame, const fs::path& cache_dir, std::stop_token stop) {
    fs::create_directories(cache_dir);
    auto path = cache_dir / (std::to_wstring(item.id) + L".jpg");
    const fs::path stage = path.native() + L".tmp";
    try {
        canceled(stop);
        encode(frame, stage);
        canceled(stop);
        check_win(MoveFileExW(stage.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING), "Commit thumbnail");
    } catch (...) {
        std::error_code ignored;
        fs::remove(stage, ignored);
        throw;
    }
    item.thumbnail = path;
    analysis::trim_cache(cache_dir);
}

void analyze_photo(LibraryItem& item, const fs::path& cache_dir, std::stop_token stop) {
    const auto photo = decode_photo(item.clip, 1280);
    canceled(stop);
    Frame frame;
    frame.width = photo.width;
    frame.height = photo.height;
    frame.bgr.resize(frame.width * frame.height * 3);
    std::vector<unsigned> colors;
    for (unsigned y = 0; y < frame.height; ++y) {
        for (unsigned x = 0; x < frame.width; ++x) {
            const auto pixel = y * frame.width + x;
            const auto* bgra = photo.pixels.data() + pixel * 4;
            std::copy_n(bgra, 3, frame.bgr.data() + pixel * 3);
            if (y % 10 == 0 && x % 10 == 0)
                colors.push_back((bgra[2] << 16) | (bgra[1] << 8) | bgra[0]);
        }
    }
    item.width = photo.source_width;
    item.height = photo.source_height;
    item.codec = photo.format;
    item.palette = analysis::palette(colors);
    save_preview(item, frame, cache_dir, stop);
}

} // namespace

std::array<unsigned, 5> analysis::palette(std::span<const unsigned> rgb) {
    std::vector<Lab> points;
    points.reserve(rgb.size());
    for (auto pixel : rgb) {
        if (std::max({(pixel>>16)&255, (pixel>>8)&255, pixel&255}) > 8) points.push_back(perceptual(pixel));
    }
    if (points.empty()) return {0, 0xbcbcbc, 0x757575, 0xeaeaea, 0x444444};

    // Deterministic farthest-first initialization produces stable swatches.
    std::array<Lab, 5> centers{};
    std::array<size_t, 5> sizes{};
    centers.front() = points[points.size()/2];
    std::vector<double> nearest(points.size(), std::numeric_limits<double>::max());
    for (size_t i=1; i<centers.size(); ++i) {
        for (size_t j=0; j<points.size(); ++j)
            nearest[j] = std::min(nearest[j], points[j].distance(centers[i-1]));
        centers[i] = points[std::max_element(nearest.begin(), nearest.end()) - nearest.begin()];
    }
    for (int pass=0; pass<8; ++pass) {
        std::array<Lab, 5> sums{};
        sizes.fill(0);
        for (auto point : points) {
            size_t best{};
            for (size_t j=1; j<centers.size(); ++j)
                if (point.distance(centers[j]) < point.distance(centers[best])) best = j;
            ++sizes[best];
            sums[best] += point;
        }
        for (size_t i=0; i<centers.size(); ++i)
            if (sizes[i]) centers[i] = sums[i].mean(sizes[i]);
    }
    const auto largest = std::max_element(sizes.begin(), sizes.end()) - sizes.begin();
    auto dominant = centers[largest], primary = dominant, secondary = dominant;
    double best{};
    for (size_t i=0; i<centers.size(); ++i) {
        if (sizes[i]*100 < points.size()) continue;
        const auto c = centers[i];
        const auto score = c.chroma()*std::sqrt(static_cast<double>(sizes[i]));
        if (score > best) { primary = c; best = score; }
    }
    if (primary.chroma() < .025)
        return {Lab{dominant.l}.rgb(0), 0xd0d0d0, 0x888888, 0xf0f0f0, 0x555555};
    best = 0;
    for (size_t i=0; i<centers.size(); ++i) {
        if (sizes[i]*100 < points.size()) continue;
        const auto c = centers[i];
        const auto score = c.distance(primary) * (.025 + c.chroma());
        if (score > best) { secondary = c; best = score; }
    }
    if (secondary.distance(primary) < .001) secondary.l = primary.l > .72 ? .54 : .78;
    return {dominant.rgb(0), primary.rgb(.64), secondary.rgb(.5), primary.rgb(.89), Lab{dominant.l*.5}.rgb(.34)};
}

void analysis::trim_cache(const fs::path& dir, uintmax_t budget, std::wstring_view extension) {
    struct Entry { fs::path path; fs::file_time_type time; uintmax_t size; };
    std::vector<Entry> entries;
    uintmax_t total{};
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& path = it->path();
        if (path.extension().native() != extension || path.stem().native().find_first_not_of(L"0123456789") != std::wstring::npos ||
            !it->is_regular_file(ec)) continue;
        const auto size = it->file_size(ec);
        if (ec) continue;
        const auto time = it->last_write_time(ec);
        if (ec) continue;
        entries.push_back({path, time, size});
        total += size;
    }
    if (total <= budget) return;
    std::ranges::sort(entries, {}, &Entry::time);
    for (const auto& entry : entries) {
        if (fs::remove(entry.path, ec)) total -= entry.size;
        if (total <= budget) break;
    }
}

void analyze(LibraryItem& item, const fs::path& cache_dir, std::stop_token stop) {
    canceled(stop);
    if (is_photo(item.clip)) {
        analyze_photo(item, cache_dir, stop);
        return;
    }
    constexpr DWORD video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    ComPtr<IMFAttributes> attrs;
    check(MFCreateAttributes(&attrs, 1), "Create source reader settings");
    check(attrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE), "Enable frame conversion");
    ComPtr<IMFByteStream> file;
    check(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE, item.clip.c_str(), &file),
          "Open the local video");
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromByteStream(file.Get(), attrs.Get(), &reader), "Read the MP4 container");
    check(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE), "Disable audio streams");
    check(reader->SetStreamSelection(video, TRUE), "Select the first video stream");
    ComPtr<IMFMediaType> native;
    check(reader->GetNativeMediaType(video, 0, &native), "Read video metadata");
    check(MFGetAttributeSize(native.Get(), MF_MT_FRAME_SIZE, &item.width, &item.height), "Read video resolution");
    if (!item.width || !item.height) throw std::runtime_error("Invalid clip dimensions.");
    UINT32 n{}, d{};
    if (SUCCEEDED(MFGetAttributeRatio(native.Get(), MF_MT_FRAME_RATE, &n, &d)) && d) item.fps = double(n)/d;
    GUID codec{};
    check(native->GetGUID(MF_MT_SUBTYPE, &codec), "Read video codec");
    item.codec = codec == MFVideoFormat_H264 ? L"H.264" :
                 codec == MFVideoFormat_HEVC || codec == MFVideoFormat_H265 ? L"HEVC" :
                 codec == MFVideoFormat_AV1 ? L"AV1" : codec == MFVideoFormat_VP90 ? L"VP9" : L"Video";
    PROPVARIANT duration{};
    check(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration),
          "Read duration");
    const auto ticks = duration.vt == VT_UI8 ? static_cast<LONGLONG>(duration.uhVal.QuadPart) : 0;
    PropVariantClear(&duration);
    if (ticks <= 0) throw std::runtime_error("No playable duration.");
    item.duration = double(ticks)/10000000.;

    ComPtr<IMFMediaType> output;
    check(MFCreateMediaType(&output), "Create thumbnail format");
    check(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set thumbnail media type");
    check(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32), "Select RGB32 video");
    const double scale = std::min({1., 1280./item.width, 800./item.height});
    check(MFSetAttributeSize(output.Get(), MF_MT_FRAME_SIZE,
        2*std::max(1u, static_cast<unsigned>(std::round(item.width*scale/2))),
        2*std::max(1u, static_cast<unsigned>(std::round(item.height*scale/2)))), "Set reduced preview size");
    const auto decode_error = "Windows could not decode " + utf8(item.codec) + ". Try an H.264 MP4.";
    if (FAILED(reader->SetCurrentMediaType(video, nullptr, output.Get()))) {
        output->DeleteItem(MF_MT_FRAME_SIZE);
        check(reader->SetCurrentMediaType(video, nullptr, output.Get()), decode_error);
    }

    std::vector<unsigned> colors;
    Frame best;
    for (int percent : {10, 30, 50, 70, 90}) {
        canceled(stop);
        PROPVARIANT pos{};
        pos.vt = VT_I8;
        pos.hVal.QuadPart = (ticks/100)*percent;
        check(reader->SetCurrentPosition(GUID_NULL, pos), "Seek to wallpaper sample");
        for (int retry=0; retry<32; ++retry) {
            canceled(stop);
            DWORD flags{};
            ComPtr<IMFSample> sample;
            check(reader->ReadSample(video, 0, nullptr, &flags, nullptr, &sample), decode_error);
            if (flags & MF_SOURCE_READERF_ERROR) throw std::runtime_error(decode_error);
            if (sample) {
                ComPtr<IMFMediaType> type;
                check(reader->GetCurrentMediaType(video, &type), "Read decoded pixel format");
                auto candidate = preview(sample.Get(), type.Get(), colors);
                if (candidate.score > best.score) best = std::move(candidate);
                break;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        }
    }
    reader.Reset();
    file.Reset();
    canceled(stop);
    if (colors.empty()) throw std::runtime_error(decode_error);
    item.palette = analysis::palette(colors);

    save_preview(item, best, cache_dir, stop);
}

} // namespace turbo
