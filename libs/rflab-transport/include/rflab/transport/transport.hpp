#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rflab/core/result.hpp"

namespace rflab::transport {

enum class TransportKind {
    Visa,
    TcpSocket,
    HiSlip,
    PxiDll,
    Plugin
};

constexpr std::string_view transport_kind_to_string(TransportKind kind) noexcept {
    switch (kind) {
        case TransportKind::Visa:      return "VISA";
        case TransportKind::TcpSocket: return "TCPIP-SOCKET";
        case TransportKind::HiSlip:    return "HiSLIP";
        case TransportKind::PxiDll:    return "PXI-DLL";
        case TransportKind::Plugin:    return "Plugin";
    }
    return "Unknown";
}

struct WireTraceEntry {
    int64_t timestamp_ms{0};
    bool is_tx{true};
    std::string resource;
    std::string payload;
};

using WireTraceCallback = std::function<void(const WireTraceEntry&)>;

struct ResourceInfo {
    std::string address;
    TransportKind kind{TransportKind::TcpSocket};
    bool reachable{false};
    std::string idn;
    std::string manufacturer;
    std::string model;
    std::string serial;
    std::string firmware;
};

class ITransport {
public:
    virtual ~ITransport() = default;

    [[nodiscard]] virtual TransportKind kind() const noexcept = 0;
    [[nodiscard]] virtual std::string address() const = 0;

    virtual Result<void> connect() = 0;
    virtual void disconnect() = 0;
    [[nodiscard]] virtual bool is_connected() const noexcept = 0;

    virtual void set_timeout_ms(uint32_t timeout_ms) = 0;

    virtual Result<void> write(std::string_view cmd) = 0;
    virtual Result<std::string> read_line() = 0;
    virtual Result<std::vector<uint8_t>> read_bytes(size_t max_bytes) = 0;

    virtual Result<std::string> query(std::string_view cmd) = 0;
    virtual Result<std::vector<uint8_t>> query_binary_block(std::string_view cmd) = 0;

    virtual Result<void> wait_opc(uint32_t timeout_ms = 5000) = 0;
    virtual Result<uint8_t> read_stb() = 0;
    virtual Result<void> clear() = 0;

    virtual void set_trace_callback(WireTraceCallback cb) = 0;
};

struct ParsedIdn {
    std::string manufacturer;
    std::string model;
    std::string serial;
    std::string firmware;
};

[[nodiscard]] ParsedIdn parse_idn(std::string_view idn);

class TransportFactory {
public:
    // Routes:
    // - TCPIP*::*::hislip*::INSTR (case-insensitive) -> HiSlipTransport
    // - TCPIP*::*::*::SOCKET, tcp://host:port, host:port -> TcpScpiTransport
    // - GPIB*, USB*, ASRL*, TCPIP*::*::INSTR -> VisaTransport (graceful error if VISA DLL absent)
    // - PXI* -> PxiDllTransport (falls back to VisaTransport if no PXI vendor DLL matches and VISA exists)
    static Result<std::unique_ptr<ITransport>> open(
        std::string_view resource_address,
        uint32_t timeout_ms = 3000);

    [[nodiscard]] static bool is_visa_available();
    [[nodiscard]] static std::string loaded_visa_dll_name();

    static std::vector<ResourceInfo> discover_resources(
        const std::vector<std::string>& probe_tcp_endpoints = {},
        uint32_t probe_timeout_ms = 400);
};

} // namespace rflab::transport
