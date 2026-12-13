#include "library.hpp"
#include "analysis.hpp"
#include "native.hpp"
#include "prism_settings.hpp"
#include "photo.hpp"
#include <algorithm>
#include <objbase.h>

namespace turbo {
namespace fs = std::filesystem;
namespace {
std::wstring fingerprint(const fs::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) return {};
    const auto time = fs::last_write_time(path, ec);
    if (ec) return {};
    return L"1:" + std::to_wstring(size) + L":" + std::to_wstring(time.time_since_epoch().count());
}

bool present(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}
void require_local(const fs::path& path) {
    if (!path.is_absolute() || path.native().starts_with(L"\\\\") || GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE)
        throw std::runtime_error("Choose a local file or folder.");
}

void extract_scene(HMODULE module, int id, const fs::path& path) {
    if (fs::is_regular_file(path)) return;
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) throw std::runtime_error("Missing bundled wallpaper.");
    const auto bytes = SizeofResource(module, resource);
    const auto data = LockResource(LoadResource(module, resource));
    if (!data || !bytes) throw std::runtime_error("Cannot read bundled wallpaper.");
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".part";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    check_win(file != INVALID_HANDLE_VALUE, "Create bundled wallpaper");
    DWORD written{};
    const bool ok = WriteFile(file, data, bytes, &written, nullptr) && written == bytes;
    if (!CloseHandle(file) || !ok || !MoveFileW(temp.c_str(), path.c_str())) {
        DeleteFileW(temp.c_str());
        throw std::runtime_error("Cannot install bundled wallpaper.");
    }
}
}

Library::Library(const Path& dir, const Path& previous) : catalog_(dir), cache_(dir / L"thumbnails") {
    if (catalog_.preference(L"initialized").empty()) {
        if (!previous.empty()) catalog_.upsert(previous, true);
        catalog_.preference(L"initialized", L"1");
    }
    if (!previous.empty() && catalog_.lookup(previous).id) queue({previous, false, true});
    worker_ = std::thread([this] { loop(); });
}

Library::~Library() {
    {
        std::lock_guard guard(mutex_);
        closing_ = true;
        cancellation_.request_stop();
    }
    cv_.notify_one();
    worker_.join();
}

void Library::install_scenes(HMODULE module) noexcept {
    // Stable paths survive portable moves and MSIX package version changes.
    // Seed once so removing a card stays effective across updates.
    constexpr const wchar_t* names[] = { L"Afterglow", L"Emerald Sky", L"Blue Hour",
        L"Sakura", L"Solar Eclipse", L"Lunar Peaks", L"Golden Mist", L"Ultraviolet" };
    try {
        constexpr auto key = L"scenes-v1";
        const auto folder = cache_.parent_path() / L"Wallpapers";
        fs::create_directories(folder);
        if (catalog_.preference(key).empty()) {
            for (int i = int(std::size(names)) - 1; i >= 0; --i) {
                const auto path = folder / (std::wstring(names[i]) + L".mp4");
                extract_scene(module, 201 + i, path);
                catalog_.upsert(path, false);
                queue({path, false, true});
            }
            catalog_.preference(key, L"1");
        }
        if (FindResourceW(module, MAKEINTRESOURCEW(221), RT_RCDATA) &&
            catalog_.preference(L"prism-scenes-v1").empty()) {
            constexpr const wchar_t* photos[]{L"Bayside", L"Ronin", L"Event Horizon", L"Silent Summit",
                                               L"Neon District", L"Emberfall"};
            const auto maps = cache_.parent_path() / L"Built-in Depth";
            fs::create_directories(maps);
            for (int i = int(std::size(photos)) - 1; i >= 0; --i) {
                const auto path = folder / (std::wstring(photos[i]) + L".jpg");
                const auto depth = maps / (std::wstring(photos[i]) + L".png");
                extract_scene(module, 221 + i * 2, path);
                extract_scene(module, 222 + i * 2, depth);
                const auto item = catalog_.upsert(path, false);
                const auto options = L"prism:" + std::to_wstring(item.id);
                if (catalog_.preference(options).empty()) {
                    PrismSettings configured;
                    configured.enabled = configured.depth = true;
                    configured.depth_map = depth;
                    catalog_.preference(options, serialize_prism(configured));
                }
                queue({path, false, true});
            }
            catalog_.preference(L"prism-scenes-v1", L"1");
        }
        ++revision_;
    } catch (const std::exception& error) {
        report(wide(error.what()));
    }
}

void Library::report(std::wstring message) {
    std::lock_guard guard(mutex_);
    error_ = std::move(message);
    ++revision_;
}

