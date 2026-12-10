#pragma once

#include "control.hpp"

#include <functional>
#include <memory>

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

class PipeServer {
public:
    using Dispatch = std::function<Response(const Request&, HANDLE stopping)>;
    explicit PipeServer(Dispatch dispatch);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace turbo
