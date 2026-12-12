#include "audio_analyzer.hpp"
#include "native.hpp"

#include <audioclient.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <wrl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <numbers>
#include <thread>

namespace turbo {

AudioAnalyzer::AudioAnalyzer(unsigned sample_rate) : sample_rate_(sample_rate) {
    if (sample_rate < 8000 || sample_rate > 384000) throw std::runtime_error("Unsupported audio sample rate.");
    for (unsigned i = 0; i < size; ++i) {
        const float angle = 2.f * std::numbers::pi_v<float> * i / size;
        window_[i] = .5f - .5f * std::cos(angle);
        if (i < roots_.size()) roots_[i] = {std::cos(angle), -std::sin(angle)};
        reversed_[i] = (reversed_[i >> 1] >> 1) | ((i & 1) * (size / 2));
    }
}

void AudioAnalyzer::reset() {
    samples_.fill(0);
    smoothed_.fill(0);
    cursor_ = since_transform_ = 0;
    quiet_samples_ = size;
    pulse_ = bass_average_ = last_low_ = refractory_ = 0;
}

void AudioAnalyzer::push(float mono_sample) {
    const float sample = std::isfinite(mono_sample) ? std::clamp(mono_sample, -1.f, 1.f) : 0.f;
    samples_[cursor_] = sample;
    cursor_ = (cursor_ + 1) & mask;
    ++since_transform_;
    quiet_samples_ = std::abs(sample) > .0001f ? 0 : std::min(size, quiet_samples_ + 1);
}

bool AudioAnalyzer::ready() const {
    return since_transform_ >= std::min<size_t>(size / 2, sample_rate_ / 80);
}

AudioFrame AudioAnalyzer::analyze(AudioSettings settings) {
    AudioFrame frame;
    frame.available = true;
    if (quiet_samples_ == size) {
        reset();
        return frame;
    }
    const auto bands = std::clamp(settings.bands, 1u, 128u);
    if (bands != previous_bands_) smoothed_.fill(0);
    previous_bands_ = bands;
    const float dt = static_cast<float>(since_transform_) / sample_rate_;
    since_transform_ = 0;
    const float sensitivity = std::min(100u, settings.sensitivity) / 100.f;
    const float gain = std::exp2(5.f * (sensitivity - .65f));
    const float smooth = std::min(100u, settings.smoothing) / 100.f;
    const float release = std::exp(-dt / (.002f + .2f * smooth));
    const float attack = std::exp(-dt / (.002f + .02f * smooth));
    float total = 0;
    for (size_t i = 0; i < size; ++i) {
        const float sample = samples_[(cursor_ + i) & mask];
        fft_[reversed_[i]] = {sample * window_[i], 0};
        total += sample * sample;
    }
    frame.level = std::min(1.f, std::sqrt(total / size) * gain);
    frame.silent = false;
    const size_t wave_start = cursor_ + size - frame.waveform.size();
    for (size_t i = 0; i < frame.waveform.size(); ++i) {
        const size_t at = wave_start + i;
        float sample = samples_[at & mask];
        // Smooth across adjacent points, never across unrelated audio phases.
        if (i && i + 1 < frame.waveform.size()) {
            const float neighbors = samples_[(at - 1) & mask] + samples_[(at + 1) & mask];
            sample = std::lerp(sample, neighbors * .5f, smooth * .5f);
        }
        frame.waveform[i] = std::clamp(sample * gain, -1.f, 1.f);
    }

    // In-place radix-2 decimation in time. Hann coherent gain is 1/2.
    for (size_t n = 2; n <= size; n *= 2) {
        for (size_t start = 0; start < size; start += n) {
            for (size_t j = 0; j < n / 2; ++j) {
                auto& even = fft_[start + j];
                auto& odd = fft_[start + j + n / 2];
                const auto product = roots_[j * size / n] * odd;
                odd = even - product;
                even += product;
            }
        }
    }
    std::array<float, size / 2 + 1> magnitude{};
    const float hz = static_cast<float>(sample_rate_) / size;
    float low = 0;
    for (unsigned i = 1; i < magnitude.size(); ++i) {
        magnitude[i] = std::sqrt(std::norm(fft_[i])) * (4.f / size) * gain;
        if (i * hz >= 20 && i * hz <= 160) low += magnitude[i] * magnitude[i];
    }

    // A transient above the recent bass floor triggers a single soft pulse.
    low = std::sqrt(low);
    refractory_ -= dt;
    pulse_ *= std::exp(-dt / .18f);
    if (refractory_ <= 0 && low > 1.55f * bass_average_ + .015f && low > last_low_ * 1.08f) {
        pulse_ = std::max(pulse_, std::min(1.f, std::sqrt(low - bass_average_)));
        refractory_ = .15f;
    }
    last_low_ = low;
    bass_average_ += (low - bass_average_) * (1.f - std::exp(-dt / .32f));
    frame.bass = pulse_;

    // Pool narrow peaks at high frequencies. Interpolate where logarithmic
    // bands near the bass end are narrower than one FFT bin.
    const float floor_hz = std::max(32.f, hz);
    const float max_hz = std::min(18000.f, sample_rate_ * .49f);
    const float ratio = std::pow(max_hz / floor_hz, 1.f / bands);
    float begin = floor_hz / hz;
    for (unsigned i = 0; i < bands; ++i) {
        const float end = begin * ratio;
        const float center = (begin + end) * .5f;
        const auto left = static_cast<unsigned>(center);
        float peak = std::lerp(magnitude[left], magnitude[left + 1], center - left);
        for (unsigned bin = static_cast<unsigned>(std::ceil(begin)); bin < end; ++bin)
            peak = std::max(peak, magnitude[bin]);
        const float target = std::clamp(1.f + std::log10(std::max(peak, .001f)) / 3.f, 0.f, 1.f);
        const float weight = smoothed_[i] < target ? attack : release;
        frame.spectrum[i] = smoothed_[i] = std::lerp(target, smoothed_[i], weight);
        begin = end;
    }
    return frame;
}

namespace {

using namespace Microsoft::WRL;

struct Event {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Event() { check_win(handle != nullptr, "Create audio event"); }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    ~Event() { CloseHandle(handle); }
};

class EndpointChanges final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IMMNotificationClient> {
public:
    Event changed;

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eMultimedia) SetEvent(changed.handle);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

struct Registration {
    IMMDeviceEnumerator* devices;
    IMMNotificationClient* callback;
    ~Registration() { devices->UnregisterEndpointNotificationCallback(callback); }
};

struct Mix {
    unsigned channels, bytes;
    bool floating;

