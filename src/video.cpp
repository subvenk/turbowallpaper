#include "video.hpp"
#include "video_layout.hpp"
#include "native.hpp"
#include "overlay.hpp"
#include "photo.hpp"
#include "prism_surface.hpp"
#include "prism_particles.hpp"

#include <d3d10_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfmediaengine.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>

namespace turbo {
namespace {

using Microsoft::WRL::ComPtr;

class MediaEvents final : public IMFMediaEngineNotify {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IMFMediaEngineNotify)) return E_NOINTERFACE;
        *result = static_cast<IMFMediaEngineNotify*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE EventNotify(DWORD event, DWORD_PTR first, DWORD second) override {
        switch (event) {
        case MF_MEDIA_ENGINE_EVENT_NOTIFYSTABLESTATE:
            SetEvent(reinterpret_cast<HANDLE>(first));
            break;
        case MF_MEDIA_ENGINE_EVENT_ERROR:
            error = FAILED(static_cast<HRESULT>(second)) ? static_cast<HRESULT>(second) : MF_E_UNSUPPORTED_BYTESTREAM_TYPE;
            break;
        case MF_MEDIA_ENGINE_EVENT_LOADEDDATA:
        case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
            loaded = true;
            break;
        }
        return S_OK;
    }

    std::atomic<bool> loaded{};
    std::atomic<HRESULT> error{S_OK};

private:
    std::atomic<ULONG> references_{1};
};

ComPtr<IDXGIAdapter1> display_adapter(const std::wstring& device_name) {
    ComPtr<IDXGIFactory1> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "Find the display's graphics adapter");
    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT enumerated = factory->EnumAdapters1(index, &adapter);
        if (enumerated == DXGI_ERROR_NOT_FOUND) break;
        check(enumerated, "Enumerate graphics adapters");
        for (UINT output_index = 0;; ++output_index) {
            ComPtr<IDXGIOutput> output;
            const HRESULT found = adapter->EnumOutputs(output_index, &output);
            if (found == DXGI_ERROR_NOT_FOUND) break;
            check(found, "Enumerate graphics outputs");
            DXGI_OUTPUT_DESC output_info{};
            if (SUCCEEDED(output->GetDesc(&output_info)) && output_info.DeviceName == device_name) return adapter;
        }
    }
    return {};
}

std::optional<uint64_t> frame_count(IMFMediaEngineEx* engine, MF_MEDIA_ENGINE_STATISTIC statistic) {
    PROPVARIANT value{};
    std::optional<uint64_t> result;
    if (SUCCEEDED(engine->GetStatistics(statistic, &value))) {
        if (value.vt == VT_UI4) result = value.ulVal;
        if (value.vt == VT_UI8) result = value.uhVal.QuadPart;
    }
    PropVariantClear(&value);
    return result;
}

std::optional<double> source_frame_rate(const std::filesystem::path& path) {
    constexpr auto first_video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)) ||
        FAILED(reader->GetNativeMediaType(first_video, 0, &type)))
        return std::nullopt;
    UINT32 numerator{}, denominator{};
    if (FAILED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &numerator, &denominator)) ||
        !numerator || !denominator)
        return std::nullopt;
    const double fps = static_cast<double>(numerator) / static_cast<double>(denominator);
    if (!std::isfinite(fps) || fps < 1 || fps > 240) return std::nullopt;
    return fps;
}

} // namespace

const char* video_timeout_message(const std::filesystem::path& path) {
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    GUID codec{};
    constexpr auto first_video = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    if (SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)) &&
        SUCCEEDED(reader->GetNativeMediaType(first_video, 0, &type)) &&
        SUCCEEDED(type->GetGUID(MF_MT_SUBTYPE, &codec))) {
        if (codec == MFVideoFormat_AV1) return "Windows could not play this AV1 video. Choose an H.264 MP4.";
        if (codec == MFVideoFormat_HEVC || codec == MFVideoFormat_H265) {
            return "Windows could not play this HEVC video. Choose an H.264 MP4.";
        }
        if (codec == MFVideoFormat_VP90) return "Windows could not play this VP9 video. Choose an H.264 MP4.";
    }
    return "Windows did not produce a video frame. Choose a supported SDR H.264 MP4.";
}

