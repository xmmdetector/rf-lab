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
#endif

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/core/types.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& tag) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("rflab_srv_test_" + tag + "_" + std::to_string(rflab::current_timestamp_ms()) +
                "_" + std::to_string(id));
        std::filesystem::create_directories(dir_);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    [[nodiscard]] std::string path() const { return dir_.string(); }
    [[nodiscard]] std::string file(const std::string& name) const {
        return (dir_ / name).string();
    }

private:
    std::filesystem::path dir_;
};

std::string to_lower_copy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

std::string trim_ows(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r')) {
        sv.remove_prefix(1U);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r')) {
        sv.remove_suffix(1U);
    }
    return std::string(sv);
}

void assert_no_raw_scpi_tools(const nlohmann::json& tools) {
    REQUIRE(tools.is_array());
    REQUIRE(tools.size() == 13U);
    for (const auto& t : tools) {
        const std::string name = to_lower_copy(t.value("name", std::string{}));
        INFO("Inspecting MCP tool: " << name);
        REQUIRE(name != "write_scpi");
        REQUIRE(name != "raw_scpi");
        REQUIRE(name != "send_command");
        REQUIRE(name.find("scpi") == std::string::npos);
    }
}

#ifdef _WIN32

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
    WsaGuard(const WsaGuard&) = delete;
    WsaGuard& operator=(const WsaGuard&) = delete;
};

struct HttpRawResponse {
    int status{0};
    std::unordered_map<std::string, std::string> headers;
    std::string body;

    [[nodiscard]] std::string header(const std::string& lower_key) const {
        if (const auto it = headers.find(lower_key); it != headers.end()) {
            return it->second;
        }
        return {};
    }
};

bool send_all(SOCKET s, std::string_view data) noexcept {
    std::size_t sent_total = 0U;
    while (sent_total < data.size()) {
        const int chunk = static_cast<int>(std::min<std::size_t>(data.size() - sent_total, 65536U));
        const int n = ::send(s, data.data() + sent_total, chunk, 0);
        if (n <= 0) {
            return false;
        }
        sent_total += static_cast<std::size_t>(n);
    }
    return true;
}

