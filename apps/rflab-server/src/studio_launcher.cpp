#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32

namespace {

std::atomic<bool> g_stop_requested{false};

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) noexcept {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_stop_requested.store(true, std::memory_order_release);
            return TRUE;
        default:
            return FALSE;
    }
}

void signal_handler(int /*sig*/) noexcept {
    g_stop_requested.store(true, std::memory_order_release);
}

struct UniqueHandle {
    HANDLE handle{nullptr};

    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE h) noexcept : handle(h) {}
    ~UniqueHandle() noexcept { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept
        : handle(std::exchange(other.handle, nullptr)) {}

    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset();
            handle = std::exchange(other.handle, nullptr);
        }
        return *this;
    }

    void reset(HANDLE h = nullptr) noexcept {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(handle);
        }
        handle = h;
    }

    [[nodiscard]] bool valid() const noexcept {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }
};

struct UniqueSocket {
    SOCKET sock{INVALID_SOCKET};

    UniqueSocket() noexcept = default;
    explicit UniqueSocket(SOCKET s) noexcept : sock(s) {}
    ~UniqueSocket() noexcept { reset(); }

    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;

    void reset(SOCKET s = INVALID_SOCKET) noexcept {
        if (sock != INVALID_SOCKET) {
            ::closesocket(sock);
        }
        sock = s;
    }
};

