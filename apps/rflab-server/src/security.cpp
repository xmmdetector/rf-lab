#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

#include "security.hpp"

#include <rflab/core/types.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace rflab::server {

namespace {

constexpr char ascii_tolower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool iequals_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_tolower(a[i]) != ascii_tolower(b[i])) {
            return false;
        }
    }
    return true;
}

bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) {
        return false;
    }
    return iequals_ascii(s.substr(0, prefix.size()), prefix);
}

int hex_digit_value(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool parse_port_str(std::string_view port_sv, uint16_t& port_out) noexcept {
    if (port_sv.empty() || port_sv.size() > 5U) {
        return false;
    }
    uint32_t port = 0;
    for (char c : port_sv) {
        if (c < '0' || c > '9') {
            return false;
        }
        port = port * 10U + static_cast<uint32_t>(c - '0');
    }
    if (port < 1U || port > 65535U) {
        return false;
    }
    port_out = static_cast<uint16_t>(port);
    return true;
}

bool is_loopback_authority(std::string_view authority,
                           uint16_t expected_port = 0,
                           bool require_exact_port = false) noexcept {
    if (authority.empty()) {
        return false;
    }
    for (unsigned char uc : authority) {
        if (uc <= 0x20U || uc == 0x7FU || uc == '/' || uc == '\\' ||
            uc == '@' || uc == '?' || uc == '#') {
            return false;
        }
    }

    std::string_view host = authority;
    std::string_view port_sv;
    bool has_port = false;
    uint16_t parsed_port = 0;
    if (const std::size_t colon = authority.find(':'); colon != std::string_view::npos) {
        if (authority.find(':', colon + 1U) != std::string_view::npos) {
            return false; // Reject multiple colons (e.g., ambiguous IPv6/malformed authority)
        }
        host = authority.substr(0, colon);
        port_sv = authority.substr(colon + 1U);
        if (!parse_port_str(port_sv, parsed_port)) {
            return false;
        }
        has_port = true;
    }

    if (host != "127.0.0.1" && !iequals_ascii(host, "localhost")) {
        return false;
    }
    if (require_exact_port && expected_port != 0U) {
        if (!has_port || parsed_port != expected_port) {
            return false;
        }
    }
    return true;
}

bool percent_decode_once(std::string_view in, std::string& out, bool& had_percent) {
    out.clear();
    out.reserve(in.size());
    had_percent = false;

    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '%') {
            had_percent = true;
            if (i + 2U >= in.size()) {
                return false;
            }
            const int hi = hex_digit_value(in[i + 1U]);
            const int lo = hex_digit_value(in[i + 2U]);
            if (hi < 0 || lo < 0) {
                return false;
            }
            const unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
            if (decoded == 0U || decoded == '\\' || decoded < 0x20U || decoded == 0x7FU) {
                return false;
            }
            out.push_back(static_cast<char>(decoded));
            i += 2U;
        } else {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (uc == 0U || uc == '\\' || uc < 0x20U || uc == 0x7FU) {
                return false;
            }
            out.push_back(c);
        }
    }
    return true;
}

bool path_has_traversal_or_dotfile(std::string_view p) noexcept {
    std::size_t pos = 0;
    while (pos <= p.size()) {
        const std::size_t next = p.find('/', pos);
        const std::size_t len = (next == std::string_view::npos) ? (p.size() - pos) : (next - pos);
        const std::string_view seg = p.substr(pos, len);
        if (seg == ".." || seg == "." ||
            (!seg.empty() && seg.front() == '.') ||
            seg.find('\\') != std::string_view::npos) {
            return true;
        }
        if (next == std::string_view::npos) {
            break;
        }
        pos = next + 1U;
    }
    return false;
}

bool path_starts_with_component_wise(const std::filesystem::path& candidate,
                                     const std::filesystem::path& root) {
    auto cand_it = candidate.begin();
    auto root_it = root.begin();
    for (; root_it != root.end(); ++root_it, ++cand_it) {
        if (cand_it == candidate.end()) {
            return false;
        }
#ifdef _WIN32
        std::wstring cw = cand_it->wstring();
        std::wstring rw = root_it->wstring();
        std::transform(cw.begin(), cw.end(), cw.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });
        std::transform(rw.begin(), rw.end(), rw.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });
        if (cw != rw) {
            return false;
        }
#else
        if (*cand_it != *root_it) {
            return false;
        }
#endif
    }
    return true;
}

double finite_or(double v, double fallback) noexcept {
    return std::isfinite(v) ? v : fallback;
}

} // namespace

