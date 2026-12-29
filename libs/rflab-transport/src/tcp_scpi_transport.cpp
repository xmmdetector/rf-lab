#include "transport_internal.hpp"

#ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
  #define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace rflab::transport {

namespace {

std::string wsa_error_string(int err) {
    char buf[256]{};
    DWORD n = ::FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(err),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        buf,
        static_cast<DWORD>(sizeof(buf)),
        nullptr);
    if (n > 0) {
        return internal::strip_trailing_crlf(std::string(buf, n));
    }
    return "WSA error " + std::to_string(err);
}

ErrorCode map_wsa_error(int err) noexcept {
    switch (err) {
        case WSAETIMEDOUT:      return ErrorCode::Timeout;
        case WSAECONNRESET:
        case WSAECONNABORTED:
        case WSAENOTCONN:
        case WSAESHUTDOWN:      return ErrorCode::NotConnected;
        case WSAECONNREFUSED:
        case WSAEHOSTUNREACH:
        case WSAENETUNREACH:    return ErrorCode::TransportIo;
        default:                return ErrorCode::TransportIo;
    }
}

void apply_socket_options(SOCKET sock, uint32_t timeout_ms) noexcept {
    BOOL nodelay = TRUE;
    (void)::setsockopt(
        sock,
        IPPROTO_TCP,
        TCP_NODELAY,
        reinterpret_cast<const char*>(&nodelay),
        static_cast<int>(sizeof(nodelay)));

    const DWORD tmo = static_cast<DWORD>(timeout_ms);
    (void)::setsockopt(
        sock,
        SOL_SOCKET,
        SO_RCVTIMEO,
        reinterpret_cast<const char*>(&tmo),
        static_cast<int>(sizeof(tmo)));
    (void)::setsockopt(
        sock,
        SOL_SOCKET,
        SO_SNDTIMEO,
        reinterpret_cast<const char*>(&tmo),
        static_cast<int>(sizeof(tmo)));
}

Result<SOCKET> connect_tcp_with_timeout(
    const std::string& host,
    uint16_t port,
    uint32_t timeout_ms,
    std::string_view context) {
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    const std::string port_str = std::to_string(port);
    struct addrinfo* raw_list = nullptr;
    const int gai_rc = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &raw_list);
    if (gai_rc != 0 || raw_list == nullptr) {
        return Error::make(ErrorCode::NotFound,
                           "DNS resolution failed for " + host + ":" + port_str +
                               " (" + std::to_string(gai_rc) + ")",
                           std::string(context));
    }

    struct AddrInfoGuard {
        struct addrinfo* ptr{nullptr};
        ~AddrInfoGuard() {
            if (ptr != nullptr) ::freeaddrinfo(ptr);
        }
    } list_guard{raw_list};

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int last_err = WSAECONNREFUSED;

    for (struct addrinfo* rp = raw_list; rp != nullptr; rp = rp->ai_next) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            last_err = WSAETIMEDOUT;
            break;
        }
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();

        SOCKET sock = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (sock == INVALID_SOCKET) {
            last_err = ::WSAGetLastError();
            continue;
        }

        u_long nonblock = 1;
        if (::ioctlsocket(sock, FIONBIO, &nonblock) == SOCKET_ERROR) {
            last_err = ::WSAGetLastError();
            ::closesocket(sock);
            continue;
        }

        int rc = ::connect(sock, rp->ai_addr, static_cast<int>(rp->ai_addrlen));
        if (rc == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
                last_err = err;
                ::closesocket(sock);
                continue;
            }

            fd_set write_fds;
            fd_set except_fds;
            FD_ZERO(&write_fds);
            FD_ZERO(&except_fds);
            FD_SET(sock, &write_fds);
            FD_SET(sock, &except_fds);

            struct timeval tv{};
            const long clamped_ms = static_cast<long>(std::clamp<int64_t>(rem_ms, 1, 86400000));
            tv.tv_sec = clamped_ms / 1000L;
            tv.tv_usec = (clamped_ms % 1000L) * 1000L;

            const int sel = ::select(0, nullptr, &write_fds, &except_fds, &tv);
            if (sel == 0) {
                last_err = WSAETIMEDOUT;
                ::closesocket(sock);
                continue;
            }
            if (sel == SOCKET_ERROR) {
                last_err = ::WSAGetLastError();
                ::closesocket(sock);
                continue;
            }

            int so_err = 0;
            int so_len = static_cast<int>(sizeof(so_err));
            if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &so_len) == SOCKET_ERROR) {
                last_err = ::WSAGetLastError();
                ::closesocket(sock);
                continue;
            }
            if (so_err != 0) {
                last_err = so_err;
                ::closesocket(sock);
                continue;
            }
        }

        nonblock = 0;
        if (::ioctlsocket(sock, FIONBIO, &nonblock) == SOCKET_ERROR) {
            last_err = ::WSAGetLastError();
            ::closesocket(sock);
            continue;
        }
        apply_socket_options(sock, timeout_ms);
        return sock;
    }

    return Error::make(map_wsa_error(last_err),
                       "TCP connect failed to " + host + ":" + port_str +
                           ": " + wsa_error_string(last_err),
                       std::string(context));
}

