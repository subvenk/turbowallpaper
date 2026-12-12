#include "video.hpp"
#include "video_layout.hpp"
#include "native.hpp"
#include "overlay.hpp"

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
    ComPtr<IDCompositionVisual> visual;
    ComPtr<IUnknown> surface;
    ComPtr<IDCompositionTarget> preview;
    HomePreview mirrored{};
    std::unique_ptr<Overlay> overlay;
    bool playing{true};
    bool visible{};
};

Video::Video(const std::filesystem::path& path, const Display& display, Fit fit)
    : impl_(std::make_unique<Impl>(display, fit)) {
    auto& video = *impl_;
    const auto adapter = display_adapter(display.device);
    constexpr UINT device_flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    check(D3D11CreateDevice(adapter.Get(), adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                           nullptr, device_flags, nullptr, 0, D3D11_SDK_VERSION, &video.graphics, nullptr, nullptr),
          "Create the Direct3D video device");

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
    ComPtr<IMFMediaEngineClassFactory> factory;
    check(CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)),
          "Open Windows Media Foundation");
    check(factory->CreateInstance(MF_MEDIA_ENGINE_FORCEMUTE, attributes.Get(), &video.engine), "Create media engine");
    check(video.engine.As(&video.extended), "Get windowless media engine controls");
    check(video.extended->EnableWindowlessSwapchainMode(TRUE), "Enable windowless video presentation");
    check(MFCreateFile(MF_ACCESSMODE_READ, MF_OPENMODE_FAIL_IF_NOT_EXIST, MF_FILEFLAGS_NONE,
                       path.c_str(), &video.stream), "Open the local MP4");
    // The byte stream supplies the file data. A simple URL supplies the container hint to Media Foundation.
    const auto free_bstr = [](wchar_t* value) { SysFreeString(value); };
    std::unique_ptr<wchar_t, decltype(free_bstr)> url(SysAllocString(L"file:///wallpaper.mp4"), free_bstr);
    if (!url) throw std::bad_alloc();
    check(video.extended->SetSourceFromByteStream(video.stream.Get(), url.get()), "Load the MP4 video");
    check(video.engine->SetLoop(TRUE), "Enable video looping");
    check(video.engine->Play(), "Start video preroll");
}

Video::~Video() = default;

bool Video::prepare() {
    auto& video = *impl_;
    check_error();
    if (video.surface) return true;
    if (!video.events->loaded) return false;
    if (!video.engine->HasVideo()) throw std::runtime_error("The selected MP4 has no video track.");

    layout(video.display, video.fit);
    HANDLE swap_chain{};
    if (FAILED(video.extended->GetVideoSwapchainHandle(&swap_chain)) || !swap_chain) return false;
    ComPtr<IDXGIDevice> dxgi;
    check(video.graphics.As(&dxgi), "Get the compositing device");
    check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&video.compositor)), "Start DirectComposition");
    check(video.compositor->CreateTargetForHwnd(video.window.hwnd(), TRUE, &video.target), "Bind the wallpaper surface");
    check(video.compositor->CreateVisual(&video.root), "Create wallpaper composition");
    check(video.compositor->CreateVisual(&video.visual), "Create video composition");
    check(video.compositor->CreateSurfaceFromHandle(swap_chain, &video.surface), "Use Media Foundation's swap chain");
    check(video.visual->SetContent(video.surface.Get()), "Set video content");
    check(video.root->AddVisual(video.visual.Get(), TRUE, nullptr), "Add the video to the wallpaper");
    check(video.target->SetRoot(video.root.Get()), "Set wallpaper composition");
    check(video.compositor->Commit(), "Commit the wallpaper composition");
    check(video.compositor->WaitForCommitCompletion(), "Wait for the wallpaper composition");
    return true;
}

bool Video::valid() const {
    return impl_->window.valid();
}

void Video::check_error() const {
    check(impl_->events->error, "Windows could not decode the MP4 video");
    check(impl_->graphics->GetDeviceRemovedReason(), "The graphics device was reset");
}

void Video::layout(const Display& display, Fit fit) {
    auto& video = *impl_;
    video.mirrored = {};
    video.display = display;
    video.fit = fit;
    video.window.resize(display);
    if (!video.events->loaded) return;

    DWORD width{}, height{}, aspect_x{}, aspect_y{};
    check(video.engine->GetNativeVideoSize(&width, &height), "Read the clip dimensions");
    if (!width || !height) throw std::runtime_error("The clip has no usable video size.");
    video.engine->GetVideoAspectRatio(&aspect_x, &aspect_y);
    const float aspect = aspect_x && aspect_y ? static_cast<float>(aspect_x) / aspect_y : static_cast<float>(width) / height;
    const RECT destination{0, 0, display.bounds.right - display.bounds.left, display.bounds.bottom - display.bounds.top};
    const float screen_aspect = static_cast<float>(destination.right) / destination.bottom;
    const auto crop = source_crop(aspect, screen_aspect, fit);
    const MFVideoNormalizedRect source{crop.left, crop.top, crop.right, crop.bottom};
    const MFARGB black{0, 0, 0, 255};
    // The windowless swap chain starts at 640 by 480, independent of the clip's native size.
    check(video.extended->UpdateVideoStream(&source, &destination, &black), "Size video to the selected display");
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
            v.compositor->Commit();
        }
        return;
    }
    if (v.mirrored.window == view.window && EqualRect(&v.mirrored.bounds, &r) &&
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
        check(v.preview->SetRoot(container.Get()), "Show preview");
        check(v.compositor->Commit(), "Commit preview");
    } catch (...) {
        // A preview failure must never interrupt the desktop or start a decoder.
        v.preview.Reset();
        v.compositor->Commit();
    }
}

void Video::play() {
    auto& video = *impl_;
    if (!video.playing) check(video.engine->Play(), "Resume the wallpaper");
    video.playing = true;
    if (!video.visible) video.window.show(true);
    video.visible = true;
}

void Video::pause() {
    auto& video = *impl_;
    if (video.visible) video.window.show(false);
    video.visible = false;
    if (video.playing) check(video.engine->Pause(), "Pause the wallpaper");
    video.playing = false;
    clear_visualizer();
}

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
    return {frame_count(impl_->extended.Get(), MF_MEDIA_ENGINE_STATISTIC_FRAMES_RENDERED),
            frame_count(impl_->extended.Get(), MF_MEDIA_ENGINE_STATISTIC_FRAMES_DROPPED)};
}

double Video::position() const {
    return impl_->engine->GetCurrentTime();
}

} // namespace turbo
