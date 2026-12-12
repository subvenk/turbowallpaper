#include "catalog.hpp"
#include "native.hpp"
#include <winsqlite/winsqlite3.h>
#include <sstream>

namespace turbo {
namespace {
using Path = std::filesystem::path;

std::wstring fold(std::wstring_view value) {
    if (value.empty()) return {};
    const int n = static_cast<int>(value.size());
    std::wstring out(n, 0);
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, value.data(), n,
                       out.data(), n, nullptr, nullptr, 0)) return std::wstring(value);
    return out;
}

struct Query {
    sqlite3_stmt* stmt{};
    sqlite3* db;
    Query(sqlite3* handle, const char* sql) : db(handle) {
        check_code(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr));
    }
    ~Query() { sqlite3_finalize(stmt); }
    void check_code(int code) const {
        if (code != SQLITE_OK) throw std::runtime_error(std::string("Wallpaper library: ") + sqlite3_errmsg(db));
    }
    void bind(int col, std::wstring_view value) {
        check_code(sqlite3_bind_text16(stmt, col, value.empty() ? L"" : value.data(),
                   static_cast<int>(value.size() * sizeof(wchar_t)), SQLITE_TRANSIENT));
    }
    void bind(int col, uint64_t value) { check_code(sqlite3_bind_int64(stmt, col, value)); }
    bool step() {
        const int result = sqlite3_step(stmt);
        if (result == SQLITE_ROW) return true;
        if (result != SQLITE_DONE) check_code(result);
        return false;
    }
    std::wstring text(int col) const {
        auto value = static_cast<const wchar_t*>(sqlite3_column_text16(stmt, col));
        return value ? value : L"";
    }
    LibraryItem read() const {
        LibraryItem item;
        item.id = sqlite3_column_int64(stmt, 0);
        item.clip = text(1);
        item.favorite = sqlite3_column_int(stmt, 2) != 0;
        item.width = sqlite3_column_int(stmt, 3);
        item.height = sqlite3_column_int(stmt, 4);
        item.fps = sqlite3_column_double(stmt, 5);
        item.duration = sqlite3_column_double(stmt, 6);
        item.codec = text(7);
        item.error = text(8);
        item.thumbnail = text(9);
        std::wistringstream colors(text(10));
        for (auto& color : item.palette) colors >> color;
        return item;
    }
};
constexpr char columns[] = "SELECT id,path,favorite,width,height,fps,duration,codec,error,thumb,palette FROM clips ";
}

