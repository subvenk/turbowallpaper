#include "pipe.hpp"
#include "native.hpp"
#include "settings.hpp"
#include "visual_options.hpp"
#include "resonance.hpp"
#include "prism_settings.hpp"

#include <sddl.h>
#include <array>
#include <iomanip>
#include <sstream>
#include <thread>

namespace turbo {
namespace {

constexpr DWORD maximum_message = 256 * 1024;
constexpr DWORD listener_count = 2;
constexpr unsigned protocol = 1;
constexpr unsigned library_protocol = 2;
constexpr unsigned visual_protocol = 3;
constexpr unsigned prism_protocol = 4;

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
    explicit Endpoint(std::wstring_view name = controller_pipe_name())
        : pipe(L"\\\\.\\pipe\\" + std::wstring(name) + L"." + sid),
          mutex(L"Local\\" + std::wstring(name) + L"." + sid) {}

    const std::wstring sid{logon_sid(GetCurrentProcess())};
    const std::wstring pipe;
    const std::wstring mutex;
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
    const bool extended = request.command >= Command::library_add;
    const bool prism = request.command == Command::prism;
    const bool visual = request.command == Command::visualizer;
    wire << (prism ? prism_protocol : visual ? visual_protocol : extended ? library_protocol : protocol) << L' ' << static_cast<unsigned>(request.command) << L' '
         << std::quoted(request.clip.native()) << L' ' << request.display.value_or(0) << L' '
         << (request.fit ? static_cast<int>(*request.fit) : -1) << L' ' << request.enabled;
    if (extended) wire << L' ' << request.id << L' ' << request.offset << L' ' << request.limit
        << L' ' << std::quoted(request.query) << L' ' << std::quoted(request.sort);
    if (visual || prism) wire << L' ' << std::quoted(request.option) << L' ' << std::quoted(request.value);
    return wire.str();
}

Request decode_request(std::wstring wire) {
    std::wistringstream input(std::move(wire));
    unsigned version{}, command{}, display{};
    std::wstring clip;
    int fit{};
    bool enabled{};
    if (!(input >> version >> command >> std::quoted(clip) >> display >> fit >> enabled) ||
        version != (command == static_cast<unsigned>(Command::prism) ? prism_protocol :
            command == static_cast<unsigned>(Command::visualizer) ? visual_protocol :
            command >= static_cast<unsigned>(Command::library_add) ? library_protocol : protocol) ||
        command > static_cast<unsigned>(Command::prism) || fit < -1 || fit > 1 ||
        clip.find(L'\0') != std::wstring::npos) {
        throw std::runtime_error("Invalid or incompatible TurboWallpaper request.");
    }
    Request request;
    if (version >= library_protocol && (!(input >> request.id >> request.offset >> request.limit >>
        std::quoted(request.query) >> std::quoted(request.sort)) || request.limit > 256))
        throw std::runtime_error("Invalid library query.");
    if (version >= visual_protocol && !(input >> std::quoted(request.option) >> std::quoted(request.value)))
        throw std::runtime_error("Missing effect option.");
    if (!(input >> std::ws).eof()) throw std::runtime_error("Unexpected command fields.");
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

void write_item(std::wostream& out, const LibraryItem& item) {
    out << L' ' << item.id << L' ' << std::quoted(item.clip.native()) << L' ' << item.favorite
        << L' ' << item.width << L' ' << item.height << L' ' << item.fps << L' ' << item.duration
        << L' ' << std::quoted(item.codec) << L' ' << std::quoted(item.error);
    for (auto c : item.palette) out << L' ' << c;
}

LibraryItem read_item(std::wistream& in) {
    LibraryItem item;
    std::wstring clip;
    in >> item.id >> std::quoted(clip) >> item.favorite >> item.width >> item.height >> item.fps
       >> item.duration >> std::quoted(item.codec) >> std::quoted(item.error);
    for (auto& c : item.palette) in >> c;
    if (!in) throw std::runtime_error("Invalid wallpaper record.");
    item.clip = clip;
    return item;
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
    if (response.revision) {
        wire << L' ' << library_protocol << L' ' << response.revision << L' ' << response.importing
             << L' ' << response.processed << L' ' << std::quoted(response.library_error) << L' ' << response.total;
        write_item(wire, response.current);
        // Send aggregate state only. Raw samples never leave the controller.
        std::wostringstream visual;
        visual << L' ' << visual_protocol << L' ' << std::quoted(serialize_visual(response.visual))
               << L' ' << response.overridden << L' ' << response.audio.available << L' ' << response.audio.silent
               << L' ' << response.rendering << L' ' << response.visual_frames << L' ' << std::quoted(response.visual_error);
        for (auto color : response.colors) visual << L' ' << color;
        visual << L' ' << response.packet_age_us;
        if (!response.prism_state.empty())
            visual << L' ' << prism_protocol << L' ' << std::quoted(response.prism_state) << L' '
                   << std::quoted(response.prism_path) << L' ' << std::quoted(response.prism_error) << L' '
                   << response.prism_overridden << L' ' << response.prism_frames << L' '
                   << std::quoted(response.prism_message) << L' ' << response.prism_depth_running;
        std::wostringstream rows;
        size_t count{};
        for (const auto& item : response.items) {
            std::wostringstream row;
            write_item(row, item);
            if ((wire.view().size()+rows.view().size()+row.view().size()+visual.view().size()+16)*sizeof(wchar_t) > maximum_message) break;
            rows << row.view();
            ++count;
        }
        wire << L' ' << count << rows.view() << visual.view();
    }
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
    } else if (!(input >> status.play_during_fullscreen)) {
        throw std::runtime_error("Invalid fullscreen preference from TurboWallpaper.");
    } else if (!(input >> std::ws).eof()) {
        unsigned extension{};
        if (!(input >> extension >> response.revision >> response.importing >> response.processed >>
              std::quoted(response.library_error) >> response.total) || extension != library_protocol)
            throw std::runtime_error("Incompatible library response.");
        response.current = read_item(input);
        if (!(input >> count) || count > 256) throw std::runtime_error("Invalid page size.");
        for (size_t i=0; i<count; ++i) response.items.push_back(read_item(input));
        if (!(input >> std::ws).eof()) {
            std::wstring options;
            if (!(input >> extension >> std::quoted(options) >> response.overridden >> response.audio.available >>
                  response.audio.silent >> response.rendering >> response.visual_frames >> std::quoted(response.visual_error))
                  || extension != visual_protocol) throw std::runtime_error("Invalid visualizer response.");
            response.visual = parse_visual(options);
            for (auto& color : response.colors)
                if (!(input >> color)) throw std::runtime_error("Invalid visualizer palette.");
            if (!(input >> std::ws).eof()) input >> response.packet_age_us;
            if (!(input >> std::ws).eof() &&
                (!(input >> extension >> std::quoted(response.prism_state) >> std::quoted(response.prism_path) >>
                   std::quoted(response.prism_error) >> response.prism_overridden >> response.prism_frames >>
                   std::quoted(response.prism_message) >> response.prism_depth_running)
                || extension != prism_protocol)) throw std::runtime_error("Invalid Prism status.");
        } else if (command == Command::visualizer) {
            throw std::runtime_error("Exit the older TurboWallpaper app and retry with the new version.");
        }
    }
    if (command == Command::prism && response.prism_state.empty() &&
        (response.result == Result::success || response.error.find(L"incompatible") != std::wstring::npos))
        throw std::runtime_error("Exit the older TurboWallpaper app and retry with the new version.");
    if (command >= Command::library_add && !response.revision &&
        (response.error.empty() || response.error.find(L"incompatible") != std::wstring::npos))
        throw std::runtime_error("Exit the older TurboWallpaper app and retry with the new version.");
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
            response.status.launch_at_sign_in = startup_enabled();
            const auto root = settings_path().parent_path();
            if (std::filesystem::is_regular_file(root / L"library.sqlite3")) {
                Catalog catalog(root, true);
                if (!settings.clip.empty()) response.current = catalog.lookup(settings.clip);
                Resonance effects;
                effects.select(catalog, response.current);
                effects.status(response);
                const auto option = response.current.id ?
                    catalog.preference(L"prism:" + std::to_wstring(response.current.id)) : L"";
                response.prism_overridden = !option.empty();
                response.prism_state = serialize_prism(parse_prism(option.empty() ? catalog.preference(L"prism") : option));
                response.prism_path = L"idle";
            }
        } catch (const std::exception& error) {
            response.status.last_error = wide(error.what());
        }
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

std::wstring controller_pipe_name() {
    const auto profile = test_profile_path();
    if (profile.empty()) return L"TurboWallpaper";
    uint64_t hash = 14695981039346656037ull;
    for (const auto c : profile.native()) {
        hash ^= static_cast<uint16_t>(c);
        hash *= 1099511628211ull;
    }
    return L"TurboWallpaper.Isolated." + std::to_wstring(hash);
}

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
    struct Listener {
        Listener(const Endpoint& endpoint, Security& security, DWORD flags)
            : event(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
              pipe(CreateNamedPipeW(endpoint.pipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | flags,
                                    PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                    listener_count, maximum_message, maximum_message, 3000, &security.info)) {
            check_win(static_cast<bool>(pipe), "Open the TurboWallpaper control pipe");
            if (!event) throw std::runtime_error("Could not create the TurboWallpaper listener event.");
        }

        Handle event, pipe;
        std::thread worker;
    };

