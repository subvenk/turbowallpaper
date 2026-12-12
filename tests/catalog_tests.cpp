#include "catalog.hpp"
#include <windows.h>
#include <iostream>

using namespace turbo;
void require(bool ok) { if (!ok) throw std::runtime_error("Catalog check failed"); }
int main() {
    const auto dir = std::filesystem::temp_directory_path() / (L"TurboCatalog-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    try {
        Request r;
        {
            Catalog db(dir);
            auto item = db.upsert(dir / L"\u96e8 [cat].mp4", true);
            require(item.id == db.upsert(dir / L"\u96e8 [CAT].MP4", false).id);
            r.id = item.id;
            r.command = Command::library_favorite;
            r.enabled = true;
            db.edit(r);
            item.palette = {1,2,3,4,5};
            db.analyzed(item, L"stamp");
            db.preference(L"test", L"saved");
            for (int i=0; i<270; ++i) db.upsert(dir / (std::to_wstring(i) + L".mp4"), false);
        }
        {
            Catalog db(dir);
            require(db.preference(L"test") == L"saved");
            Response page;
            r.enabled = false;
            db.list(r,page);
            require(page.total == 271 && page.items.size() == 32 && page.items.front().id == r.id);
            r.offset = 260;
            page = {};
            db.list(r,page);
            require(page.items.size() == 11);
            r.offset = 0;
            r.enabled = true;
            r.query = L"caT";
            page = {};
            db.list(r,page);
            require(page.total == 1 && page.items.front().palette[4] == 5);
            require(db.fresh(page.items.front(), L"stamp") && !db.fresh(page.items.front(), L"changed"));
            r.command = Command::library_locate;
            r.clip = dir / L"replacement.mp4";
            db.edit(r);
            require(db.lookup(r.clip).favorite && !db.fresh(db.find(r.id), L"stamp"));
            r.command = Command::library_remove;
            db.edit(r);
            require(!db.lookup(r.clip).id);
        }
        std::filesystem::remove(dir / L"library.sqlite3");
        std::filesystem::remove(dir);
    } catch (const std::exception& e) { std::cerr << e.what(); return 1; }
}