struct WsaGuard {
    bool ok{false};
    WsaGuard() noexcept {
        WSADATA wsa{};
        ok = (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WsaGuard() noexcept {
        if (ok) {
            ::WSACleanup();
        }
    }
};

std::string generate_token_hex(std::size_t num_bytes = 32) {
    std::vector<uint8_t> bytes(num_bytes, 0U);
    const NTSTATUS status = ::BCryptGenRandom(
        nullptr,
        reinterpret_cast<PUCHAR>(bytes.data()),
        static_cast<ULONG>(bytes.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(num_bytes * 2U);
    for (uint8_t b : bytes) {
        out.push_back(kHex[(b >> 4U) & 0x0FU]);
        out.push_back(kHex[b & 0x0FU]);
    }
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::wstring quote_win32_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out;
    out.push_back(L'"');
    std::size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2U + 1U, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(ch);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2U, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring build_command_line(const std::vector<std::wstring>& args) {
    std::wstring cmd;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (i > 0U) {
            cmd.push_back(L' ');
        }
        cmd.append(quote_win32_arg(args[i]));
    }
    return cmd;
}

std::optional<std::filesystem::path> exe_directory() {
    std::wstring buf(32768U, L'\0');
    const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0U || len >= buf.size()) {
        return std::nullopt;
    }
    buf.resize(len);
    return std::filesystem::path(buf).parent_path();
}

std::vector<wchar_t> build_child_env_with_token(const std::string& token_utf8) {
    std::vector<std::wstring> entries;
    LPWCH raw_env = ::GetEnvironmentStringsW();
    if (raw_env != nullptr) {
        for (const wchar_t* p = raw_env; *p != L'\0'; p += std::wcslen(p) + 1U) {
            std::wstring entry(p);
            if (_wcsnicmp(entry.c_str(), L"RFLAB_SESSION_TOKEN=", 20U) == 0) {
                continue; // Replace any inherited token cleanly.
            }
            entries.push_back(std::move(entry));
        }
        ::FreeEnvironmentStringsW(raw_env);
    }
    entries.push_back(L"RFLAB_SESSION_TOKEN=" + utf8_to_wide(token_utf8));
    std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });

    std::vector<wchar_t> block;
    for (const auto& e : entries) {
        block.insert(block.end(), e.begin(), e.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

std::optional<std::wstring> get_env_wide(const wchar_t* name) {
    const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0U) {
        return std::nullopt;
    }
    std::wstring val(needed, L'\0');
    const DWORD len = ::GetEnvironmentVariableW(name, val.data(), needed);
    if (len == 0U) {
        return std::nullopt;
    }
    val.resize(len);
    return val;
}

std::optional<std::filesystem::path> find_msedge_path() {
    std::vector<std::filesystem::path> candidates;
    if (const auto pf86 = get_env_wide(L"ProgramFiles(x86)")) {
        candidates.push_back(std::filesystem::path(*pf86) / L"Microsoft/Edge/Application/msedge.exe");
    }
    if (const auto pf = get_env_wide(L"ProgramFiles")) {
        candidates.push_back(std::filesystem::path(*pf) / L"Microsoft/Edge/Application/msedge.exe");
    }
    if (const auto local = get_env_wide(L"LocalAppData")) {
        candidates.push_back(std::filesystem::path(*local) / L"Microsoft/Edge/Application/msedge.exe");
    }
    for (const auto& p : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec) && std::filesystem::is_regular_file(p, ec)) {
            return p;
        }
    }
    return std::nullopt;
}

bool parse_ready_line(const std::string& line, uint16_t& port_out, std::string& token_out) {
    static constexpr std::string_view kPrefix = "RFLAB_SERVER_READY ";
    if (line.rfind(kPrefix, 0) != 0) {
        return false;
    }
    const std::string_view rest(line.data() + kPrefix.size(), line.size() - kPrefix.size());

    const std::size_t port_pos = rest.find("port=");
    if (port_pos == std::string_view::npos) {
        return false;
    }
    const std::size_t port_start = port_pos + 5U;
    const std::size_t port_end = rest.find(' ', port_start);
    const std::string_view port_sv = (port_end == std::string_view::npos)
        ? rest.substr(port_start)
        : rest.substr(port_start, port_end - port_start);

    uint32_t port_val = 0;
    const auto [ptr, ec] = std::from_chars(port_sv.data(), port_sv.data() + port_sv.size(), port_val);
    if (ec != std::errc{} || ptr != port_sv.data() + port_sv.size() || port_val == 0U || port_val > 65535U) {
        return false;
    }
    port_out = static_cast<uint16_t>(port_val);

    if (const std::size_t tok_pos = rest.find("token="); tok_pos != std::string_view::npos) {
        const std::size_t tok_start = tok_pos + 6U;
        const std::size_t tok_end = rest.find_first_of(" \r\n", tok_start);
        token_out = std::string((tok_end == std::string_view::npos)
            ? rest.substr(tok_start)
            : rest.substr(tok_start, tok_end - tok_start));
    }
    return true;
}

std::optional<std::pair<int, std::string>> http_get_loopback(uint16_t port,
                                                             const std::string& path,
                                                             const std::string& bearer_token) {
    UniqueSocket s(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (s.sock == INVALID_SOCKET) {
        return std::nullopt;
    }

    const DWORD timeout_ms = 1500U;
    ::setsockopt(s.sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    ::setsockopt(s.sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        return std::nullopt;
    }
    if (::connect(s.sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        return std::nullopt;
    }

    std::string req = "GET " + path + " HTTP/1.1\r\n"
                      "Host: 127.0.0.1:" + std::to_string(port) + "\r\n"
                      "Connection: close\r\n";
    if (!bearer_token.empty()) {
        req.append("Authorization: Bearer " + bearer_token + "\r\n");
    }
    req.append("\r\n");

    std::size_t sent_total = 0;
    while (sent_total < req.size()) {
        const int sent = ::send(s.sock, req.data() + sent_total,
                                static_cast<int>(req.size() - sent_total), 0);
        if (sent <= 0) {
            return std::nullopt;
        }
        sent_total += static_cast<std::size_t>(sent);
    }

    std::string resp;
    char buf[4096]{};
    for (;;) {
        const int n = ::recv(s.sock, buf, static_cast<int>(sizeof(buf)), 0);
        if (n <= 0) {
            break;
        }
        resp.append(buf, static_cast<std::size_t>(n));
        if (resp.size() > 4U * 1024U * 1024U) {
            break;
        }
    }

    const std::size_t sp1 = resp.find(' ');
    if (sp1 == std::string::npos || sp1 + 4U > resp.size()) {
        return std::nullopt;
    }
    int status = 0;
    const auto [ptr, ec] = std::from_chars(resp.data() + sp1 + 1U, resp.data() + sp1 + 4U, status);
    if (ec != std::errc{}) {
        return std::nullopt;
    }
    (void)ptr;
    const std::size_t body_sep = resp.find("\r\n\r\n");
    std::string body = (body_sep == std::string::npos) ? std::string{} : resp.substr(body_sep + 4U);
    return std::make_pair(status, std::move(body));
}

bool wait_for_ready_pipe(HANDLE read_pipe,
                         HANDLE child_proc,
                         uint16_t& port_out,
                         std::string& token_out,
                         std::chrono::seconds max_wait) {
    const auto deadline = std::chrono::steady_clock::now() + max_wait;
    std::string pending;
    char buf[512]{};

    while (std::chrono::steady_clock::now() < deadline &&
           !g_stop_requested.load(std::memory_order_acquire)) {
        DWORD available = 0;
        if (::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr) && available > 0U) {
            DWORD read_bytes = 0;
            const DWORD to_read = (available < sizeof(buf)) ? available : static_cast<DWORD>(sizeof(buf));
            if (::ReadFile(read_pipe, buf, to_read, &read_bytes, nullptr) && read_bytes > 0U) {
                pending.append(buf, read_bytes);
                std::size_t nl = std::string::npos;
                while ((nl = pending.find('\n')) != std::string::npos) {
                    std::string line = pending.substr(0, nl);
                    pending.erase(0, nl + 1U);
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    if (parse_ready_line(line, port_out, token_out)) {
                        return true;
                    }
                }
            }
        } else {
            if (::WaitForSingleObject(child_proc, 0) == WAIT_OBJECT_0) {
                return false; // Child exited prematurely before printing READY line.
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    }
    return false;
}

void drain_pipe_bg(UniqueHandle pipe) {
    std::thread([p = std::move(pipe)]() mutable {
        char buf[512]{};
        DWORD read_bytes = 0;
        while (p.valid() && ::ReadFile(p.handle, buf, sizeof(buf), &read_bytes, nullptr) &&
               read_bytes > 0U) {
        }
    }).detach();
}

struct LauncherOptions {
    bool sandbox{true};
    bool smoke_test{false};
    bool mcp_arm{false};
    std::string static_dir;
    std::string profiles_dir;
};

} // namespace

int main(int argc, char* argv[]) {
    LauncherOptions opts{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--no-sandbox") {
            opts.sandbox = false;
        } else if (arg == "--sandbox") {
            opts.sandbox = true;
        } else if (arg == "--smoke-test") {
            opts.smoke_test = true;
        } else if (arg == "--mcp-arm") {
            opts.mcp_arm = true;
        } else if (arg == "--static" && i + 1 < argc) {
            opts.static_dir = argv[++i];
        } else if (arg == "--profiles" && i + 1 < argc) {
            opts.profiles_dir = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout
                << "RF Lab Studio Launcher v2.0.0\n"
                << "Usage: rflab-studio [--sandbox|--no-sandbox] [--smoke-test] "
                << "[--mcp-arm] [--static <dir>] [--profiles <dir>]\n";
            return 0;
        }
    }

    ::SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    WsaGuard wsa;
    if (!wsa.ok) {
        std::cerr << "[rflab-studio] Failed to initialize WinSock2.\n";
        return 1;
    }

    const auto dir_opt = exe_directory();
    if (!dir_opt.has_value()) {
        std::cerr << "[rflab-studio] Failed to determine executable directory.\n";
        return 1;
    }

    const std::filesystem::path server_exe = *dir_opt / L"rflab-server.exe";
    std::error_code ec;
    if (!std::filesystem::exists(server_exe, ec)) {
        std::cerr << "[rflab-studio] Missing rflab-server.exe next to rflab-studio.exe: "
                  << server_exe.string() << "\n";
        return 1;
    }

    const std::string generated_token = generate_token_hex(32);
    if (generated_token.size() != 64U) {
        std::cerr << "[rflab-studio] Failed to generate 256-bit CSPRNG session token.\n";
        return 1;
    }

    // Create kill-on-close Job Object so child rflab-server.exe can never orphan on crash.
    UniqueHandle job(::CreateJobObjectW(nullptr, nullptr));
    if (job.valid()) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ::SetInformationJobObject(job.handle, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    // Anonymous pipe for reading RFLAB_SERVER_READY port=<p> token=<t>
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE raw_read = nullptr;
    HANDLE raw_write = nullptr;
    if (!::CreatePipe(&raw_read, &raw_write, &sa, 0)) {
        std::cerr << "[rflab-studio] Failed to create stdout pipe.\n";
        return 1;
    }
    UniqueHandle read_pipe(raw_read);
    UniqueHandle write_pipe(raw_write);
    ::SetHandleInformation(read_pipe.handle, HANDLE_FLAG_INHERIT, 0);

    std::vector<std::wstring> server_args = {
        server_exe.wstring(),
        L"--port", L"0"
    };
    if (opts.sandbox) {
        server_args.push_back(L"--sandbox");
    }
    if (opts.mcp_arm) {
        server_args.push_back(L"--mcp-arm");
    }
    if (!opts.static_dir.empty()) {
        server_args.push_back(L"--static");
        server_args.push_back(utf8_to_wide(opts.static_dir));
    } else {
        for (const auto& rel : {std::filesystem::path(L"studio"),
                                std::filesystem::path(L"..") / L".." / L"apps" / L"rflab-studio" / L"dist"}) {
            const auto cand = (*dir_opt / rel).lexically_normal();
            if (std::filesystem::exists(cand, ec) && std::filesystem::is_directory(cand, ec)) {
                server_args.push_back(L"--static");
                server_args.push_back(cand.wstring());
                break;
            }
        }
    }
    if (!opts.profiles_dir.empty()) {
        server_args.push_back(L"--profiles");
        server_args.push_back(utf8_to_wide(opts.profiles_dir));
    } else {
        for (const auto& rel : {std::filesystem::path(L"profiles"),
                                std::filesystem::path(L"..") / L".." / L"profiles"}) {
            const auto cand = (*dir_opt / rel).lexically_normal();
            if (std::filesystem::exists(cand, ec) && std::filesystem::is_directory(cand, ec)) {
                server_args.push_back(L"--profiles");
                server_args.push_back(cand.wstring());
                break;
            }
        }
    }

    // Pass session token via environment block instead of command line arguments.
    std::vector<wchar_t> env_block = build_child_env_with_token(generated_token);

    std::wstring cmdline = build_command_line(server_args);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe.handle;
    si.hStdError = ::GetStdHandle(STD_ERROR_HANDLE);
    si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    const BOOL spawned = ::CreateProcessW(
        server_exe.c_str(),
        cmdline.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT,
        env_block.data(),
        dir_opt->c_str(),
        &si,
        &pi);

    // Close write end in parent immediately so EOF/pipe handling behaves properly.
    write_pipe.reset();

    if (!spawned) {
        std::cerr << "[rflab-studio] CreateProcessW failed for rflab-server.exe (err="
                  << ::GetLastError() << ").\n";
        return 1;
    }

    UniqueHandle server_proc(pi.hProcess);
    UniqueHandle server_thread(pi.hThread);
    const DWORD server_pid = pi.dwProcessId;
    if (job.valid()) {
        ::AssignProcessToJobObject(job.handle, server_proc.handle);
    }

    auto shutdown_server = [&]() noexcept {
        if (server_proc.valid()) {
            // Request graceful safety teardown first via CTRL_BREAK_EVENT.
            ::GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, server_pid);
            if (::WaitForSingleObject(server_proc.handle, 2000) == WAIT_TIMEOUT) {
                ::TerminateProcess(server_proc.handle, 0);
                ::WaitForSingleObject(server_proc.handle, 3000);
            }
            server_proc.reset();
        }
    };

    uint16_t bound_port = 0;
    std::string ready_token;
    if (!wait_for_ready_pipe(read_pipe.handle, server_proc.handle,
                             bound_port, ready_token, std::chrono::seconds(20))) {
        std::cerr << "[rflab-studio] Timed out waiting for RFLAB_SERVER_READY from rflab-server.exe.\n";
        shutdown_server();
        return 1;
    }

    const std::string active_token = ready_token.empty() ? generated_token : ready_token;
    drain_pipe_bg(std::move(read_pipe));

    // Poll /api/health until ready
    bool healthy = false;
    const auto health_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < health_deadline &&
           !g_stop_requested.load(std::memory_order_acquire)) {
        const auto res = http_get_loopback(bound_port, "/api/health", "");
        if (res.has_value() && res->first == 200 && res->second.find("healthy") != std::string::npos) {
            healthy = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!healthy) {
        std::cerr << "[rflab-studio] Health probe failed on http://127.0.0.1:"
                  << bound_port << "/api/health.\n";
        shutdown_server();
        return 1;
    }

    if (opts.smoke_test) {
        const auto state_res = http_get_loopback(bound_port, "/api/state", active_token);
        if (!state_res.has_value() || state_res->first != 200) {
            std::cerr << "[rflab-studio] Smoke test failed: /api/state returned "
                      << (state_res.has_value() ? std::to_string(state_res->first) : "no response")
                      << "\n";
            shutdown_server();
            return 1;
        }
        std::cout << "[rflab-studio] Smoke test passed: http://127.0.0.1:"
                  << bound_port << " (/api/health=200, /api/state=200, token verified)\n";
        shutdown_server();
        return 0;
    }

    const std::wstring url = utf8_to_wide(
        "http://127.0.0.1:" + std::to_string(bound_port) + "/?token=" + active_token);

    bool launched_edge = false;
    if (const auto edge_path = find_msedge_path()) {
        std::wstring profile_dir;
        if (const auto local = get_env_wide(L"LocalAppData")) {
            const std::filesystem::path pd = std::filesystem::path(*local) / L"RF-Lab" / L"WebViewProfile";
            std::filesystem::create_directories(pd, ec);
            profile_dir = pd.wstring();
        }

        std::vector<std::wstring> edge_args = {
            edge_path->wstring(),
            L"--app=" + url,
            L"--window-size=1520,940",
            L"--no-first-run",
            L"--no-default-browser-check"
        };
        if (!profile_dir.empty()) {
            edge_args.push_back(L"--user-data-dir=" + profile_dir);
        }

        std::wstring edge_cmd = build_command_line(edge_args);
        STARTUPINFOW esi{};
        esi.cb = sizeof(esi);
        PROCESS_INFORMATION epi{};
        if (::CreateProcessW(edge_path->c_str(), edge_cmd.data(), nullptr, nullptr,
                             FALSE, 0, nullptr, nullptr, &esi, &epi)) {
            launched_edge = true;
            UniqueHandle edge_proc(epi.hProcess);
            UniqueHandle edge_thread(epi.hThread);

            std::cout << "[rflab-studio] Launched Edge App Mode on http://127.0.0.1:"
                      << bound_port << "\n";

            while (!g_stop_requested.load(std::memory_order_acquire)) {
                const DWORD wait_edge = ::WaitForSingleObject(edge_proc.handle, 200);
                if (wait_edge == WAIT_OBJECT_0) {
                    break;
                }
                if (::WaitForSingleObject(server_proc.handle, 0) == WAIT_OBJECT_0) {
                    break;
                }
            }
        }
    }

    if (!launched_edge) {
        std::cout << "[rflab-studio] Edge not found; opening default browser to http://127.0.0.1:"
                  << bound_port << "\n"
                  << "Press Ctrl+C to stop RF Lab Studio.\n";
        ::ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);

        while (!g_stop_requested.load(std::memory_order_acquire)) {
            if (::WaitForSingleObject(server_proc.handle, 250) == WAIT_OBJECT_0) {
                break;
            }
        }
    }

    shutdown_server();
    return 0;
}

#else

int main() {
    std::cerr << "[rflab-studio] Native Edge WebView2 launcher is implemented for Windows.\n";
    return 1;
}

#endif
