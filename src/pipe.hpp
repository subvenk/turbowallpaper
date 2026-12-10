#pragma once

#include "control.hpp"

#include <functional>
#include <memory>
#include <string_view>

namespace turbo {

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() { if (*this) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    [[nodiscard]] HANDLE get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE value_;
};

std::unique_ptr<Handle> claim_controller();

inline constexpr std::wstring_view controller_pipe_name = L"TurboWallpaper";

class PipeServer {
public:
    // Requests can be dispatched concurrently. The caller owns state synchronization.
    using Dispatch = std::function<Response(const Request&, HANDLE stopping)>;
    explicit PipeServer(Dispatch dispatch, std::wstring_view name = controller_pipe_name);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

Response send_request(const Request& request, bool start_if_missing, std::wstring_view pipe_name);

} // namespace turbo
