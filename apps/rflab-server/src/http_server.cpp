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
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "http_server.hpp"
#include "security.hpp"

#include <rflab/core/json_serialization.hpp>
#include <rflab/engine/sweep_plan.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rflab::server {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSock = INVALID_SOCKET;

void close_sock(NativeSocket s) noexcept {
    if (s != INVALID_SOCKET) {
        ::closesocket(s);
    }
}

void set_sock_rcv_timeout_ms(NativeSocket s, uint32_t ms) noexcept {
    const DWORD tv = static_cast<DWORD>(std::max<uint32_t>(1U, ms));
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}

void set_sock_snd_timeout_ms(NativeSocket s, uint32_t ms) noexcept {
    const DWORD tv = static_cast<DWORD>(std::max<uint32_t>(1U, ms));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}

void set_sock_timeout_ms(NativeSocket s, uint32_t ms) noexcept {
    set_sock_rcv_timeout_ms(s, ms);
    set_sock_snd_timeout_ms(s, ms);
}

struct WsaInitGuard {
    bool initialized{false};
    WsaInitGuard() noexcept {
        WSADATA wsa{};
        if (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            initialized = true;
        }
    }
    ~WsaInitGuard() noexcept {
        if (initialized) {
            ::WSACleanup();
        }
    }
    WsaInitGuard(const WsaInitGuard&) = delete;
    WsaInitGuard& operator=(const WsaInitGuard&) = delete;
};
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidSock = -1;

void close_sock(NativeSocket s) noexcept {
    if (s >= 0) {
        ::close(s);
    }
}

void set_sock_rcv_timeout_ms(NativeSocket s, uint32_t ms) noexcept {
    const uint32_t clamped = std::max<uint32_t>(1U, ms);
    timeval tv{};
    tv.tv_sec = static_cast<long>(clamped / 1000U);
    tv.tv_usec = static_cast<long>((clamped % 1000U) * 1000U);
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}

void set_sock_snd_timeout_ms(NativeSocket s, uint32_t ms) noexcept {
    const uint32_t clamped = std::max<uint32_t>(1U, ms);
    timeval tv{};
    tv.tv_sec = static_cast<long>(clamped / 1000U);
    tv.tv_usec = static_cast<long>((clamped % 1000U) * 1000U);
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void set_sock_timeout_ms(NativeSocket s, uint32_t ms) noexcept {
    set_sock_rcv_timeout_ms(s, ms);
    set_sock_snd_timeout_ms(s, ms);
}

struct WsaInitGuard {
    bool initialized{true};
};
#endif

constexpr std::size_t kMaxHeaderBytes = 65536U;
constexpr std::size_t kMaxHeaderCount = 100U;
constexpr std::size_t kMaxQueryParams = 64U;
constexpr std::size_t kMaxRequestLineBytes = 8192U;
constexpr std::size_t kMaxStaticFileBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxSseQueueSize = 512U;
constexpr std::size_t kMaxSseClients = 12U;
constexpr std::size_t kAbortReservedSlots = 4U;
constexpr auto kHeaderReadDeadline = std::chrono::seconds(5);
constexpr auto kBodyReadDeadline = std::chrono::seconds(15);

std::string safe_json_dump(const nlohmann::json& j) {
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool is_rfc9110_tchar(unsigned char c) noexcept {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
        return true;
    }
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
        case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

bool is_valid_header_name(std::string_view name) noexcept {
    if (name.empty() || name.size() > 128U) {
        return false;
    }
    for (char c : name) {
        if (!is_rfc9110_tchar(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

bool is_valid_header_value(std::string_view val) noexcept {
    for (char c : val) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (uc == '\0' || uc == '\r' || uc == '\n' || (uc < 0x20U && uc != '\t') || uc == 0x7FU) {
            return false;
        }
    }
    return true;
}

bool is_singleton_security_header(std::string_view lower_key) noexcept {
    return lower_key == "host" ||
           lower_key == "origin" ||
           lower_key == "content-length" ||
           lower_key == "transfer-encoding" ||
           lower_key == "authorization" ||
           lower_key == "x-rflab-token";
}

bool apply_remaining_rcv_timeout(NativeSocket sock,
                                 std::chrono::steady_clock::time_point deadline) noexcept {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return false;
    }
    const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
    const uint32_t capped_ms = static_cast<uint32_t>(std::clamp<int64_t>(rem_ms, 1, 5000));
    set_sock_rcv_timeout_ms(sock, capped_ms);
    return true;
}

char to_lower_ascii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string lower_copy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(to_lower_ascii(c));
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

int hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string url_decode_query(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (std::size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '+') {
            out.push_back(' ');
        } else if (sv[i] == '%' && i + 2U < sv.size()) {
            const int hi = hex_val(sv[i + 1U]);
            const int lo = hex_val(sv[i + 2U]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2U;
            } else {
                out.push_back(sv[i]);
            }
        } else {
            out.push_back(sv[i]);
        }
    }
    return out;
}

bool parse_query_string(std::string_view query,
                        std::unordered_map<std::string, std::string>& params) {
    params.clear();
    std::size_t pos = 0;
    std::size_t count = 0;
    while (pos < query.size()) {
        const std::size_t amp = query.find('&', pos);
        const std::string_view pair = (amp == std::string_view::npos)
            ? query.substr(pos)
            : query.substr(pos, amp - pos);
        if (!pair.empty()) {
            if (++count > kMaxQueryParams) {
                return false;
            }
            const std::size_t eq = pair.find('=');
            if (eq == std::string_view::npos) {
                params[url_decode_query(pair)] = "";
            } else {
                params[url_decode_query(pair.substr(0, eq))] = url_decode_query(pair.substr(eq + 1U));
            }
        }
        if (amp == std::string_view::npos) {
            break;
        }
        pos = amp + 1U;
    }
    return true;
}

bool send_all(NativeSocket s, std::string_view data) noexcept {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const std::size_t remaining = data.size() - offset;
        const int chunk = static_cast<int>(std::min<std::size_t>(remaining, 65536U));
        const int sent = ::send(s, data.data() + offset, chunk, 0);
        if (sent <= 0) {
            return false;
        }
        offset += static_cast<std::size_t>(sent);
    }
    return true;
}

const char* status_reason(int code) noexcept {
    switch (code) {
        case 200: return "OK";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 411: return "Length Required";
        case 413: return "Payload Too Large";
        case 500: return "Internal Server Error";
        case 501: return "Not Implemented";
        case 503: return "Service Unavailable";
        default:  return "OK";
    }
}

std::string mime_type_for_path(const std::filesystem::path& p) {
    const std::string ext = lower_copy(p.extension().string());
    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".js" || ext == ".mjs") return "application/javascript; charset=utf-8";
    if (ext == ".css") return "text/css; charset=utf-8";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".json") return "application/json; charset=utf-8";
    if (ext == ".woff2") return "font/woff2";
    if (ext == ".woff") return "font/woff";
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".ico") return "image/x-icon";
    if (ext == ".map") return "application/json; charset=utf-8";
    if (ext == ".txt") return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

