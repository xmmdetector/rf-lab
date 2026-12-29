#pragma once

#include "security.hpp"

#include <rflab/cal/scalar_cal.hpp>
#include <rflab/core/event_bus.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/engine/capability_scanner.hpp>
#include <rflab/engine/chronograph.hpp>
#include <rflab/engine/lab_session.hpp>
#include <rflab/engine/sweep_plan.hpp>
#include <rflab/sim/virtual_bench.hpp>
#include <rflab/transport/transport.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace rflab::server {

struct RunRecord {
    int64_t run_id{0};
    std::string dut_serial;
    int64_t timestamp_ms{0};
    bool overall_pass{true};
    double total_duration_ms{0.0};
    bool aborted{false};
    std::string abort_reason;
    engine::SweepExecutionOutput output;
};

struct PresetPlanInfo {
    std::string id;
    std::string name;
    std::string description;
    engine::SweepPlan plan;
};

struct StudioEvent {
    std::string type; ///< "log" | "progress" | "telemetry" | "state"
    nlohmann::json data;
    int64_t timestamp_ms{0};
};

/// Central thread-safe controller integrating LabSession, VirtualBenchServer,
/// SecurityPolicy, AuditLogger, async/sync sweep execution, RunRecord history,
/// smart IP resolution, preset pro sweep plans, and real-time SSE event fan-out.
class StudioController {
public:
    using EventCallback = std::function<void(const StudioEvent&)>;
    using EventSubId = uint64_t;

    StudioController();
    ~StudioController();

    StudioController(const StudioController&) = delete;
    StudioController& operator=(const StudioController&) = delete;

    // Accessors
    [[nodiscard]] SecurityPolicy& policy() noexcept { return policy_; }
    [[nodiscard]] const SecurityPolicy& policy() const noexcept { return policy_; }
    [[nodiscard]] AuditLogger& audit() noexcept { return audit_; }
    [[nodiscard]] const AuditLogger& audit() const noexcept { return audit_; }
    [[nodiscard]] engine::LabSession& session() noexcept { return session_; }
    [[nodiscard]] const engine::LabSession& session() const noexcept { return session_; }

    // Startup configuration
    [[nodiscard]] Result<std::size_t> load_profiles_dir(const std::string& dir_path);
    [[nodiscard]] std::size_t profiles_count() const;

    // Event fan-out for SSE clients
    [[nodiscard]] EventSubId subscribe_events(EventCallback cb);
    void unsubscribe_events(EventSubId id) noexcept;
    void emit_state_event(const std::string& reason = "updated");

    // Health & complete state snapshots
    [[nodiscard]] nlohmann::json build_health_json() const;
    [[nodiscard]] nlohmann::json build_state_json() const;
    [[nodiscard]] nlohmann::json build_security_status_json() const;
    [[nodiscard]] nlohmann::json list_profiles_json(const std::string& query = "",
                                                    const std::string& role_filter = "") const;
    [[nodiscard]] std::vector<PresetPlanInfo> get_preset_plans() const;
    [[nodiscard]] nlohmann::json get_presets_json() const;

    // 1-Click 14-instrument VirtualBench sandbox
    [[nodiscard]] Result<nlohmann::json> start_full_sandbox(bool run_initial_sweep = false,
                                                            const std::string& actor = "system");
    void stop_sandbox(const std::string& actor = "system");
    [[nodiscard]] bool is_sandbox_running() const noexcept;

    // Hardware discovery & zero-friction smart connect
    [[nodiscard]] nlohmann::json discover_bench(
        const std::vector<std::string>& extra_endpoints = {},
        uint32_t timeout_ms = 400,
        const std::string& actor = "http");

    [[nodiscard]] Result<nlohmann::json> smart_connect(
        const std::string& address,
        const std::string& requested_role = "auto",
        const std::string& requested_profile = "",
        uint32_t timeout_ms = 3000,
        const std::string& actor = "http");

    [[nodiscard]] Result<nlohmann::json> assign_role_explicit(
        const std::string& role_str,
        const std::string& address,
        const std::string& profile_id = "",
        uint32_t timeout_ms = 3000,
        const std::string& actor = "http");

    [[nodiscard]] Result<void> clear_role_by_name(
        const std::string& role_str,
        const std::string& actor = "http");

    // Capability scan & chronograph validation
    [[nodiscard]] nlohmann::json run_scan(const engine::ScanRequirements& reqs = {},
                                          const std::string& actor = "http");
    [[nodiscard]] nlohmann::json validate_chronograph(const PulseTimingPlan& plan,
                                                      double max_duty_cycle_pct = 50.0,
                                                      const std::string& actor = "http") const;

