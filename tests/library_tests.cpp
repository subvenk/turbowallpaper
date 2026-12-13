#include "library.hpp"
#include "native.hpp"
#include "resonance.hpp"
#include "prism_settings.hpp"
#include "photo.hpp"
#include <mfapi.h>
#include <chrono>
#include <fstream>
#include <iostream>

using namespace turbo;
namespace fs = std::filesystem;
namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

Response wait_for_worker(Library& library, const fs::path& selected) {
    for (int retry = 0; retry < 500; ++retry) {
        Response snapshot;
        library.status(snapshot, selected);
        if (!snapshot.importing) {
            require(snapshot.library_error.empty(), "Worker failed.");
            return snapshot;
        }
        Sleep(20);
    }
    throw std::runtime_error("Library worker timed out.");
}

void check_library(const fs::path& dir) {
    const auto folder = dir / L"Folder";
    const auto nested = folder / L"More";
    fs::create_directories(nested);
    const auto first = folder / L"\u6d77 [1].mp4";
    const auto second = nested / L"test.MP4";
    std::ofstream(first) << "Invalid MP4";
    std::ofstream(second) << "Corrupt file";
    std::ofstream(folder / L"readme.txt") << "Unrelated file";

    Request query;
    query.command = Command::library_list;
    uint64_t id{};
    {
        Library library(dir, first);
        auto state = wait_for_worker(library, first);
        require(state.current.id && !state.current.error.empty(), "Migration or invalid clip detection failed.");
        id = state.current.id;
        Request add;
        add.command = Command::library_add;
        add.clip = folder;
        Response result;
        library.execute(add, result, first);
        wait_for_worker(library, first);
        Response page;
        library.execute(query, page, first);
        require(page.total == 2 && page.items.front().id == id, "Recursive import or order incorrect.");
        library.applied(second);
        auto active = wait_for_worker(library, second);
        require(active.current.id != id && active.current.clip == second, "Stale selection.");
        fs::remove(second);
        Response missing;
        library.execute(query, missing, first);
        require(missing.items.front().error.starts_with(L"Missing"), "Missing video not reported.");

        Resonance fx;
        fx.select(library.db(), state.current);
        Request edit;
        edit.command = Command::visualizer;
        edit.option = L"save";
        fx.command(library.db(), edit);
        edit.option = L"style";
        edit.value = L"waveform";
        fx.command(library.db(), edit);
        fx.select(library.db(), active.current);
        Response other;
        fx.status(other);
        require(!other.overridden && other.visual.style == L"spectrum", "Override leaked into global scope.");
    }
    {
        Catalog readonly(dir, true);
        require(readonly.lookup(first).id == id, "Read-only offline lookup failed.");
        bool denied = false;
        try { readonly.preference(L"sample", L"do not write"); }
        catch (const std::exception&) { denied = true; }
        require(denied, "Offline status must not be able to modify settings.");
        Library library(dir, first);
        const auto item = wait_for_worker(library, first).current;
        require(item.id == id, "Migration must be idempotent.");
        Resonance fx;
        fx.select(library.db(), item);
        Response restored;
        fx.status(restored);
        require(restored.overridden && restored.visual.style == L"waveform", "Override was lost.");
        Request edit;
        edit.command = Command::visualizer;
        edit.option = L"global";
        fx.command(library.db(), edit);
        fx.status(restored);
        require(!restored.overridden && restored.visual.style == L"spectrum", "Global restore failed.");
        Request remove;
        remove.command = Command::library_remove;
        remove.id = id;
        library.execute(remove, restored, first);
        require(fs::exists(first) && !restored.current.id, "Removing a record must preserve the clip.");
    }
    Library reopened(dir, first);
    require(!wait_for_worker(reopened, first).current.id, "Restart should not undo explicit removal.");
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize COM");
        check(MFStartup(MF_VERSION), "Start Media Foundation");
        struct Shutdown { ~Shutdown() { MFShutdown(); CoUninitialize(); } } shutdown;
        const auto dir = fs::temp_directory_path() / (L"TurboWallpaper-library-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        require(fs::create_directory(dir), "Cannot create isolated test directory.");
        struct Cleanup {
            fs::path dir;
            ~Cleanup() { std::error_code ignored; fs::remove_all(dir, ignored); }
        } cleanup{dir};
        check_library(dir);
        require(argc == 2, "Missing app executable.");
        auto module = LoadLibraryExW(argv[1], nullptr, LOAD_LIBRARY_AS_DATAFILE);
        require(module != nullptr, "Cannot open packaged scenes.");
        Library scenes(dir / L"builtins", {});
        scenes.install_scenes(module);
        wait_for_worker(scenes, {});
        Request list;
        list.command = Command::library_list;
        list.sort = L"built-in";
        list.limit = 16;
        Response page;
        scenes.execute(list, page, {});
        require(page.items.size() == 14, "Expected eight videos and six photos.");
        unsigned photos{};
        for (const auto& item : page.items) {
            if (is_photo(item.clip)) {
                const auto settings = parse_prism(scenes.db().preference(L"prism:" + std::to_wstring(item.id)));
                require(item.error.empty() && item.width == 2560 && item.height == 1440 &&
                        item.codec == L"JPEG" && !item.fps && is_regular_file(item.thumbnail),
                        "Expected a library-ready 1440p photo.");
                require(settings.depth && settings.enabled && is_regular_file(settings.depth_map),
                        "Expected authored depth settings for the bundled scene.");
                const auto depth = decode_photo(settings.depth_map, 256);
                require(depth.source_width == 2560 && depth.source_height == 1440, "Depth map dimensions differ.");
                ++photos;
                continue;
            }
            require(fs::file_size(item.clip) > 100000, "Empty scene.");
            require(item.error.empty() && item.width == 2560 && item.height == 1440 &&
                    item.codec == L"H.264" && item.fps == 30 && item.duration == 16 &&
                    fs::is_regular_file(item.thumbnail), "Expected a playable 1440p30 scene.");
        }
        require(photos == 6, "Expected six photos.");
        Request remove;
        remove.command = Command::library_remove;
        remove.id = page.items.front().id;
        scenes.execute(remove, page, {});
        scenes.install_scenes(module);
        Response after;
        scenes.execute(list, after, {});
        require(after.total == 13, "Installing again restored a removed scene.");
        FreeLibrary(module);
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what(); return 1; }
}
