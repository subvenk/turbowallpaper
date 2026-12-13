#include "depth_installer.hpp"
#include <iostream>

// Explicit opt-in network smoke test. Never use a real profile.
int wmain(int argc, wchar_t** argv) {
    namespace fs = std::filesystem;
    if (argc != 2 || !fs::create_directory(argv[1])) return 2;
    const fs::path root(argv[1]);
    turbo::DepthInstaller setup;
    setup.start(root);
    setup.cancel();
    while (setup.running()) Sleep(50);
    if (!fs::is_empty(root) || !setup.error().empty()) return 3;
    setup.start(root);
    while (setup.running()) Sleep(200);
    if (!setup.error().empty()) std::wcerr << setup.error() << L'\n';
    if (!setup.ready(root) || setup.progress() != 100) return 4;
    setup.start(root);
    return setup.running() ? 5 : 0;
}
