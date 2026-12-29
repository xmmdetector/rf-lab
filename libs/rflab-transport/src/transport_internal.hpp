#pragma once

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rflab/core/result.hpp"
#include "rflab/transport/transport.hpp"

namespace rflab::transport::internal {

// Process-wide reference-counted WinSock2 lifetime guard (implemented in discovery.cpp).
class WinsockRef {
public:
    WinsockRef() = default;
    ~WinsockRef();

    WinsockRef(const WinsockRef&) = delete;
    WinsockRef& operator=(const WinsockRef&) = delete;
    WinsockRef(WinsockRef&& other) noexcept;
    WinsockRef& operator=(WinsockRef&& other) noexcept;

    Result<void> acquire();
    void release() noexcept;
    [[nodiscard]] bool held() const noexcept { return held_; }

private:
    bool held_{false};
};

inline int64_t now_epoch_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

inline std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

inline std::string_view trim_ascii(std::string_view s) noexcept {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return s;
}

inline std::string strip_trailing_crlf(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    return s;
}

inline std::string ensure_lf_terminated(std::string_view cmd) {
    std::string out(cmd);
    if (out.empty() || out.back() != '\n') {
        out.push_back('\n');
    }
    return out;
}

inline bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

inline bool ends_with_ci(std::string_view s, std::string_view suffix) noexcept {
    if (s.size() < suffix.size()) return false;
    const size_t offset = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[offset + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

inline bool equals_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    return starts_with_ci(a, b);
}

inline std::vector<std::string_view> split_visa_fields(std::string_view addr) {
    std::vector<std::string_view> fields;
    size_t start = 0;
    while (start <= addr.size()) {
        const size_t pos = addr.find("::", start);
        if (pos == std::string_view::npos) {
            fields.push_back(addr.substr(start));
            break;
        }
        fields.push_back(addr.substr(start, pos - start));
        start = pos + 2;
    }
    return fields;
}

struct ParsedEndpoint {
    std::string host;
    uint16_t port{5025};
};

struct ParsedHiSlipAddress {
    std::string host;
    std::string sub_address{"hislip0"};
    uint16_t port{4880};
};

inline Result<uint16_t> parse_port(std::string_view text) {
    text = trim_ascii(text);
    if (text.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty TCP port");
    }
    uint32_t value = 0;
    for (unsigned char ch : text) {
        if (ch < '0' || ch > '9') {
            return Error::make(ErrorCode::InvalidArgument, "Invalid TCP port: " + std::string(text));
        }
        value = value * 10U + static_cast<uint32_t>(ch - '0');
        if (value > 65535U) {
            return Error::make(ErrorCode::InvalidArgument, "TCP port out of range: " + std::string(text));
        }
    }
    if (value == 0U) {
        return Error::make(ErrorCode::InvalidArgument, "TCP port must be in range 1..65535");
    }
    return static_cast<uint16_t>(value);
}

inline Result<ParsedEndpoint> parse_tcp_socket_address(std::string_view raw) {
    std::string_view s = trim_ascii(raw);
    if (s.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty TCP socket address");
    }

    // Form 1: TCPIP[n]::host::port::SOCKET
    if (starts_with_ci(s, "tcpip") && ends_with_ci(s, "::socket")) {
        const auto fields = split_visa_fields(s);
        if (fields.size() != 4 || trim_ascii(fields[1]).empty()) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Malformed TCPIP SOCKET resource string", std::string(s));
        }
        auto port_res = parse_port(fields[2]);
        if (!port_res) return port_res.error();
        return ParsedEndpoint{std::string(trim_ascii(fields[1])), port_res.value()};
    }

    // Form 2: tcp://host[:port] or tcp://[ipv6][:port]
    if (starts_with_ci(s, "tcp://")) {
        s.remove_prefix(6);
        if (s.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Missing host in tcp:// URI");
        }
        if (s.front() == '[') {
            const size_t close = s.find(']');
            if (close == std::string_view::npos || close <= 1) {
                return Error::make(ErrorCode::InvalidArgument, "Malformed IPv6 host in tcp:// URI");
            }
            const std::string host(s.substr(1, close - 1));
            std::string_view rest = s.substr(close + 1);
            if (rest.empty()) {
                return ParsedEndpoint{host, 5025};
            }
            if (rest.front() != ':') {
                return Error::make(ErrorCode::InvalidArgument, "Unexpected suffix after IPv6 host");
            }
            auto port_res = parse_port(rest.substr(1));
            if (!port_res) return port_res.error();
            return ParsedEndpoint{host, port_res.value()};
        }
        const size_t colon = s.rfind(':');
        if (colon == std::string_view::npos) {
            return ParsedEndpoint{std::string(s), 5025};
        }
        const std::string_view host = trim_ascii(s.substr(0, colon));
        if (host.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty host in tcp:// URI");
        }
        auto port_res = parse_port(s.substr(colon + 1));
        if (!port_res) return port_res.error();
        return ParsedEndpoint{std::string(host), port_res.value()};
    }

    // Form 3: host:port or [ipv6]:port (must not contain "::" or "://")
    if (s.find("::") != std::string_view::npos || s.find("://") != std::string_view::npos) {
        return Error::make(ErrorCode::InvalidArgument, "Not a TCP socket endpoint", std::string(s));
    }
    if (s.front() == '[') {
        const size_t close = s.find(']');
        if (close == std::string_view::npos || close <= 1 ||
            close + 2 >= s.size() || s[close + 1] != ':') {
            return Error::make(ErrorCode::InvalidArgument, "Malformed [IPv6]:port endpoint");
        }
        auto port_res = parse_port(s.substr(close + 2));
        if (!port_res) return port_res.error();
        return ParsedEndpoint{std::string(s.substr(1, close - 1)), port_res.value()};
    }
    const size_t colon = s.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 >= s.size()) {
        return Error::make(ErrorCode::InvalidArgument, "Expected host:port endpoint", std::string(s));
    }
    auto port_res = parse_port(s.substr(colon + 1));
    if (!port_res) return port_res.error();
    return ParsedEndpoint{std::string(trim_ascii(s.substr(0, colon))), port_res.value()};
}

