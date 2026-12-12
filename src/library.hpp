#pragma once
#include "catalog.hpp"
#include <condition_variable>
#include <deque>
#include <thread>
#include <atomic>

namespace turbo {

class Library {
public:
    explicit Library(const std::filesystem::path& dir, const std::filesystem::path& previous);
    ~Library();
    void install_scenes(HMODULE module) noexcept;
    void applied(const std::filesystem::path& clip) noexcept;
    void status(Response& response, const std::filesystem::path& clip) noexcept;
    void execute(const Request& request, Response& response, const std::filesystem::path& active);
    Catalog& db() { return catalog_; }
private:
    using Path = std::filesystem::path;
    struct Work { Path path; bool force{}, existing{}; };
    void queue(Work work);
    void loop();
    void process(const Work& work, std::stop_token stop);
    void report(std::wstring message);
    Catalog catalog_;
    // Only the controller thread reads and refreshes this snapshot.
    LibraryItem current_;
    Path selection_;
    uint64_t cached_revision_{};
    Path cache_;
    std::atomic_uint64_t revision_{1};
    std::atomic_uint processed_{};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Work> queue_;
    std::stop_source cancellation_;
    bool active_{}, closing_{};
    std::wstring error_;
    std::thread worker_;
};

} // namespace turbo
