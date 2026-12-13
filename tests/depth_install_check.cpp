#include "depth_installer.hpp"
#include <iostream>
#include <fstream>

// No arguments runs the offline uninstall test. A new folder opts into the download test.
int wmain(int argc, wchar_t** argv) {
    namespace fs = std::filesystem;
    const bool copy = argc == 3 && std::wstring_view(argv[1]) == L"--copy";
    if (argc > 2 && !copy) return 2;
    const auto root = argc == 2 ? fs::path(argv[1]) :
        fs::temp_directory_path() / (L"turbo-depth-test-" + std::to_wstring(GetCurrentProcessId()));
    if (!fs::create_directory(root)) return 2;
    const auto engine = root / "depth-engine";
    turbo::DepthInstaller setup;
    if (argc == 1 || copy) {
        if (copy) fs::copy(argv[2], engine, fs::copy_options::recursive | fs::copy_options::skip_symlinks);
        else {
            fs::create_directories(engine / ".venv/Scripts");
            for (auto name : {".venv/Scripts/python.exe", "Prism-Depth.py", "depth-anything-v2-small.onnx",
                              "model.onnx_data"}) std::ofstream(engine / name) << "test";
        }
        std::ofstream(engine / "personal.jpg") << "test";
        fs::create_directory(root / "depth-cache");
        std::ofstream(root / "depth-cache/map.png") << "map";
        const auto cache = root / "depth-cache";
        std::ofstream(cache / "123.png") << "generated";
        std::ofstream(cache / "18446744073709551615.png") << "second";
        std::ofstream(cache / "123-5.pending.png") << "pending";
        fs::create_directory(cache / "456.png");
        std::ofstream(cache / "456.png/7.png") << "nested";
        const auto before = turbo::depth_storage(root);
        if (!before.engine || !*before.engine || before.cache != 15 || before.maps != 2) return 9;
        const auto after = turbo::depth_storage(root, true);
        if (after.clear_failed || after.cache != 0 || after.maps || after.engine != before.engine ||
            !setup.ready(root) || fs::exists(cache / "123.png") || fs::exists(cache / "18446744073709551615.png") ||
            !fs::exists(cache / "123-5.pending.png") || !fs::exists(cache / "456.png/7.png") ||
            !fs::exists(cache / "map.png")) return 10;
        std::ofstream(cache / "123.png") << "map";
        setup.uninstall(root);
        while (setup.running()) Sleep(10);
        if (setup.error().empty() || !fs::exists(engine / "personal.jpg") || !setup.ready(root)) return 6;
        fs::rename(engine / "personal.jpg", root / "personal.jpg");
        setup.uninstall(root);
        while (setup.running()) Sleep(10);
        if (!setup.error().empty() || fs::exists(engine) || !fs::exists(root / "personal.jpg") ||
            !fs::exists(root / "depth-cache/map.png")) return 7;
        const auto removed = turbo::depth_storage(root);
        if (removed.engine != 0 || removed.cache != 3 || turbo::depth_storage(root, true).cache != 0) return 11;
        fs::remove_all(root);
        return 0;
    }
    setup.start(root);
    setup.cancel();
    while (setup.running()) Sleep(50);
    if (!fs::is_empty(root) || !setup.error().empty()) return 3;
    setup.start(root);
    while (setup.running()) Sleep(200);
    if (!setup.error().empty()) std::wcerr << setup.error() << L'\n';
    if (!setup.ready(root) || setup.progress() != 100) return 4;
    setup.start(root);
    if (setup.running()) return 5;
    setup.uninstall(root);
    while (setup.running()) Sleep(50);
    return setup.error().empty() && fs::is_empty(root) ? 0 : 8;
}