struct Video::Impl {
    Impl(const Display& display, Fit fit) : window(display), display(display), fit(fit) {}
    ~Impl() {
        if (engine) engine->Shutdown();
    }

    DesktopWindow window;
    Display display;
    Fit fit;
    ComPtr<ID3D11Device> graphics;
    ComPtr<IMFDXGIDeviceManager> manager;
    ComPtr<MediaEvents> events;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<IMFMediaEngineEx> extended;
    ComPtr<IMFByteStream> stream;
    ComPtr<IDCompositionDevice> compositor;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root;
    ComPtr<IDCompositionVisual> content;
    ComPtr<IDCompositionVisual> cover;
    ComPtr<IDCompositionSurface> cover_surface;
    ComPtr<IDCompositionEffectGroup> cover_effect;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IUnknown> surface;
    ComPtr<IDCompositionTarget> preview;
    HomePreview mirrored{};
    ComPtr<IUnknown> preview_particles;
    std::unique_ptr<Overlay> overlay;
    std::unique_ptr<ParticleLayer> particles;
    std::unique_ptr<PrismSurface> prism;
    std::future<Photo> photo_open;
    std::filesystem::path pending_depth;
    std::wstring prism_error;
    std::wstring care_error;
    std::wstring cover_error;
    unsigned image_width{}, image_height{};
    unsigned source_width{}, source_height{};
    std::optional<double> source_fps;
    uint64_t presented{};
    bool frame_server{};
    bool playing{true};
    bool visible{};
    bool care_dim{}, care_black{}, care_shift{};
    unsigned care_dim_percent{};
    int care_shift_x{}, care_shift_y{};

    void clear_cover() noexcept {
        cover.Reset();
        cover_surface.Reset();
        cover_effect.Reset();
    }

    void attach_cover() {
        if (!compositor || !root || !content) throw std::runtime_error("The wallpaper composition is not ready.");
        clear_cover();
        try {
            check(compositor->CreateVisual(&cover), "Create the wallpaper cover");
            check(compositor->CreateEffectGroup(&cover_effect), "Create the wallpaper tint");
            check(cover_effect->SetOpacity(0.f), "Hide the wallpaper tint");
            check(cover->SetEffect(cover_effect.Get()), "Attach the wallpaper tint");
            check(compositor->CreateSurface(1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_IGNORE,
                                            &cover_surface), "Create the wallpaper cover surface");
            POINT offset{};
            ComPtr<ID3D11Texture2D> texture;
            check(cover_surface->BeginDraw(nullptr, IID_PPV_ARGS(&texture), &offset), "Draw the wallpaper cover");
            D3D11_TEXTURE2D_DESC description{};
            texture->GetDesc(&description);
            const D3D11_RENDER_TARGET_VIEW_DESC view_description{description.Format, D3D11_RTV_DIMENSION_TEXTURE2D};
            ComPtr<ID3D11RenderTargetView> view;
            check(graphics->CreateRenderTargetView(texture.Get(), &view_description, &view),
                  "Prepare the wallpaper cover");
            ComPtr<ID3D11DeviceContext> context;
            graphics->GetImmediateContext(&context);
            constexpr float black[]{0.f, 0.f, 0.f, 1.f};
            context->ClearRenderTargetView(view.Get(), black);
            context->Flush();
            check(cover_surface->EndDraw(), "Finish the wallpaper cover");
            check(cover->SetContent(cover_surface.Get()), "Attach the wallpaper cover");
            check(root->AddVisual(cover.Get(), TRUE, content.Get()), "Place the wallpaper cover");
            cover_error.clear();
        } catch (...) {
            clear_cover();
            throw;
        }
    }

    void report_cover_failure(const std::exception& error) {
        clear_cover();
        auto message = L"OLED dimming and blackout are unavailable on this system. " + wide(error.what());
        if (message.size() > 240) message.resize(240);
        cover_error = std::move(message);
    }

