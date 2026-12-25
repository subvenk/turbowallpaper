#pragma once

#include "native.hpp"
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <map>
#include <tuple>

namespace turbo::skyline {

using Microsoft::WRL::ComPtr;
using Box = D2D1_RECT_F;

// DirectWrite can silently substitute a missing font. Pick the Windows 10
// symbol family explicitly so private-use navigation glyphs remain legible.
struct UiFonts {
    const wchar_t* text = L"Segoe UI";
    const wchar_t* icons = L"Segoe MDL2 Assets";
};

inline const UiFonts& ui_fonts() {
    static const UiFonts fonts = [] {
        UiFonts result;
        ComPtr<IDWriteFactory> factory;
        ComPtr<IDWriteFontCollection> families;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                      reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
            FAILED(factory->GetSystemFontCollection(&families))) return result;
        auto installed = [&](const wchar_t* name) {
            UINT32 index{};
            BOOL found{};
            return SUCCEEDED(families->FindFamilyName(name, &index, &found)) && found;
        };
        if (installed(L"Segoe UI Variable")) result.text = L"Segoe UI Variable";
        if (installed(L"Segoe Fluent Icons")) result.icons = L"Segoe Fluent Icons";
        return result;
    }();
    return fonts;
}

constexpr Box rect(float x, float y, float w, float h) {
    return {x, y, x + w, y + h};
}

inline COLORREF color(unsigned rgb) {
    return RGB(rgb >> 16, rgb >> 8, rgb);
}

// One DC render target for the controls and the parent. The media engine never
// participates in UI painting. Only the current page's cached stills are held.
class Canvas {
    ComPtr<ID2D1Factory> factory_;
    ComPtr<IDWriteFactory> text_;
    ComPtr<IWICImagingFactory> images_;
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    std::map<std::tuple<int,bool,bool>, ComPtr<IDWriteTextFormat>> styles_;
    std::map<std::filesystem::path, ComPtr<ID2D1Bitmap>> stills_;

    ID2D1SolidColorBrush* ink(COLORREF c, float alpha = 1) {
        brush_->SetColor(D2D1::ColorF(GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, alpha));
        return brush_.Get();
    }

    IDWriteTextFormat* style(int size, bool bold, bool symbol) {
        auto& format = styles_[{size, bold, symbol}];
        if (format) return format.Get();
        if (FAILED(text_->CreateTextFormat(symbol ? ui_fonts().icons : ui_fonts().text, nullptr,
            bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, static_cast<float>(size), L"", &format))) return nullptr;
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> dots;
        if (SUCCEEDED(text_->CreateEllipsisTrimmingSign(format.Get(), &dots))) format->SetTrimming(&trim, dots.Get());
        return format.Get();
    }

    ID2D1Bitmap* load(const std::filesystem::path& path) {
        if (path.empty()) return nullptr;
        auto& bitmap = stills_[path];
        if (bitmap) return bitmap.Get();
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        if (FAILED(images_->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                WICDecodeMetadataCacheOnDemand, &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) || FAILED(images_->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                nullptr, 0, WICBitmapPaletteTypeCustom))) return nullptr;
        target_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap);
        return bitmap.Get();
    }

public:
    ID2D1RenderTarget* target() const { return target_.Get(); }
    void clear_stills() { stills_.clear(); }
    void release() {
        clear_stills();
        brush_.Reset();
        target_.Reset();
    }

    bool begin(HDC dc, RECT bounds, UINT dpi) {
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
        if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
        if (!text_ && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                                  reinterpret_cast<IUnknown**>(text_.GetAddressOf())))) return false;
        if (!images_ && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                 IID_PPV_ARGS(&images_)))) return false;
        if (!target_) {
            const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (FAILED(factory_->CreateDCRenderTarget(&props, &target_))) return false;
        }
        if (!brush_ && FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(0u), &brush_))) return false;
        if (FAILED(target_->BindDC(dc, &bounds))) return false;
        target_->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
        target_->BeginDraw();
        return true;
    }

    bool end() {
        if (SUCCEEDED(target_->EndDraw())) return true;
        release();
        return false;
    }

    void box(Box b, COLORREF c, float radius = 0, float alpha = 1) {
        if (radius) target_->FillRoundedRectangle({b, radius, radius}, ink(c, alpha));
        else target_->FillRectangle(b, ink(c, alpha));
    }

    void outline(Box b, COLORREF c, float radius = 8, float width = 1) {
        target_->DrawRoundedRectangle({b, radius, radius}, ink(c), width);
    }

    void label(std::wstring_view value, Box b, int size, COLORREF c, bool bold = false,
               DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING, bool symbol = false) {
        if (value.empty() || b.right <= b.left) return;
        auto format = style(size, bold, symbol);
        if (!format) return;
        format->SetTextAlignment(align);
        target_->DrawText(value.data(), static_cast<UINT32>(value.size()), format, b, ink(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void glyph(std::wstring_view value, Box b, int size, COLORREF c) {
        label(value, b, size, c, false, DWRITE_TEXT_ALIGNMENT_CENTER, true);
    }

    bool photo(const std::filesystem::path& file, Box b, float radius, bool contain = false) {
        auto bitmap = load(file);
        if (!bitmap || b.right <= b.left || b.bottom <= b.top) return false;
        const auto source = bitmap->GetSize();
        if (contain) {
            const float fit = std::min((b.right - b.left) / source.width, (b.bottom - b.top) / source.height);
            const float w = source.width * fit, h = source.height * fit;
            b = rect((b.left + b.right - w) / 2, (b.top + b.bottom - h) / 2, w, h);
        }
        const float scale = std::max((b.right - b.left) / source.width, (b.bottom - b.top) / source.height);
        const float x = (source.width - (b.right - b.left) / scale) / 2;
        // Match desktop Fill by cropping equally on both sides.
        const float cropped = source.height - (b.bottom - b.top) / scale;
        const float y = cropped * .5f;
        ComPtr<ID2D1RoundedRectangleGeometry> clip;
        ComPtr<ID2D1Layer> layer;
        if (FAILED(factory_->CreateRoundedRectangleGeometry({b, radius, radius}, &clip)) ||
            FAILED(target_->CreateLayer(&layer))) return false;
        target_->PushLayer(D2D1::LayerParameters(b, clip.Get()), layer.Get());
        target_->DrawBitmap(bitmap, b, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
                            D2D1::RectF(x, y, source.width - x, source.height - cropped + y));
        target_->PopLayer();
        return true;
    }
};
} // namespace turbo::skyline