inline bool is_hislip_resource(std::string_view raw) noexcept {
    const std::string_view s = trim_ascii(raw);
    if (!starts_with_ci(s, "tcpip") || !ends_with_ci(s, "::instr")) {
        return false;
    }
    const auto fields = split_visa_fields(s);
    if (fields.size() != 4) {
        return false;
    }
    return starts_with_ci(trim_ascii(fields[2]), "hislip");
}

inline Result<ParsedHiSlipAddress> parse_hislip_address(std::string_view raw) {
    const std::string_view s = trim_ascii(raw);
    if (!is_hislip_resource(s)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Malformed HiSLIP resource address", std::string(s));
    }
    const auto fields = split_visa_fields(s);
    ParsedHiSlipAddress out;
    out.host = std::string(trim_ascii(fields[1]));
    if (out.host.empty()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Empty host in HiSLIP resource address", std::string(s));
    }
    std::string_view hislip_field = trim_ascii(fields[2]);
    const size_t comma = hislip_field.find(',');
    if (comma != std::string_view::npos) {
        out.sub_address = std::string(trim_ascii(hislip_field.substr(0, comma)));
        auto port_res = parse_port(hislip_field.substr(comma + 1));
        if (!port_res) return port_res.error();
        out.port = port_res.value();
    } else {
        out.sub_address = std::string(hislip_field);
        out.port = 4880;
    }
    if (out.sub_address.empty()) {
        out.sub_address = "hislip0";
    }
    return out;
}