    explicit Mix(const WAVEFORMATEX& format)
        : channels(format.nChannels), bytes(format.wBitsPerSample / 8) {
        unsigned tag = format.wFormatTag;
        if (tag == WAVE_FORMAT_EXTENSIBLE && format.cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
            tag = reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).SubFormat.Data1;
        floating = tag == WAVE_FORMAT_IEEE_FLOAT;
        if ((!floating && tag != WAVE_FORMAT_PCM) || !channels || bytes * channels != format.nBlockAlign ||
            format.wBitsPerSample != bytes * 8 || bytes < 2 || bytes > 4 || (floating && bytes != 4))
            throw std::runtime_error("Unsupported Windows audio mix format.");
    }

    float mono(const BYTE* frame) const {
        float value = 0;
        for (unsigned i = 0; i < channels; ++i, frame += bytes) {
            if (floating) {
                float sample;
                std::memcpy(&sample, frame, sizeof(sample));
                value += sample;
            } else {
                // Left-align signed little-endian 16/24/32-bit PCM.
                int32_t sample = 0;
                std::memcpy(reinterpret_cast<BYTE*>(&sample) + 4 - bytes, frame, bytes);
                value += sample / 2147483648.f;
            }
        }
        return value / channels;
    }
};

} // namespace

struct AudioCapture::Impl {
    std::mutex mutex;
    AudioSettings settings;
    AudioFrame latest;
    Event stop;
    Event activity;
    std::thread worker;

    Impl() : worker([this] { run(); }) {}
    ~Impl() {
        SetEvent(stop.handle);
        worker.join();
    }

    void publish(AudioFrame frame) {
        std::lock_guard lock(mutex);
        if (latest.silent && frame.silent && latest.available == frame.available && latest.error == frame.error)
            return;
        if (latest.silent != frame.silent || latest.available != frame.available) SetEvent(activity.handle);
        frame.sequence = latest.sequence + 1;
        latest = std::move(frame);
    }

    void report(const std::exception& e) {
        AudioFrame error;
        error.error = wide(e.what());
        publish(std::move(error));
    }

