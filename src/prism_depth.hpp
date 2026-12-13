#pragma once

#include "native.hpp"
#include <optional>

namespace turbo {

class DepthJob {
public:
    DepthJob() = default;
    ~DepthJob() { cancel(); }
    DepthJob(const DepthJob&) = delete;
    DepthJob& operator=(const DepthJob&) = delete;
    bool running() const noexcept { return process_ != nullptr; }
    const std::filesystem::path& source() const noexcept { return source_; }
    // Returns a cached map, or starts the worker.
    std::filesystem::path begin(const std::filesystem::path& root, const std::filesystem::path& photo);
    // An empty result means the worker is still waiting.
    std::filesystem::path poll();
    void cancel() noexcept;

private:
    HANDLE process_{};
    HANDLE job_{};
    ULONGLONG deadline_{};
    std::filesystem::path source_, output_, final_;
};

}
