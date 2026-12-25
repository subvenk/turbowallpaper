#pragma once

#include <windows.h>
#include <string>
#include <vector>

namespace turbo {

struct Display {
    unsigned number{};
    std::wstring id;
    std::wstring name;
    std::wstring device;
    RECT bounds{};
    bool primary{};
    RECT work_area{}; // Local to the controller. Refreshed with bounds on display/settings changes.
};

std::vector<Display> displays();

class DesktopWindow {
public:
    explicit DesktopWindow(const Display& display);
    ~DesktopWindow();
    DesktopWindow(const DesktopWindow&) = delete;
    DesktopWindow& operator=(const DesktopWindow&) = delete;

    [[nodiscard]] HWND hwnd() const { return window_; }
    [[nodiscard]] bool valid() const;
    void resize(const Display& display);
    void show(bool visible);

private:
    HWND parent_{};
    HWND icons_{};
    HWND window_{};
    bool raised_{};
};

} // namespace turbo