Catalog::Catalog(const Path& directory, bool read_only) {
    scenes_prefix_ = fold((directory / L"Wallpapers" / L"").lexically_normal().native());
    if (!read_only) std::filesystem::create_directories(directory);
    try {
        const auto file = directory / L"library.sqlite3";
        const auto result = read_only
            ? sqlite3_open_v2(utf8(file.native()).c_str(), &db_, SQLITE_OPEN_READONLY, nullptr)
            : sqlite3_open16(file.c_str(), &db_);
        if (result != SQLITE_OK)
            throw std::runtime_error("Cannot open the wallpaper library.");
        sqlite3_busy_timeout(db_, 300);
        Query version(db_, "PRAGMA user_version");
        if (!version.step() || sqlite3_column_int(version.stmt, 0) > 1)
            throw std::runtime_error("The library requires a newer TurboWallpaper.");
        if (read_only) return;
        if (sqlite3_exec(db_, R"(
            BEGIN;
            CREATE TABLE IF NOT EXISTS clips(
                id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT NOT NULL, normalized TEXT UNIQUE NOT NULL,
                name TEXT NOT NULL, favorite INTEGER DEFAULT 0, recent INTEGER DEFAULT 0,
                width INTEGER, height INTEGER, fps REAL, duration REAL, codec TEXT, error TEXT,
                thumb TEXT, palette TEXT, stamp TEXT);
            CREATE INDEX IF NOT EXISTS recently_used ON clips(recent DESC, id DESC);
            CREATE TABLE IF NOT EXISTS preferences(key TEXT PRIMARY KEY,value TEXT NOT NULL);
            PRAGMA user_version=1;
            COMMIT;)", nullptr, nullptr, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db_));
    } catch (...) {
        sqlite3_close(db_);
        throw;
    }
}
Catalog::~Catalog() { sqlite3_close(db_); }

LibraryItem Catalog::lookup(const Path& path) {
    std::lock_guard guard(mutex_);
    Query q(db_, (std::string(columns) + "WHERE normalized=?").c_str());
    q.bind(1, fold(path.lexically_normal().native()));
    return q.step() ? q.read() : LibraryItem{};
}

LibraryItem Catalog::find(uint64_t id) {
    std::lock_guard guard(mutex_);
    Query q(db_, (std::string(columns) + "WHERE id=?").c_str());
    q.bind(1, id);
    if (!q.step()) throw std::runtime_error("Wallpaper ID not found.");
    return q.read();
}

LibraryItem Catalog::upsert(const Path& path, bool applied) {
    std::lock_guard guard(mutex_);
    auto normalized = path.lexically_normal();
    Query insert(db_, "INSERT OR IGNORE INTO clips(path,normalized,name) VALUES(?,?,?)");
    insert.bind(1, normalized.native());
    insert.bind(2, fold(normalized.native()));
    insert.bind(3, fold(normalized.filename().native()));
    insert.step();
    if (applied) {
        Query touch(db_, "UPDATE clips SET recent=(SELECT COALESCE(MAX(recent),0)+1 FROM clips) WHERE normalized=?");
        touch.bind(1, fold(normalized.native()));
        touch.step();
    }
    return lookup(normalized);
}

void Catalog::edit(const Request& r) {
    std::lock_guard guard(mutex_);
    find(r.id);
    if (r.command == Command::library_locate) {
        Query q(db_, "UPDATE clips SET path=?,normalized=?,name=?,stamp=NULL,error=NULL,thumb=NULL,palette=NULL WHERE id=?");
        const auto path = r.clip.lexically_normal();
        q.bind(1, path.native());
        q.bind(2, fold(path.native()));
        q.bind(3, fold(path.filename().native()));
        q.bind(4, r.id);
        q.step();
    } else if (r.command == Command::library_favorite) {
        Query q(db_, "UPDATE clips SET favorite=? WHERE id=?");
        q.bind(1, r.enabled);
        q.bind(2, r.id);
        q.step();
    } else if (r.command == Command::library_remove) {
        Query q(db_, "DELETE FROM clips WHERE id=?");
        q.bind(1, r.id);
        q.step();
    }
}

void Catalog::list(const Request& r, Response& response) {
    std::lock_guard guard(mutex_);
    const auto filter = fold(r.query);
    std::string where = "WHERE (?=0 OR favorite=1) AND instr(name,?)>0 ";
    if (r.sort == L"applied") where += "AND recent>0 ";
    const bool scenes = r.sort == L"built-in";
    if (scenes) where += "AND instr(normalized,?)=1 ";
    Query count(db_, ("SELECT COUNT(*) FROM clips " + where).c_str());
    count.bind(1, r.enabled);
    count.bind(2, filter);
    if (scenes) count.bind(3, scenes_prefix_);
    count.step();
    response.total = sqlite3_column_int(count.stmt, 0);
    std::string order = r.sort == L"name" ? "name,id" : r.sort == L"added" ? "id DESC" : "recent DESC,id DESC";
    Query page(db_, (columns + where + "ORDER BY " + order + " LIMIT ? OFFSET ?").c_str());
    page.bind(1, r.enabled);
    page.bind(2, filter);
    if (scenes) page.bind(3, scenes_prefix_);
    page.bind(scenes ? 4 : 3, std::min(r.limit, 256u));
    page.bind(scenes ? 5 : 4, r.offset);
    while (page.step()) response.items.push_back(page.read());
}

bool Catalog::fresh(const LibraryItem& item, std::wstring_view stamp) {
    std::lock_guard guard(mutex_);
    Query q(db_, "SELECT 1 FROM clips WHERE id=? AND stamp=?");
    q.bind(1, item.id);
    q.bind(2, stamp);
    return q.step();
}

void Catalog::analyzed(const LibraryItem& item, std::wstring_view stamp) {
    std::lock_guard guard(mutex_);
    Query q(db_, "UPDATE clips SET width=?,height=?,fps=?,duration=?,codec=?,error=?,thumb=?,palette=?,stamp=? WHERE id=? AND path=?");
    q.bind(1, item.width);
    q.bind(2, item.height);
    q.check_code(sqlite3_bind_double(q.stmt, 3, item.fps));
    q.check_code(sqlite3_bind_double(q.stmt, 4, item.duration));
    q.bind(5, item.codec);
    q.bind(6, item.error);
    q.bind(7, item.thumbnail.native());
    std::wostringstream colors;
    for (auto color : item.palette) colors << color << ' ';
    q.bind(8, colors.str());
    q.bind(9, stamp);
    q.bind(10, item.id);
    q.bind(11, item.clip.native());
    q.step();
}

std::wstring Catalog::preference(std::wstring_view key) {
    std::lock_guard guard(mutex_);
    Query q(db_, "SELECT value FROM preferences WHERE key=?");
    q.bind(1, key);
    return q.step() ? q.text(0) : L"";
}

void Catalog::preference(std::wstring_view key, std::wstring_view value) {
    std::lock_guard guard(mutex_);
    Query q(db_, "INSERT OR REPLACE INTO preferences(key,value) VALUES(?,?)");
    q.bind(1, key);
    q.bind(2, value);
    q.step();
}
} // namespace turbo
