#pragma once
#include "native.hpp"
#include <atomic>
#include <optional>
#include <thread>

namespace turbo {
struct DepthStorage {
    std::optional<uintmax_t> engine, cache;
    size_t maps{};
    bool clear_failed{};
};
DepthStorage depth_storage(const std::filesystem::path& root, bool clear_cache = false);
std::wstring depth_size(std::optional<uintmax_t> bytes);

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