    // Scalar & VNA calibration
    [[nodiscard]] Result<void> load_scalar_s2p_from_content(const std::string& target,
                                                            const std::string& touchstone_text,
                                                            const std::string& actor = "http");
    [[nodiscard]] Result<void> load_scalar_s2p_from_path(const std::string& target,
                                                         const std::string& path,
                                                         const std::string& actor = "http");
    [[nodiscard]] Result<nlohmann::json> apply_sandbox_scalar_cal(
        const std::string& actor = "http");
    [[nodiscard]] Result<nlohmann::json> run_vna_solt_auto(
        double start_hz = 1.0e9,
        double stop_hz = 6.0e9,
        int32_t num_points = 21,
        double if_bw_hz = 10.0e3,
        double power_dbm = -10.0,
        const std::string& actor = "http");

    // Live bias control (clamped against hard_ceilings)
    [[nodiscard]] Result<nlohmann::json> power_up_bias(
        const std::vector<BiasChannelConfig>& channels,
        const std::string& actor = "http");
    void power_down_bias(const std::string& actor = "http");
    [[nodiscard]] Result<nlohmann::json> read_live_bias_json(
        const std::string& actor = "http") const;

    // Safety limits, fault injection, abort controls
    [[nodiscard]] nlohmann::json set_safety_limits(const engine::SafetyLimits& requested,
                                                   const std::string& actor = "http");
    [[nodiscard]] Result<nlohmann::json> set_faults(const nlohmann::json& patch,
                                                    const std::string& actor = "http");
    [[nodiscard]] nlohmann::json trigger_abort(const std::string& reason,
                                               const std::string& actor = "http");
    [[nodiscard]] nlohmann::json reset_abort(const std::string& actor = "http");

    // Security policy control
    void set_mcp_armed(bool armed, const std::string& actor = "http");

    // Sweep execution (sync or background async) & run history
    [[nodiscard]] Result<nlohmann::json> run_sweep_plan(
        engine::SweepPlan plan,
        bool sync,
        const std::string& actor = "http");

    [[nodiscard]] nlohmann::json list_runs_json() const;
    [[nodiscard]] std::optional<nlohmann::json> get_run_json(int64_t run_id) const;
    [[nodiscard]] Result<nlohmann::json> export_run(int64_t run_id,
                                                    const std::string& requested_dir,
                                                    const std::string& actor = "http");

    // Observability
    [[nodiscard]] nlohmann::json get_wire_trace_json(std::size_t max_count = 200) const;
    [[nodiscard]] nlohmann::json get_audit_json(std::size_t max_count = 200) const;

    // Helper: default GaN PA gate/drain bias config
    [[nodiscard]] static std::vector<BiasChannelConfig> default_gan_pa_bias_channels();

private:
    struct EventListener {
        EventSubId id{0};
        EventCallback callback;
    };

    void publish_event(StudioEvent evt);
    [[nodiscard]] RunRecord record_run(const engine::SweepExecutionOutput& output);
    void join_completed_sweep_thread();
    [[nodiscard]] Result<RunRecord> execute_plan_internal(const engine::SweepPlan& clamped_plan,
                                                          const std::string& actor);
    [[nodiscard]] nlohmann::json fault_state_json_unlocked() const;
    [[nodiscard]] std::vector<std::string> build_smart_connect_candidates(
        const std::string& address) const;

    SecurityPolicy policy_;
    AuditLogger audit_;
    engine::LabSession session_;
    std::unique_ptr<sim::VirtualBenchServer> virtual_bench_;

    mutable std::mutex bench_mutex_;
    sim::VirtualBenchEndpoints sandbox_endpoints_{};
    bool sandbox_running_{false};

    mutable std::mutex events_mutex_;
    EventSubId next_event_sub_id_{1};
    std::vector<EventListener> event_listeners_;

    // Subscriptions declared after events_mutex_/event_listeners_ and reset first in destructor.
    EventBus::ScopedSubscription log_sub_;
    EventBus::ScopedSubscription progress_sub_;
    EventBus::ScopedSubscription telemetry_sub_;

    mutable std::mutex runs_mutex_;
    int64_t next_run_id_{1001};
    std::size_t max_runs_{100};
    std::deque<RunRecord> runs_;

    mutable std::mutex sweep_mutex_;
    std::atomic<bool> sweep_active_{false};
    std::string active_plan_name_;
    std::string active_dut_serial_;
    std::string last_sweep_error_;
    std::thread sweep_thread_;

    mutable std::mutex scan_mutex_;
    engine::ScanRequirements default_scan_reqs_{};
};

} // namespace rflab::server
