#include "rflab/transport/transport.hpp"
#include "rflab/transport/pxi_dll_host.hpp"
#include "rflab/transport/visa_abi.h"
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
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace rflab::transport {

namespace {

std::mutex& wsa_mutex() {
    static auto* m = new std::mutex();
    return *m;
}
int64_t g_wsa_refcount = 0;

TransportKind classify_resource_kind(std::string_view addr) noexcept {
    const std::string_view s = internal::trim_ascii(addr);
    if (internal::is_hislip_resource(s)) {
        return TransportKind::HiSlip;
    }
    if (internal::starts_with_ci(s, "pxi")) {
        return TransportKind::PxiDll;
    }
    if ((internal::starts_with_ci(s, "tcpip") && internal::ends_with_ci(s, "::socket")) ||
        internal::starts_with_ci(s, "tcp://")) {
        return TransportKind::TcpSocket;
    }
    if (internal::starts_with_ci(s, "gpib") ||
        internal::starts_with_ci(s, "usb") ||
        internal::starts_with_ci(s, "asrl") ||
        (internal::starts_with_ci(s, "tcpip") && internal::ends_with_ci(s, "::instr"))) {
        return TransportKind::Visa;
    }
    if (internal::parse_tcp_socket_address(s)) {
        return TransportKind::TcpSocket;
    }
    return TransportKind::Visa;
}

ResourceInfo probe_single_resource(const std::string& addr, uint32_t timeout_ms) {
    ResourceInfo info;
    info.address = addr;
    info.kind = classify_resource_kind(addr);

    auto open_res = TransportFactory::open(addr, timeout_ms);
    if (!open_res) {
        return info;
    }

    auto transport = std::move(open_res.value());
    transport->set_timeout_ms(timeout_ms);
    if (!transport->connect()) {
        return info;
    }

    info.reachable = true;
    auto idn_res = transport->query("*IDN?");
    if (idn_res) {
        info.idn = std::string(internal::trim_ascii(idn_res.value()));
        const ParsedIdn parsed = parse_idn(info.idn);
        info.manufacturer = parsed.manufacturer;
        info.model = parsed.model;
        info.serial = parsed.serial;
        info.firmware = parsed.firmware;
    }
    transport->disconnect();
    return info;
}

} // namespace

// -----------------------------------------------------------------------------
// WinsockRef (single process-wide refcount shared by TCP SCPI and HiSLIP)
// -----------------------------------------------------------------------------

namespace internal {

WinsockRef::~WinsockRef() {
    release();
}

WinsockRef::WinsockRef(WinsockRef&& other) noexcept : held_(other.held_) {
    other.held_ = false;
}

WinsockRef& WinsockRef::operator=(WinsockRef&& other) noexcept {
    if (this != &other) {
        release();
        held_ = other.held_;
        other.held_ = false;
    }
    return *this;
}

Result<void> WinsockRef::acquire() {
    if (held_) {
        return Result<void>::success();
    }
    std::lock_guard<std::mutex> lock(wsa_mutex());
    if (g_wsa_refcount == 0) {
        WSADATA wsa{};
        const int rc = ::WSAStartup(MAKEWORD(2, 2), &wsa);
        if (rc != 0) {
            return Error::make(ErrorCode::TransportIo,
                               "WSAStartup failed with code " + std::to_string(rc));
        }
    }
    ++g_wsa_refcount;
    held_ = true;
    return Result<void>::success();
}

void WinsockRef::release() noexcept {
    if (!held_) {
        return;
    }
    std::lock_guard<std::mutex> lock(wsa_mutex());
    if (g_wsa_refcount > 0) {
        --g_wsa_refcount;
        if (g_wsa_refcount == 0) {
            (void)::WSACleanup();
        }
    }
    held_ = false;
}

} // namespace internal

// -----------------------------------------------------------------------------
// parse_idn
// -----------------------------------------------------------------------------

ParsedIdn parse_idn(std::string_view idn) {
    ParsedIdn out;
    const std::string_view s = internal::trim_ascii(idn);
    if (s.empty()) {
        return out;
    }

    size_t pos = 0;
    for (int field = 0; field < 4 && pos <= s.size(); ++field) {
        if (field == 3) {
            out.firmware = std::string(internal::trim_ascii(s.substr(pos)));
            break;
        }
        const size_t comma = s.find(',', pos);
        const std::string_view part = (comma == std::string_view::npos)
            ? s.substr(pos)
            : s.substr(pos, comma - pos);
        const std::string_view trimmed = internal::trim_ascii(part);
        switch (field) {
            case 0: out.manufacturer = std::string(trimmed); break;
            case 1: out.model = std::string(trimmed); break;
            case 2: out.serial = std::string(trimmed); break;
            default: break;
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return out;
}

// -----------------------------------------------------------------------------
// TransportFactory
// -----------------------------------------------------------------------------

bool TransportFactory::is_visa_available() {
    return VisaApi::instance().is_loaded();
}

std::string TransportFactory::loaded_visa_dll_name() {
    return VisaApi::instance().loaded_dll_name;
}

Result<std::unique_ptr<ITransport>> TransportFactory::open(
    std::string_view resource_address,
    uint32_t timeout_ms) {
    const std::string_view trimmed = internal::trim_ascii(resource_address);
    if (trimmed.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty resource address");
    }

    // 1. HiSLIP: TCPIP*::*::hislip*::INSTR (case-insensitive)
    if (internal::is_hislip_resource(trimmed)) {
        auto parsed = internal::parse_hislip_address(trimmed);
        if (!parsed) return parsed.error();
        return internal::make_hislip_transport(
            std::string(trimmed),
            std::move(parsed.value().host),
            std::move(parsed.value().sub_address),
            parsed.value().port,
            timeout_ms);
    }

    // 2. TCP raw SCPI socket: TCPIP*::*::*::SOCKET, tcp://host:port, host:port
    if ((internal::starts_with_ci(trimmed, "tcpip") && internal::ends_with_ci(trimmed, "::socket")) ||
        internal::starts_with_ci(trimmed, "tcp://")) {
        auto parsed = internal::parse_tcp_socket_address(trimmed);
        if (!parsed) return parsed.error();
        return internal::make_tcp_scpi_transport(
            std::string(trimmed),
            std::move(parsed.value().host),
            parsed.value().port,
            timeout_ms);
    }

    // 3. PXI modular instruments -> PxiDllTransport (falls back to VISA if MEMACC or explicit VISA fallback needed)
    if (internal::starts_with_ci(trimmed, "pxi")) {
        PxiTransportConfig cfg;
        cfg.timeout_ms = timeout_ms;
        return std::unique_ptr<ITransport>(
            std::make_unique<PxiDllTransport>(std::string(trimmed), std::move(cfg)));
    }

    // 4. VISA resources: GPIB*, USB*, ASRL*, TCPIP*::*::INSTR
    if (internal::starts_with_ci(trimmed, "gpib") ||
        internal::starts_with_ci(trimmed, "usb") ||
        internal::starts_with_ci(trimmed, "asrl") ||
        (internal::starts_with_ci(trimmed, "tcpip") && internal::ends_with_ci(trimmed, "::instr"))) {
        if (!is_visa_available()) {
            return Error::make(
                ErrorCode::DllLoadFailed,
                "VISA resource '" + std::string(trimmed) +
                    "' requires a VISA runtime (visa64.dll / ktvisa64.dll / niVisa64.dll), which is not installed",
                std::string(trimmed));
        }
        return internal::make_visa_transport(std::string(trimmed), timeout_ms);
    }

    // 5. Bare host:port (or [ipv6]:port)
    auto host_port = internal::parse_tcp_socket_address(trimmed);
    if (host_port) {
        return internal::make_tcp_scpi_transport(
            std::string(trimmed),
            std::move(host_port.value().host),
            host_port.value().port,
            timeout_ms);
    }

    return Error::make(ErrorCode::InvalidArgument,
                       "Unrecognized instrument resource address: " + std::string(trimmed),
                       std::string(trimmed));
}

std::vector<ResourceInfo> TransportFactory::discover_resources(
    const std::vector<std::string>& probe_tcp_endpoints,
    uint32_t probe_timeout_ms) {
    std::vector<ResourceInfo> discovered;
    std::unordered_set<std::string> seen_lower;

    // Step 1: Enumerate VISA resources if runtime DLL is available.
    const std::vector<std::string> visa_addrs = internal::visa_find_resources();
    for (const std::string& addr : visa_addrs) {
        const std::string key = internal::to_lower_ascii(internal::trim_ascii(addr));
        if (key.empty() || !seen_lower.insert(key).second) {
            continue;
        }
        discovered.push_back(probe_single_resource(addr, probe_timeout_ms));
    }

    // Step 2: Deduplicate caller-provided TCP/HiSLIP endpoints to probe.
    std::vector<std::string> to_probe;
    to_probe.reserve(probe_tcp_endpoints.size());
    for (const std::string& raw : probe_tcp_endpoints) {
        const std::string trimmed(internal::trim_ascii(raw));
        const std::string key = internal::to_lower_ascii(trimmed);
        if (key.empty() || !seen_lower.insert(key).second) {
            continue;
        }
        to_probe.push_back(trimmed);
    }

    if (to_probe.empty()) {
        return discovered;
    }

    // Hold one WinSock ref across all probe workers so WSAStartup/WSACleanup doesn't thrash.
    internal::WinsockRef wsa_guard;
    if (!wsa_guard.acquire()) {
        return discovered;
    }

    if (to_probe.size() == 1) {
        discovered.push_back(probe_single_resource(to_probe[0], probe_timeout_ms));
        return discovered;
    }

    std::vector<ResourceInfo> probe_results(to_probe.size());
    std::atomic<size_t> next_index{0};
    const size_t worker_count = std::min<size_t>(16, to_probe.size());
    std::vector<std::thread> workers;
    workers.reserve(worker_count);

    for (size_t w = 0; w < worker_count; ++w) {
        workers.emplace_back([&]() {
            while (true) {
                const size_t idx = next_index.fetch_add(1, std::memory_order_relaxed);
                if (idx >= to_probe.size()) {
                    break;
                }
                try {
                    probe_results[idx] = probe_single_resource(to_probe[idx], probe_timeout_ms);
                } catch (...) {
                    ResourceInfo fallback;
                    fallback.address = to_probe[idx];
                    fallback.kind = classify_resource_kind(to_probe[idx]);
                    probe_results[idx] = std::move(fallback);
                }
            }
        });
    }
    for (auto& th : workers) {
        th.join();
    }

    for (auto& info : probe_results) {
        discovered.push_back(std::move(info));
    }
    return discovered;
}

} // namespace rflab::transport
