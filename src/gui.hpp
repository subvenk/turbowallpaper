#pragma once

#include "control.hpp"

#include <functional>
#include <memory>

namespace turbo {

struct AudioFrame;

class Gui {
public:
    Gui(HINSTANCE instance, std::function<Response(const Request&)> execute,
        std::function<void(HomePreview)> mirror = {});
    ~Gui();
    Gui(const Gui&) = delete;
    Gui& operator=(const Gui&) = delete;

    void show();
    std::wstring depth_action(const Request& request);
    bool depth_busy() const;
    void preview(const AudioFrame& frame, float alpha, const Palette& colors) noexcept;
    void refresh(const Response& response);
    void restore_tray();
    bool handle_message(MSG& message);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
