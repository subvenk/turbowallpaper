#include "depth_installer.hpp"
#include <wincrypt.h>
#include <fstream>
#include <format>
#include <vector>

namespace turbo {
namespace {
namespace fs = std::filesystem;
struct Download {
    const wchar_t* url;
    const char* sha256;
    unsigned bytes;
    const wchar_t* filename{};
};
constexpr Download files[]{
    {L"https://www.python.org/ftp/python/3.12.10/python-3.12.10-embed-amd64.zip",
     "4acbed6dd1c744b0376e3b1cf57ce906f9dc9e95e68824584c8099a63025a3c3", 11133606},
#include "depth_wheels.inc"
    {L"https://huggingface.co/onnx-community/depth-anything-v2-small-ONNX/resolve/c3b67641fd837b2368757101311e5d21e511441e/onnx/model.onnx",
     "345f249eda90f33e0548890f2fe1e89662c1dbb5a8b7c10a50492558f65e85a3", 127382, L"depth-anything-v2-small.onnx"},
    {L"https://huggingface.co/onnx-community/depth-anything-v2-small-ONNX/resolve/c3b67641fd837b2368757101311e5d21e511441e/onnx/model.onnx_data",
     "c4fba31e921953367d8c5348b92296b2bf41f9cef9745ffaca01e2b1653e6d08", 98798080, L"model.onnx_data"}
};

bool verified(const fs::path& path, const Download& file) {
    if (fs::file_size(path) != file.bytes) return false;
    std::ifstream stream(path, std::ios::binary);
    HCRYPTPROV provider{};
    if (!CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) return false;
    HCRYPTHASH hash{};
    bool ok = CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash) != FALSE;
    char buffer[65536];
    while (ok && stream) {
        stream.read(buffer, sizeof(buffer));
        if (stream.gcount())
            ok = CryptHashData(hash, reinterpret_cast<BYTE*>(buffer), static_cast<DWORD>(stream.gcount()), 0) != FALSE;
    }
    BYTE digest[32]{};
    DWORD length = sizeof(digest);
    ok = ok && stream.eof() && CryptGetHashParam(hash, HP_HASHVAL, digest, &length, 0);
    if (hash) CryptDestroyHash(hash);
    CryptReleaseContext(provider, 0);
    std::string hex;
    for (auto byte : digest) hex += std::format("{:02x}", byte);
    return ok && hex == file.sha256;
}

struct Stage {
    fs::path path;
    ~Stage() {
        std::error_code ignored;
        if (!path.empty()) fs::remove_all(path, ignored);
    }
};

void install(const fs::path& root, std::stop_token stop, std::atomic<int>& progress) {
    const auto dest = root / L"depth-engine";
    if (fs::exists(dest))
        throw std::runtime_error("An incomplete depth engine exists. Move the depth-engine folder aside before retrying.");
    if (fs::space(root).available < 500ull * 1024 * 1024)
        throw std::runtime_error("Free 500 MiB of disk space and try again.");
    wchar_t sys[MAX_PATH]{};
    if (!GetSystemDirectoryW(sys, MAX_PATH)) throw std::runtime_error("Cannot locate Windows tools.");
    const auto path = root / std::format(L"depth-install-{}-{}", GetCurrentProcessId(), GetTickCount64());
    if (!fs::create_directory(path)) throw std::runtime_error("Cannot create a temporary installation folder.");
    Stage stage{path};
    const auto bin = path / L".venv" / L"Scripts";
    fs::create_directories(bin);
    const auto part = path / L"package.zip";
    unsigned total{}, complete{};
    for (const auto& file : files) total += file.bytes;
    auto run = [&](fs::path exe, std::wstring args, const char* failure, bool downloading = false) {
        if (stop.stop_requested()) throw std::runtime_error("Cancelled");
        auto command = L"\"" + exe.native() + L"\" " + args;
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW |
                            BELOW_NORMAL_PRIORITY_CLASS, nullptr, path.c_str(), &si, &pi))
            throw std::runtime_error(failure);
        CloseHandle(pi.hThread);
        const auto deadline = GetTickCount64() + (downloading ? 610000 : 90000);
        while (WaitForSingleObject(pi.hProcess, 150) == WAIT_TIMEOUT) {
            if (stop.stop_requested() || GetTickCount64() > deadline) {
                TerminateProcess(pi.hProcess, ERROR_CANCELLED);
                WaitForSingleObject(pi.hProcess, 5000);
                break;
            }
            if (downloading) {
                std::error_code ec;
                const auto size = fs::file_size(part, ec);
                if (!ec) progress = static_cast<int>(98 * (complete + size) / total);
            }
        }
        DWORD code{1};
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        if (code || stop.stop_requested()) throw std::runtime_error(failure);
    };
    for (const auto& file : files) {
        // Ignore user curl configuration and allow HTTPS on every redirect.
        run(fs::path(sys) / L"curl.exe",
            std::format(L"-q --fail --silent --location --proto =https --proto-redir =https "
                        L"--connect-timeout 20 --max-time 600 --max-filesize {} --output package.zip \"{}\"",
                        file.bytes, file.url),
            "Download failed. Check your connection and access to Python.org, PyPI and Hugging Face.", true);
        if (!verified(part, file)) throw std::runtime_error("Download verification failed. Please retry.");
        complete += file.bytes;
        progress = static_cast<int>(98ull * complete / total);
        if (file.filename) fs::rename(part, path / file.filename);
        else {
            run(fs::path(sys) / L"tar.exe", L"-xf package.zip -C .venv\\Scripts",
                "Windows could not unpack the verified runtime.");
            fs::remove(part);
        }
    }
    progress = 99;
    const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(241), RT_RCDATA);
    const auto data = resource ? LockResource(LoadResource(nullptr, resource)) : nullptr;
    if (!data) throw std::runtime_error("Depth worker resource missing.");
    std::ofstream worker(path / L"Prism-Depth.py", std::ios::binary);
    worker.write(static_cast<const char*>(data), SizeofResource(nullptr, resource));
    worker.close();
    if (!worker) throw std::runtime_error("Could not save the depth worker.");
    run(bin / L"python.exe", L"-I -c \"import numpy, onnxruntime as ort; from PIL import Image, ImageOps; "
        L"ort.InferenceSession('depth-anything-v2-small.onnx', providers=['CPUExecutionProvider'])\"",
        "Depth engine failed its startup test. Check that Windows is up to date.");
    if (stop.stop_requested()) return;
    fs::rename(path, dest);
    stage.path.clear();
    progress = 100;
}

