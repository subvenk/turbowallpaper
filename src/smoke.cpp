#include "native.hpp"
#include "video.hpp"
#include "prism_grade.hpp"
#include "prism_particles.hpp"

#include <mfapi.h>
#include <cmath>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    const bool soak = argc == 4 && std::wstring_view(argv[1]) == L"--soak";
    const bool gpu = soak || (argc >= 3 && std::wstring_view(argv[1]) == L"--gpu");
    if ((!gpu && argc != 2) || (gpu && argc > 4)) {
        std::wcerr << L"Usage: turbo-smoke <clip> or turbo-smoke --gpu <media> [depth.png] or "
                      L"turbo-smoke --soak <photo> <depth.png>\n";
        return 2;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const HRESULT media = SUCCEEDED(com) ? MFStartup(MF_VERSION) : com;
    int result{};
    try {
        turbo::check(media, "Initialize playback");
        const auto displays = turbo::displays();
        if (displays.empty()) throw std::runtime_error("No active display.");
        turbo::Video video(std::filesystem::absolute(argv[gpu ? 2 : 1]), displays.front(), turbo::Fit::fill, gpu);
        if (gpu) {
            turbo::GradeSettings grade;
            grade.contrast = .1f;
            grade.bloom = true;
            video.grade(grade, {});
            if (argc == 4) video.depth_map(std::filesystem::absolute(argv[3]));
        }
        const auto start = GetTickCount64();
        const ULONGLONG duration = soak ? 3600000 : gpu ? 4000 : 25000;
        auto report = start + 10000;
        bool ready{};
        bool looped{};
        double previous{};
        while (GetTickCount64() - start < duration) {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (!ready && video.prepare()) {
                ready = true;
                if (!gpu) video.play();
                std::cout << (gpu ? "Hidden GPU surface ready." : "Wallpaper attached and playback started.") << std::endl;
            }
            if (!ready && GetTickCount64() - start > 8000) throw std::runtime_error("Timed out opening the clip.");
            if (ready) {
                if (gpu) {
                    const auto elapsed = (GetTickCount64() - start) / 1000.;
                    const auto phase = static_cast<float>(elapsed * .13962634);
                    video.render(.013f * std::sin(phase), .006f * std::cos(phase), .20f);
                    if (soak) {
                        turbo::ParticleSettings particles;
                        particles.style = turbo::ParticleStyle::petals;
                        video.particles(particles, elapsed, 0.0f, .10f);
                    }
                }
                const double position = video.position();
                if (position + 0.25 < previous) looped = true;
                previous = position;
            }
            video.check_error();
            if (soak && GetTickCount64() >= report) {
                std::cout << "Seconds " << (report-start)/1000 << " Frames "
                          << video.frames().rendered.value_or(0) << std::endl;
                report += 10000;
            }
            MsgWaitForMultipleObjectsEx(0, nullptr, soak ? 33 : gpu ? 15 : 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        const auto counts = video.frames();
        if (gpu && (!ready || !counts.rendered || *counts.rendered < 3))
            throw std::runtime_error("GPU frames were not presented.");
        if (counts.rendered) std::cout << "Frames rendered: " << *counts.rendered << '\n';
        if (counts.dropped) std::cout << "Frames dropped: " << *counts.dropped << '\n';
        std::cout << "Passed loop boundary: " << (looped ? "yes" : "no") << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (SUCCEEDED(media)) MFShutdown();
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