// Shared IEEE 488.2 definite/indefinite length binary block parser.
// `read_exact` must return up to max_bytes (>0 bytes) per call, blocking up to transport timeout.
inline Result<std::vector<uint8_t>> parse_ieee4882_block(
    const std::function<Result<std::vector<uint8_t>>(size_t)>& read_chunk,
    const std::function<void()>& consume_optional_eol,
    std::string_view context) {
    constexpr size_t kMaxLeadingWs = 16;
    constexpr uint64_t kMaxBlockBytes = 64ULL * 1024ULL * 1024ULL; // 64 MiB safety cap
    constexpr size_t kMaxInitialReserve = 4U * 1024U * 1024U;

    uint8_t first = 0;
    bool found_hash = false;
    for (size_t i = 0; i <= kMaxLeadingWs; ++i) {
        auto r = read_chunk(1);
        if (!r) return r.error();
        if (r.value().empty()) {
            return Error::make(ErrorCode::ParseError,
                               "Unexpected EOF waiting for IEEE 488.2 '#' header",
                               std::string(context));
        }
        first = r.value()[0];
        if (first == '#') {
            found_hash = true;
            break;
        }
        if (first != ' ' && first != '\t' && first != '\r' && first != '\n') {
            return Error::make(ErrorCode::ParseError,
                               std::string("Expected IEEE 488.2 '#' header, got '") +
                                   static_cast<char>(first) + "'",
                               std::string(context));
        }
    }
    if (!found_hash) {
        return Error::make(ErrorCode::ParseError,
                           "Too much leading whitespace before IEEE 488.2 '#' header",
                           std::string(context));
    }

    auto digit_res = read_chunk(1);
    if (!digit_res || digit_res.value().empty()) {
        return digit_res ? Result<std::vector<uint8_t>>(Error::make(
                               ErrorCode::ParseError,
                               "Truncated IEEE 488.2 block length descriptor",
                               std::string(context)))
                         : Result<std::vector<uint8_t>>(digit_res.error());
    }
    const uint8_t dchar = digit_res.value()[0];
    if (dchar < '0' || dchar > '9') {
        return Error::make(ErrorCode::ParseError,
                           "Invalid IEEE 488.2 digit count character",
                           std::string(context));
    }

    const uint32_t ndigits = static_cast<uint32_t>(dchar - '0');
    if (ndigits == 0) {
        // Indefinite-length block (#0...<LF>) per IEEE 488.2 section 7.7.6.3
        std::vector<uint8_t> payload;
        bool terminated = false;
        while (true) {
            auto ch_res = read_chunk(1);
            if (!ch_res) return ch_res.error();
            if (ch_res.value().empty()) {
                return Error::make(ErrorCode::TransportIo,
                                   "Connection closed mid IEEE 488.2 indefinite binary block",
                                   std::string(context));
            }
            const uint8_t b = ch_res.value()[0];
            if (b == '\n') {
                terminated = true;
                break;
            }
            if (payload.size() >= kMaxBlockBytes) {
                return Error::make(ErrorCode::ParseError,
                                   "IEEE 488.2 indefinite block exceeds 64 MiB safety cap",
                                   std::string(context));
            }
            payload.push_back(b);
        }
        if (terminated && !payload.empty() && payload.back() == '\r') {
            payload.pop_back();
        }
        return payload;
    }

    // Read exact ndigits ASCII count
    std::string count_str;
    count_str.reserve(ndigits);
    while (count_str.size() < ndigits) {
        auto r = read_chunk(ndigits - count_str.size());
        if (!r) return r.error();
        if (r.value().empty()) {
            return Error::make(ErrorCode::ParseError,
                               "Truncated IEEE 488.2 byte count",
                               std::string(context));
        }
        for (uint8_t b : r.value()) {
            if (b < '0' || b > '9') {
                return Error::make(ErrorCode::ParseError,
                                   "Non-digit in IEEE 488.2 byte count",
                                   std::string(context));
            }
            count_str.push_back(static_cast<char>(b));
        }
    }

    uint64_t expected_bytes = 0;
    for (char ch : count_str) {
        expected_bytes = expected_bytes * 10ULL + static_cast<uint64_t>(ch - '0');
        if (expected_bytes > kMaxBlockBytes) {
            return Error::make(ErrorCode::ParseError,
                               "IEEE 488.2 block exceeds 64 MiB safety cap",
                               std::string(context));
        }
    }

    std::vector<uint8_t> payload;
    payload.reserve(std::min<size_t>(static_cast<size_t>(expected_bytes), kMaxInitialReserve));
    while (payload.size() < static_cast<size_t>(expected_bytes)) {
        const size_t remaining = static_cast<size_t>(expected_bytes) - payload.size();
        const size_t req = remaining > 65536 ? 65536 : remaining;
        auto r = read_chunk(req);
        if (!r) return r.error();
        if (r.value().empty()) {
            return Error::make(ErrorCode::TransportIo,
                               "Connection closed mid IEEE 488.2 binary block",
                               std::string(context));
        }
        payload.insert(payload.end(), r.value().begin(), r.value().end());
    }

    if (consume_optional_eol) {
        consume_optional_eol();
    }
    return payload;
}

// Concrete transport constructors implemented in their respective .cpp files.
std::unique_ptr<ITransport> make_tcp_scpi_transport(
    std::string resource_address,
    std::string host,
    uint16_t port,
    uint32_t timeout_ms);

std::unique_ptr<ITransport> make_hislip_transport(
    std::string resource_address,
    std::string host,
    std::string sub_address,
    uint16_t port,
    uint32_t timeout_ms);

std::unique_ptr<ITransport> make_visa_transport(
    std::string resource_address,
    uint32_t timeout_ms);

std::vector<std::string> visa_find_resources();

} // namespace rflab::transport::internal
