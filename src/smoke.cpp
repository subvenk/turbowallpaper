#include "native.hpp"
#include "video.hpp"

#include <mfapi.h>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        std::wcerr << L"Usage: turbo-smoke <MP4 clip>\n";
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
        turbo::Video video(std::filesystem::absolute(argv[1]), displays.front(), turbo::Fit::fill);
        const auto start = GetTickCount64();
        bool ready{};
        bool looped{};
        double previous{};
        while (GetTickCount64() - start < 25000) {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (!ready && video.prepare()) {
                ready = true;
                video.play();
                std::cout << "Wallpaper attached and playback started." << std::endl;
            }
            if (!ready && GetTickCount64() - start > 8000) throw std::runtime_error("Timed out opening the clip.");
            if (ready) {
                const double position = video.position();
                if (position + 0.25 < previous) looped = true;
                previous = position;
            }
            video.check_error();
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        const auto counts = video.frames();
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