class TcpScpiTransport final : public ITransport {
public:
    TcpScpiTransport(std::string resource_address, std::string host, uint16_t port, uint32_t timeout_ms)
        : address_(std::move(resource_address)),
          host_(std::move(host)),
          port_(port),
          timeout_ms_(timeout_ms) {}

    ~TcpScpiTransport() override { disconnect(); }

    TcpScpiTransport(const TcpScpiTransport&) = delete;
    TcpScpiTransport& operator=(const TcpScpiTransport&) = delete;

    [[nodiscard]] TransportKind kind() const noexcept override { return TransportKind::TcpSocket; }

    [[nodiscard]] std::string address() const override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        return address_;
    }

    Result<void> connect() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (sock_ != INVALID_SOCKET) {
            return Result<void>::success();
        }
        auto wsa = wsa_ref_.acquire();
        if (!wsa) return wsa;

        auto sock_res = connect_tcp_with_timeout(host_, port_, timeout_ms_, address_);
        if (!sock_res) {
            wsa_ref_.release();
            return sock_res.error();
        }
        sock_ = sock_res.value();
        rx_buf_.clear();
        rx_pos_ = 0;
        return Result<void>::success();
    }

    void disconnect() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        disconnect_locked();
    }

    [[nodiscard]] bool is_connected() const noexcept override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        return sock_ != INVALID_SOCKET;
    }

    void set_timeout_ms(uint32_t timeout_ms) override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        set_timeout_locked(timeout_ms);
    }

    Result<void> write(std::string_view cmd) override {
        if (cmd.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty SCPI command", address_);
        }
        std::string wire = internal::ensure_lf_terminated(cmd);
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            auto res = send_all_locked(wire.data(), wire.size());
            if (!res) return res;
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        return Result<void>::success();
    }

    Result<std::string> read_line() override {
        Result<std::string> res(Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_));
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            res = read_line_locked();
        }
        if (res) {
            emit_trace(false, res.value());
        }
        return res;
    }

    Result<std::vector<uint8_t>> read_bytes(size_t max_bytes) override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_);
        }
        if (max_bytes == 0) {
            return std::vector<uint8_t>{};
        }
        return read_some_locked(max_bytes);
    }

    Result<std::string> query(std::string_view cmd) override {
        if (cmd.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty SCPI query", address_);
        }
        std::string wire = internal::ensure_lf_terminated(cmd);
        std::string line;
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            auto qres = query_locked(wire);
            if (!qres) return qres.error();
            line = std::move(qres.value());
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        emit_trace(false, line);
        return line;
    }

    Result<std::vector<uint8_t>> query_binary_block(std::string_view cmd) override {
        if (cmd.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty SCPI binary query", address_);
        }
        std::string wire = internal::ensure_lf_terminated(cmd);
        std::vector<uint8_t> block;
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            auto wres = send_all_locked(wire.data(), wire.size());
            if (!wres) return wres.error();

            auto bres = internal::parse_ieee4882_block(
                [this](size_t n) { return read_some_locked(n); },
                [this]() { consume_optional_eol_locked(); },
                address_);
            if (!bres) return bres.error();
            block = std::move(bres.value());
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        emit_trace(false, "[binary block: " + std::to_string(block.size()) + " bytes]");
        return block;
    }

    Result<void> wait_opc(uint32_t timeout_ms) override {
        const std::string wire = "*OPC?\n";
        Result<std::string> res(Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_));
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (sock_ == INVALID_SOCKET) {
                return Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_);
            }
            const uint32_t prev_timeout = timeout_ms_;
            set_timeout_locked(timeout_ms);
            struct TimeoutRestore {
                TcpScpiTransport* self;
                uint32_t prev;
                ~TimeoutRestore() { self->set_timeout_locked(prev); }
            } restore{this, prev_timeout};

            res = query_locked(wire);
        }
        if (!res) return res.error();
        emit_trace(true, "*OPC?");
        emit_trace(false, res.value());
        const std::string_view trimmed = internal::trim_ascii(res.value());
        if (trimmed == "1" || trimmed == "+1") {
            return Result<void>::success();
        }
        return Error::make(ErrorCode::InstrumentError,
                           "Unexpected *OPC? response: " + std::string(trimmed),
                           address_);
    }

    Result<uint8_t> read_stb() override {
        auto res = query("*STB?");
        if (!res) return res.error();
        const std::string_view trimmed = internal::trim_ascii(res.value());
        if (trimmed.empty()) {
            return Error::make(ErrorCode::ParseError, "Empty *STB? response", address_);
        }
        int32_t val = 0;
        size_t i = 0;
        if (trimmed[0] == '+') {
            i = 1;
        }
        if (i >= trimmed.size()) {
            return Error::make(ErrorCode::ParseError, "Invalid *STB? response", address_);
        }
        for (; i < trimmed.size(); ++i) {
            const char ch = trimmed[i];
            if (ch < '0' || ch > '9') {
                return Error::make(ErrorCode::ParseError,
                                   "Non-numeric *STB? response: " + std::string(trimmed),
                                   address_);
            }
            val = val * 10 + (ch - '0');
            if (val > 255) {
                return Error::make(ErrorCode::ParseError,
                                   "*STB? value out of range: " + std::string(trimmed),
                                   address_);
            }
        }
        return static_cast<uint8_t>(val);
    }

    Result<void> clear() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_);
        }
        rx_buf_.clear();
        rx_pos_ = 0;

        // Non-blocking drain of any stale bytes already queued in OS receive buffer.
        u_long nonblock = 1;
        if (::ioctlsocket(sock_, FIONBIO, &nonblock) == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            return Error::make(map_wsa_error(err),
                               "TCP ioctlsocket(FIONBIO=1) failed: " + wsa_error_string(err),
                               address_);
        }
        char discard[4096];
        bool fatal_disconnect = false;
        int fatal_err = 0;
        for (int iter = 0; iter < 64; ++iter) {
            const int n = ::recv(sock_, discard, static_cast<int>(sizeof(discard)), 0);
            if (n > 0) {
                continue;
            }
            if (n == 0) {
                fatal_disconnect = true;
                break;
            }
            const int err = ::WSAGetLastError();
            if (err == WSAEWOULDBLOCK) {
                break;
            }
            fatal_disconnect = true;
            fatal_err = err;
            break;
        }
        if (fatal_disconnect) {
            disconnect_locked();
            if (fatal_err != 0) {
                return Error::make(map_wsa_error(fatal_err),
                                   "TCP clear recv failed: " + wsa_error_string(fatal_err),
                                   address_);
            }
            return Error::make(ErrorCode::NotConnected,
                               "TCP peer closed connection during clear",
                               address_);
        }
        nonblock = 0;
        if (::ioctlsocket(sock_, FIONBIO, &nonblock) == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            disconnect_locked();
            return Error::make(map_wsa_error(err),
                               "TCP ioctlsocket(FIONBIO=0) failed: " + wsa_error_string(err),
                               address_);
        }
        return Result<void>::success();
    }

    void set_trace_callback(WireTraceCallback cb) override {
        std::lock_guard<std::mutex> lock(trace_mutex_);
        trace_cb_ = std::move(cb);
    }