bool parse_strict_i64(std::string_view sv, int64_t& out) noexcept {
    if (sv.empty()) {
        return false;
    }
    int64_t value = 0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = value;
    return true;
}

bool parse_strict_u64(std::string_view sv, uint64_t& out) noexcept {
    if (sv.empty()) {
        return false;
    }
    uint64_t value = 0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = value;
    return true;
}

int http_status_for_error(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::InvalidArgument:
        case ErrorCode::ParseError:
        case ErrorCode::TimingViolation:
            return 400;
        case ErrorCode::NotFound:
            return 404;
        case ErrorCode::NotConnected:
        case ErrorCode::CapabilityBlocked:
        case ErrorCode::CalibrationRequired:
            return 409;
        case ErrorCode::SafetyInterlock:
        case ErrorCode::Aborted:
            return 409;
        default:
            return 500;
    }
}

struct HttpRequest {
    std::string method;
    std::string raw_target;
    std::string path;
    std::unordered_map<std::string, std::string> query;
    std::unordered_map<std::string, std::string> headers;
    std::string body;

    [[nodiscard]] std::string header(const std::string& lower_key) const {
        if (const auto it = headers.find(lower_key); it != headers.end()) {
            return it->second;
        }
        return {};
    }
};

struct HttpResponse {
    int status{200};
    std::string content_type{"application/json; charset=utf-8"};
    std::string body;
    bool no_store{true};
    bool is_html{false};
    std::string cors_origin;
    std::vector<std::pair<std::string, std::string>> extra_headers;
};

void send_http_response(NativeSocket s, const HttpResponse& resp) noexcept {
    std::string hdr;
    hdr.reserve(512U);
    hdr.append("HTTP/1.1 ");
    hdr.append(std::to_string(resp.status));
    hdr.push_back(' ');
    hdr.append(status_reason(resp.status));
    hdr.append("\r\nContent-Type: ");
    hdr.append(resp.content_type);
    hdr.append("\r\nContent-Length: ");
    hdr.append(std::to_string(resp.body.size()));
    hdr.append("\r\nConnection: close\r\n");
    hdr.append("X-Content-Type-Options: nosniff\r\n");
    hdr.append("X-Frame-Options: DENY\r\n");
    hdr.append("Referrer-Policy: no-referrer\r\n");
    hdr.append("Cross-Origin-Resource-Policy: same-origin\r\n");
    if (resp.no_store) {
        hdr.append("Cache-Control: no-store\r\n");
    }
    if (resp.is_html) {
        hdr.append("Content-Security-Policy: default-src 'self'; script-src 'self'; "
                   "style-src 'self' 'unsafe-inline'; img-src 'self' data:; font-src 'self' data:; "
                   "connect-src 'self'; base-uri 'none'; object-src 'none'; "
                   "form-action 'self'; frame-ancestors 'none'\r\n");
    }
    if (!resp.cors_origin.empty()) {
        hdr.append("Access-Control-Allow-Origin: ");
        hdr.append(resp.cors_origin);
        hdr.append("\r\nVary: Origin\r\n");
    }
    for (const auto& [k, v] : resp.extra_headers) {
        hdr.append(k);
        hdr.append(": ");
        hdr.append(v);
        hdr.append("\r\n");
    }
    hdr.append("\r\n");
    if (!send_all(s, hdr)) {
        return;
    }
    if (!resp.body.empty()) {
        (void)send_all(s, resp.body);
    }
}

HttpResponse json_response(int status, const nlohmann::json& j, const std::string& origin = {}) {
    HttpResponse r{};
    r.status = status;
    r.content_type = "application/json; charset=utf-8";
    r.body = safe_json_dump(j);
    r.no_store = true;
    r.cors_origin = origin;
    return r;
}

HttpResponse error_response(int status, const std::string& msg, const std::string& origin = {}) {
    return json_response(status, nlohmann::json{{"ok", false}, {"error", msg}}, origin);
}

std::string extract_bearer_or_header_token(const HttpRequest& req) {
    const std::string auth = req.header("authorization");
    if (auth.size() > 7U) {
        const std::string prefix = lower_copy(auth.substr(0, 7U));
        if (prefix == "bearer ") {
            return trim_ows(auth.substr(7U));
        }
    }
    return trim_ows(req.header("x-rflab-token"));
}

struct SseClientQueue {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<StudioEvent> events;
    bool closed{false};

    void push(StudioEvent evt) {
        std::lock_guard<std::mutex> lock(mutex);
        if (closed) {
            return;
        }
        if (events.size() >= kMaxSseQueueSize) {
            // Prefer dropping oldest telemetry before dropping logs/state.
            auto it = std::find_if(events.begin(), events.end(),
                                   [](const StudioEvent& e) { return e.type == "telemetry"; });
            if (it != events.end()) {
                events.erase(it);
            } else {
                events.pop_front();
            }
        }
        events.push_back(std::move(evt));
        cv.notify_one();
    }

    void close() {
        std::lock_guard<std::mutex> lock(mutex);
        closed = true;
        cv.notify_all();
    }
};

} // namespace

struct HttpServer::Impl {
    WsaInitGuard wsa;
    NativeSocket listen_sock{kInvalidSock};
    std::atomic<bool> stop_requested{false};
    std::thread accept_thread;

    std::mutex workers_mutex;
    std::condition_variable workers_cv;
    std::size_t active_workers{0};

    std::mutex sse_mutex;
    std::vector<std::shared_ptr<SseClientQueue>> sse_clients;

