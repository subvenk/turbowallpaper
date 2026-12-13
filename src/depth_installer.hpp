#pragma once
#include "native.hpp"
#include <atomic>
#include <thread>

namespace turbo {
class DepthInstaller {
public:
    static bool ready(const std::filesystem::path& root);
    void start(const std::filesystem::path& root);
    void uninstall(const std::filesystem::path& root);
    void cancel() { worker_.request_stop(); }
    bool running() const { return running_; }
    int progress() const { return progress_; }
    std::wstring error() const { return running_ ? L"" : error_; }
private:
    void launch(const std::filesystem::path& root, bool removing);
    std::atomic<bool> running_{};
    std::atomic<int> progress_{};
    std::wstring error_;
    std::jthread worker_;
};
}