private:
    void set_timeout_locked(uint32_t timeout_ms) noexcept {
        timeout_ms_ = timeout_ms;
        if (sock_ != INVALID_SOCKET) {
            const DWORD tmo = static_cast<DWORD>(timeout_ms_);
            (void)::setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO,
                               reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
            (void)::setsockopt(sock_, SOL_SOCKET, SO_SNDTIMEO,
                               reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
        }
    }

    Result<std::string> query_locked(const std::string& wire) {
        auto wres = send_all_locked(wire.data(), wire.size());
        if (!wres) return wres.error();
        return read_line_locked();
    }

    void disconnect_locked() noexcept {
        if (sock_ != INVALID_SOCKET) {
            (void)::shutdown(sock_, SD_BOTH);
            ::closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
        rx_buf_.clear();
        rx_pos_ = 0;
        wsa_ref_.release();
    }

    Result<void> send_all_locked(const char* data, size_t len) {
        if (sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_);
        }
        size_t sent = 0;
        while (sent < len) {
            const size_t remaining = len - sent;
            const int chunk = remaining > 65536U ? 65536 : static_cast<int>(remaining);
            const int n = ::send(sock_, data + sent, chunk, 0);
            if (n == SOCKET_ERROR) {
                const int err = ::WSAGetLastError();
                if (err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAENOTCONN ||
                    err == WSAESHUTDOWN || (err == WSAETIMEDOUT && sent > 0)) {
                    disconnect_locked();
                }
                return Error::make(map_wsa_error(err),
                                   "TCP send failed: " + wsa_error_string(err),
                                   address_);
            }
            if (n == 0) {
                disconnect_locked();
                return Error::make(ErrorCode::NotConnected, "TCP peer closed connection during send", address_);
            }
            sent += static_cast<size_t>(n);
        }
        return Result<void>::success();
    }

    Result<void> fill_rx_buffer_locked() {
        if (sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_);
        }
        if (rx_pos_ >= rx_buf_.size()) {
            rx_buf_.clear();
            rx_pos_ = 0;
        }
        const size_t prev_size = rx_buf_.size();
        rx_buf_.resize(prev_size + 65536U);
        const int n = ::recv(
            sock_,
            reinterpret_cast<char*>(rx_buf_.data() + prev_size),
            65536,
            0);
        if (n == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            rx_buf_.resize(prev_size);
            if (err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAENOTCONN ||
                err == WSAESHUTDOWN) {
                disconnect_locked();
            }
            return Error::make(map_wsa_error(err),
                               "TCP recv failed: " + wsa_error_string(err),
                               address_);
        }
        if (n == 0) {
            rx_buf_.resize(prev_size);
            disconnect_locked();
            return Error::make(ErrorCode::NotConnected, "TCP peer closed connection", address_);
        }
        rx_buf_.resize(prev_size + static_cast<size_t>(n));
        return Result<void>::success();
    }

    Result<std::vector<uint8_t>> read_some_locked(size_t max_bytes) {
        if (rx_pos_ >= rx_buf_.size()) {
            auto fill = fill_rx_buffer_locked();
            if (!fill) return fill.error();
        }
        const size_t avail = rx_buf_.size() - rx_pos_;
        const size_t take = std::min(avail, max_bytes);
        std::vector<uint8_t> out(
            rx_buf_.begin() + static_cast<std::ptrdiff_t>(rx_pos_),
            rx_buf_.begin() + static_cast<std::ptrdiff_t>(rx_pos_ + take));
        rx_pos_ += take;
        if (rx_pos_ >= rx_buf_.size()) {
            rx_buf_.clear();
            rx_pos_ = 0;
        }
        return out;
    }

    Result<std::string> read_line_locked() {
        if (sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "TCP socket not connected", address_);
        }
        std::string line;
        constexpr size_t kMaxLineBytes = 16U * 1024U * 1024U;
        while (line.size() < kMaxLineBytes) {
            if (rx_pos_ >= rx_buf_.size()) {
                auto fill = fill_rx_buffer_locked();
                if (!fill) return fill.error();
            }
            const auto begin_it = rx_buf_.begin() + static_cast<std::ptrdiff_t>(rx_pos_);
            const auto lf_it = std::find(begin_it, rx_buf_.end(), static_cast<uint8_t>('\n'));
            if (lf_it != rx_buf_.end()) {
                line.append(reinterpret_cast<const char*>(&(*begin_it)),
                            static_cast<size_t>(lf_it - begin_it));
                rx_pos_ = static_cast<size_t>(lf_it - rx_buf_.begin()) + 1U;
                if (rx_pos_ >= rx_buf_.size()) {
                    rx_buf_.clear();
                    rx_pos_ = 0;
                }
                return internal::strip_trailing_crlf(std::move(line));
            }
            line.append(reinterpret_cast<const char*>(&(*begin_it)), rx_buf_.size() - rx_pos_);
            rx_buf_.clear();
            rx_pos_ = 0;
        }
        return Error::make(ErrorCode::ProtocolError, "SCPI response exceeded 16 MiB line limit", address_);
    }

    void consume_optional_eol_locked() {
        // Consume CR/LF already buffered without blocking if the instrument omitted trailing LF.
        if (rx_pos_ >= rx_buf_.size() && sock_ != INVALID_SOCKET) {
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(sock_, &read_fds);
            struct timeval tv{0, 0};
            if (::select(0, &read_fds, nullptr, nullptr, &tv) > 0) {
                (void)fill_rx_buffer_locked();
            }
        }
        if (rx_pos_ < rx_buf_.size() && rx_buf_[rx_pos_] == static_cast<uint8_t>('\r')) {
            ++rx_pos_;
        }
        if (rx_pos_ < rx_buf_.size() && rx_buf_[rx_pos_] == static_cast<uint8_t>('\n')) {
            ++rx_pos_;
        }
        if (rx_pos_ >= rx_buf_.size()) {
            rx_buf_.clear();
            rx_pos_ = 0;
        }
    }

    void emit_trace(bool is_tx, std::string payload) const {
        WireTraceCallback cb;
        {
            std::lock_guard<std::mutex> lock(trace_mutex_);
            cb = trace_cb_;
        }
        if (cb) {
            cb(WireTraceEntry{internal::now_epoch_ms(), is_tx, address_, std::move(payload)});
        }
    }

    std::string address_;
    std::string host_;
    uint16_t port_{5025};
    uint32_t timeout_ms_{3000};

    mutable std::mutex io_mutex_;
    mutable std::mutex trace_mutex_;
    WireTraceCallback trace_cb_;

    internal::WinsockRef wsa_ref_;
    SOCKET sock_{INVALID_SOCKET};
    std::vector<uint8_t> rx_buf_;
    size_t rx_pos_{0};
};

} // namespace

namespace internal {

std::unique_ptr<ITransport> make_tcp_scpi_transport(
    std::string resource_address,
    std::string host,
    uint16_t port,
    uint32_t timeout_ms) {
    return std::make_unique<TcpScpiTransport>(
        std::move(resource_address), std::move(host), port, timeout_ms);
}

} // namespace internal

} // namespace rflab::transport
