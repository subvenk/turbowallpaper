#include "pipe.hpp"
#include "native.hpp"
#include "settings.hpp"

#include <sddl.h>
#include <array>
#include <iomanip>
#include <sstream>
#include <thread>

namespace turbo {
namespace {

constexpr DWORD maximum_message = 256 * 1024;
constexpr unsigned protocol = 1;

std::wstring logon_sid(HANDLE process) {
    HANDLE token_handle{};
    check_win(OpenProcessToken(process, TOKEN_QUERY, &token_handle), "Read the Windows sign-in token");
    const Handle token(token_handle);
    DWORD size{};
    GetTokenInformation(token.get(), TokenLogonSid, nullptr, 0, &size);
    if (!size) check_win(FALSE, "Find the Windows sign-in ID");
    std::vector<std::byte> buffer(size);
    check_win(GetTokenInformation(token.get(), TokenLogonSid, buffer.data(), size, &size), "Read the Windows sign-in ID");
    const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(buffer.data());
    if (!groups->GroupCount) throw std::runtime_error("The process has no interactive Windows sign-in ID.");
    LPWSTR text{};
    check_win(ConvertSidToStringSidW(groups->Groups[0].Sid, &text), "Format the Windows sign-in ID");
    const std::unique_ptr<wchar_t, decltype(&LocalFree)> release(text, LocalFree);
    return text;
}

struct Endpoint {
    const std::wstring sid{logon_sid(GetCurrentProcess())};
    const std::wstring pipe{L"\\\\.\\pipe\\TurboWallpaper." + sid};
    const std::wstring mutex{L"Local\\TurboWallpaper." + sid};
};

class Security {
public:
    explicit Security(const Endpoint& endpoint) {
        const auto descriptor = L"D:P(A;;GA;;;" + endpoint.sid + L")";
        check_win(ConvertStringSecurityDescriptorToSecurityDescriptorW(descriptor.c_str(), SDDL_REVISION_1,
                                                                       &info.lpSecurityDescriptor, nullptr),
                  "Restrict TurboWallpaper to this Windows sign-in");
    }
    ~Security() { LocalFree(info.lpSecurityDescriptor); }
    SECURITY_ATTRIBUTES info{sizeof(info), nullptr, FALSE};
};

bool wait_io(HANDLE file, OVERLAPPED& operation, HANDLE stopping, DWORD timeout, DWORD& bytes) {
    const HANDLE events[]{operation.hEvent, stopping};
    if (WaitForMultipleObjects(stopping ? 2 : 1, events, FALSE, timeout) == WAIT_OBJECT_0) {
        return GetOverlappedResult(file, &operation, &bytes, FALSE) != FALSE;
    }
    CancelIoEx(file, &operation);
    GetOverlappedResult(file, &operation, &bytes, TRUE);
    return false;
}

bool connect(HANDLE pipe, HANDLE stopping, HANDLE event) {
    ResetEvent(event);
    OVERLAPPED operation{};
    operation.hEvent = event;
    if (ConnectNamedPipe(pipe, &operation)) return true;
    switch (GetLastError()) {
    case ERROR_PIPE_CONNECTED: return true;
    case ERROR_IO_PENDING: {
        DWORD ignored{};
        return wait_io(pipe, operation, stopping, INFINITE, ignored);
    }
    default: return false;
    }
}

std::wstring receive(HANDLE pipe, HANDLE stopping, HANDLE event, DWORD timeout) {
    std::wstring buffer(maximum_message / sizeof(wchar_t), L'\0');
    ResetEvent(event);
    OVERLAPPED operation{};
    operation.hEvent = event;
    DWORD bytes{};
    if (!ReadFile(pipe, buffer.data(), maximum_message, &bytes, &operation)) {
        if (GetLastError() != ERROR_IO_PENDING || !wait_io(pipe, operation, stopping, timeout, bytes)) return {};
    }
    if (bytes % sizeof(wchar_t)) return {};
    buffer.resize(bytes / sizeof(wchar_t));
    return buffer;
}

bool send(HANDLE pipe, const std::wstring& value, HANDLE stopping, HANDLE event, DWORD timeout) {
    if (value.empty() || value.size() > maximum_message / sizeof(wchar_t)) return false;
    ResetEvent(event);
    OVERLAPPED operation{};
    operation.hEvent = event;
    DWORD bytes{};
    const auto size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    if (!WriteFile(pipe, value.data(), size, &bytes, &operation)) {
        if (GetLastError() != ERROR_IO_PENDING || !wait_io(pipe, operation, stopping, timeout, bytes)) return false;
    }
    return bytes == size;
}

std::wstring encode(const Request& request) {
    std::wostringstream wire;
    wire << protocol << L' ' << static_cast<unsigned>(request.command) << L' '
         << std::quoted(request.clip.native()) << L' ' << request.display.value_or(0) << L' '
         << (request.fit ? static_cast<int>(*request.fit) : -1) << L' ' << request.enabled;
    return wire.str();
}

Request decode_request(std::wstring wire) {
    std::wistringstream input(std::move(wire));
    unsigned version{}, command{}, display{};
    std::wstring clip;
    int fit{};
    bool enabled{};
    if (!(input >> version >> command >> std::quoted(clip) >> display >> fit >> enabled) ||
        version != protocol || command > static_cast<unsigned>(Command::play_during_fullscreen) || fit < -1 || fit > 1 ||
        clip.find(L'\0') != std::wstring::npos || !(input >> std::ws).eof()) {
        throw std::runtime_error("Invalid or incompatible TurboWallpaper request.");
    }
    Request request;
    request.command = static_cast<Command>(command);
    request.clip = clip;
    if (display) request.display = display;
    if (fit >= 0) request.fit = static_cast<Fit>(fit);
    request.enabled = enabled;
    return request;
}

void write_count(std::wostream& output, const std::optional<uint64_t>& count) {
    output << count.has_value() << L' ' << count.value_or(0) << L' ';
}

bool read_count(std::wistream& input, std::optional<uint64_t>& count) {
    bool known{};
    uint64_t value{};
    if (!(input >> known >> value)) return false;
    if (known) count = value;
    return true;
}

std::wstring encode(const Response& response) {
    std::wostringstream wire;
    const auto& status = response.status;
    wire << protocol << L' ' << static_cast<unsigned>(response.result) << L' ' << std::quoted(response.error) << L' '
         << static_cast<unsigned>(status.playback) << L' ' << std::quoted(status.clip.native()) << L' '
         << status.display.value_or(0) << L' ' << static_cast<unsigned>(status.fit) << L' '
         << status.launch_at_sign_in << L' ' << std::quoted(status.reason) << L' ' << std::quoted(status.last_error) << L' ';
    write_count(wire, status.frames.rendered);
    write_count(wire, status.frames.dropped);
    wire << response.displays.size();
    for (const auto& display : response.displays) {
        const auto& bounds = display.bounds;
        wire << L' ' << display.number << L' ' << std::quoted(display.id) << L' ' << std::quoted(display.name) << L' '
             << std::quoted(display.device) << L' ' << bounds.left << L' ' << bounds.top << L' ' << bounds.right << L' '
             << bounds.bottom << L' ' << display.primary;
    }
    // Older clients ignore trailing fields, and older controllers omit this field.
    wire << L' ' << status.play_during_fullscreen;
    return wire.str();
}

Response decode_response(std::wstring wire, Command command) {
    std::wistringstream input(std::move(wire));
    Response response;
    auto& status = response.status;
    std::wstring clip;
    unsigned version{}, result{}, playback{}, display{}, fit{};
    size_t count{};
    if (!(input >> version >> result >> std::quoted(response.error) >> playback >> std::quoted(clip) >> display >> fit >>
          status.launch_at_sign_in >> std::quoted(status.reason) >> std::quoted(status.last_error)) ||
        version != protocol || result > static_cast<unsigned>(Result::failed) ||
        playback > static_cast<unsigned>(Playback::error) || fit > 1 ||
        !read_count(input, status.frames.rendered) || !read_count(input, status.frames.dropped) ||
        !(input >> count) || count > 128) {
        throw std::runtime_error("Invalid or incompatible TurboWallpaper response.");
    }
    response.result = static_cast<Result>(result);
    status.playback = static_cast<Playback>(playback);
    status.clip = clip;
    if (display) status.display = display;
    status.fit = static_cast<Fit>(fit);
    for (size_t i = 0; i < count; ++i) {
        Display item;
        auto& bounds = item.bounds;
        if (!(input >> item.number >> std::quoted(item.id) >> std::quoted(item.name) >> std::quoted(item.device) >>
              bounds.left >> bounds.top >> bounds.right >> bounds.bottom >> item.primary)) {
            throw std::runtime_error("Invalid display data from TurboWallpaper.");
        }
        response.displays.push_back(std::move(item));
    }
    if ((input >> std::ws).eof()) {
        if (command == Command::play_during_fullscreen) {
            response.result = Result::unavailable;
            response.error = L"Exit the older TurboWallpaper app, then retry with this version.";
        }
    } else if (!(input >> status.play_during_fullscreen) || !(input >> std::ws).eof()) {
        throw std::runtime_error("Invalid fullscreen preference from TurboWallpaper.");
    }
    return response;
}

Response transport_error(std::wstring message) {
    Response response;
    response.result = Result::unavailable;
    response.error = std::move(message);
    return response;
}

void start_controller() {
    std::array<wchar_t, 32768> module{};
    const DWORD length = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    check_win(length && length < module.size(), "Find the TurboWallpaper installation");
    const auto host = std::filesystem::path(std::wstring_view(module.data(), length)).parent_path() / L"TurboWallpaper.App.exe";
    std::wstring command = L"\"" + host.native() + L"\" --background";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    check_win(CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &child),
              "Start TurboWallpaper.App.exe");
    const Handle process(child.hProcess), thread(child.hThread);
}

Response offline(const Request& request) {
    Response response;
    switch (request.command) {
    case Command::status: {
        try {
            const auto settings = load_settings(settings_path());
            response.status.clip = settings.clip;
            response.status.fit = settings.fit;
            response.status.play_during_fullscreen = settings.play_during_fullscreen;
            if (!settings.display_id.empty()) {
                for (const auto& display : displays()) {
                    if (display.id == settings.display_id) response.status.display = display.number;
                }
            }
        } catch (const std::exception& error) {
            response.status.last_error = wide(error.what());
        }
        response.status.launch_at_sign_in = startup_enabled();
        break;
    }
    case Command::monitors: response.displays = displays(); break;
    case Command::stop:
    case Command::exit: break;
    default: return transport_error(L"TurboWallpaper is not running.");
    }
    return response;
}

} // namespace