    void update_care() {
        if (!content) return;
        const float width = static_cast<float>(display.bounds.right - display.bounds.left);
        const float height = static_cast<float>(display.bounds.bottom - display.bounds.top);
        D2D_MATRIX_3X2_F transform{1, 0, 0, 1, 0, 0};
        if (care_shift && fit == Fit::fill && width > 0 && height > 0) {
            const float scale = std::max((width + 4.f) / width, (height + 4.f) / height);
            transform = {scale, 0, 0, scale,
                         (width - width * scale) / 2 + care_shift_x,
                         (height - height * scale) / 2 + care_shift_y};
        }
        check(content->SetTransform(transform), "Position the wallpaper content");
        if (cover && cover_effect) {
            check(cover_effect->SetOpacity(care_black ? 1.f : care_dim ? care_dim_percent / 100.f : 0.f),
                  "Set the wallpaper tint");
            if (width > 0 && height > 0) {
                const D2D_MATRIX_3X2_F scale{width, 0, 0, height, 0, 0};
                check(cover->SetTransform(scale), "Cover the wallpaper");
            }
        }
        check(compositor->Commit(), "Commit the wallpaper tint");
    }
};

Video::Video(const std::filesystem::path& path, const Display& display, Fit fit, bool processed)
    : impl_(std::make_unique<Impl>(display, fit)) {
    auto& video = *impl_;
    const auto adapter = display_adapter(display.device);
    constexpr UINT device_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    check(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                           nullptr, device_flags, nullptr, 0, D3D11_SDK_VERSION, &video.graphics, nullptr, nullptr),
          "Create the Direct3D wallpaper device");

    if (turbo::is_photo(path)) {
        video.prism = std::make_unique<PrismSurface>(video.graphics.Get());
        video.photo_open = std::async(std::launch::async, [path] {
            check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize photo decoding");
            struct ComScope { ~ComScope() { CoUninitialize(); } } scope;
            return decode_photo(path);
        });
        return;
    }
    video.frame_server = processed;
    if (processed) video.prism = std::make_unique<PrismSurface>(video.graphics.Get());

    ComPtr<ID3D10Multithread> multithread;
    check(video.graphics.As(&multithread), "Enable graphics access from the media engine");
    multithread->SetMultithreadProtected(TRUE);
    UINT manager_token{};
    check(MFCreateDXGIDeviceManager(&manager_token, &video.manager), "Create the media graphics manager");
    check(video.manager->ResetDevice(video.graphics.Get(), manager_token), "Assign the video device");

    video.events.Attach(new MediaEvents());
    ComPtr<IMFAttributes> attributes;
    check(MFCreateAttributes(&attributes, 2), "Create media engine attributes");
    check(attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, video.events.Get()), "Set media callback");
    check(attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, video.manager.Get()), "Enable GPU video processing");
    if (processed)
        check(attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM),
              "Select GPU frame output");
    ComPtr<IMFMediaEngineClassFactory> factory;
    check(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
          "Open Windows Media Foundation");
    check(factory->CreateInstance(MF_MEDIA_ENGINE_FORCEMUTE, attributes.Get(), &video.engine), "Create media engine");
    check(video.engine.As(&video.extended), "Get windowless media engine controls");
    if (!processed)
        check(video.extended->EnableWindowlessSwapchainMode(TRUE), "Enable windowless video presentation");
    check(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE,
                       path.c_str(), &video.stream), "Open the local MP4");
    // The byte stream supplies the file data. A simple URL supplies the container hint to Media Foundation.
    const auto free_bstr = [](wchar_t* value) { SysFreeString(value); };
    std::unique_ptr<wchar_t, decltype(free_bstr)> url(SysAllocString(L"file:///wallpaper.mp4"), free_bstr);
    if (!url) throw std::bad_alloc();
    check(video.extended->SetSourceFromByteStream(video.stream.Get(), url.get()), "Load the MP4 video");
    video.source_fps = source_frame_rate(path);
    check(video.engine->SetLoop(TRUE), "Enable video looping");
    check(video.engine->Play(), "Start video preroll");
}

Video::~Video() = default;

