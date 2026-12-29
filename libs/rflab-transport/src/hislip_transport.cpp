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
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace rflab::transport {

namespace {

// IVI-6.1 HiSLIP Protocol constants
inline constexpr uint8_t  kPrologue0 = 'H';
inline constexpr uint8_t  kPrologue1 = 'S';
inline constexpr size_t   kHeaderSize = 16;
inline constexpr uint16_t kHiSlipProtocolVersion10 = 0x0100U;
inline constexpr uint16_t kClientVendorId = 0x5246U; // "RF"
inline constexpr uint32_t kInitialMessageId = 0xFFFFFF00U;
inline constexpr uint64_t kDefaultMaxMessageSize = 1024ULL * 1024ULL;
inline constexpr uint64_t kPreferredMaxMessageSize = 16ULL * 1024ULL * 1024ULL;
inline constexpr uint64_t kMaxErrorPayload = 16ULL * 1024ULL;
inline constexpr uint64_t kMaxDataFramePayload = 32ULL * 1024ULL * 1024ULL;
inline constexpr uint64_t kMaxIncomingPayload = 64ULL * 1024ULL * 1024ULL;
inline constexpr size_t   kMaxFramesPerMessage = 4096U;

enum class HiSlipMsgType : uint8_t {
    Initialize                      = 0,
    InitializeResponse              = 1,
    FatalError                      = 2,
    Error                           = 3,
    AsyncLock                       = 4,
    AsyncLockResponse               = 5,
    Data                            = 6,
    DataEnd                         = 7,
    DeviceClearComplete             = 8,
    DeviceClearAcknowledge          = 9,
    AsyncRemoteLocalControl         = 10,
    AsyncRemoteLocalResponse        = 11,
    Trigger                         = 12,
    Interrupted                     = 13,
    AsyncInterrupted                = 14,
    AsyncMaximumMessageSize         = 15,
    AsyncMaximumMessageSizeResponse = 16,
    AsyncInitialize                 = 17,
    AsyncInitializeResponse         = 18,
    AsyncDeviceClear                = 19,
    AsyncServiceRequest             = 20,
    AsyncStatusQuery                = 21,
    AsyncStatusResponse             = 22,
    AsyncDeviceClearAcknowledge     = 23,
    AsyncLockInfo                   = 24,
    AsyncLockInfoResponse           = 25
};

struct HiSlipFrame {
    HiSlipMsgType type{HiSlipMsgType::Data};
    uint8_t control_code{0};
    uint32_t param{0};
    std::vector<uint8_t> payload;
};

void put_be32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    dst[3] = static_cast<uint8_t>(v & 0xFFU);
}

void put_be64(uint8_t* dst, uint64_t v) noexcept {
    dst[0] = static_cast<uint8_t>((v >> 56) & 0xFFU);
    dst[1] = static_cast<uint8_t>((v >> 48) & 0xFFU);
    dst[2] = static_cast<uint8_t>((v >> 40) & 0xFFU);
    dst[3] = static_cast<uint8_t>((v >> 32) & 0xFFU);
    dst[4] = static_cast<uint8_t>((v >> 24) & 0xFFU);
    dst[5] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    dst[6] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    dst[7] = static_cast<uint8_t>(v & 0xFFU);
}

uint32_t get_be32(const uint8_t* src) noexcept {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8) |
           static_cast<uint32_t>(src[3]);
}

uint64_t get_be64(const uint8_t* src) noexcept {
    return (static_cast<uint64_t>(src[0]) << 56) |
           (static_cast<uint64_t>(src[1]) << 48) |
           (static_cast<uint64_t>(src[2]) << 40) |
           (static_cast<uint64_t>(src[3]) << 32) |
           (static_cast<uint64_t>(src[4]) << 24) |
           (static_cast<uint64_t>(src[5]) << 16) |
           (static_cast<uint64_t>(src[6]) << 8) |
           static_cast<uint64_t>(src[7]);
}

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
        default:                return ErrorCode::TransportIo;
    }
}

void set_sock_timeout_and_nodelay(SOCKET sock, uint32_t timeout_ms) noexcept {
    BOOL nodelay = TRUE;
    (void)::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY,
                       reinterpret_cast<const char*>(&nodelay), static_cast<int>(sizeof(nodelay)));
    const DWORD tmo = static_cast<DWORD>(timeout_ms);
    (void)::setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
    (void)::setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
}

