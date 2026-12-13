#include "photo.hpp"
#include "native.hpp"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>

namespace turbo {
namespace {

using Microsoft::WRL::ComPtr;

unsigned orientation(IWICBitmapFrameDecode& frame) {
    ComPtr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame.GetMetadataQueryReader(&metadata))) return 1;
    // JPEG and TIFF expose the same tag under different metadata paths.
    for (auto path : {L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}", L"/eXIf/ifd/{ushort=274}"}) {
        PROPVARIANT value{};
        const auto hr = metadata->GetMetadataByName(path, &value);
        const unsigned tag = SUCCEEDED(hr) && value.vt == VT_UI2 ? value.uiVal : 0;
        PropVariantClear(&value);
        if (tag >= 1 && tag <= 8) return tag;
    }
    return 1;
}

WICBitmapTransformOptions transform_for(unsigned orientation) {
    constexpr WICBitmapTransformOptions transforms[] = {
        WICBitmapTransformRotate0,
        WICBitmapTransformFlipHorizontal,
        WICBitmapTransformRotate180,
        WICBitmapTransformFlipVertical,
        static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipVertical),
        WICBitmapTransformRotate90,
        static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal),
        WICBitmapTransformRotate270
    };
    return transforms[orientation - 1];
}

std::wstring photo_format(IWICBitmapDecoder& decoder) {
    GUID format{};
    check(decoder.GetContainerFormat(&format), "Read image format");
    if (format == GUID_ContainerFormatPng) return L"PNG";
    if (format == GUID_ContainerFormatJpeg) return L"JPEG";
    if (format == GUID_ContainerFormatBmp) return L"BMP";
    if (format == GUID_ContainerFormatTiff) return L"TIFF";
    throw std::runtime_error("Choose a PNG, JPEG, BMP or TIFF image.");
}

} // namespace

bool is_photo(const std::filesystem::path& path) {
    const auto extension = path.extension();
    for (auto supported : {L".png", L".jpg", L".jpeg", L".bmp", L".tif", L".tiff"}) {
        if (_wcsicmp(extension.c_str(), supported) == 0) return true;
    }
    return false;
}

bool supported_wallpaper(const std::filesystem::path& path) {
    return _wcsicmp(path.extension().c_str(), L".mp4") == 0 || is_photo(path);
}

Photo decode_photo(const std::filesystem::path& path, unsigned max_edge) {
    if (!max_edge || max_edge > 8192) throw std::invalid_argument("Invalid image decode size.");
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&factory)), "Open Windows Imaging Component");
    ComPtr<IWICBitmapDecoder> decoder;
    check(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                             WICDecodeMetadataCacheOnDemand, &decoder), "Open image");
    Photo result;
    result.format = photo_format(*decoder.Get());
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame), "Read image");
    UINT width{}, height{};
    check(frame->GetSize(&width, &height), "Read image dimensions");
    constexpr uint64_t pixel_limit = 64ull * 1024 * 1024;
    if (!width || !height || width > 16384 || height > 16384 || uint64_t{width} * height > pixel_limit)
        throw std::runtime_error("Image dimensions exceed the wallpaper limit.");
    const auto tag = orientation(*frame.Get());
    result.source_width = tag >= 5 ? height : width;
    result.source_height = tag >= 5 ? width : height;

    ComPtr<IWICFormatConverter> converter;
    check(factory->CreateFormatConverter(&converter), "Create image format converter");
    check(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                nullptr, 0, WICBitmapPaletteTypeCustom), "Convert image pixels");
    ComPtr<IWICBitmapSource> source = converter;
    if (std::max(width, height) > max_edge) {
        const double scale = static_cast<double>(max_edge) / std::max(width, height);
        const auto scaled = [scale](UINT size) {
            return std::max(1u, static_cast<UINT>(std::lround(size * scale)));
        };
        ComPtr<IWICBitmapScaler> scaler;
        check(factory->CreateBitmapScaler(&scaler), "Create image scaler");
        check(scaler->Initialize(source.Get(), scaled(width), scaled(height), WICBitmapInterpolationModeFant),
              "Scale image");
        source = scaler;
    }
    if (tag != 1) {
        ComPtr<IWICBitmap> buffered;
        check(factory->CreateBitmapFromSource(source.Get(), WICBitmapCacheOnLoad, &buffered), "Buffer image rows");
        ComPtr<IWICBitmapFlipRotator> rotator;
        check(factory->CreateBitmapFlipRotator(&rotator), "Create image orientation transform");
        check(rotator->Initialize(buffered.Get(), transform_for(tag)), "Orient image");
        source = rotator;
    }

    check(source->GetSize(&result.width, &result.height), "Read oriented image size");
    const UINT stride = result.width * 4;
    result.pixels.resize(stride * result.height);
    check(source->CopyPixels(nullptr, stride, static_cast<UINT>(result.pixels.size()), result.pixels.data()),
          "Decode image pixels");
    for (size_t i = 0; i < result.pixels.size(); i += 4) {
        // Premultiplication has already composited the image over black.
        result.pixels[i + 3] = 255;
    }
    return result;
}

} // namespace turbo