    void notify_all_sse_close() {
        std::lock_guard<std::mutex> lock(sse_mutex);
        for (auto& q : sse_clients) {
            if (q) {
                q->close();
            }
        }
    }

    bool register_sse(const std::shared_ptr<SseClientQueue>& q) {
        std::lock_guard<std::mutex> lock(sse_mutex);
        if (sse_clients.size() >= kMaxSseClients) {
            return false;
        }
        sse_clients.push_back(q);
        return true;
    }

    void unregister_sse(const std::shared_ptr<SseClientQueue>& q) {
        std::lock_guard<std::mutex> lock(sse_mutex);
        sse_clients.erase(
            std::remove(sse_clients.begin(), sse_clients.end(), q),
            sse_clients.end());
    }

    bool read_headers(NativeSocket sock,
                      std::size_t max_body_bytes,
                      HttpRequest& req,
                      std::string& leftover,
                      uint64_t& content_len_out,
                      int& err_status,
                      std::string& err_msg) const {
        err_status = 400;
        err_msg = "Malformed HTTP request.";
        leftover.clear();
        content_len_out = 0U;

        const auto deadline = std::chrono::steady_clock::now() + kHeaderReadDeadline;
        std::string buf;
        buf.reserve(4096U);
        char tmp[4096]{};
        std::size_t header_end = std::string::npos;
        std::size_t search_from = 0U;

        while (header_end == std::string::npos) {
            if (!apply_remaining_rcv_timeout(sock, deadline)) {
                err_status = 408;
                err_msg = "Request header timeout.";
                return false;
            }
            const int n = ::recv(sock, tmp, static_cast<int>(sizeof(tmp)), 0);
            if (n <= 0) {
                return false;
            }
            const std::size_t prev_size = buf.size();
            buf.append(tmp, static_cast<std::size_t>(n));
            search_from = (prev_size >= 3U) ? (prev_size - 3U) : 0U;
            header_end = buf.find("\r\n\r\n", search_from);
            if (header_end == std::string::npos && buf.size() > kMaxHeaderBytes) {
                err_status = 400;
                err_msg = "HTTP header exceeds limit.";
                return false;
            }
        }

        if (header_end > kMaxHeaderBytes) {
            err_status = 400;
            err_msg = "HTTP header exceeds limit.";
            return false;
        }

        const std::string_view header_block(buf.data(), header_end);
        const std::size_t first_eol = header_block.find("\r\n");
        const std::string_view request_line = (first_eol == std::string_view::npos)
            ? header_block
            : header_block.substr(0, first_eol);
        if (request_line.size() > kMaxRequestLineBytes) {
            err_status = 400;
            err_msg = "Request line exceeds limit.";
            return false;
        }

        const std::size_t sp1 = request_line.find(' ');
        const std::size_t sp2 = (sp1 == std::string_view::npos)
            ? std::string_view::npos
            : request_line.find(' ', sp1 + 1U);
        if (sp1 == std::string_view::npos || sp2 == std::string_view::npos || sp2 <= sp1 + 1U) {
            return false;
        }
        // Reject extra spaces in request line.
        if (request_line.find(' ', sp2 + 1U) != std::string_view::npos) {
            return false;
        }

        const std::string_view method_sv = request_line.substr(0, sp1);
        const std::string_view target_sv = request_line.substr(sp1 + 1U, sp2 - sp1 - 1U);
        const std::string_view version_sv = request_line.substr(sp2 + 1U);

        if (!is_valid_header_name(method_sv)) {
            return false;
        }
        if (version_sv != "HTTP/1.1" && version_sv != "HTTP/1.0") {
            err_status = 400;
            err_msg = "Unsupported HTTP version.";
            return false;
        }
        if (target_sv.empty() || target_sv.front() != '/') {
            return false;
        }
        for (char c : target_sv) {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (uc <= 0x20U || uc == 0x7FU) {
                return false;
            }
        }

        req.method = std::string(method_sv);
        req.raw_target = std::string(target_sv);

        const std::size_t qpos = req.raw_target.find('?');
        if (qpos == std::string::npos) {
            req.path = req.raw_target;
        } else {
            req.path = req.raw_target.substr(0, qpos);
            if (!parse_query_string(std::string_view(req.raw_target).substr(qpos + 1U), req.query)) {
                err_status = 400;
                err_msg = "Too many query parameters.";
                return false;
            }
        }

        // Parse headers strictly (RFC 9112 smuggling hardening).
        if (first_eol != std::string_view::npos) {
            std::size_t pos = first_eol + 2U;
            std::size_t header_count = 0U;
            while (pos < header_block.size()) {
                const std::size_t next = header_block.find("\r\n", pos);
                const std::string_view line = (next == std::string_view::npos)
                    ? header_block.substr(pos)
                    : header_block.substr(pos, next - pos);
                if (line.empty()) {
                    return false;
                }
                if (++header_count > kMaxHeaderCount) {
                    err_status = 400;
                    err_msg = "Too many HTTP headers.";
                    return false;
                }
                // Reject obs-fold (leading SP/HTAB) and bare CR/LF.
                if (line.front() == ' ' || line.front() == '\t') {
                    return false;
                }
                const std::size_t colon = line.find(':');
                if (colon == std::string_view::npos || colon == 0U) {
                    return false;
                }
                const std::string_view raw_name = line.substr(0, colon);
                if (!is_valid_header_name(raw_name)) {
                    err_status = 400;
                    err_msg = "Invalid HTTP header name.";
                    return false;
                }
                const std::string_view raw_val = line.substr(colon + 1U);
                if (!is_valid_header_value(raw_val)) {
                    err_status = 400;
                    err_msg = "Invalid HTTP header value.";
                    return false;
                }
                const std::string key = lower_copy(raw_name);
                const std::string val = trim_ows(raw_val);
                if (is_singleton_security_header(key) && req.headers.count(key) > 0U) {
                    err_status = 400;
                    err_msg = "Duplicate security-sensitive HTTP header: " + key;
                    return false;
                }
                req.headers[key] = val;
                if (next == std::string_view::npos) {
                    break;
                }
                pos = next + 2U;
            }
        }

        // Reject ANY presence of Transfer-Encoding (even with an empty value!).
        if (req.headers.count("transfer-encoding") > 0U) {
            err_status = 501;
            err_msg = "Transfer-Encoding is not supported; supply Content-Length.";
            return false;
        }

        uint64_t content_len = 0;
        if (const auto cl_it = req.headers.find("content-length"); cl_it != req.headers.end()) {
            if (!parse_strict_u64(cl_it->second, content_len)) {
                err_status = 400;
                err_msg = "Invalid Content-Length header.";
                return false;
            }
            if (content_len > max_body_bytes) {
                err_status = 413;
                err_msg = "Request body exceeds maximum allowed size (4 MiB).";
                return false;
            }
        }
        content_len_out = content_len;

        const std::size_t body_start = header_end + 4U;
        if (buf.size() > body_start) {
            leftover.assign(buf.data() + body_start, buf.size() - body_start);
        }
        return true;
    }

