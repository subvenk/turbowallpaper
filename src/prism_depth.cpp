#include "prism_depth.hpp"
#include "analysis.hpp"
#include "photo.hpp"
#include <sstream>

namespace turbo {
namespace fs = std::filesystem;
namespace {

std::wstring fingerprint(const fs::path& photo, const fs::path& model) {
    std::wostringstream identity;
    identity << "prism-depth-1";
    const auto weights = model.parent_path() / L"model.onnx_data";
    for (const auto& file : {photo, model, weights}) {
        if (!fs::is_regular_file(file)) continue;
        identity << file.lexically_normal().native() << L'\0' << fs::file_size(file) << L'\0'
                 << fs::last_write_time(file).time_since_epoch().count() << L'\0';
    }
    uint64_t hash = 14695981039346656037ull;
    for (auto code : identity.str()) {
        hash ^= static_cast<uint16_t>(code);
        hash *= 1099511628211ull;
    }
    return std::to_wstring(hash);
}

std::wstring quote(const fs::path& path) {
    return L"\"" + path.native() + L"\"";
}
}

fs::path DepthJob::begin(const fs::path& root, const fs::path& photo) {
    if (running()) throw std::runtime_error("Cancel the current depth job first.");
    if (!is_photo(photo)) throw std::runtime_error("Choose a photo first.");
    const auto engine = root / L"depth-engine";
    const auto python = engine / L".venv" / L"Scripts" / L"python.exe";
    const auto worker = engine / L"Prism-Depth.py";
    const auto model = engine / L"depth-anything-v2-small.onnx";
    for (const auto& file : {python, worker, model}) {
        if (!fs::is_regular_file(file))
            throw std::runtime_error("Install the optional local depth engine or import a grayscale PNG.");
    }
    const auto cache = root / L"depth-cache";
    fs::create_directories(cache);
    const auto key = fingerprint(photo, model);
    final_ = cache / (key + L".png");
    if (fs::is_regular_file(final_)) return final_;
    output_ = cache / (key + L"-" + std::to_wstring(GetCurrentProcessId()) + L".pending.png");
    source_ = photo;
    std::wstring command = quote(python) + L" -I " + quote(worker) + L' ' + quote(model) +
                           L' ' + quote(photo) + L' ' + quote(output_);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    check_win(job != nullptr, "Create depth worker job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        CloseHandle(job);
        throw std::runtime_error("Cannot configure the depth worker job.");
    }
    if (!CreateProcessW(python.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
                        nullptr, engine.c_str(), &startup, &child)) {
        CloseHandle(job);
        throw std::runtime_error("Cannot start the local depth worker.");
    }
    if (!AssignProcessToJobObject(job, child.hProcess) || ResumeThread(child.hThread) == DWORD(-1)) {
        TerminateProcess(child.hProcess, ERROR_CANCELLED);
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
        CloseHandle(job);
        throw std::runtime_error("Cannot run the depth worker in its job.");
    }
    CloseHandle(child.hThread);
    process_ = child.hProcess;
    job_ = job;
    deadline_ = GetTickCount64() + 180000;
    return {};
}

fs::path DepthJob::poll() {
    if (!running()) return {};
    if (WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
        if (GetTickCount64() <= deadline_) return {};
        cancel();
        throw std::runtime_error("Depth generation timed out.");
    }
    DWORD code{};
    const BOOL exited = GetExitCodeProcess(process_, &code);
    CloseHandle(process_);
    process_ = nullptr;
    CloseHandle(job_);
    job_ = nullptr;
    std::error_code ignored;
    if (!exited || code || !fs::is_regular_file(output_) || fs::file_size(output_) > 16 * 1024 * 1024) {
        fs::remove(output_, ignored);
        throw std::runtime_error("Depth generation failed. Check the local model and runtime or import a depth map.");
    }
    if (!MoveFileExW(output_.c_str(), final_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        fs::remove(output_, ignored);
        throw std::runtime_error("Cannot store the generated depth map.");
    }
    analysis::trim_cache(final_.parent_path(), 512ull * 1024 * 1024, L".png");
    return final_;
}

void DepthJob::cancel() noexcept {
    if (!running()) return;
    TerminateJobObject(job_, ERROR_CANCELLED);
    WaitForSingleObject(process_, 500);
    CloseHandle(process_);
    process_ = nullptr;
    CloseHandle(job_);
    job_ = nullptr;
    std::error_code ignored;
    fs::remove(output_, ignored);
    auto partial = output_;
    partial += L".part";
    fs::remove(partial, ignored);
}
}