std::unique_ptr<Handle> claim_controller() {
    const Endpoint endpoint;
    Security security(endpoint);
    const HANDLE mutex = CreateMutexW(&security.info, FALSE, endpoint.mutex.c_str());
    const DWORD error = GetLastError();
    auto handle = std::make_unique<Handle>(mutex);
    if (!*handle) check(HRESULT_FROM_WIN32(error), "Create the TurboWallpaper session lock");
    if (error == ERROR_ALREADY_EXISTS) return {};
    return handle;
}

struct PipeServer::Impl {
    explicit Impl(Dispatch dispatch) : stopping(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        event(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        pipe(CreateNamedPipeW(endpoint.pipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                             PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                             1, maximum_message, maximum_message, 3000, &security.info)) {
        check_win(static_cast<bool>(pipe), "Open the TurboWallpaper control pipe");
        if (!stopping || !event) throw std::runtime_error("Could not start the TurboWallpaper control pipe events.");
        worker = std::thread([this, dispatch = std::move(dispatch)] {
            while (WaitForSingleObject(stopping.get(), 0) == WAIT_TIMEOUT) {
                if (!connect(pipe.get(), stopping.get(), event.get())) break;
                const auto message = receive(pipe.get(), stopping.get(), event.get(), 3000);
                if (!message.empty()) {
                    Response response;
                    try {
                        response = dispatch(decode_request(message), stopping.get());
                    } catch (const std::exception& error) {
                        response.result = Result::failed;
                        response.error = wide(error.what());
                    }
                    send(pipe.get(), encode(response), stopping.get(), event.get(), 3000);
                    // Wait for the request client to close so disconnect cannot discard an unread reply.
                    receive(pipe.get(), stopping.get(), event.get(), 3000);
                }
                DisconnectNamedPipe(pipe.get());
            }
        });
    }
    ~Impl() {
        SetEvent(stopping.get());
        worker.join();
    }

    Endpoint endpoint;
    Security security{endpoint};
    Handle stopping, event, pipe;
    std::thread worker;
};

PipeServer::PipeServer(Dispatch dispatch) : impl_(std::make_unique<Impl>(std::move(dispatch))) {}
PipeServer::~PipeServer() = default;

Response send_request(const Request& request, bool start_if_missing) {
    try {
        const Endpoint endpoint;
        const auto start = GetTickCount64();
        bool launched{};
        while (true) {
            const Handle pipe(CreateFileW(endpoint.pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
            const auto error = GetLastError();
            if (pipe) {
                ULONG process_id{};
                check_win(GetNamedPipeServerProcessId(pipe.get(), &process_id), "Identify the TurboWallpaper controller");
                const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id));
                check_win(static_cast<bool>(process), "Verify the TurboWallpaper controller");
                if (logon_sid(process.get()) != endpoint.sid) return transport_error(L"TurboWallpaper is running in another Windows sign-in.");
                DWORD mode = PIPE_READMODE_MESSAGE;
                check_win(SetNamedPipeHandleState(pipe.get(), &mode, nullptr, nullptr), "Connect to the TurboWallpaper controller");
                const Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
                check_win(static_cast<bool>(event), "Open the TurboWallpaper response event");
                if (!send(pipe.get(), encode(request), nullptr, event.get(), 3000)) {
                    return transport_error(L"The TurboWallpaper controller did not accept the command.");
                }
                const auto response = receive(pipe.get(), nullptr, event.get(), 16000);
                if (response.empty()) return transport_error(L"The TurboWallpaper controller did not respond.");
                return decode_response(response, request.command);
            }
            if (error == ERROR_FILE_NOT_FOUND && !launched) {
                if (!start_if_missing) return offline(request);
                start_controller();
                launched = true;
            } else if (error != ERROR_PIPE_BUSY && error != ERROR_FILE_NOT_FOUND) {
                check(HRESULT_FROM_WIN32(error), "Connect to TurboWallpaper");
            }
            if (GetTickCount64() - start >= 12000) return transport_error(L"Timed out connecting to TurboWallpaper.");
            Sleep(35);
        }
    } catch (const std::exception& error) {
        return transport_error(wide(error.what()));
    }
}

} // namespace turbo