    bool read_body(NativeSocket sock,
                   std::string& leftover,
                   uint64_t content_len,
                   std::string& body_out,
                   int& err_status,
                   std::string& err_msg) const {
        body_out.clear();
        if (content_len == 0U) {
            return true;
        }
        const std::size_t target = static_cast<std::size_t>(content_len);
        body_out.swap(leftover);
        if (body_out.size() > target) {
            body_out.resize(target);
        }
        if (body_out.size() == target) {
            return true;
        }

        const auto deadline = std::chrono::steady_clock::now() + kBodyReadDeadline;
        char tmp[4096]{};
        while (body_out.size() < target) {
            if (!apply_remaining_rcv_timeout(sock, deadline)) {
                err_status = 400;
                err_msg = "Request body timeout.";
                return false;
            }
            const std::size_t need = target - body_out.size();
            const int to_read = static_cast<int>(std::min<std::size_t>(need, sizeof(tmp)));
            const int n = ::recv(sock, tmp, to_read, 0);
            if (n <= 0) {
                err_status = 400;
                err_msg = "Incomplete request body.";
                return false;
            }
            body_out.append(tmp, static_cast<std::size_t>(n));
        }
        return true;
    }

    static bool parse_json_body(const HttpRequest& req, nlohmann::json& out, std::string& err) {
        if (req.body.empty()) {
            out = nlohmann::json::object();
            return true;
        }
        try {
            out = nlohmann::json::parse(req.body);
            if (!out.is_object()) {
                err = "Expected JSON object body.";
                return false;
            }
            return true;
        } catch (const std::exception& ex) {
            err = std::string("Invalid JSON body: ") + ex.what();
            return false;
        }
    }