std::string generate_csprng_token_hex(std::size_t num_bytes) {
    if (num_bytes == 0U || num_bytes > 1024U) {
        throw std::invalid_argument("CSPRNG token byte length must be between 1 and 1024.");
    }

    std::vector<uint8_t> bytes(num_bytes, 0U);
#ifdef _WIN32
    const NTSTATUS status = ::BCryptGenRandom(
        nullptr,
        reinterpret_cast<PUCHAR>(bytes.data()),
        static_cast<ULONG>(bytes.size()),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status < 0) {
        throw std::runtime_error("BCryptGenRandom failed with NTSTATUS " + std::to_string(status));
    }
#else
    std::ifstream urandom("/dev/urandom", std::ios::binary);
    if (!urandom.read(reinterpret_cast<char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Failed to read cryptographic randomness from /dev/urandom.");
    }
#endif

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(num_bytes * 2U);
    for (uint8_t b : bytes) {
        hex.push_back(kHex[(b >> 4U) & 0x0FU]);
        hex.push_back(kHex[b & 0x0FU]);
    }
    return hex;
}

bool constant_time_equals(std::string_view a, std::string_view b) noexcept {
    volatile std::size_t diff = a.size() ^ b.size();
    const std::size_t max_len = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < max_len; ++i) {
        const unsigned char ca = (i < a.size()) ? static_cast<unsigned char>(a[i]) : 0U;
        const unsigned char cb = (i < b.size()) ? static_cast<unsigned char>(b[i]) : 0U;
        diff = static_cast<std::size_t>(diff | static_cast<std::size_t>(ca ^ cb));
    }
    return diff == 0U;
}

bool validate_loopback_host_and_origin(std::string_view host_hdr,
                                       std::string_view origin_hdr,
                                       uint16_t expected_port,
                                       bool allow_vite_dev_origin,
                                       std::string_view explicit_allow_origin) noexcept {
    // Trim optional HTTP OWS around Host header.
    while (!host_hdr.empty() && (host_hdr.front() == ' ' || host_hdr.front() == '\t')) {
        host_hdr.remove_prefix(1U);
    }
    while (!host_hdr.empty() && (host_hdr.back() == ' ' || host_hdr.back() == '\t')) {
        host_hdr.remove_suffix(1U);
    }
    if (!is_loopback_authority(host_hdr, expected_port, expected_port != 0U)) {
        return false;
    }

    while (!origin_hdr.empty() && (origin_hdr.front() == ' ' || origin_hdr.front() == '\t')) {
        origin_hdr.remove_prefix(1U);
    }
    while (!origin_hdr.empty() && (origin_hdr.back() == ' ' || origin_hdr.back() == '\t')) {
        origin_hdr.remove_suffix(1U);
    }

    if (origin_hdr.empty()) {
        return true; // Direct non-browser local clients omit Origin.
    }

    if (iequals_ascii(origin_hdr, "null")) {
        return false; // Block opaque/sandboxed-iframe CSRF origins.
    }

    // Explicit --allow-origin match (exact scheme + authority, no trailing slashes/whitespace).
    if (!explicit_allow_origin.empty() && iequals_ascii(origin_hdr, explicit_allow_origin)) {
        return true;
    }

    // Allow Vite dev server (port 5173) ONLY when explicitly opted in (--no-auth).
    if (allow_vite_dev_origin &&
        (iequals_ascii(origin_hdr, "http://127.0.0.1:5173") ||
         iequals_ascii(origin_hdr, "http://localhost:5173"))) {
        return true;
    }

    // Strict same-scheme HTTP + exact loopback host/port matching server bound_port.
    if (!starts_with_ci(origin_hdr, "http://")) {
        return false;
    }
    const std::string_view authority = origin_hdr.substr(7U);
    return is_loopback_authority(authority, expected_port, expected_port != 0U);
}