HttpRawResponse send_raw_http(uint16_t port,
                              const std::string& method,
                              const std::string& target,
                              const std::vector<std::pair<std::string, std::string>>& headers,
                              const std::string& body = "") {
    HttpRawResponse resp{};
    SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE(sock != INVALID_SOCKET);

    struct SockGuard {
        SOCKET s;
        ~SockGuard() noexcept {
            if (s != INVALID_SOCKET) {
                ::closesocket(s);
            }
        }
    } guard{sock};

    const DWORD timeout_ms = 20000U;
    ::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
    ::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    REQUIRE(::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    REQUIRE(::connect(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);

    std::string raw;
    raw.reserve(256U + body.size());
    raw.append(method).push_back(' ');
    raw.append(target).append(" HTTP/1.1\r\n");

    bool has_host = false;
    bool has_conn = false;
    bool has_cl = false;
    for (const auto& [k, v] : headers) {
        const std::string lk = to_lower_copy(k);
        if (lk == "host") has_host = true;
        if (lk == "connection") has_conn = true;
        if (lk == "content-length") has_cl = true;
        raw.append(k).append(": ").append(v).append("\r\n");
    }
    if (!has_host) {
        raw.append("Host: 127.0.0.1:").append(std::to_string(port)).append("\r\n");
    }
    if (!has_conn) {
        raw.append("Connection: close\r\n");
    }
    if (!body.empty() && !has_cl) {
        raw.append("Content-Length: ").append(std::to_string(body.size())).append("\r\n");
    }
    raw.append("\r\n").append(body);

    REQUIRE(send_all(sock, raw));

    std::string buf;
    char tmp[4096]{};
    for (;;) {
        const int n = ::recv(sock, tmp, static_cast<int>(sizeof(tmp)), 0);
        if (n <= 0) {
            break;
        }
        buf.append(tmp, static_cast<std::size_t>(n));
    }

    const std::size_t hdr_end = buf.find("\r\n\r\n");
    REQUIRE(hdr_end != std::string::npos);

    const std::string_view hdr_block(buf.data(), hdr_end);
    resp.body = buf.substr(hdr_end + 4U);

    const std::size_t first_eol = hdr_block.find("\r\n");
    const std::string_view status_line = (first_eol == std::string_view::npos)
        ? hdr_block
        : hdr_block.substr(0U, first_eol);
    const std::size_t sp1 = status_line.find(' ');
    REQUIRE(sp1 != std::string_view::npos);
    const std::size_t sp2 = status_line.find(' ', sp1 + 1U);
    const std::string_view code_sv = (sp2 == std::string_view::npos)
        ? status_line.substr(sp1 + 1U)
        : status_line.substr(sp1 + 1U, sp2 - sp1 - 1U);
    const auto [ptr, ec] = std::from_chars(code_sv.data(), code_sv.data() + code_sv.size(), resp.status);
    REQUIRE(ec == std::errc{});
    REQUIRE(ptr == code_sv.data() + code_sv.size());

    if (first_eol != std::string_view::npos) {
        std::size_t pos = first_eol + 2U;
        while (pos < hdr_block.size()) {
            const std::size_t next = hdr_block.find("\r\n", pos);
            const std::string_view line = (next == std::string_view::npos)
                ? hdr_block.substr(pos)
                : hdr_block.substr(pos, next - pos);
            if (const std::size_t colon = line.find(':'); colon != std::string_view::npos) {
                resp.headers[to_lower_copy(trim_ows(line.substr(0U, colon)))] =
                    trim_ows(line.substr(colon + 1U));
            }
            if (next == std::string_view::npos) {
                break;
            }
            pos = next + 2U;
        }
    }

    return resp;
}

std::string quote_win_arg(const std::string& arg) {
    if (arg.find_first_of(" \t\"") == std::string::npos) {
        return arg;
    }
    std::string out = "\"";
    for (char c : arg) {
        if (c == '"') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

void close_handle_safe(HANDLE& h) noexcept {
    if (h != nullptr && h != INVALID_HANDLE_VALUE) {
        ::CloseHandle(h);
        h = nullptr;
    }
}

class ChildServerProcess {
public:
    ChildServerProcess() = default;
    ~ChildServerProcess() { terminate(); }

    ChildServerProcess(const ChildServerProcess&) = delete;
    ChildServerProcess& operator=(const ChildServerProcess&) = delete;

    bool start(const std::string& exe_path,
               const std::vector<std::string>& args,
               bool pipe_stdin) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE stdout_write = nullptr;
        if (!::CreatePipe(&stdout_read_, &stdout_write, &sa, 0)) {
            return false;
        }
        ::SetHandleInformation(stdout_read_, HANDLE_FLAG_INHERIT, 0);

        HANDLE stdin_read = nullptr;
        if (pipe_stdin) {
            if (!::CreatePipe(&stdin_read, &stdin_write_, &sa, 0)) {
                close_handle_safe(stdout_read_);
                close_handle_safe(stdout_write);
                return false;
            }
            ::SetHandleInformation(stdin_write_, HANDLE_FLAG_INHERIT, 0);
        }

        // Redirect stderr to NUL so child log output never fills a pipe buffer.
        HANDLE nul_err = ::CreateFileA(
            "NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
            &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (nul_err == INVALID_HANDLE_VALUE) {
            nul_err = nullptr;
        }

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = stdout_write;
        si.hStdError = nul_err ? nul_err : stdout_write;
        si.hStdInput = pipe_stdin ? stdin_read : ::GetStdHandle(STD_INPUT_HANDLE);

        std::string cmd = quote_win_arg(exe_path);
        for (const auto& a : args) {
            cmd.push_back(' ');
            cmd.append(quote_win_arg(a));
        }
        std::vector<char> cmd_buf(cmd.begin(), cmd.end());
        cmd_buf.push_back('\0');

        PROCESS_INFORMATION pi{};
        const BOOL ok = ::CreateProcessA(
            exe_path.c_str(),
            cmd_buf.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &si,
            &pi);

        close_handle_safe(stdout_write);
        close_handle_safe(stdin_read);
        close_handle_safe(nul_err);

        if (!ok) {
            close_handle_safe(stdout_read_);
            close_handle_safe(stdin_write_);
            return false;
        }

        process_ = pi.hProcess;
        thread_ = pi.hThread;
        return true;
    }

    bool write_stdin(std::string_view data) const {
        if (!stdin_write_) {
            return false;
        }
        std::size_t off = 0U;
        while (off < data.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - off, 65536U));
            DWORD written = 0;
            if (!::WriteFile(stdin_write_, data.data() + off, chunk, &written, nullptr) || written == 0) {
                return false;
            }
            off += static_cast<std::size_t>(written);
        }
        return true;
    }

    void close_stdin() noexcept {
        close_handle_safe(stdin_write_);
    }

    bool read_ready_line(std::string& out_line, int timeout_ms = 10000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        std::string accum;
        char buf[1024]{};

        while (std::chrono::steady_clock::now() < deadline) {
            DWORD avail = 0;
            if (::PeekNamedPipe(stdout_read_, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                const DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
                DWORD got = 0;
                if (::ReadFile(stdout_read_, buf, to_read, &got, nullptr) && got > 0) {
                    accum.append(buf, got);
                    std::size_t pos = 0U;
                    for (;;) {
                        const std::size_t eol = accum.find('\n', pos);
                        if (eol == std::string::npos) {
                            break;
                        }
                        std::string line = accum.substr(pos, eol - pos);
                        if (!line.empty() && line.back() == '\r') {
                            line.pop_back();
                        }
                        if (line.find("RFLAB_SERVER_READY") != std::string::npos) {
                            out_line = std::move(line);
                            return true;
                        }
                        pos = eol + 1U;
                    }
                    if (pos > 0U) {
                        accum.erase(0U, pos);
                    }
                }
            } else {
                if (process_ && ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        return false;
    }

    std::string read_all_stdout(int timeout_ms = 10000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        std::string out;
        char buf[4096]{};

        while (std::chrono::steady_clock::now() < deadline) {
            DWORD avail = 0;
            if (::PeekNamedPipe(stdout_read_, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                const DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
                DWORD got = 0;
                if (::ReadFile(stdout_read_, buf, to_read, &got, nullptr) && got > 0) {
                    out.append(buf, got);
                    continue;
                }
            }
            if (process_ && ::WaitForSingleObject(process_, 0) == WAIT_OBJECT_0) {
                // Drain any remaining bytes flushed right before exit.
                while (::PeekNamedPipe(stdout_read_, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                    const DWORD to_read = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
                    DWORD got = 0;
                    if (!::ReadFile(stdout_read_, buf, to_read, &got, nullptr) || got == 0) {
                        break;
                    }
                    out.append(buf, got);
                }
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        return out;
    }

    void terminate() noexcept {
        close_handle_safe(stdin_write_);
        if (process_) {
            if (::WaitForSingleObject(process_, 0) == WAIT_TIMEOUT) {
                ::TerminateProcess(process_, 0);
                ::WaitForSingleObject(process_, 3000);
            }
        }
        close_handle_safe(stdout_read_);
        close_handle_safe(thread_);
        close_handle_safe(process_);
    }

private:
    HANDLE process_{nullptr};
    HANDLE thread_{nullptr};
    HANDLE stdout_read_{nullptr};
    HANDLE stdin_write_{nullptr};
};

std::pair<uint16_t, std::string> parse_ready_line(const std::string& line) {
    const std::string port_key = "port=";
    const std::string tok_key = "token=";

    const std::size_t p_pos = line.find(port_key);
    const std::size_t t_pos = line.find(tok_key);
    REQUIRE(p_pos != std::string::npos);
    REQUIRE(t_pos != std::string::npos);

    const std::size_t p_start = p_pos + port_key.size();
    const std::size_t p_end = line.find(' ', p_start);
    const std::string port_str = (p_end == std::string::npos)
        ? line.substr(p_start)
        : line.substr(p_start, p_end - p_start);

    uint16_t port = 0;
    const auto [ptr, ec] = std::from_chars(port_str.data(), port_str.data() + port_str.size(), port);
    REQUIRE(ec == std::errc{});
    REQUIRE(ptr == port_str.data() + port_str.size());
    REQUIRE(port > 0U);

    const std::size_t t_start = t_pos + tok_key.size();
    const std::size_t t_end = line.find(' ', t_start);
    const std::string token = (t_end == std::string::npos)
        ? line.substr(t_start)
        : line.substr(t_start, t_end - t_start);
    REQUIRE(!token.empty());

    return {port, token};
}

nlohmann::json mcp_http_post(uint16_t port,
                             const std::string& token,
                             const nlohmann::json& rpc_req) {
    const auto resp = send_raw_http(
        port, "POST", "/mcp",
        {
            {"Authorization", "Bearer " + token},
            {"Content-Type", "application/json"}
        },
        rpc_req.dump());
    REQUIRE(resp.status == 200);
    return nlohmann::json::parse(resp.body);
}

#endif // _WIN32

} // namespace

#ifdef _WIN32

TEST_CASE("rflab-server enforces HTTP security controls and MCP HTTP arming/safety ceilings",
          "[integration][security][mcp]") {
    WsaGuard wsa;
    REQUIRE(wsa.ok);

    const std::string server_exe = std::string(RFLAB_BIN_DIR) + "/rflab-server.exe";
    REQUIRE(std::filesystem::exists(server_exe));

    ScopedTempDir static_dir("static");
    {
        std::ofstream ifs(static_dir.file("index.html"), std::ios::binary);
        ifs << "<!doctype html><html><body>RF Lab Test Static</body></html>\n";
    }

    ChildServerProcess server;
    REQUIRE(server.start(
        server_exe,
        {"--port", "0", "--profiles", RFLAB_PROFILES_DIR, "--static", static_dir.path()},
        /*pipe_stdin=*/false));

    std::string ready_line;
    REQUIRE(server.read_ready_line(ready_line, 10000));
    const auto [port, token] = parse_ready_line(ready_line);
    const std::string auth_hdr = "Bearer " + token;

    // 1. Unauthenticated health endpoint & security headers
    {
        const auto resp = send_raw_http(port, "GET", "/api/health", {});
        REQUIRE(resp.status == 200);
        REQUIRE(resp.header("x-content-type-options") == "nosniff");
        REQUIRE(resp.header("x-frame-options") == "DENY");
        const auto j = nlohmann::json::parse(resp.body);
        REQUIRE(j.value("ok", false));
        REQUIRE(j.value("status", std::string{}) == "healthy");
    }

    // 2. Auth enforcement (missing & wrong bearer token)
    {
        const auto no_tok = send_raw_http(port, "GET", "/api/state", {});
        REQUIRE(no_tok.status == 401);
        REQUIRE(no_tok.header("x-content-type-options") == "nosniff");
        REQUIRE(no_tok.header("x-frame-options") == "DENY");

        const auto bad_tok = send_raw_http(
            port, "GET", "/api/state", {{"Authorization", "Bearer 0000deadbeef"}});
        REQUIRE(bad_tok.status == 401);
    }

    // 3. CSRF Origin & DNS-rebinding Host rejections
    {
        const auto evil_origin = send_raw_http(
            port, "GET", "/api/state",
            {{"Authorization", auth_hdr}, {"Origin", "https://evil.attacker.com"}});
        REQUIRE(evil_origin.status == 403);

        const auto null_origin = send_raw_http(
            port, "GET", "/api/state",
            {{"Authorization", auth_hdr}, {"Origin", "null"}});
        REQUIRE(null_origin.status == 403);

        const auto rebind_host = send_raw_http(
            port, "GET", "/api/state",
            {{"Authorization", auth_hdr}, {"Host", "attacker.com:1234"}});
        REQUIRE(rebind_host.status == 403);

        // Wrong loopback port on Origin must also be rejected (strict port match)
        const uint16_t wrong_port = (port == 65535U) ? 65534U : static_cast<uint16_t>(port + 1U);
        const auto wrong_port_origin = send_raw_http(
            port, "GET", "/api/state",
            {{"Authorization", auth_hdr},
             {"Origin", "http://127.0.0.1:" + std::to_string(wrong_port)}});
        REQUIRE(wrong_port_origin.status == 403);

        // Query-string token on SSE /api/events must be rejected (Bearer header only)
        const auto sse_qtok = send_raw_http(
            port, "GET", "/api/events?token=" + token, {});
        REQUIRE(sse_qtok.status == 401);

        // Request smuggling hardening: Transfer-Encoding -> 501, duplicate Host -> 400
        const auto te_resp = send_raw_http(
            port, "POST", "/api/abort",
            {{"Authorization", auth_hdr}, {"Transfer-Encoding", "chunked"}},
            "0\r\n\r\n");
        REQUIRE(te_resp.status == 501);

        const auto dup_host = send_raw_http(
            port, "GET", "/api/health",
            {{"Host", "127.0.0.1:" + std::to_string(port)},
             {"Host", "127.0.0.1:" + std::to_string(port)}});
        REQUIRE(dup_host.status == 400);
    }

    // 4. Static path traversal jail (raw and percent-encoded)
    {
        const auto trav_raw = send_raw_http(port, "GET", "/../../CMakeLists.txt", {});
        REQUIRE(trav_raw.status != 200);
        REQUIRE((trav_raw.status == 403 || trav_raw.status == 404));
        REQUIRE(trav_raw.body.find("project(rf_lab") == std::string::npos);

        const auto trav_enc = send_raw_http(port, "GET", "/%2e%2e/%2e%2e/CMakeLists.txt", {});
        REQUIRE(trav_enc.status != 200);
        REQUIRE((trav_enc.status == 403 || trav_enc.status == 404));
        REQUIRE(trav_enc.body.find("project(rf_lab") == std::string::npos);

        const auto idx = send_raw_http(port, "GET", "/", {});
        REQUIRE(idx.status == 200);
        REQUIRE(idx.header("x-content-type-options") == "nosniff");
        REQUIRE(idx.header("x-frame-options") == "DENY");
        const std::string csp = idx.header("content-security-policy");
        REQUIRE(csp.find("script-src 'self'") != std::string::npos);
        REQUIRE(csp.find("script-src 'self' 'unsafe-inline'") == std::string::npos);
        REQUIRE(csp.find("frame-ancestors 'none'") != std::string::npos);
        REQUIRE(idx.body.find("RF Lab Test Static") != std::string::npos);
    }

    // 5. Authenticated sandbox startup, 200+ profiles, synchronous preset sweep, and export path jail
    {
        const auto sb = send_raw_http(
            port, "POST", "/api/bench/sandbox/start",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            "{}");
        REQUIRE(sb.status == 200);
        const auto sb_json = nlohmann::json::parse(sb.body);
        REQUIRE(sb_json.value("ok", false));

        const auto profs = send_raw_http(
            port, "GET", "/api/profiles", {{"Authorization", auth_hdr}});
        REQUIRE(profs.status == 200);
        const auto profs_json = nlohmann::json::parse(profs.body);
        REQUIRE(profs_json.value("total", 0) >= 200);
        REQUIRE(profs_json.value("count", 0) >= 200);

        const auto sweep = send_raw_http(
            port, "POST", "/api/sweep/run",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            R"({"preset_id":"fast_pa_core","sync":true})");
        REQUIRE(sweep.status == 200);
        const auto sweep_json = nlohmann::json::parse(sweep.body);
        REQUIRE(sweep_json.value("ok", false));
        REQUIRE(sweep_json["run"]["output"]["evaluations"].is_array());
        REQUIRE(!sweep_json["run"]["output"]["evaluations"].empty());

        const uint64_t run_id_num = sweep_json["run"].value("run_id", uint64_t{0});
        REQUIRE(run_id_num > 0U);
        const std::string run_id = std::to_string(run_id_num);

        // Export path jail must reject absolute Windows paths, rooted backslash paths, and traversal
        const auto exp_abs = send_raw_http(
            port, "POST", "/api/runs/" + run_id + "/export",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            R"({"output_dir":"C:\\Windows\\Temp\\pwn"})");
        REQUIRE((exp_abs.status == 400 || exp_abs.status == 403));

        const auto exp_bs = send_raw_http(
            port, "POST", "/api/runs/" + run_id + "/export",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            R"({"output_dir":"\\Windows\\Temp\\pwn"})");
        REQUIRE((exp_bs.status == 400 || exp_bs.status == 403));

        const auto exp_trav = send_raw_http(
            port, "POST", "/api/runs/" + run_id + "/export",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            R"({"output_dir":"../escape"})");
        REQUIRE((exp_trav.status == 400 || exp_trav.status == 403));
    }

    // 6. MCP JSON-RPC 2.0 over POST /mcp
    {
        const auto init_resp = mcp_http_post(port, token, {
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "initialize"},
            {"params", {
                {"protocolVersion", "2024-11-05"},
                {"clientInfo", {{"name", "rflab-catch2"}, {"version", "1.0"}}}
            }}
        });
        REQUIRE(init_resp["result"]["protocolVersion"] == "2024-11-05");

        const auto list_resp = mcp_http_post(port, token, {
            {"jsonrpc", "2.0"},
            {"id", 2},
            {"method", "tools/list"},
            {"params", nlohmann::json::object()}
        });
        assert_no_raw_scpi_tools(list_resp["result"]["tools"]);

        // Disarmed: read-only tools succeed
        const auto prof_call = mcp_http_post(port, token, {
            {"jsonrpc", "2.0"},
            {"id", 3},
            {"method", "tools/call"},
            {"params", {{"name", "rflab_list_profiles"}, {"arguments", nlohmann::json::object()}}}
        });
        REQUIRE(!prof_call["result"].value("isError", true));
        const auto prof_payload = nlohmann::json::parse(
            prof_call["result"]["content"][0]["text"].get<std::string>());
        REQUIRE(prof_payload.value("total", 0) >= 200);

        const auto scan_call = mcp_http_post(port, token, {
            {"jsonrpc", "2.0"},
            {"id", 4},
            {"method", "tools/call"},
            {"params", {{"name", "rflab_scan_capabilities"}, {"arguments", nlohmann::json::object()}}}
        });
        REQUIRE(!scan_call["result"].value("isError", true));
        const auto scan_payload = nlohmann::json::parse(
            scan_call["result"]["content"][0]["text"].get<std::string>());
        REQUIRE(scan_payload["measurements"].size() == 14U);

        // Disarmed: actuation tool MUST be denied and recorded in /api/audit
        const auto blocked_call = mcp_http_post(port, token, {
            {"jsonrpc", "2.0"},
            {"id", 5},
            {"method", "tools/call"},
            {"params", {
                {"name", "rflab_run_sweep_plan"},
                {"arguments", {{"preset_id", "fast_pa_core"}}}
            }}
        });
        REQUIRE(blocked_call["result"].value("isError", false));
        const std::string err_text =
            blocked_call["result"]["content"][0]["text"].get<std::string>();
        REQUIRE(err_text.find("mcp_armed_for_rf") != std::string::npos);

        const auto audit_resp = send_raw_http(
            port, "GET", "/api/audit?limit=100", {{"Authorization", auth_hdr}});
        REQUIRE(audit_resp.status == 200);
        const auto audit_json = nlohmann::json::parse(audit_resp.body);
        bool saw_denial = false;
        for (const auto& entry : audit_json["entries"]) {
            if (entry.value("actor", std::string{}) == "mcp" &&
                entry.value("action", std::string{}) == "rflab_run_sweep_plan" &&
                !entry.value("allowed", true)) {
                saw_denial = true;
                break;
            }
        }
        REQUIRE(saw_denial);

        // Arm MCP and verify hard RF ceiling clamps dangerous max_source_dbm = 99.0 to <= 25.0 dBm
        const auto arm_resp = send_raw_http(
            port, "POST", "/api/security/mcp-arm",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            R"({"armed":true})");
        REQUIRE(arm_resp.status == 200);
        REQUIRE(nlohmann::json::parse(arm_resp.body).value("mcp_armed_for_rf", false));

        const auto lim_resp = send_raw_http(
            port, "POST", "/api/safety/limits",
            {{"Authorization", auth_hdr}, {"Content-Type", "application/json"}},
            nlohmann::json{
                {"max_source_dbm", 99.0},
                {"max_drain_current_a", 2.0},
                {"max_gate_current_a", 0.05},
                {"max_drain_voltage_v", 32.0},
                {"enforce_pinch_off_sequence", true},
                {"watchdog_poll_ms", 25}
            }.dump());
        REQUIRE(lim_resp.status == 200);
        const auto lim_json = nlohmann::json::parse(lim_resp.body);
        REQUIRE(lim_json.value("ok", false));
        REQUIRE(lim_json["safety_limits"].value("max_source_dbm", 99.0) <= 25.0 + 1e-6);

        const nlohmann::json dangerous_plan = {
            {"name", "MCP Ceiling Clamp Check"},
            {"dut_serial", "CLAMP-TEST-01"},
            {"safety", {
                {"max_source_dbm", 99.0},
                {"max_drain_current_a", 2.0},
                {"max_gate_current_a", 0.05},
                {"max_drain_voltage_v", 32.0},
                {"enforce_pinch_off_sequence", true},
                {"watchdog_poll_ms", 25}
            }},
            {"steps", nlohmann::json::array({
                {
                    {"kind", "CwPowerSweep"},
                    {"name", "Over-Ceiling CW Attempt"},
                    {"start_freq_hz", 2.4e9},
                    {"stop_freq_hz", 2.4e9},
                    {"freq_points", 1},
                    {"start_pin_dbm", 99.0},
                    {"stop_pin_dbm", 99.0},
                    {"power_points", 3},
                    {"enable_power_leveling", false}
                }
            })}
        };

        const auto armed_call = mcp_http_post(port, token, {
            {"jsonrpc", "2.0"},
            {"id", 6},
            {"method", "tools/call"},
            {"params", {
                {"name", "rflab_run_sweep_plan"},
                {"arguments", {{"plan", dangerous_plan}}}
            }}
        });
        REQUIRE(!armed_call["result"].value("isError", true));
        const auto run_payload = nlohmann::json::parse(
            armed_call["result"]["content"][0]["text"].get<std::string>());
        REQUIRE(run_payload.value("ok", false));
        REQUIRE(!run_payload["run"].value("aborted", true));
        const auto& pts = run_payload["run"]["output"]["power_results"][0]["points"];
        REQUIRE(pts.size() == 3U);
        for (const auto& pt : pts) {
            REQUIRE(pt.value("source_set_dbm", 99.0) <= 25.0 + 1e-6);
        }
    }

    server.terminate();
}

TEST_CASE("rflab-server --mcp stdio mode speaks JSON-RPC 2.0 and enforces arm gate",
          "[integration][mcp]") {
    const std::string server_exe = std::string(RFLAB_BIN_DIR) + "/rflab-server.exe";
    REQUIRE(std::filesystem::exists(server_exe));

    ChildServerProcess mcp_proc;
    REQUIRE(mcp_proc.start(
        server_exe,
        {"--mcp", "--profiles", RFLAB_PROFILES_DIR},
        /*pipe_stdin=*/true));

    const std::vector<nlohmann::json> requests = {
        {
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "initialize"},
            {"params", {{"protocolVersion", "2024-11-05"}}}
        },
        {
            {"jsonrpc", "2.0"},
            {"id", 2},
            {"method", "tools/list"},
            {"params", nlohmann::json::object()}
        },
        {
            {"jsonrpc", "2.0"},
            {"id", 3},
            {"method", "tools/call"},
            {"params", {{"name", "rflab_list_profiles"}, {"arguments", nlohmann::json::object()}}}
        },
        {
            {"jsonrpc", "2.0"},
            {"id", 4},
            {"method", "tools/call"},
            {"params", {{"name", "rflab_scan_capabilities"}, {"arguments", nlohmann::json::object()}}}
        },
        {
            {"jsonrpc", "2.0"},
            {"id", 5},
            {"method", "tools/call"},
            {"params", {{"name", "rflab_run_sweep_plan"}, {"arguments", {{"preset_id", "fast_pa_core"}}}}}
        }
    };

    for (const auto& req : requests) {
        const std::string line = req.dump() + "\n";
        REQUIRE(mcp_proc.write_stdin(line));
    }
    mcp_proc.close_stdin();

    const std::string stdout_data = mcp_proc.read_all_stdout(10000);
    std::map<int, nlohmann::json> by_id;
    std::istringstream iss(stdout_data);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        const auto parsed = nlohmann::json::parse(line);
        if (parsed.contains("id") && parsed["id"].is_number_integer()) {
            by_id[parsed["id"].get<int>()] = parsed;
        }
    }

    REQUIRE(by_id.size() == 5U);
    REQUIRE(by_id[1]["result"]["protocolVersion"] == "2024-11-05");
    assert_no_raw_scpi_tools(by_id[2]["result"]["tools"]);

    REQUIRE(!by_id[3]["result"].value("isError", true));
    const auto prof_payload = nlohmann::json::parse(
        by_id[3]["result"]["content"][0]["text"].get<std::string>());
    REQUIRE(prof_payload.value("total", 0) >= 200);

    REQUIRE(!by_id[4]["result"].value("isError", true));
    const auto scan_payload = nlohmann::json::parse(
        by_id[4]["result"]["content"][0]["text"].get<std::string>());
    REQUIRE(scan_payload["measurements"].size() == 14U);

    REQUIRE(by_id[5]["result"].value("isError", false));
    REQUIRE(by_id[5]["result"]["content"][0]["text"].get<std::string>().find("mcp_armed_for_rf") !=
            std::string::npos);

    mcp_proc.terminate();
}

#endif // _WIN32