    void run() {
        const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) {
            report(std::runtime_error(failure_message("Initialize audio worker", com)));
            return;
        }
        try {
            ComPtr<IMMDeviceEnumerator> devices;
            check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)),
                  "Connect to Windows audio devices");
            auto notifications = Make<EndpointChanges>();
            if (!notifications) throw std::runtime_error("Create audio device notifications.");
            check(devices->RegisterEndpointNotificationCallback(notifications.Get()), "Watch audio output changes");
            Registration registration{devices.Get(), notifications.Get()};
            HANDLE changes[]{stop.handle, notifications->changed.handle};
            for (;;) {
                try {
                    if (!capture(devices.Get(), changes[1])) break;
                } catch (const std::exception& e) {
                    report(e);
                    // No output, exclusive use or invalidated device. A new
                    // default or shutdown wakes this backoff immediately.
                    const auto wait = WaitForMultipleObjects(2, changes, FALSE, 2000);
                    if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) break;
                }
            }
        } catch (const std::exception& e) {
            report(e);
        }
        CoUninitialize();
    }

    bool capture(IMMDeviceEnumerator* devices, HANDLE changed) {
        Event packet;
        ComPtr<IMMDevice> device;
        check(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device), "Find default playback device");
        ComPtr<IAudioClient> client;
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void**>(client.GetAddressOf())), "Open Windows audio output");
        WAVEFORMATEX* raw{};
        check(client->GetMixFormat(&raw), "Read Windows audio format");
        const std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> format(raw, CoTaskMemFree);
        const Mix mix(*format);
        // Keep useful bass resolution and a similar analysis window even on
        // 96/192 kHz endpoints. Average blocks before reducing the rate.
        const unsigned step = std::max(1ul, (format->nSamplesPerSec + 24000) / 48000);
        AudioAnalyzer analyzer(format->nSamplesPerSec / step);
        unsigned accumulated = 0;
        float sum = 0;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                 0, 0, format.get(), nullptr), "Initialize playback loopback");
        check(client->SetEventHandle(packet.handle), "Connect audio event");
        ComPtr<IAudioCaptureClient> reader;
        check(client->GetService(IID_PPV_ARGS(&reader)), "Open the loopback stream");
        ComPtr<IAudioEndpointVolume> volume;
        device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                         reinterpret_cast<void**>(volume.GetAddressOf()));
        check(client->Start(), "Start audio analysis");
        struct StopStream {
            IAudioClient* stream;
            ~StopStream() { stream->Stop(); }
        } stream{client.Get()};

        AudioFrame silence;
        silence.available = true;
        publish(silence);
        bool silent = true;
        ULONGLONG check_volume_at = 0;
        bool muted = false;
        HANDLE events[]{stop.handle, changed, packet.handle};
        for (;;) {
            // WASAPI may stop delivering packets completely when the last
            // application stops playing. Emit silence once, then sleep.
            const auto event = WaitForMultipleObjects(3, events, FALSE, silent ? INFINITE : 120);
            if (event == WAIT_OBJECT_0) return false;
            if (event == WAIT_OBJECT_0 + 1) return true;
            if (event == WAIT_TIMEOUT) {
                analyzer.reset();
                accumulated = 0;
                sum = 0;
                publish(silence);
                silent = true;
                continue;
            }
            check_win(event == WAIT_OBJECT_0 + 2, "Wait for playback audio");
            const auto now = GetTickCount64();
            if (volume && now >= check_volume_at) {
                BOOL mute{};
                float scalar{1};
                volume->GetMute(&mute);
                volume->GetMasterVolumeLevelScalar(&scalar);
                muted = mute || scalar == 0;
                check_volume_at = now + 100;
            }
            UINT64 latest_time{};
            for (;;) {
                BYTE* data{};
                UINT32 count{};
                DWORD flags{};
                UINT64 stamp{};
                const auto hr = reader->GetBuffer(&data, &count, &flags, nullptr, &stamp);
                if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
                check(hr, "Read playback audio");
                latest_time = (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) ? 0 : stamp;
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
                    analyzer.reset();
                    sum = 0;
                    accumulated = 0;
                }
                const bool empty = muted || !data || (flags & AUDCLNT_BUFFERFLAGS_SILENT);
                for (UINT32 i = 0; i < count; ++i) {
                    if (!empty) sum += mix.mono(data + i * format->nBlockAlign);
                    if (++accumulated == step) {
                        analyzer.push(sum / step);
                        sum = 0;
                        accumulated = 0;
                    }
                }
                check(reader->ReleaseBuffer(count), "Release playback audio");
            }
            if (analyzer.ready()) {
                AudioSettings options;
                {
                    std::lock_guard lock(mutex);
                    options = settings;
                }
                auto frame = analyzer.analyze(options);
                frame.packet_time = latest_time;
                silent = frame.silent;
                publish(std::move(frame));
            }
        }
    }
};

AudioCapture::AudioCapture() : impl_(std::make_unique<Impl>()) {}
AudioCapture::~AudioCapture() = default;
void* AudioCapture::activity_event() const noexcept { return impl_->activity.handle; }

void AudioCapture::configure(unsigned bands, unsigned sensitivity, unsigned smoothing) {
    std::lock_guard lock(impl_->mutex);
    impl_->settings = {bands, sensitivity, smoothing};
}

AudioFrame AudioCapture::snapshot() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->latest;
}

} // namespace turbo