void Library::queue(Work work) {
    std::lock_guard guard(mutex_);
    if (!active_ && queue_.empty()) {
        processed_ = 0;
        error_.clear();
    }
    for (auto& pending : queue_) {
        if (pending.path == work.path) {
            pending.force |= work.force;
            pending.existing &= work.existing;
            return;
        }
    }
    if (work.existing) queue_.push_front(std::move(work));
    else queue_.push_back(std::move(work));
    cv_.notify_one();
}

void Library::applied(const Path& path) noexcept {
    try {
        catalog_.upsert(path, true);
        ++revision_;
        queue({path, false, true});
    } catch (const std::exception& e) { report(wide(e.what())); }
}

void Library::status(Response& response, const Path& clip) noexcept {
    try {
        {
            std::lock_guard guard(mutex_);
            response.revision = revision_;
            response.processed = processed_;
            response.importing = active_ || !queue_.empty();
            response.library_error = error_;
        }
        if (response.revision != cached_revision_ || selection_ != clip) {
            current_ = clip.empty() ? LibraryItem{} : catalog_.lookup(clip);
            selection_ = clip;
            cached_revision_ = response.revision;
        }
        response.current = current_;
    } catch (const std::exception& e) { response.library_error = wide(e.what()); }
}

void Library::execute(const Request& request, Response& response, const Path& active) {
    switch (request.command) {
    case Command::library_add: {
        require_local(request.clip);
        if (!fs::is_directory(request.clip) && (!supported_wallpaper(request.clip) || !present(request.clip)))
            throw std::runtime_error("Choose an existing local MP4, PNG, JPEG, BMP, TIFF or folder.");
        queue({request.clip});
        break;
    }
    case Command::library_list:
        catalog_.list(request, response);
        for (auto& item : response.items) {
            const auto stamp = fingerprint(item.clip);
            if (stamp.empty()) item.error = L"Missing or unavailable file";
            else if (!catalog_.fresh(item, stamp) || (item.error.empty() && !present(item.thumbnail)))
                queue({item.clip, false, true});
        }
        break;
    case Command::library_cancel: {
        std::lock_guard guard(mutex_);
        queue_.clear();
        cancellation_.request_stop();
        cancellation_ = {};
        ++revision_;
        break;
    }
    case Command::library_locate:
        require_local(request.clip);
        if (!present(request.clip) || !supported_wallpaper(request.clip))
            throw std::runtime_error("Select an existing MP4, PNG, JPEG, BMP or TIFF.");
        catalog_.edit(request);
        queue({request.clip, true, true});
        ++revision_;
        break;
    case Command::library_remove:
    case Command::library_favorite:
        catalog_.edit(request);
        ++revision_;
        break;
    case Command::palette_refresh:
        if (active.empty()) throw std::runtime_error("Select a wallpaper first.");
        catalog_.upsert(active, false);
        queue({active, true, true});
        break;
    default: break;
    }
    status(response, active);
}

void Library::process(const Work& work, std::stop_token stop) {
    auto item = work.existing ? catalog_.lookup(work.path) : catalog_.upsert(work.path, false);
    if (!item.id || stop.stop_requested()) return;
    const auto stamp = fingerprint(item.clip);
    if (!work.force && catalog_.fresh(item, stamp) && present(item.thumbnail)) return;
    // Do not reuse stale colors or dimensions if the file was replaced.
    const auto id = item.id;
    const auto clip = item.clip;
    item = {};
    item.id = id;
    item.clip = clip;
    try {
        if (stamp.empty()) throw std::runtime_error("Missing or unavailable file");
        analyze(item, cache_, stop);
    } catch (const std::exception& e) {
        item.error = wide(e.what());
    }
    if (!stop.stop_requested()) {
        catalog_.analyzed(item, stamp);
        ++revision_;
    }
}

void Library::loop() {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        Work work;
        std::stop_token token;
        {
            std::unique_lock lock(mutex_);
            active_ = false;
            cv_.wait(lock, [&] { return closing_ || !queue_.empty(); });
            if (closing_) break;
            active_ = true;
            work = std::move(queue_.front());
            queue_.pop_front();
            token = cancellation_.get_token();
        }
        try {
            check(com, "Initialize media analysis");
            if (!work.existing && fs::is_directory(work.path)) {
                for (const auto& entry : fs::recursive_directory_iterator(work.path, fs::directory_options::skip_permission_denied)) {
                    if (token.stop_requested()) break;
                    std::error_code ec;
                    if (supported_wallpaper(entry.path()) && entry.is_regular_file(ec)) {
                        process({entry.path()}, token);
                        ++processed_;
                    }
                }
            } else {
                process(work, token);
                ++processed_;
            }
        } catch (const std::exception& e) { report(wide(e.what())); }
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

} // namespace turbo