bool Video::prepare() {
    auto& video = *impl_;
    check_error();
    if (video.surface) return true;
    if (video.photo_open.valid()) {
        if (video.photo_open.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return false;
        const auto photo = video.photo_open.get();
        video.prism->photo(photo);
        video.image_width = photo.source_width;
        video.image_height = photo.source_height;
        video.source_width = photo.source_width;
        video.source_height = photo.source_height;
        if (!video.pending_depth.empty()) {
            try { depth_map(video.pending_depth); }
            catch (const std::exception& e) {
                video.prism->discard_depth();
                video.prism_error = wide(e.what());
            }
            video.pending_depth.clear();
        }
    }
    if (video.events && !video.events->loaded) return false;
    if (video.engine && !video.engine->HasVideo()) throw std::runtime_error("The selected MP4 has no video track.");

    layout(video.display, video.fit);
    HANDLE swap_chain{};
    if (!video.prism && (FAILED(video.extended->GetVideoSwapchainHandle(&swap_chain)) || !swap_chain)) return false;
    if (video.prism && !render()) return false;
    ComPtr<IDXGIDevice> dxgi;
    check(video.graphics.As(&dxgi), "Get the compositing device");
    check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&video.compositor)), "Start DirectComposition");
    check(video.compositor->CreateTargetForHwnd(video.window.hwnd(), TRUE, &video.target), "Bind the wallpaper surface");
    check(video.compositor->CreateVisual(&video.root), "Create wallpaper composition");
    check(video.compositor->CreateVisual(&video.content), "Create wallpaper content");
    check(video.compositor->CreateVisual(&video.visual), "Create video composition");
    if (video.prism)
        check(video.prism->surface()->QueryInterface(IID_PPV_ARGS(&video.surface)), "Use the GPU wallpaper swap chain");
    else
        check(video.compositor->CreateSurfaceFromHandle(swap_chain, &video.surface), "Use Media Foundation's swap chain");
    check(video.visual->SetContent(video.surface.Get()), "Set video content");
    check(video.content->AddVisual(video.visual.Get(), TRUE, nullptr), "Add the video to the wallpaper content");
    check(video.root->AddVisual(video.content.Get(), TRUE, nullptr), "Add the wallpaper content");
    try {
        video.attach_cover();
    } catch (const std::exception& error) {
        // Care is optional; ordinary playback must still work if DComp refuses
        // the tiny cover surface. Retry only after a layout or surface change.
        video.report_cover_failure(error);
    }
    check(video.target->SetRoot(video.root.Get()), "Set wallpaper composition");
    check(video.compositor->Commit(), "Commit the wallpaper composition");
    check(video.compositor->WaitForCommitCompletion(), "Wait for the wallpaper composition");
    return true;
}

bool Video::valid() const {
    return impl_->window.valid();
}

void Video::check_error() const {
    if (impl_->events) check(impl_->events->error, "Windows could not decode the MP4 video");
    check(impl_->graphics->GetDeviceRemovedReason(), "The graphics device was reset");
}

void Video::layout(const Display& display, Fit fit) {
    auto& video = *impl_;
    video.mirrored = {};
    video.display = display;
    video.fit = fit;
    video.window.resize(display);
    if (!video.cover && !video.cover_error.empty() && video.compositor && video.root && video.content) {
        try {
            video.attach_cover();
        } catch (const std::exception& error) {
            video.report_cover_failure(error);
        }
    }
    if (video.prism) {
        video.prism->resize(display.bounds.right - display.bounds.left, display.bounds.bottom - display.bounds.top);
        if (is_photo() && video.surface) render();
        if (!is_photo() && video.engine) {
            DWORD width{}, height{};
            if (SUCCEEDED(video.engine->GetNativeVideoSize(&width, &height)) && width && height) {
                video.source_width = width;
                video.source_height = height;
            }
        }
        if (video.content) video.update_care();
        return;
    }
    if (!video.events->loaded) return;

    DWORD width{}, height{}, aspect_x{}, aspect_y{};
    check(video.engine->GetNativeVideoSize(&width, &height), "Read the clip dimensions");
    if (!width || !height) throw std::runtime_error("The clip has no usable video size.");
    video.source_width = width;
    video.source_height = height;
    video.engine->GetVideoAspectRatio(&aspect_x, &aspect_y);
    const float aspect = aspect_x && aspect_y ? static_cast<float>(aspect_x) / aspect_y : static_cast<float>(width) / height;
    const RECT destination{0, 0, display.bounds.right - display.bounds.left, display.bounds.bottom - display.bounds.top};
    const float screen_aspect = static_cast<float>(destination.right) / destination.bottom;
    const auto crop = source_crop(aspect, screen_aspect, fit);
    const MFVideoNormalizedRect source{crop.left, crop.top, crop.right, crop.bottom};
    const MFARGB black{0, 0, 0, 255};
    // The windowless swap chain starts at 640 by 480, independent of the clip's native size.
    check(video.extended->UpdateVideoStream(&source, &destination, &black), "Size video to the selected display");
    if (video.content) video.update_care();
}