    void handle_sse_stream(NativeSocket sock,
                           StudioController& controller,
                           const std::string& origin) {
        auto queue = std::make_shared<SseClientQueue>();
        if (!register_sse(queue)) {
            set_sock_snd_timeout_ms(sock, 250U);
            send_http_response(sock,
                               error_response(503, "Too many concurrent SSE streams (max 12).",
                                              origin));
            return;
        }

        const auto sub_id = controller.subscribe_events([queue](const StudioEvent& evt) {
            queue->push(evt);
        });

        struct Cleanup {
            Impl* self;
            StudioController& ctrl;
            StudioController::EventSubId id;
            std::shared_ptr<SseClientQueue> q;
            ~Cleanup() {
                ctrl.unsubscribe_events(id);
                q->close();
                self->unregister_sse(q);
            }
        } cleanup{this, controller, sub_id, queue};

        // Increase send timeout slightly for SSE streaming, disable Nagle.
        set_sock_timeout_ms(sock, 5000U);
        const int one = 1;
        ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));

        std::string hdr =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream; charset=utf-8\r\n"
            "Cache-Control: no-store\r\n"
            "Connection: keep-alive\r\n"
            "X-Accel-Buffering: no\r\n"
            "X-Content-Type-Options: nosniff\r\n"
            "X-Frame-Options: DENY\r\n"
            "Referrer-Policy: no-referrer\r\n"
            "Cross-Origin-Resource-Policy: same-origin\r\n";
        if (!origin.empty()) {
            hdr.append("Access-Control-Allow-Origin: ");
            hdr.append(origin);
            hdr.append("\r\nVary: Origin\r\n");
        }
        hdr.append("\r\n");
        if (!send_all(sock, hdr)) {
            return;
        }

        // Send initial state snapshot immediately.
        {
            const std::string init_msg = "event: state\ndata: " +
                                         safe_json_dump(controller.build_state_json()) + "\n\n";
            if (!send_all(sock, init_msg)) {
                return;
            }
        }

        while (!stop_requested.load(std::memory_order_acquire)) {
            std::optional<StudioEvent> next_evt;
            {
                std::unique_lock<std::mutex> lock(queue->mutex);
                queue->cv.wait_for(lock, std::chrono::seconds(15), [&]() {
                    return queue->closed || !queue->events.empty() ||
                           stop_requested.load(std::memory_order_acquire);
                });
                if (queue->closed || stop_requested.load(std::memory_order_acquire)) {
                    break;
                }
                if (!queue->events.empty()) {
                    next_evt = std::move(queue->events.front());
                    queue->events.pop_front();
                }
            }

            if (next_evt.has_value()) {
                std::string frame;
                frame.reserve(next_evt->type.size() + 64U);
                frame.append("event: ");
                frame.append(next_evt->type);
                frame.append("\ndata: ");
                frame.append(safe_json_dump(next_evt->data));
                frame.append("\n\n");
                if (!send_all(sock, frame)) {
                    break;
                }
            } else {
                if (!send_all(sock, ": keepalive\n\n")) {
                    break;
                }
            }
        }
    }

    HttpResponse serve_static(const std::filesystem::path& static_dir,
                              const std::string& url_path,
                              const std::string& origin) const {
        if (static_dir.empty()) {
            return error_response(404, "Frontend static directory not configured.", origin);
        }

        const auto jailed = resolve_jailed_static_path(static_dir, url_path);
        if (!jailed.has_value()) {
            return error_response(403, "Forbidden static path.", origin);
        }

        std::filesystem::path file_to_serve = *jailed;
        std::error_code ec;
        if (!std::filesystem::exists(file_to_serve, ec) ||
            !std::filesystem::is_regular_file(file_to_serve, ec)) {
            // Do not SPA-fallback missing hashed asset files under /assets/.
            if (url_path.rfind("/assets/", 0) == 0) {
                return error_response(404, "Asset not found.", origin);
            }
            const auto index_opt = resolve_jailed_static_path(static_dir, "/index.html");
            if (!index_opt.has_value()) {
                return error_response(404, "Not found.", origin);
            }
            ec.clear();
            if (!std::filesystem::exists(*index_opt, ec) ||
                !std::filesystem::is_regular_file(*index_opt, ec)) {
                return error_response(404,
                                      "RF Lab Studio frontend dist not built yet (missing index.html).",
                                      origin);
            }
            file_to_serve = *index_opt;
        }

        const uint64_t fsize = std::filesystem::file_size(file_to_serve, ec);
        if (ec || fsize > kMaxStaticFileBytes) {
            return error_response(413, "Static asset exceeds maximum size limit (16 MiB).", origin);
        }

        std::ifstream ifs(file_to_serve, std::ios::binary);
        if (!ifs) {
            return error_response(404, "Unable to read static asset.", origin);
        }
        std::string body_data;
        body_data.resize(static_cast<std::size_t>(fsize));
        if (fsize > 0U && !ifs.read(body_data.data(), static_cast<std::streamsize>(fsize))) {
            return error_response(500, "Failed to read static asset.", origin);
        }

        const std::string ext = lower_copy(file_to_serve.extension().string());
        const bool is_html = (ext == ".html" || ext == ".htm");

        HttpResponse resp{};
        resp.status = 200;
        resp.content_type = mime_type_for_path(file_to_serve);
        resp.body = std::move(body_data);
        resp.no_store = is_html;
        resp.is_html = is_html;
        resp.cors_origin = origin;
        return resp;
    }

    HttpResponse route_api(const HttpRequest& req,
                           StudioController& controller,
                           McpHandler& mcp,
                           const std::string& origin) {
        const std::string& m = req.method;
        const std::string& p = req.path;

        // MCP JSON-RPC 2.0 over HTTP
        if (p == "/mcp") {
            if (m != "POST") {
                return error_response(405, "Method not allowed; use POST /mcp.", origin);
            }
            try {
                nlohmann::json rpc = nlohmann::json::parse(req.body);
                const auto out = mcp.handle_json_rpc(rpc);
                if (!out.has_value()) {
                    HttpResponse accepted{};
                    accepted.status = 202;
                    accepted.content_type = "application/json; charset=utf-8";
                    accepted.cors_origin = origin;
                    return accepted;
                }
                return json_response(200, *out, origin);
            } catch (const nlohmann::json::parse_error& ex) {
                return json_response(400, nlohmann::json{
                    {"jsonrpc", "2.0"},
                    {"id", nullptr},
                    {"error", {{"code", -32700}, {"message", std::string("Parse error: ") + ex.what()}}}
                }, origin);
            } catch (const std::exception& ex) {
                return json_response(500, nlohmann::json{
                    {"jsonrpc", "2.0"},
                    {"id", nullptr},
                    {"error", {{"code", -32603}, {"message", std::string("Internal error: ") + ex.what()}}}
                }, origin);
            }
        }

        // Core read endpoints
        try {
            if (m == "GET" && p == "/api/state") {
                return json_response(200, controller.build_state_json(), origin);
            }
            if (m == "GET" && p == "/api/profiles") {
                std::string q;
                std::string role;
                if (const auto it = req.query.find("q"); it != req.query.end()) q = it->second;
                if (const auto it = req.query.find("role"); it != req.query.end()) role = it->second;
                return json_response(200, controller.list_profiles_json(q, role), origin);
            }
            if (m == "GET" && p == "/api/presets") {
                return json_response(200, controller.get_presets_json(), origin);
            }
            if (m == "GET" && p == "/api/bias/live") {
                auto res = controller.read_live_bias_json("http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (m == "GET" && p == "/api/runs") {
                return json_response(200, controller.list_runs_json(), origin);
            }
            if (m == "GET" && p == "/api/wire-trace") {
                std::size_t limit = 200U;
                if (const auto it = req.query.find("limit"); it != req.query.end()) {
                    uint64_t parsed = 0;
                    if (parse_strict_u64(it->second, parsed)) {
                        limit = static_cast<std::size_t>(parsed);
                    }
                }
                return json_response(200, controller.get_wire_trace_json(limit), origin);
            }
            if (m == "GET" && p == "/api/audit") {
                std::size_t limit = 200U;
                if (const auto it = req.query.find("limit"); it != req.query.end()) {
                    uint64_t parsed = 0;
                    if (parse_strict_u64(it->second, parsed)) {
                        limit = static_cast<std::size_t>(parsed);
                    }
                }
                return json_response(200, controller.get_audit_json(limit), origin);
            }
            if (m == "GET" && p == "/api/security/status") {
                return json_response(200, controller.build_security_status_json(), origin);
            }

            // Dynamic /api/runs/<id> and /api/runs/<id>/export routes
            if (p.rfind("/api/runs/", 0) == 0) {
                const std::string_view rest = std::string_view(p).substr(10U);
                const std::size_t slash = rest.find('/');
                int64_t run_id = 0;
                if (slash == std::string_view::npos) {
                    if (m != "GET") {
                        return error_response(405, "Method not allowed.", origin);
                    }
                    if (!parse_strict_i64(rest, run_id) || run_id <= 0) {
                        return error_response(400, "Invalid run ID.", origin);
                    }
                    const auto run_opt = controller.get_run_json(run_id);
                    if (!run_opt.has_value()) {
                        return error_response(404, "Run not found.", origin);
                    }
                    return json_response(200, *run_opt, origin);
                }
                const std::string_view id_part = rest.substr(0, slash);
                const std::string_view sub_part = rest.substr(slash + 1U);
                if (sub_part == "export" && m == "POST") {
                    if (!parse_strict_i64(id_part, run_id) || run_id <= 0) {
                        return error_response(400, "Invalid run ID.", origin);
                    }
                    nlohmann::json body;
                    std::string jerr;
                    if (!parse_json_body(req, body, jerr)) {
                        return error_response(400, jerr, origin);
                    }
                    const std::string out_dir = body.value("output_dir", std::string{});
                    auto res = controller.export_run(run_id, out_dir, "http");
                    if (!res) {
                        return error_response(http_status_for_error(res.error().code),
                                              res.error().message, origin);
                    }
                    return json_response(200, res.value(), origin);
                }
                return error_response(404, "Unknown runs route.", origin);
            }
        } catch (const std::exception& ex) {
            return error_response(500, std::string("Internal request error: ") + ex.what(), origin);
        }

        // POST routes
        if (m != "POST") {
            return error_response(404, "Endpoint not found.", origin);
        }

        nlohmann::json body;
        std::string jerr;
        if (!parse_json_body(req, body, jerr)) {
            return error_response(400, jerr, origin);
        }

        try {
            if (p == "/api/bench/sandbox/start") {
                const bool run_initial = body.value("run_initial_sweep", false);
                auto res = controller.start_full_sandbox(run_initial, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/bench/sandbox/stop") {
                controller.stop_sandbox("http");
                return json_response(200, nlohmann::json{{"ok", true}}, origin);
            }
            if (p == "/api/bench/discover") {
                std::vector<std::string> endpoints;
                if (body.contains("endpoints") && body["endpoints"].is_array()) {
                    for (const auto& item : body["endpoints"]) {
                        if (item.is_string()) {
                            endpoints.push_back(item.get<std::string>());
                        }
                    }
                }
                const uint32_t timeout_ms = body.value("timeout_ms", 400U);
                return json_response(200, controller.discover_bench(endpoints, timeout_ms, "http"), origin);
            }
            if (p == "/api/bench/smart-connect") {
                const std::string addr = body.value("address", std::string{});
                const std::string role = body.value("role", std::string("auto"));
                const std::string prof = body.value("profile_id", std::string{});
                const uint32_t timeout_ms = body.value("timeout_ms", 3000U);
                auto res = controller.smart_connect(addr, role, prof, timeout_ms, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/bench/role/assign") {
                const std::string role = body.value("role", std::string{});
                const std::string addr = body.value("address", body.value("resource_address", std::string{}));
                const std::string prof = body.value("profile_id", std::string{});
                const uint32_t timeout_ms = body.value("timeout_ms", 3000U);
                auto res = controller.assign_role_explicit(role, addr, prof, timeout_ms, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/bench/role/clear") {
                const std::string role = body.value("role", std::string{});
                auto res = controller.clear_role_by_name(role, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, nlohmann::json{{"ok", true}}, origin);
            }
            if (p == "/api/scan") {
                engine::ScanRequirements reqs{};
                reqs.min_freq_hz = body.value("min_freq_hz", 1.0e9);
                reqs.max_freq_hz = body.value("max_freq_hz", 4.0e9);
                reqs.max_pin_dbm = body.value("max_pin_dbm", 10.0);
                reqs.require_pulsed = body.value("require_pulsed", true);
                if (body.contains("pulse_plan") && body["pulse_plan"].is_object()) {
                    reqs.pulse_plan = body["pulse_plan"].get<PulseTimingPlan>();
                } else {
                    reqs.pulse_plan.enabled = true;
                    reqs.pulse_plan.period_s = 100.0e-6;
                    reqs.pulse_plan.drain_delay_s = 0.0;
                    reqs.pulse_plan.drain_width_s = 25.0e-6;
                    reqs.pulse_plan.rf_delay_s = 5.0e-6;
                    reqs.pulse_plan.rf_width_s = 15.0e-6;
                    reqs.pulse_plan.sensor_gate_delay_s = 8.0e-6;
                    reqs.pulse_plan.sensor_gate_width_s = 8.0e-6;
                    reqs.pulse_plan.use_external_trigger = true;
                    reqs.pulse_plan.pulsed_drain = false;
                }
                return json_response(200, controller.run_scan(reqs, "http"), origin);
            }
            if (p == "/api/chronograph/validate") {
                PulseTimingPlan plan{};
                if (body.contains("plan") && body["plan"].is_object()) {
                    plan = body["plan"].get<PulseTimingPlan>();
                } else {
                    plan = body.get<PulseTimingPlan>();
                }
                const double max_duty = body.value("max_duty_cycle_pct", 50.0);
                return json_response(200, controller.validate_chronograph(plan, max_duty, "http"), origin);
            }
            if (p == "/api/cal/load-s2p") {
                const std::string target = body.value("target", std::string("pin"));
                if (body.contains("content") && body["content"].is_string()) {
                    auto res = controller.load_scalar_s2p_from_content(
                        target, body["content"].get<std::string>(), "http");
                    if (!res) {
                        return error_response(http_status_for_error(res.error().code),
                                              res.error().message, origin);
                    }
                    return json_response(200, nlohmann::json{{"ok", true}}, origin);
                }
                if (body.contains("path") && body["path"].is_string()) {
                    auto res = controller.load_scalar_s2p_from_path(
                        target, body["path"].get<std::string>(), "http");
                    if (!res) {
                        return error_response(http_status_for_error(res.error().code),
                                              res.error().message, origin);
                    }
                    return json_response(200, nlohmann::json{{"ok", true}}, origin);
                }
                return error_response(400, "Provide either 'content' or 'path' for .s2p calibration.", origin);
            }
            if (p == "/api/cal/sandbox-defaults") {
                auto res = controller.apply_sandbox_scalar_cal("http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/cal/vna-solt-auto") {
                const double start_hz = body.value("start_hz", 1.0e9);
                const double stop_hz = body.value("stop_hz", 6.0e9);
                const int32_t pts = body.value("num_points", 21);
                const double if_bw = body.value("if_bw_hz", 10.0e3);
                const double pwr = body.value("power_dbm", -10.0);
                auto res = controller.run_vna_solt_auto(start_hz, stop_hz, pts, if_bw, pwr, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/bias/power-up") {
                std::vector<BiasChannelConfig> channels;
                if (body.contains("channels") && body["channels"].is_array()) {
                    channels = body["channels"].get<std::vector<BiasChannelConfig>>();
                }
                auto res = controller.power_up_bias(channels, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/bias/power-down") {
                controller.power_down_bias("http");
                return json_response(200, nlohmann::json{{"ok", true}}, origin);
            }
            if (p == "/api/safety/limits") {
                const engine::SafetyLimits limits = body.get<engine::SafetyLimits>();
                return json_response(200, controller.set_safety_limits(limits, "http"), origin);
            }
            if (p == "/api/safety/faults") {
                auto res = controller.set_faults(body, "http");
                if (!res) {
                    return error_response(http_status_for_error(res.error().code),
                                          res.error().message, origin);
                }
                return json_response(200, res.value(), origin);
            }
            if (p == "/api/abort") {
                const std::string reason = body.value("reason", std::string("HTTP emergency abort"));
                return json_response(200, controller.trigger_abort(reason, "http"), origin);
            }
            if (p == "/api/abort/reset") {
                return json_response(200, controller.reset_abort("http"), origin);
            }
            if (p == "/api/security/mcp-arm") {
                if (!body.contains("armed") || !body["armed"].is_boolean()) {
                    return error_response(400, "Expected boolean field 'armed'.", origin);
                }
                controller.set_mcp_armed(body["armed"].get<bool>(), "http");
                return json_response(200, controller.build_security_status_json(), origin);
            }
            if (p == "/api/sweep/run") {
                const bool sync = body.value("sync", false);
                engine::SweepPlan plan{};
                if (body.contains("preset_id") && body["preset_id"].is_string()) {
                    const std::string preset_id = body["preset_id"].get<std::string>();
                    const auto presets = controller.get_preset_plans();
                    const auto it = std::find_if(presets.begin(), presets.end(),
                                                 [&](const PresetPlanInfo& pr) { return pr.id == preset_id; });
                    if (it == presets.end()) {
                        return error_response(404, "Preset plan not found: " + preset_id, origin);
                    }
                    plan = it->plan;
                } else if (body.contains("plan") && body["plan"].is_object()) {
                    auto parsed = engine::sweep_plan_from_json(body["plan"]);
                    if (!parsed) {
                        return error_response(400, parsed.error().message, origin);
                    }
                    plan = std::move(parsed.value());
                } else {
                    auto parsed = engine::sweep_plan_from_json(body);
                    if (!parsed) {
                        return error_response(400, parsed.error().message, origin);
                    }
                    plan = std::move(parsed.value());
                }
                if (body.contains("dut_serial") && body["dut_serial"].is_string()) {
                    const std::string s = body["dut_serial"].get<std::string>();
                    if (!s.empty()) {
                        plan.dut_serial = s;
                    }
                }
                auto res = controller.run_sweep_plan(std::move(plan), sync, "http");
                if (!res) {
                    const int st = (res.error().message.find("currently running") != std::string::npos)
                        ? 409
                        : http_status_for_error(res.error().code);
                    return error_response(st, res.error().message, origin);
                }
                return json_response(sync ? 200 : 202, res.value(), origin);
            }
        } catch (const std::exception& ex) {
            return error_response(400, std::string("Invalid request payload: ") + ex.what(), origin);
        }

        return error_response(404, "Endpoint not found.", origin);
    }

    void handle_client(NativeSocket sock,
                       StudioController& controller,
                       McpHandler& mcp,
                       const HttpServerConfig& cfg,
                       uint16_t bound_port,
                       bool reserved_abort_slot) {
        set_sock_timeout_ms(sock, 5000U);

        // Phase 1: Read headers only (5 s absolute deadline, strict RFC 9112 parsing).
        HttpRequest req{};
        std::string leftover;
        uint64_t content_len = 0U;
        int err_status = 400;
        std::string err_msg;
        if (!read_headers(sock, controller.policy().max_body_bytes,
                          req, leftover, content_len, err_status, err_msg)) {
            if (err_status == 400 || err_status == 413 || err_status == 501) {
                set_sock_snd_timeout_ms(sock, 250U);
                send_http_response(sock, error_response(err_status, err_msg));
            }
            close_sock(sock);
            return;
        }

        // Security middleware 1: strict same-scheme/same-port loopback Host + Origin check.
        const std::string host_hdr = req.header("host");
        const std::string origin_hdr = req.header("origin");
        const bool allow_vite = !controller.policy().auth_enabled;
        if (!validate_loopback_host_and_origin(
                host_hdr, origin_hdr, bound_port, allow_vite, controller.policy().allow_origin)) {
            controller.audit().record("http", "host_origin_check", false,
                                      "Rejected Host='" + host_hdr + "' Origin='" + origin_hdr + "'");
            send_http_response(sock, error_response(403, "Forbidden Host or Origin header."));
            close_sock(sock);
            return;
        }

        const std::string validated_origin = origin_hdr;

        // Reserved emergency-abort slots exclusively accept POST /api/abort.
        if (reserved_abort_slot && !(req.method == "POST" && req.path == "/api/abort")) {
            set_sock_snd_timeout_ms(sock, 250U);
            send_http_response(sock,
                               error_response(503, "Server busy; reserved slots are for emergency abort.",
                                              validated_origin));
            close_sock(sock);
            return;
        }

        // Handle CORS preflight strictly for already-validated loopback origin.
        if (req.method == "OPTIONS") {
            HttpResponse preflight{};
            preflight.status = 204;
            preflight.content_type = "text/plain";
            preflight.cors_origin = validated_origin;
            preflight.extra_headers = {
                {"Access-Control-Allow-Methods", "GET, POST, OPTIONS"},
                {"Access-Control-Allow-Headers", "Authorization, Content-Type, X-RFLab-Token"},
                {"Access-Control-Max-Age", "600"}
            };
            send_http_response(sock, preflight);
            close_sock(sock);
            return;
        }

        // Unauthenticated health probe (still Host/Origin checked above).
        if (req.method == "GET" && req.path == "/api/health") {
            send_http_response(sock, json_response(200, controller.build_health_json(), validated_origin));
            close_sock(sock);
            return;
        }

        const bool is_api_or_mcp = (req.path.rfind("/api/", 0) == 0) || (req.path == "/mcp");
        if (is_api_or_mcp) {
            // Security middleware 2: constant-time CSPRNG token authentication BEFORE reading body.
            // Query-string `?token=` is intentionally disallowed (SSE uses fetch Authorization header).
            if (controller.policy().auth_enabled) {
                const std::string provided = extract_bearer_or_header_token(req);
                if (provided.empty() ||
                    !constant_time_equals(provided, controller.policy().session_token)) {
                    controller.audit().record("http", "auth_check", false,
                                              "Unauthorized " + req.method + " " + req.path);
                    send_http_response(sock,
                                       error_response(401, "Unauthorized: missing or invalid session token.",
                                                      validated_origin));
                    close_sock(sock);
                    return;
                }
            }

            if (req.method == "GET" && req.path == "/api/events") {
                handle_sse_stream(sock, controller, validated_origin);
                close_sock(sock);
                return;
            }

            // Phase 2: Read request body ONLY after Host/Origin + Auth pass (15 s absolute deadline).
            if (!read_body(sock, leftover, content_len, req.body, err_status, err_msg)) {
                set_sock_snd_timeout_ms(sock, 250U);
                send_http_response(sock, error_response(err_status, err_msg, validated_origin));
                close_sock(sock);
                return;
            }

            send_http_response(sock, route_api(req, controller, mcp, validated_origin));
            close_sock(sock);
            return;
        }

        // Static frontend serving (GET only, strictly jailed to static_dir).
        if (req.method != "GET") {
            send_http_response(sock, error_response(405, "Method not allowed.", validated_origin));
            close_sock(sock);
            return;
        }

        send_http_response(sock, serve_static(cfg.static_dir, req.path, validated_origin));
        close_sock(sock);
    }
};

HttpServer::HttpServer(StudioController& controller, McpHandler& mcp, HttpServerConfig config)
    : impl_(std::make_unique<Impl>()),
      controller_(controller),
      mcp_(mcp),
      config_(std::move(config)) {}

HttpServer::~HttpServer() {
    stop();
}

Result<uint16_t> HttpServer::start() {
    if (running_.load(std::memory_order_acquire)) {
        return bound_port_.load(std::memory_order_acquire);
    }
    if (!impl_->wsa.initialized) {
        return Error::make(ErrorCode::InternalError, "Failed to initialize WinSock2.");
    }

    NativeSocket sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == kInvalidSock) {
        return Error::make(ErrorCode::TransportIo, "Failed to create HTTP listening socket.");
    }

#ifdef _WIN32
    const int excl = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&excl), sizeof(excl));
#else
    const int reuse = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config_.port);
    if (::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        close_sock(sock);
        return Error::make(ErrorCode::InternalError, "Failed to bind 127.0.0.1 address.");
    }

    if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        close_sock(sock);
        return Error::make(ErrorCode::TransportIo,
                           "Failed to bind HTTP server on 127.0.0.1:" + std::to_string(config_.port));
    }

    if (::listen(sock, SOMAXCONN) != 0) {
        close_sock(sock);
        return Error::make(ErrorCode::TransportIo, "Failed to listen on HTTP socket.");
    }

    sockaddr_in actual{};
#ifdef _WIN32
    int actual_len = sizeof(actual);
#else
    socklen_t actual_len = sizeof(actual);
#endif
    if (::getsockname(sock, reinterpret_cast<sockaddr*>(&actual), &actual_len) != 0) {
        close_sock(sock);
        return Error::make(ErrorCode::TransportIo, "Failed to query bound HTTP port.");
    }

    const uint16_t actual_port = ntohs(actual.sin_port);
    impl_->listen_sock = sock;
    impl_->stop_requested.store(false, std::memory_order_release);
    bound_port_.store(actual_port, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    impl_->accept_thread = std::thread([this, actual_port]() {
        while (!impl_->stop_requested.load(std::memory_order_acquire)) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(impl_->listen_sock, &rfds);
            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 50000; // 50 ms shutdown polling
#ifdef _WIN32
            const int ready = ::select(0, &rfds, nullptr, nullptr, &tv);
#else
            const int ready = ::select(impl_->listen_sock + 1, &rfds, nullptr, nullptr, &tv);
#endif
            if (ready <= 0) {
                continue;
            }
            if (!FD_ISSET(impl_->listen_sock, &rfds)) {
                continue;
            }

            NativeSocket client = ::accept(impl_->listen_sock, nullptr, nullptr);
            if (client == kInvalidSock) {
                continue;
            }

            const std::size_t normal_cap = (config_.max_clients > kAbortReservedSlots)
                ? (config_.max_clients - kAbortReservedSlots)
                : config_.max_clients;
            bool reserved_abort_slot = false;
            {
                std::lock_guard<std::mutex> lock(impl_->workers_mutex);
                if (impl_->active_workers >= config_.max_clients) {
                    set_sock_snd_timeout_ms(client, 250U);
                    send_http_response(client, error_response(503, "Too many concurrent connections."));
                    close_sock(client);
                    continue;
                }
                reserved_abort_slot = (impl_->active_workers >= normal_cap);
                ++impl_->active_workers;
            }

            const uint16_t bp = actual_port;
            try {
                std::thread([this, client, bp, reserved_abort_slot]() {
                    try {
                        impl_->handle_client(client, controller_, mcp_, config_, bp, reserved_abort_slot);
                    } catch (...) {
                        close_sock(client);
                    }
                    std::lock_guard<std::mutex> lock(impl_->workers_mutex);
                    if (impl_->active_workers > 0U) {
                        --impl_->active_workers;
                    }
                    impl_->workers_cv.notify_all();
                }).detach();
            } catch (...) {
                {
                    std::lock_guard<std::mutex> lock(impl_->workers_mutex);
                    if (impl_->active_workers > 0U) {
                        --impl_->active_workers;
                    }
                    impl_->workers_cv.notify_all();
                }
                set_sock_snd_timeout_ms(client, 250U);
                send_http_response(client, error_response(503, "Server thread capacity exhausted."));
                close_sock(client);
            }
        }
    });

    controller_.audit().record("system", "http_server_start", true,
                               "Listening strictly on 127.0.0.1:" + std::to_string(actual_port));
    return actual_port;
}

void HttpServer::stop() noexcept {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    impl_->stop_requested.store(true, std::memory_order_release);
    impl_->notify_all_sse_close();

    if (impl_->accept_thread.joinable()) {
        impl_->accept_thread.join();
    }
    if (impl_->listen_sock != kInvalidSock) {
        close_sock(impl_->listen_sock);
        impl_->listen_sock = kInvalidSock;
    }

    // Wait for all detached worker threads to finish cleanly before returning.
    {
        std::unique_lock<std::mutex> lock(impl_->workers_mutex);
        impl_->workers_cv.wait(lock, [this]() { return impl_->active_workers == 0U; });
    }
    bound_port_.store(0, std::memory_order_release);
}

} // namespace rflab::server
