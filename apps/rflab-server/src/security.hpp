#pragma once

#include <rflab/engine/safety_interlock.hpp>
#include <rflab/engine/sweep_plan.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rflab::server {

/// Generate a cryptographically strong random hex token (default: 32 bytes = 256 bits = 64 hex chars).
[[nodiscard]] std::string generate_csprng_token_hex(std::size_t num_bytes = 32);

/// Constant-time comparison preventing timing side-channel attacks on bearer tokens.
[[nodiscard]] bool constant_time_equals(std::string_view a, std::string_view b) noexcept;

/// Validate HTTP Host and Origin headers to mitigate DNS rebinding and CSRF.
/// Strictly permits only `127.0.0.1[:port]` and `localhost[:port]` (case-insensitive hostname).
/// Empty Host is rejected. Empty Origin is permitted (non-browser clients); `"null"` is rejected.
/// When `expected_port != 0`, both Host and Origin (when present) must use that exact port
/// and Origin must use `http://`, unless matched by `allow_vite_dev_origin` (port 5173)
/// or `explicit_allow_origin`.
[[nodiscard]] bool validate_loopback_host_and_origin(
    std::string_view host_hdr,
    std::string_view origin_hdr,
    uint16_t expected_port = 0,
    bool allow_vite_dev_origin = false,
    std::string_view explicit_allow_origin = {}) noexcept;

/// Resolve a URL path strictly within `root_dir`, rejecting NUL bytes, backslashes,
/// `..` segments, dotfiles (`/.env`), encoded/double-encoded traversal (`%2e%2e`, `%252e`,
/// `%2f`, `%5c`), drive letters, and symlink escapes outside canonical `root_dir`.
[[nodiscard]] std::optional<std::filesystem::path> resolve_jailed_static_path(
    const std::filesystem::path& root_dir,
    std::string_view url_path);

struct AuditEntry {
    int64_t timestamp_ms{0};
    std::string actor;   ///< "http" | "mcp" | "system"
    std::string action;
    bool allowed{true};
    std::string detail;
};

[[nodiscard]] nlohmann::json audit_entry_to_json(const AuditEntry& entry);

/// Thread-safe bounded in-memory audit log (last 1,000 entries by default) with optional JSONL append.
class AuditLogger {
public:
    explicit AuditLogger(std::size_t max_entries = 1000);
    ~AuditLogger();

    AuditLogger(const AuditLogger&) = delete;
    AuditLogger& operator=(const AuditLogger&) = delete;

    /// Configure an optional JSONL output file for append-only audit persistence.
    bool set_log_file(const std::string& path);

    void record(std::string actor,
                std::string action,
                bool allowed,
                std::string detail = {});

    [[nodiscard]] std::vector<AuditEntry> recent(std::size_t max_count = 0) const;
    [[nodiscard]] std::size_t size() const;

private:
    std::size_t max_entries_{1000};
    mutable std::mutex mutex_;
    std::deque<AuditEntry> entries_;
    std::ofstream file_;
    int64_t rate_window_start_ms_{0};
    std::size_t unauth_count_in_window_{0};
    std::size_t host_reject_count_in_window_{0};
};

/// Server-wide security policy enforcing authentication, request size caps, MCP RF arming,
/// and immutable hardware safety ceilings that neither HTTP nor MCP callers can override.
struct SecurityPolicy {
    std::string session_token;
    std::string allow_origin;           ///< Optional explicit Origin allowed by --allow-origin.
    bool auth_enabled{true};
    bool allow_remote_plugins{false};
    std::atomic<bool> mcp_armed_for_rf{false};
    std::size_t max_body_bytes{4U * 1024U * 1024U};

    // Immutable hard hardware ceiling:
    // {max_source_dbm, max_drain_current_a, max_gate_current_a, max_drain_voltage_v,
    //  enforce_pinch_off_sequence, watchdog_poll_ms}
    const engine::SafetyLimits hard_ceilings{25.0, 2.5, 0.1, 35.0, true, 25U};

    SecurityPolicy() = default;
    SecurityPolicy(const SecurityPolicy&) = delete;
    SecurityPolicy& operator=(const SecurityPolicy&) = delete;
    SecurityPolicy(SecurityPolicy&&) = delete;
    SecurityPolicy& operator=(SecurityPolicy&&) = delete;

    /// Clamp user/MCP-supplied SafetyLimits strictly within immutable `hard_ceilings`.
    [[nodiscard]] engine::SafetyLimits clamp_safety_limits(
        const engine::SafetyLimits& requested) const noexcept;

    /// Clamp an entire SweepPlan (safety envelope, bias levels, RF drive, sweep counts)
    /// against `hard_ceilings` before execution.
    void clamp_sweep_plan(engine::SweepPlan& plan) const;
};

} // namespace rflab::server