// Attach the existing Media Foundation surface to a second visual. The desktop
// keeps its own tree, transform and overlay. The cached still remains underneath.
void Video::mirror(const HomePreview& view) noexcept {
    auto& v = *impl_;
    const auto& r = view.bounds;
    const float w = float(r.right - r.left), h = float(r.bottom - r.top);
    if (!view.window || !v.visible || !v.playing || !v.surface || w <= 0 || h <= 0) {
        v.mirrored = {};
        if (v.preview) {
            v.preview->SetRoot(nullptr);
            v.preview.Reset();
            v.preview_particles.Reset();
            v.compositor->Commit();
        }
        return;
    }
    const auto particles = v.particles ? v.particles->surface() : nullptr;
    if (v.preview_particles.Get() == particles && v.mirrored.window == view.window && EqualRect(&v.mirrored.bounds, &r) &&
        v.mirrored.radius == view.radius) return;
    v.mirrored = view;
    try {
        if (!v.preview)
            check(v.compositor->CreateTargetForHwnd(view.window, FALSE, &v.preview), "Bind Home preview");
        ComPtr<IDCompositionVisual> container, image;
        ComPtr<IDCompositionRectangleClip> clip;
        check(v.compositor->CreateVisual(&container), "Create preview card");
        check(v.compositor->CreateVisual(&image), "Create preview image");
        check(v.compositor->CreateRectangleClip(&clip), "Create preview corners");
        const auto& screen = v.display.bounds;
        const float sw = float(screen.right-screen.left), sh = float(screen.bottom-screen.top);
        const float scale = std::max(w/sw, h/sh);
        const D2D_MATRIX_3X2_F transform{scale, 0, 0, scale, (w-sw*scale)/2, (h-sh*scale)/2};
        check(image->SetContent(v.surface.Get()), "Mirror wallpaper");
        check(image->SetTransform(transform), "Scale preview");
        check(container->SetOffsetX(float(r.left)), "Position preview");
        check(container->SetOffsetY(float(r.top)), "Position preview");
        check(clip->SetLeft(0.f), "Clip preview");
        check(clip->SetTop(0.f), "Clip preview");
        check(clip->SetRight(w), "Clip preview");
        check(clip->SetBottom(h), "Clip preview");
        const float radius = float(view.radius);
        clip->SetTopLeftRadiusX(radius);
        clip->SetTopLeftRadiusY(radius);
        clip->SetTopRightRadiusX(radius);
        clip->SetTopRightRadiusY(radius);
        clip->SetBottomLeftRadiusX(radius);
        clip->SetBottomLeftRadiusY(radius);
        clip->SetBottomRightRadiusX(radius);
        clip->SetBottomRightRadiusY(radius);
        check(container->SetClip(clip.Get()), "Clip preview");
        check(container->AddVisual(image.Get(), TRUE, nullptr), "Add preview");
        if (particles) {
            ComPtr<IDCompositionVisual> overlay;
            check(v.compositor->CreateVisual(&overlay), "Create effect preview");
            const D2D_MATRIX_3X2_F overlay_transform{scale * sw / std::ceil(sw/2), 0, 0,
                scale * sh / std::ceil(sh/2), transform._31, transform._32};
            check(overlay->SetTransform(overlay_transform), "Scale effect preview");
            check(overlay->SetContent(particles), "Share the effects surface");
            check(container->AddVisual(overlay.Get(), TRUE, image.Get()), "Add effect preview");
        }
        v.preview_particles = particles;
        check(v.preview->SetRoot(container.Get()), "Show preview");
        check(v.compositor->Commit(), "Commit preview");
    } catch (...) {
        // A preview failure must never interrupt the desktop or start a decoder.
        v.preview.Reset();
        v.preview_particles.Reset();
        v.compositor->Commit();
    }
}

