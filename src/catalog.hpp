#pragma once
#include "control.hpp"
#include <mutex>

struct sqlite3;

namespace turbo {

// One user database. Never hold its lock while probing or decoding a clip.
class Catalog {
public:
    explicit Catalog(const std::filesystem::path& directory, bool read_only = false);
    ~Catalog();
    LibraryItem upsert(const std::filesystem::path& path, bool applied);
    LibraryItem find(uint64_t id);
    LibraryItem lookup(const std::filesystem::path& path);
    void list(const Request& request, Response& response);
    void edit(const Request& request);
    bool fresh(const LibraryItem& item, std::wstring_view stamp);
    void analyzed(const LibraryItem& item, std::wstring_view stamp);
    std::wstring preference(std::wstring_view key);
    void preference(std::wstring_view key, std::wstring_view value);
private:
    std::wstring scenes_prefix_;
    std::recursive_mutex mutex_;
    sqlite3* db_{};
};

} // namespace turbo