Result<SOCKET> open_tcp_channel(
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
                           "HiSLIP DNS resolution failed for " + host + ":" + port_str,
                           std::string(context));
    }

    struct AddrInfoGuard {
        struct addrinfo* ptr{nullptr};
        ~AddrInfoGuard() {
            if (ptr != nullptr) ::freeaddrinfo(ptr);
        }
    } guard{raw_list};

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

        const int rc = ::connect(sock, rp->ai_addr, static_cast<int>(rp->ai_addrlen));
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
        set_sock_timeout_and_nodelay(sock, timeout_ms);
        return sock;
    }

    return Error::make(map_wsa_error(last_err),
                       "HiSLIP TCP connect failed to " + host + ":" + port_str +
                           ": " + wsa_error_string(last_err),
                       std::string(context));
}

class HiSlipTransport final : public ITransport {
public:
    HiSlipTransport(
        std::string resource_address,
        std::string host,
        std::string sub_address,
        uint16_t port,
        uint32_t timeout_ms)
        : address_(std::move(resource_address)),
          host_(std::move(host)),
          sub_address_(std::move(sub_address)),
          port_(port),
          timeout_ms_(timeout_ms) {}

    ~HiSlipTransport() override { disconnect(); }

    HiSlipTransport(const HiSlipTransport&) = delete;
    HiSlipTransport& operator=(const HiSlipTransport&) = delete;

    [[nodiscard]] TransportKind kind() const noexcept override { return TransportKind::HiSlip; }