void remove_engine(const fs::path& root) {
    const auto engine = root / L"depth-engine";
    auto reject_link = [](const fs::path& path) {
        const auto attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("Cannot safely remove a linked or inaccessible engine folder.");
    };
    reject_link(engine);
    if (!DepthInstaller::ready(root))
        throw std::runtime_error("The depth engine has changed. Reopen 3D Depth and try again.");
    for (const auto& entry : fs::directory_iterator(engine)) {
        const auto name = entry.path().filename();
        if (name != L".venv" && name != L"Prism-Depth.py" &&
            name != L"depth-anything-v2-small.onnx" && name != L"model.onnx_data")
            throw std::runtime_error("Move unrelated files out of the depth-engine folder before uninstalling.");
        if ((name == L".venv") != entry.is_directory())
            throw std::runtime_error("Unexpected depth engine layout. Nothing was removed.");
    }
    for (const auto& entry : fs::recursive_directory_iterator(engine)) reject_link(entry.path());
    // Detach the runtime first. A concurrent request cannot open a half-removed worker.
    const auto detached = root / std::format(L"depth-uninstall-{}-{}", GetCurrentProcessId(), GetTickCount64());
    fs::rename(engine, detached);
    std::error_code ec;
    fs::remove_all(detached, ec);
    if (ec) throw std::runtime_error("Engine disabled. Close any programs using it and remove the remaining files in " +
                                     utf8(detached.native()));
}
}