std::optional<std::filesystem::path> resolve_jailed_static_path(
    const std::filesystem::path& root_dir,
    std::string_view url_path) {
    if (root_dir.empty()) {
        return std::nullopt;
    }

    // Reject NUL bytes anywhere in the raw request target.
    if (url_path.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }

    // Strip query string and fragment.
    if (const std::size_t q = url_path.find_first_of("?#"); q != std::string_view::npos) {
        url_path = url_path.substr(0, q);
    }

    if (url_path.empty()) {
        url_path = "/";
    }

    // Reject backslashes, raw traversal, or dotfiles immediately.
    if (url_path.find('\\') != std::string_view::npos || path_has_traversal_or_dotfile(url_path)) {
        return std::nullopt;
    }

    // Single percent-decode, rejecting malformed escapes, NUL, backslash, and control chars.
    std::string decoded;
    bool had_percent = false;
    if (!percent_decode_once(url_path, decoded, had_percent)) {
        return std::nullopt;
    }

    // Reject double-encoded traversal attempts (e.g. %252e%252e, %252f, %255c).
    if (had_percent && decoded.find('%') != std::string::npos) {
        std::string decoded2;
        bool had_percent2 = false;
        if (!percent_decode_once(decoded, decoded2, had_percent2) ||
            path_has_traversal_or_dotfile(decoded2) ||
            decoded2.find(':') != std::string::npos) {
            return std::nullopt;
        }
    }

    if (decoded.find('\\') != std::string::npos || path_has_traversal_or_dotfile(decoded)) {
        return std::nullopt;
    }

    std::string_view rel = decoded;
    while (!rel.empty() && rel.front() == '/') {
        rel.remove_prefix(1U);
    }

    // Reject Windows drive letters / alternate data streams / colon tricks.
    if (rel.find(':') != std::string_view::npos) {
        return std::nullopt;
    }

    std::string clean_rel = rel.empty() ? std::string("index.html") : std::string(rel);

    std::error_code ec;
    const std::filesystem::path root_canon = std::filesystem::weakly_canonical(root_dir, ec);
    if (ec || root_canon.empty()) {
        return std::nullopt;
    }

    const std::filesystem::path combined = root_canon / std::filesystem::path(clean_rel);
    ec.clear();
    const std::filesystem::path resolved = std::filesystem::weakly_canonical(combined, ec);
    if (ec || resolved.empty()) {
        return std::nullopt;
    }

    if (!path_starts_with_component_wise(resolved, root_canon)) {
        return std::nullopt;
    }

    return resolved;
}

nlohmann::json audit_entry_to_json(const AuditEntry& entry) {
    return nlohmann::json{
        {"timestamp_ms", entry.timestamp_ms},
        {"actor", entry.actor},
        {"action", entry.action},
        {"allowed", entry.allowed},
        {"detail", entry.detail}
    };
}

AuditLogger::AuditLogger(std::size_t max_entries)
    : max_entries_(max_entries == 0U ? 1000U : max_entries) {}

AuditLogger::~AuditLogger() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_.is_open()) {
        file_.flush();
        file_.close();
    }
}

bool AuditLogger::set_log_file(const std::string& path) {
    if (path.empty() || path.find('\0') != std::string::npos) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (file_.is_open()) {
        file_.close();
    }
    try {
        const std::filesystem::path fs_path(path);
        if (fs_path.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(fs_path.parent_path(), ec);
        }
        file_.open(path, std::ios::out | std::ios::app | std::ios::binary);
        return file_.is_open();
    } catch (...) {
        return false;
    }
}

void AuditLogger::record(std::string actor,
                         std::string action,
                         bool allowed,
                         std::string detail) {
    static constexpr std::size_t kMaxActorLen = 64U;
    static constexpr std::size_t kMaxActionLen = 128U;
    static constexpr std::size_t kMaxDetailLen = 1024U;
    static constexpr int64_t kRateWindowMs = 1000;
    static constexpr std::size_t kMaxBurstPerWindow = 10U;

    if (actor.size() > kMaxActorLen) {
        actor.resize(kMaxActorLen);
    }
    if (action.size() > kMaxActionLen) {
        action.resize(kMaxActionLen);
    }
    if (detail.size() > kMaxDetailLen) {
        detail.resize(kMaxDetailLen);
    }

    AuditEntry entry{};
    entry.timestamp_ms = current_timestamp_ms();
    entry.actor = std::move(actor);
    entry.action = std::move(action);
    entry.allowed = allowed;
    entry.detail = std::move(detail);

    std::lock_guard<std::mutex> lock(mutex_);
    // Rate-limit bursty unauth/host-origin rejection logs to prevent audit ring flooding.
    if (!entry.allowed &&
        (entry.action == "auth_check" || entry.action == "host_origin_check")) {
        if (rate_window_start_ms_ == 0 ||
            (entry.timestamp_ms - rate_window_start_ms_) >= kRateWindowMs) {
            rate_window_start_ms_ = entry.timestamp_ms;
            unauth_count_in_window_ = 0U;
            host_reject_count_in_window_ = 0U;
        }
        std::size_t& bucket = (entry.action == "auth_check")
            ? unauth_count_in_window_
            : host_reject_count_in_window_;
        if (bucket >= kMaxBurstPerWindow) {
            return;
        }
        ++bucket;
    }

    entries_.push_back(entry);
    while (entries_.size() > max_entries_) {
        entries_.pop_front();
    }
    if (file_.is_open()) {
        try {
            file_ << audit_entry_to_json(entry).dump(
                         -1, ' ', false, nlohmann::json::error_handler_t::replace)
                  << '\n';
            file_.flush();
        } catch (...) {
            // Never throw from audit logging path.
        }
    }
}