    [[nodiscard]] std::string address() const override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        return address_;
    }

    Result<void> connect() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (sync_sock_ != INVALID_SOCKET && async_sock_ != INVALID_SOCKET) {
            return Result<void>::success();
        }
        max_message_size_ = kDefaultMaxMessageSize;
        overlap_mode_ = 0;
        auto wsa = wsa_ref_.acquire();
        if (!wsa) return wsa;

        auto sync_res = open_tcp_channel(host_, port_, timeout_ms_, address_);
        if (!sync_res) {
            wsa_ref_.release();
            return sync_res.error();
        }
        sync_sock_ = sync_res.value();

        // Step 1: Send Initialize on sync channel
        const uint32_t init_param =
            (static_cast<uint32_t>(kHiSlipProtocolVersion10) << 16) |
            static_cast<uint32_t>(kClientVendorId);
        auto send_init = send_frame_locked(
            sync_sock_,
            HiSlipMsgType::Initialize,
            0,
            init_param,
            reinterpret_cast<const uint8_t*>(sub_address_.data()),
            sub_address_.size());
        if (!send_init) {
            disconnect_locked();
            return send_init;
        }

        // Step 2: Receive InitializeResponse
        HiSlipFrame init_resp;
        auto recv_init = read_frame_locked(sync_sock_, init_resp);
        if (!recv_init) {
            disconnect_locked();
            return recv_init;
        }
        if (init_resp.type == HiSlipMsgType::FatalError || init_resp.type == HiSlipMsgType::Error) {
            const std::string msg(init_resp.payload.begin(), init_resp.payload.end());
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "HiSLIP Initialize rejected (code " +
                                   std::to_string(init_resp.control_code) + "): " + msg,
                               address_);
        }
        if (init_resp.type != HiSlipMsgType::InitializeResponse) {
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "Expected HiSLIP InitializeResponse, got type " +
                                   std::to_string(static_cast<unsigned>(init_resp.type)),
                               address_);
        }
        overlap_mode_ = init_resp.control_code;
        session_id_ = static_cast<uint16_t>(init_resp.param & 0xFFFFU);

        // Step 3: Open async channel and send AsyncInitialize
        auto async_res = open_tcp_channel(host_, port_, timeout_ms_, address_);
        if (!async_res) {
            disconnect_locked();
            return async_res.error();
        }
        async_sock_ = async_res.value();

        auto send_async = send_frame_locked(
            async_sock_,
            HiSlipMsgType::AsyncInitialize,
            0,
            static_cast<uint32_t>(session_id_),
            nullptr,
            0);
        if (!send_async) {
            disconnect_locked();
            return send_async;
        }

        HiSlipFrame async_resp;
        auto recv_async = read_frame_locked(async_sock_, async_resp);
        if (!recv_async) {
            disconnect_locked();
            return recv_async;
        }
        if (async_resp.type == HiSlipMsgType::FatalError || async_resp.type == HiSlipMsgType::Error) {
            const std::string msg(async_resp.payload.begin(), async_resp.payload.end());
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "HiSLIP AsyncInitialize rejected (code " +
                                   std::to_string(async_resp.control_code) + "): " + msg,
                               address_);
        }
        if (async_resp.type != HiSlipMsgType::AsyncInitializeResponse) {
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "Expected HiSLIP AsyncInitializeResponse, got type " +
                                   std::to_string(static_cast<unsigned>(async_resp.type)),
                               address_);
        }

        // Step 4: Negotiate AsyncMaximumMessageSize (best-effort fallback to 1 MiB on non-fatal Error)
        std::array<uint8_t, 8> max_sz_buf{};
        put_be64(max_sz_buf.data(), kPreferredMaxMessageSize);
        auto send_max = send_frame_locked(async_sock_, HiSlipMsgType::AsyncMaximumMessageSize, 0, 0,
                                          max_sz_buf.data(), max_sz_buf.size());
        if (!send_max) {
            disconnect_locked();
            return send_max;
        }
        HiSlipFrame max_resp;
        auto recv_max = read_frame_locked(async_sock_, max_resp);
        if (!recv_max) {
            disconnect_locked();
            return recv_max;
        }
        if (max_resp.type == HiSlipMsgType::FatalError) {
            const std::string msg(max_resp.payload.begin(), max_resp.payload.end());
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "HiSLIP FatalError during AsyncMaximumMessageSize (code " +
                                   std::to_string(max_resp.control_code) + "): " + msg,
                               address_);
        }
        if (max_resp.type == HiSlipMsgType::AsyncMaximumMessageSizeResponse &&
            max_resp.payload.size() >= 8) {
            const uint64_t server_max = get_be64(max_resp.payload.data());
            if (server_max >= 256ULL) {
                max_message_size_ = std::min(kPreferredMaxMessageSize, server_max);
            } else {
                max_message_size_ = kDefaultMaxMessageSize;
            }
        } else if (max_resp.type == HiSlipMsgType::Error) {
            max_message_size_ = kDefaultMaxMessageSize;
        } else {
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "Unexpected HiSLIP response to AsyncMaximumMessageSize: type " +
                                   std::to_string(static_cast<unsigned>(max_resp.type)),
                               address_);
        }

        message_id_ = kInitialMessageId;
        last_sent_message_id_ = kInitialMessageId;
        last_received_message_id_ = kInitialMessageId;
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
        return sync_sock_ != INVALID_SOCKET && async_sock_ != INVALID_SOCKET;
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
            auto res = send_data_message_locked(
                reinterpret_cast<const uint8_t*>(wire.data()), wire.size());
            if (!res) return res;
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        return Result<void>::success();
    }

    Result<std::string> read_line() override {
        Result<std::string> res(Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_));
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
        if (sync_sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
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
            auto wres = send_data_message_locked(
                reinterpret_cast<const uint8_t*>(wire.data()), wire.size());
            if (!wres) return wres.error();

            auto bres = internal::parse_ieee4882_block(
                [this](size_t n) { return read_some_locked(n); },
                [this]() { consume_buffered_eol_locked(); },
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
        Result<std::string> res(Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_));
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (sync_sock_ == INVALID_SOCKET) {
                return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
            }
            const uint32_t prev_timeout = timeout_ms_;
            set_timeout_locked(timeout_ms);
            struct TimeoutRestore {
                HiSlipTransport* self;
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
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (async_sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
        }
        // IVI-6.1 AsyncStatusQuery on async channel
        auto sres = send_frame_locked(
            async_sock_, HiSlipMsgType::AsyncStatusQuery, 0, last_sent_message_id_, nullptr, 0);
        if (!sres) return sres.error();

        HiSlipFrame resp;
        auto rres = read_frame_locked(async_sock_, resp);
        if (!rres) return rres.error();
        if (resp.type == HiSlipMsgType::FatalError) {
            const std::string msg(resp.payload.begin(), resp.payload.end());
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError, "HiSLIP FatalError: " + msg, address_);
        }
        if (resp.type != HiSlipMsgType::AsyncStatusResponse) {
            return Error::make(ErrorCode::ProtocolError,
                               "Expected AsyncStatusResponse, got type " +
                                   std::to_string(static_cast<unsigned>(resp.type)),
                               address_);
        }
        return resp.control_code;
    }

    Result<void> clear() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (sync_sock_ == INVALID_SOCKET || async_sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
        }

        // IVI-6.1 Device Clear handshake:
        // 1. AsyncDeviceClear -> async socket
        auto s1 = send_frame_locked(async_sock_, HiSlipMsgType::AsyncDeviceClear, 0, 0, nullptr, 0);
        if (!s1) return s1;

        // 2. AsyncDeviceClearAcknowledge <- async socket
        HiSlipFrame ack1;
        auto r1 = read_frame_locked(async_sock_, ack1);
        if (!r1) return r1;
        if (ack1.type != HiSlipMsgType::AsyncDeviceClearAcknowledge) {
            return Error::make(ErrorCode::ProtocolError,
                               "Expected AsyncDeviceClearAcknowledge, got type " +
                                   std::to_string(static_cast<unsigned>(ack1.type)),
                               address_);
        }
        const uint8_t feature_setting = static_cast<uint8_t>(ack1.control_code & 0x01U);

        // 3. DeviceClearComplete -> sync socket
        auto s2 = send_frame_locked(sync_sock_, HiSlipMsgType::DeviceClearComplete, feature_setting, 0, nullptr, 0);
        if (!s2) return s2;

        // 4. DeviceClearAcknowledge <- sync socket (skip any Interrupted/Data frames flushed prior to DCL)
        for (int i = 0; i < 64; ++i) {
            HiSlipFrame ack2;
            auto r2 = read_frame_locked(sync_sock_, ack2);
            if (!r2) return r2;
            if (ack2.type == HiSlipMsgType::FatalError) {
                const std::string msg(ack2.payload.begin(), ack2.payload.end());
                disconnect_locked();
                return Error::make(ErrorCode::ProtocolError, "HiSLIP FatalError during clear: " + msg, address_);
            }
            if (ack2.type == HiSlipMsgType::DeviceClearAcknowledge) {
                rx_buf_.clear();
                rx_pos_ = 0;
                message_id_ = kInitialMessageId;
                last_sent_message_id_ = kInitialMessageId;
                last_received_message_id_ = kInitialMessageId;
                return Result<void>::success();
            }
        }
        return Error::make(ErrorCode::ProtocolError,
                           "Timed out draining sync frames before DeviceClearAcknowledge",
                           address_);
    }

    Result<void> send_trigger() {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (sync_sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
        }
        const uint32_t msg_id = next_message_id_locked();
        return send_frame_locked(sync_sock_, HiSlipMsgType::Trigger, 0, msg_id, nullptr, 0);
    }

    void set_trace_callback(WireTraceCallback cb) override {
        std::lock_guard<std::mutex> lock(trace_mutex_);
        trace_cb_ = std::move(cb);
    }