std::wstring depth_size(std::optional<uintmax_t> bytes) {
    if (!bytes) return L"Unavailable";
    if (*bytes < 1024) return std::format(L"{} B", *bytes);
    if (*bytes < 1024 * 1024) return std::format(L"{:.1f} KiB", *bytes / 1024.);
    return std::format(L"{:.1f} MiB", *bytes / 1048576.);
}

DepthStorage depth_storage(const fs::path& root, bool clear_cache) {
    DepthStorage usage;
    auto attributes = [](const fs::path& path) {
        const auto flags = GetFileAttributesW(path.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES)
            throw std::runtime_error("Cannot read depth storage.");
        return flags;
    };
    auto directory = [&](const fs::path& path) {
        if (!fs::exists(path)) return false;
        if ((attributes(path) & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
            throw std::runtime_error("Unexpected depth storage location.");
        return true;
    };
    try {
        const auto engine = root / L"depth-engine";
        uintmax_t bytes{};
        if (directory(engine)) {
            for (fs::recursive_directory_iterator it(engine), end; it != end; ++it) {
                const auto flags = attributes(it->path());
                if (flags & FILE_ATTRIBUTE_REPARSE_POINT) it.disable_recursion_pending();
                else if (!(flags & FILE_ATTRIBUTE_DIRECTORY)) bytes += it->file_size();
            }
        }
        usage.engine = bytes;
    } catch (const std::exception&) { /* Keep the independent cache controls available. */ }
    try {
        const auto cache = root / L"depth-cache";
        uintmax_t bytes{};
        if (directory(cache)) {
            for (const auto& file : fs::directory_iterator(cache)) {
                // DepthJob commits a decimal uint64 fingerprint followed by .png.
                // Ignore temporary worker files, links, subfolders and other images.
                const auto name = file.path().filename().native();
                if (name.size() < 5 || name.size() > 24 || !name.ends_with(L".png") ||
                    name.find_first_not_of(L"0123456789") != name.size() - 4 ||
                    (attributes(file.path()) & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) continue;
                if (clear_cache) {
                    if (DeleteFileW(file.path().c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) continue;
                    usage.clear_failed = true;
                }
                bytes += file.file_size();
                ++usage.maps;
            }
        }
        usage.cache = bytes;
    } catch (const std::exception&) { usage.clear_failed = clear_cache; }
    return usage;
}

bool DepthInstaller::ready(const fs::path& root) {
    const auto engine = root / L"depth-engine";
    std::error_code ec;
    return fs::is_regular_file(engine / L".venv/Scripts/python.exe", ec)
        && fs::is_regular_file(engine / L"Prism-Depth.py", ec)
        && fs::is_regular_file(engine / L"depth-anything-v2-small.onnx", ec);
}

void DepthInstaller::start(const fs::path& root) {
    if (running_ || ready(root)) return;
    launch(root, false);
}

void DepthInstaller::uninstall(const fs::path& root) {
    if (running_ || !ready(root)) return;
    launch(root, true);
}

void DepthInstaller::launch(const fs::path& root, bool removing) {
    error_.clear();
    progress_ = 0;
    running_ = true;
    try {
        worker_ = std::jthread([this, root, removing](std::stop_token stop) {
            try {
                if (removing) remove_engine(root);
                else install(root, stop, progress_);
            }
            catch (const fs::filesystem_error&) {
                if (!stop.stop_requested()) error_ = L"Check folder permissions and close any programs using the depth engine, then retry.";
            }
            catch (const std::exception& ex) {
                if (!stop.stop_requested()) error_ = wide(ex.what());
            }
            running_ = false;
        });
    } catch (...) {
        running_ = false;
        throw;
    }
}
}