    Impl(Dispatch dispatch, std::wstring_view name)
        : endpoint(name), stopping(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          listeners{Listener(endpoint, security, FILE_FLAG_FIRST_PIPE_INSTANCE), Listener(endpoint, security, 0)} {
        if (!stopping) throw std::runtime_error("Could not create the TurboWallpaper shutdown event.");
        try {
            for (auto& listener : listeners) {
                listener.worker = std::thread([this, dispatch, &listener] { listen(listener, dispatch); });
            }
        } catch (...) {
            stop();
            throw;
        }
    }

    ~Impl() { stop(); }

    void stop() {
        SetEvent(stopping.get());
        for (auto& listener : listeners) {
            if (listener.worker.joinable()) listener.worker.join();
        }
    }

    void listen(const Listener& listener, const Dispatch& dispatch) const {
        const auto pipe = listener.pipe.get();
        const auto event = listener.event.get();
        while (WaitForSingleObject(stopping.get(), 0) == WAIT_TIMEOUT) {
            if (!connect(pipe, stopping.get(), event)) break;
            const auto message = receive(pipe, stopping.get(), event, 3000);
            if (!message.empty()) {
                Response response;
                try {
                    response = dispatch(decode_request(message), stopping.get());
                } catch (const std::exception& error) {
                    response.result = Result::failed;
                    response.error = wide(error.what());
                }
                send(pipe, encode(response), stopping.get(), event, 3000);
                // Wait for the request client to close so disconnect cannot discard an unread reply.
                receive(pipe, stopping.get(), event, 3000);
            }
            DisconnectNamedPipe(pipe);
        }
    }

    Endpoint endpoint;
    Security security{endpoint};
    Handle stopping;
    std::array<Listener, listener_count> listeners;
};

PipeServer::PipeServer(Dispatch dispatch, std::wstring_view name)
    : impl_(std::make_unique<Impl>(std::move(dispatch), name)) {}
PipeServer::~PipeServer() = default;

Response send_request(const Request& request, bool start_if_missing) {
    return send_request(request, start_if_missing, controller_pipe_name());
}

Response send_request(const Request& request, bool start_if_missing, std::wstring_view pipe_name) {
    try {
        const Endpoint endpoint(pipe_name);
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