std::vector<AuditEntry> AuditLogger::recent(std::size_t max_count) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (max_count == 0U || max_count >= entries_.size()) {
        return {entries_.begin(), entries_.end()};
    }
    const auto start = entries_.end() - static_cast<std::ptrdiff_t>(max_count);
    return {start, entries_.end()};
}

std::size_t AuditLogger::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

engine::SafetyLimits SecurityPolicy::clamp_safety_limits(
    const engine::SafetyLimits& requested) const noexcept {
    // Fail-closed: non-finite values drop to the safest minimum bound, never the hard ceiling.
    engine::SafetyLimits out{};
    out.max_source_dbm = std::clamp(
        finite_or(requested.max_source_dbm, -100.0),
        -100.0, hard_ceilings.max_source_dbm);
    out.max_drain_current_a = std::clamp(
        finite_or(requested.max_drain_current_a, 0.001),
        0.001, hard_ceilings.max_drain_current_a);
    out.max_gate_current_a = std::clamp(
        finite_or(requested.max_gate_current_a, 0.0001),
        0.0001, hard_ceilings.max_gate_current_a);
    out.max_drain_voltage_v = std::clamp(
        finite_or(requested.max_drain_voltage_v, 0.0),
        0.0, hard_ceilings.max_drain_voltage_v);
    out.enforce_pinch_off_sequence =
        hard_ceilings.enforce_pinch_off_sequence ? true : requested.enforce_pinch_off_sequence;
    out.watchdog_poll_ms = std::clamp<uint32_t>(requested.watchdog_poll_ms, 5U, 500U);
    return out;
}

void SecurityPolicy::clamp_sweep_plan(engine::SweepPlan& plan) const {
    plan.safety = clamp_safety_limits(plan.safety);
    if (plan.steps.size() > 64U) {
        plan.steps.resize(64U);
    }

    for (auto& step : plan.steps) {
        step.wait_s = std::clamp(finite_or(step.wait_s, 0.0), 0.0, 60.0);
        step.start_pin_dbm = std::clamp(finite_or(step.start_pin_dbm, -100.0),
                                        -120.0, plan.safety.max_source_dbm);
        step.stop_pin_dbm = std::clamp(finite_or(step.stop_pin_dbm, -100.0),
                                       -120.0, plan.safety.max_source_dbm);
        step.vna_power_dbm = std::clamp(finite_or(step.vna_power_dbm, -100.0),
                                        -100.0, plan.safety.max_source_dbm);
        step.freq_points = std::clamp(step.freq_points, 1, 201);
        step.power_points = std::clamp(step.power_points, 1, 501);
        step.trace_points = std::clamp(step.trace_points, 2, 8001);
        step.iq_num_symbols = std::clamp(step.iq_num_symbols, 16, 4096);
        step.load_pull_max_gamma = std::clamp(finite_or(step.load_pull_max_gamma, 0.0), 0.0, 0.95);
        step.load_pull_rings = std::clamp(step.load_pull_rings, 1, 8);
        step.load_pull_angles = std::clamp(step.load_pull_angles, 4, 36);
        step.wafer_radius_dies = std::clamp(step.wafer_radius_dies, 1, 10);

        if (step.bias_channels.size() > 8U) {
            step.bias_channels.resize(8U);
        }

        for (auto& ch : step.bias_channels) {
            if (ch.is_gate) {
                ch.current_limit_a = std::clamp(
                    finite_or(ch.current_limit_a, 0.0001),
                    0.0001, plan.safety.max_gate_current_a);
                ch.target_voltage_v = std::clamp(
                    finite_or(ch.target_voltage_v, -4.0), -15.0, 2.0);
                ch.pinch_off_v = std::clamp(
                    finite_or(ch.pinch_off_v, -4.0), -15.0, 0.0);
            } else {
                ch.current_limit_a = std::clamp(
                    finite_or(ch.current_limit_a, 0.001),
                    0.001, plan.safety.max_drain_current_a);
                ch.target_voltage_v = std::clamp(
                    finite_or(ch.target_voltage_v, 0.0), 0.0, plan.safety.max_drain_voltage_v);
                ch.pinch_off_v = std::clamp(
                    finite_or(ch.pinch_off_v, 0.0), 0.0, plan.safety.max_drain_voltage_v);
            }
            if (ch.pinch_off_v > ch.target_voltage_v) {
                ch.pinch_off_v = ch.target_voltage_v;
            }
            ch.ramp_delay_s = std::clamp(finite_or(ch.ramp_delay_s, 0.002), 0.0, 1.0);
            ch.ramp_step_v = std::clamp(finite_or(ch.ramp_step_v, 1.0), 0.05, 5.0);
        }
    }
}

} // namespace rflab::server