void Video::play() {
    auto& video = *impl_;
    const bool resume_photo = !video.playing && is_photo();
    if (!video.playing && video.engine) check(video.engine->Play(), "Resume the wallpaper");
    video.playing = true;
    if (resume_photo) render();
    if (!video.visible) video.window.show(true);
    video.visible = true;
}

void Video::pause(bool keep_visible) {
    auto& video = *impl_;
    if (!keep_visible && video.visible) video.window.show(false);
    if (keep_visible) {
        if (!video.visible) video.window.show(true);
        video.visible = true;
    } else {
        video.visible = false;
    }
    if (video.playing && video.engine) check(video.engine->Pause(), "Pause the wallpaper");
    video.playing = false;
    clear_visualizer();
    clear_particles();
}

bool Video::care(bool dim, unsigned dim_percent, bool black, bool shift, int shift_x, int shift_y) {
    auto& video = *impl_;
    if ((dim || black) && !video.cover) {
        if (video.cover_error.empty())
            video.cover_error = L"OLED dimming and blackout are unavailable on this system.";
        return false;
    }
    video.care_dim = dim;
    video.care_dim_percent = dim_percent;
    video.care_black = black;
    video.care_shift = shift;
    video.care_shift_x = shift_x;
    video.care_shift_y = shift_y;
    try {
        video.update_care();
        video.care_error.clear();
        return true;
    } catch (const std::exception& error) {
        auto message = L"OLED care stopped on this display. " + wide(error.what());
        if (message.size() > 240) message.resize(240);
        video.care_error = std::move(message);
        video.care_dim = video.care_black = video.care_shift = false;
        try { video.update_care(); } catch (...) {}
        return false;
    }
}

std::wstring_view Video::care_error() const noexcept {
    return !impl_->care_error.empty() ? std::wstring_view(impl_->care_error)
                                      : std::wstring_view(impl_->cover_error);
}

unsigned Video::width() const noexcept { return impl_->source_width; }
unsigned Video::height() const noexcept { return impl_->source_height; }
std::optional<double> Video::source_fps() const noexcept { return impl_->source_fps; }

bool Video::visualize(const VisualSettings& settings, const AudioFrame& frame, float alpha, const Palette& colors) {
    auto& video = *impl_;
    if (!video.visible || !video.playing || !settings.enabled || !settings.opacity || alpha <= 0) {
        clear_visualizer();
        return false;
    }
    try {
        if (!video.overlay) {
            ComPtr<IDXGIDevice> device;
            check(video.graphics.As(&device), "Get the overlay device");
            video.overlay = std::make_unique<Overlay>(device.Get(), video.compositor.Get(), video.visual.Get());
        }
        const auto& bounds = video.display.bounds;
        return video.overlay->present(static_cast<float>(bounds.right - bounds.left),
                               static_cast<float>(bounds.bottom - bounds.top), settings, frame, alpha, colors);
    } catch (...) {
        clear_visualizer();
        throw;
    }
}

void Video::clear_visualizer() noexcept {
    impl_->overlay.reset();
}

FrameCounts Video::frames() const {
    if (impl_->prism) {
        return {impl_->presented, impl_->engine ?
            frame_count(impl_->extended.Get(), MF_MEDIA_ENGINE_STATISTIC_FRAMES_DROPPED) : std::nullopt};
    }
    return {frame_count(impl_->extended.Get(), MF_MEDIA_ENGINE_STATISTIC_FRAMES_RENDERED),
            frame_count(impl_->extended.Get(), MF_MEDIA_ENGINE_STATISTIC_FRAMES_DROPPED)};
}

double Video::position() const {
    return impl_->engine ? impl_->engine->GetCurrentTime() : 0;
}