private:
    uint32_t next_message_id_locked() noexcept {
        const uint32_t id = message_id_;
        last_sent_message_id_ = id;
        message_id_ = id + 2U; // IVI-6.1 wraps mod 2^32 in steps of 2
        return id;
    }

    void set_timeout_locked(uint32_t timeout_ms) noexcept {
        timeout_ms_ = timeout_ms;
        const DWORD tmo = static_cast<DWORD>(timeout_ms_);
        if (sync_sock_ != INVALID_SOCKET) {
            (void)::setsockopt(sync_sock_, SOL_SOCKET, SO_RCVTIMEO,
                               reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
            (void)::setsockopt(sync_sock_, SOL_SOCKET, SO_SNDTIMEO,
                               reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
        }
        if (async_sock_ != INVALID_SOCKET) {
            (void)::setsockopt(async_sock_, SOL_SOCKET, SO_RCVTIMEO,
                               reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
            (void)::setsockopt(async_sock_, SOL_SOCKET, SO_SNDTIMEO,
                               reinterpret_cast<const char*>(&tmo), static_cast<int>(sizeof(tmo)));
        }
    }

    Result<std::string> query_locked(const std::string& wire) {
        auto wres = send_data_message_locked(
            reinterpret_cast<const uint8_t*>(wire.data()), wire.size());
        if (!wres) return wres.error();
        return read_line_locked();
    }

    static uint64_t max_payload_for_type(HiSlipMsgType type) noexcept {
        switch (type) {
            case HiSlipMsgType::AsyncInitializeResponse:
            case HiSlipMsgType::DeviceClearAcknowledge:
            case HiSlipMsgType::AsyncDeviceClearAcknowledge:
            case HiSlipMsgType::AsyncStatusResponse:
            case HiSlipMsgType::Interrupted:
                return 0ULL;
            case HiSlipMsgType::AsyncMaximumMessageSizeResponse:
                return 8ULL;
            case HiSlipMsgType::Error:
            case HiSlipMsgType::FatalError:
                return kMaxErrorPayload;
            case HiSlipMsgType::Data:
            case HiSlipMsgType::DataEnd:
                return kMaxDataFramePayload;
            case HiSlipMsgType::InitializeResponse:
                return kMaxErrorPayload;
            default:
                return kMaxErrorPayload;
        }
    }

    void disconnect_locked() noexcept {
        if (async_sock_ != INVALID_SOCKET) {
            (void)::shutdown(async_sock_, SD_BOTH);
            ::closesocket(async_sock_);
            async_sock_ = INVALID_SOCKET;
        }
        if (sync_sock_ != INVALID_SOCKET) {
            (void)::shutdown(sync_sock_, SD_BOTH);
            ::closesocket(sync_sock_);
            sync_sock_ = INVALID_SOCKET;
        }
        rx_buf_.clear();
        rx_pos_ = 0;
        session_id_ = 0;
        overlap_mode_ = 0;
        max_message_size_ = kDefaultMaxMessageSize;
        wsa_ref_.release();
    }

    Result<void> send_raw_locked(SOCKET sock, const uint8_t* data, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            const size_t rem = len - sent;
            const int chunk = rem > 65536U ? 65536 : static_cast<int>(rem);
            const int n = ::send(sock, reinterpret_cast<const char*>(data + sent), chunk, 0);
            if (n == SOCKET_ERROR) {
                const int err = ::WSAGetLastError();
                if (err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAENOTCONN ||
                    err == WSAESHUTDOWN || (err == WSAETIMEDOUT && sent > 0)) {
                    disconnect_locked();
                }
                return Error::make(map_wsa_error(err),
                                   "HiSLIP send failed: " + wsa_error_string(err),
                                   address_);
            }
            if (n == 0) {
                disconnect_locked();
                return Error::make(ErrorCode::NotConnected, "HiSLIP peer closed connection", address_);
            }
            sent += static_cast<size_t>(n);
        }
        return Result<void>::success();
    }

    Result<void> recv_exact_locked(SOCKET sock, uint8_t* dst, size_t len) {
        size_t got = 0;
        while (got < len) {
            const size_t rem = len - got;
            const int chunk = rem > 65536U ? 65536 : static_cast<int>(rem);
            const int n = ::recv(sock, reinterpret_cast<char*>(dst + got), chunk, 0);
            if (n == SOCKET_ERROR) {
                const int err = ::WSAGetLastError();
                if (err == WSAECONNRESET || err == WSAECONNABORTED || err == WSAENOTCONN ||
                    err == WSAESHUTDOWN || (err == WSAETIMEDOUT && got > 0)) {
                    disconnect_locked();
                }
                return Error::make(map_wsa_error(err),
                                   "HiSLIP recv failed: " + wsa_error_string(err),
                                   address_);
            }
            if (n == 0) {
                disconnect_locked();
                return Error::make(ErrorCode::NotConnected, "HiSLIP peer closed connection", address_);
            }
            got += static_cast<size_t>(n);
        }
        return Result<void>::success();
    }

    Result<void> send_frame_locked(
        SOCKET sock,
        HiSlipMsgType type,
        uint8_t control_code,
        uint32_t param,
        const uint8_t* payload,
        size_t payload_len) {
        if (sock == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP socket not connected", address_);
        }
        std::array<uint8_t, kHeaderSize> hdr{};
        hdr[0] = kPrologue0;
        hdr[1] = kPrologue1;
        hdr[2] = static_cast<uint8_t>(type);
        hdr[3] = control_code;
        put_be32(hdr.data() + 4, param);
        put_be64(hdr.data() + 8, static_cast<uint64_t>(payload_len));

        auto r_hdr = send_raw_locked(sock, hdr.data(), hdr.size());
        if (!r_hdr) return r_hdr;
        if (payload_len > 0 && payload != nullptr) {
            return send_raw_locked(sock, payload, payload_len);
        }
        return Result<void>::success();
    }

    Result<void> read_frame_locked(SOCKET sock, HiSlipFrame& out) {
        if (sock == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP socket not connected", address_);
        }
        std::array<uint8_t, kHeaderSize> hdr{};
        auto r_hdr = recv_exact_locked(sock, hdr.data(), hdr.size());
        if (!r_hdr) return r_hdr;

        if (hdr[0] != kPrologue0 || hdr[1] != kPrologue1) {
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "Invalid HiSLIP prologue bytes (expected 'HS')",
                               address_);
        }

        out.type = static_cast<HiSlipMsgType>(hdr[2]);
        out.control_code = hdr[3];
        out.param = get_be32(hdr.data() + 4);
        const uint64_t payload_len = get_be64(hdr.data() + 8);
        const uint64_t max_allowed = max_payload_for_type(out.type);
        if (payload_len > max_allowed) {
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "HiSLIP payload (" + std::to_string(payload_len) +
                                   " B) exceeds cap (" + std::to_string(max_allowed) +
                                   " B) for message type " + std::to_string(static_cast<unsigned>(out.type)),
                               address_);
        }
        try {
            out.payload.assign(static_cast<size_t>(payload_len), 0);
        } catch (const std::bad_alloc&) {
            out.payload.clear();
            disconnect_locked();
            return Error::make(ErrorCode::InternalError,
                               "Out of memory allocating HiSLIP frame payload",
                               address_);
        }
        if (payload_len > 0) {
            auto r_pay = recv_exact_locked(sock, out.payload.data(), static_cast<size_t>(payload_len));
            if (!r_pay) {
                disconnect_locked();
                return r_pay;
            }
        }
        return Result<void>::success();
    }

    Result<void> send_data_message_locked(const uint8_t* data, size_t len) {
        if (sync_sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
        }
        const uint32_t msg_id = next_message_id_locked();
        const size_t max_chunk = static_cast<size_t>(std::max<uint64_t>(256ULL, max_message_size_));
        size_t offset = 0;
        while (offset < len) {
            const size_t remaining = len - offset;
            const bool is_last = (remaining <= max_chunk);
            const size_t chunk_len = is_last ? remaining : max_chunk;
            const auto type = is_last ? HiSlipMsgType::DataEnd : HiSlipMsgType::Data;
            auto res = send_frame_locked(sync_sock_, type, 0, msg_id, data + offset, chunk_len);
            if (!res) return res;
            offset += chunk_len;
        }
        if (len == 0) {
            return send_frame_locked(sync_sock_, HiSlipMsgType::DataEnd, 0, msg_id, nullptr, 0);
        }
        return Result<void>::success();
    }

    Result<void> receive_complete_data_message_locked() {
        rx_buf_.clear();
        rx_pos_ = 0;
        const auto eff_tmo_ms = std::max<uint32_t>(1U, timeout_ms_);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(eff_tmo_ms);
        size_t frame_count = 0;
        while (true) {
            if (frame_count >= kMaxFramesPerMessage) {
                disconnect_locked();
                return Error::make(ErrorCode::ProtocolError,
                                   "HiSLIP message exceeded max frame count limit (4096)",
                                   address_);
            }
            if (frame_count > 0 && std::chrono::steady_clock::now() >= deadline) {
                disconnect_locked();
                return Error::make(ErrorCode::Timeout,
                                   "Timed out receiving multi-frame HiSLIP message",
                                   address_);
            }
            HiSlipFrame frame;
            auto r = read_frame_locked(sync_sock_, frame);
            if (!r) return r;
            ++frame_count;

            if (frame.type == HiSlipMsgType::FatalError) {
                const std::string msg(frame.payload.begin(), frame.payload.end());
                disconnect_locked();
                return Error::make(ErrorCode::ProtocolError,
                                   "HiSLIP FatalError (code " +
                                       std::to_string(frame.control_code) + "): " + msg,
                                   address_);
            }
            if (frame.type == HiSlipMsgType::Error) {
                rx_buf_.clear();
                rx_pos_ = 0;
                const std::string msg(frame.payload.begin(), frame.payload.end());
                return Error::make(ErrorCode::ProtocolError,
                                   "HiSLIP Error (code " +
                                       std::to_string(frame.control_code) + "): " + msg,
                                   address_);
            }
            if (frame.type == HiSlipMsgType::Interrupted) {
                rx_buf_.clear();
                rx_pos_ = 0;
                continue;
            }
            if (frame.type == HiSlipMsgType::Data || frame.type == HiSlipMsgType::DataEnd) {
                if (frame.payload.size() > kMaxIncomingPayload - rx_buf_.size()) {
                    disconnect_locked();
                    return Error::make(ErrorCode::ProtocolError,
                                       "HiSLIP assembled message exceeds 64 MiB cap",
                                       address_);
                }
                try {
                    rx_buf_.insert(rx_buf_.end(), frame.payload.begin(), frame.payload.end());
                } catch (const std::bad_alloc&) {
                    disconnect_locked();
                    return Error::make(ErrorCode::InternalError,
                                       "Out of memory assembling HiSLIP message",
                                       address_);
                }
                if (frame.type == HiSlipMsgType::DataEnd) {
                    last_received_message_id_ = frame.param;
                    return Result<void>::success();
                }
                continue;
            }
            disconnect_locked();
            return Error::make(ErrorCode::ProtocolError,
                               "Unexpected HiSLIP frame type during data receive: " +
                                   std::to_string(static_cast<unsigned>(frame.type)),
                               address_);
        }
    }

    Result<std::vector<uint8_t>> read_some_locked(size_t max_bytes) {
        if (rx_pos_ >= rx_buf_.size()) {
            auto r = receive_complete_data_message_locked();
            if (!r) return r.error();
            if (rx_buf_.empty()) {
                return std::vector<uint8_t>{};
            }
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
        if (sync_sock_ == INVALID_SOCKET) {
            return Error::make(ErrorCode::NotConnected, "HiSLIP session not connected", address_);
        }
        if (rx_pos_ >= rx_buf_.size()) {
            auto r = receive_complete_data_message_locked();
            if (!r) return r.error();
            if (rx_pos_ >= rx_buf_.size()) {
                return std::string{};
            }
        }
        const auto begin_it = rx_buf_.begin() + static_cast<std::ptrdiff_t>(rx_pos_);
        const auto lf_it = std::find(begin_it, rx_buf_.end(), static_cast<uint8_t>('\n'));
        std::string line;
        if (lf_it != rx_buf_.end()) {
            line.append(reinterpret_cast<const char*>(&(*begin_it)),
                        static_cast<size_t>(lf_it - begin_it));
            rx_pos_ = static_cast<size_t>(lf_it - rx_buf_.begin()) + 1U;
        } else {
            line.append(reinterpret_cast<const char*>(&(*begin_it)), rx_buf_.size() - rx_pos_);
            rx_pos_ = rx_buf_.size();
        }
        if (rx_pos_ >= rx_buf_.size()) {
            rx_buf_.clear();
            rx_pos_ = 0;
        }
        return internal::strip_trailing_crlf(std::move(line));
    }

    void consume_buffered_eol_locked() noexcept {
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
    std::string sub_address_;
    uint16_t port_{4880};
    uint32_t timeout_ms_{3000};

    mutable std::mutex io_mutex_;
    mutable std::mutex trace_mutex_;
    WireTraceCallback trace_cb_;

    internal::WinsockRef wsa_ref_;
    SOCKET sync_sock_{INVALID_SOCKET};
    SOCKET async_sock_{INVALID_SOCKET};

    [[maybe_unused]] uint8_t overlap_mode_{0};
    uint16_t session_id_{0};
    uint64_t max_message_size_{kDefaultMaxMessageSize};
    uint32_t message_id_{kInitialMessageId};
    uint32_t last_sent_message_id_{kInitialMessageId};
    [[maybe_unused]] uint32_t last_received_message_id_{kInitialMessageId};

    std::vector<uint8_t> rx_buf_;
    size_t rx_pos_{0};
};

} // namespace

namespace internal {

std::unique_ptr<ITransport> make_hislip_transport(
    std::string resource_address,
    std::string host,
    std::string sub_address,
    uint16_t port,
    uint32_t timeout_ms) {
    return std::make_unique<HiSlipTransport>(
        std::move(resource_address), std::move(host), std::move(sub_address), port, timeout_ms);
}

} // namespace internal

} // namespace rflab::transport