bool Video::is_photo() const noexcept { return !impl_->engine; }
bool Video::processed() const noexcept { return impl_->frame_server; }
std::wstring_view Video::prism_error() const noexcept { return impl_->prism_error; }

void Video::grade(const GradeSettings& settings, const std::filesystem::path& lut) {
    if (impl_->prism) impl_->prism->grade(settings, lut);
}

void Video::seek(double seconds) {
    if (impl_->engine && seconds > 0)
        check(impl_->engine->SetCurrentTime(seconds), "Restore video position");
}

bool Video::particles(const ParticleSettings& settings, double elapsed, float bass, float fog) {
    auto& v = *impl_;
    if (!v.surface || !v.playing) return false;
    if (!v.particles)
        v.particles = std::make_unique<ParticleLayer>(v.graphics.Get(), v.compositor.Get(), v.visual.Get());
    const auto presented = v.particles->present(v.display.bounds.right-v.display.bounds.left,
                                v.display.bounds.bottom-v.display.bounds.top, settings, elapsed, bass, fog);
    if (v.preview && v.preview_particles.Get() != v.particles->surface()) mirror(v.mirrored);
    return presented;
}

void Video::clear_particles() noexcept {
    auto& v = *impl_;
    v.particles.reset();
    if (v.preview_particles) mirror(v.mirrored);
}

void Video::depth_map(const std::filesystem::path& path) {
    if (!is_photo()) throw std::runtime_error("Depth maps require a still image.");
    if (impl_->photo_open.valid()) {
        impl_->pending_depth = path;
        return;
    }
    if (path.empty()) {
        impl_->prism->discard_depth();
        impl_->prism_error.clear();
        return;
    }
    const auto map = decode_photo(path, 1024);
    if (map.format != L"PNG") throw std::runtime_error("Choose a grayscale PNG depth map.");
    for (size_t i = 0; i < map.pixels.size(); i += 4)
        if (map.pixels[i] != map.pixels[i+1] || map.pixels[i] != map.pixels[i+2])
            throw std::runtime_error("The depth map must be grayscale.");
    const auto ratio = (double(map.source_width) * impl_->image_height) /
                       (double(map.source_height) * impl_->image_width);
    if (ratio < 0.995 || ratio > 1.005)
        throw std::runtime_error("The depth map must match the photo's aspect ratio.");
    impl_->prism->depth(map);
    impl_->prism_error.clear();
}

bool Video::render(float x, float y, float strength, bool invert, float zoom, float focus) {
    auto& v = *impl_;
    if (!v.prism || !v.playing) return false;
    if (v.frame_server) {
        LONGLONG pts{};
        const auto ready = v.engine->OnVideoStreamTick(&pts);
        check(ready, "Check for a video frame");
        if (ready != S_OK) return false;
        v.prism->frame_input();
        const RECT target{0, 0, v.display.bounds.right - v.display.bounds.left,
                                v.display.bounds.bottom - v.display.bounds.top};
        const MFARGB black{0, 0, 0, 255};
        DWORD w{}, h{}, ax{}, ay{};
        check(v.engine->GetNativeVideoSize(&w, &h), "Read video size");
        v.engine->GetVideoAspectRatio(&ax, &ay);
        const float aspect = ax && ay ? float(ax) / ay : float(w) / h;
        const float screen = float(target.right) / target.bottom;
        auto dest = target;
        if (v.fit == Fit::contain) {
            if (aspect > screen) {
                dest.top = (target.bottom - LONG(target.right / aspect)) / 2;
                dest.bottom -= dest.top;
            } else {
                dest.left = (target.right - LONG(target.bottom * aspect)) / 2;
                dest.right -= dest.left;
            }
        }
        const auto crop = source_crop(aspect, screen, v.fit);
        const MFVideoNormalizedRect source{crop.left, crop.top, crop.right, crop.bottom};
        check(v.engine->TransferVideoFrame(v.prism->frame_target(), &source, &dest, &black), "Transfer a GPU video frame");
    }
    const bool presented = v.frame_server ? v.prism->draw_video_frame() :
        v.prism->draw(v.fit, x, y, strength, invert, zoom, focus);
    if (presented) ++v.presented;
    return presented;
}

} // namespace turbo
