#pragma once

#include <rflab/cal/scalar_cal.hpp>
#include <rflab/cal/vna_cal.hpp>
#include <rflab/core/event_bus.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/drivers/roles.hpp>
#include <rflab/engine/capability_scanner.hpp>
#include <rflab/engine/chronograph.hpp>
#include <rflab/engine/safety_interlock.hpp>
#include <rflab/engine/sweep_plan.hpp>
#include <rflab/transport/transport.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rflab::engine {

/// Top-level thread-safe bench orchestrator shared by RF Lab Studio, CLI, and C FFI layer.
/// Owns DriverRegistry, EventBus, AbortToken, assigned instruments, bench calibrations,
/// safety limits, latest scan/sweep results, and a bounded SCPI wire-trace ring buffer.
class LabSession {
public:
    explicit LabSession(size_t max_wire_traces = 2000, size_t max_log_history = 1000);
    ~LabSession();

    LabSession(const LabSession&) = delete;
    LabSession& operator=(const LabSession&) = delete;
    LabSession(LabSession&&) = delete;
    LabSession& operator=(LabSession&&) = delete;

    // Driver profiles & plugin loading
    [[nodiscard]] Result<size_t> load_profiles_dir(const std::string& dir_path);
    [[nodiscard]] Result<std::string> load_plugin_dll(const std::string& dll_path);

    // Hardware resource discovery
    [[nodiscard]] std::vector<transport::ResourceInfo> discover_resources(
        const std::vector<std::string>& probe_tcp_endpoints = {},
        uint32_t probe_timeout_ms = 400);

    // Role assignment & bench management
    // Connects instrument, reads *IDN?, probes live options/capabilities, and attaches wire-trace callback.
    // When profile_id is empty, queries *IDN? and automatically matches a loaded profile in DriverRegistry.
    [[nodiscard]] Result<RoleAssignment> assign_role(
        Role role,
        const std::string& resource_address,
        const std::string& profile_id = "",
        uint32_t timeout_ms = 3000);

    void clear_role(Role role);

    [[nodiscard]] std::vector<RoleAssignment> get_assignments() const;
    [[nodiscard]] std::optional<RoleAssignment> get_assignment(Role role) const;
    [[nodiscard]] std::shared_ptr<drivers::IInstrument> get_instrument(Role role) const;

    // Capability scanner & pulsed chronograph validation
    [[nodiscard]] ScanReport scan(const ScanRequirements& reqs = {});
    [[nodiscard]] std::optional<ScanReport> latest_scan() const;

    [[nodiscard]] TimingValidationResult validate_chronograph(
        const PulseTimingPlan& plan,
        double max_duty_cycle_pct = 50.0) const;

    // Scalar & VNA SOLT calibration management
    [[nodiscard]] Result<void> load_pin_cal_s2p(const std::string& path);
    [[nodiscard]] Result<void> load_pout_cal_s2p(const std::string& path);
    void set_scalar_cal(cal::ScalarBenchCalibration cal);
    [[nodiscard]] cal::ScalarBenchCalibration get_scalar_cal() const;

    // Solve 2-port 12-term SOLT calibration from pre-captured standard measurements
    [[nodiscard]] Result<std::vector<cal::SoltErrorTerms>> run_vna_solt_calibration(
        const std::vector<cal::SoltMeasurements>& measurements,
        Complex std_open = {1.0, 0.0},
        Complex std_short = {-1.0, 0.0},
        Complex std_load = {0.0, 0.0});

    // Interactive/automated live VNA 2-port 12-term SOLT calibration wizard
    [[nodiscard]] Result<std::vector<cal::SoltErrorTerms>> run_vna_solt_calibration(
        double start_hz,
        double stop_hz,
        int32_t num_points,
        double if_bw_hz,
        double power_dbm,
        const std::function<Result<void>(std::string_view standard_prompt)>& prompt_connect_standard,
        Complex std_open = {1.0, 0.0},
        Complex std_short = {-1.0, 0.0},
        Complex std_load = {0.0, 0.0});

    void set_vna_solt_cal(std::vector<cal::SoltErrorTerms> terms);
    void clear_vna_solt_cal();
    [[nodiscard]] bool has_vna_solt_cal() const;
    [[nodiscard]] std::optional<std::vector<cal::SoltErrorTerms>> get_vna_solt_cal() const;

    // Safety limits
    [[nodiscard]] SafetyLimits safety_limits() const;
    void set_safety_limits(const SafetyLimits& limits);

    // Plan execution & emergency abort
    [[nodiscard]] Result<SweepExecutionOutput> run_plan(const SweepPlan& plan);
    [[nodiscard]] std::optional<SweepExecutionOutput> latest_output() const;
    [[nodiscard]] bool is_sweep_running() const noexcept;

    void emergency_abort(std::string reason = "User emergency abort") noexcept;
    void reset_abort();
    [[nodiscard]] bool is_aborted() const noexcept;

    // Interactive live DC bias control & telemetry
    // Empty `channels` reads channels 1..max(1, capabilities().num_channels).
    [[nodiscard]] Result<std::vector<BiasReading>> read_live_bias(
        const std::vector<int32_t>& channels = {}) const;

    // Safe GaN/GaAs sequenced multi-channel bias power-up (empty list powers down active live bias)
    [[nodiscard]] Result<void> set_live_bias(const std::vector<BiasChannelConfig>& channels);

    // Single-channel interactive bias control with SafetyLimits enforcement
    [[nodiscard]] Result<void> set_live_bias(int32_t channel,
                                             double voltage_v,
                                             double current_limit_a,
                                             bool enable_output);

    void safe_power_down_bias() noexcept;

    // SCPI wire-trace ring buffer
    [[nodiscard]] std::vector<transport::WireTraceEntry> recent_wire_traces(
        size_t max_count = 0) const;
    void clear_wire_traces();

    // Direct accessors for GUI / CLI / FFI
    [[nodiscard]] EventBus& event_bus() noexcept { return event_bus_; }
    [[nodiscard]] const EventBus& event_bus() const noexcept { return event_bus_; }

    [[nodiscard]] drivers::DriverRegistry& registry() noexcept { return registry_; }
    [[nodiscard]] const drivers::DriverRegistry& registry() const noexcept { return registry_; }

    [[nodiscard]] AbortToken& abort_token() noexcept { return abort_token_; }
    [[nodiscard]] const AbortToken& abort_token() const noexcept { return abort_token_; }

private:
    struct WireTraceBuffer {
        mutable std::mutex mutex;
        size_t capacity{2000};
        std::deque<transport::WireTraceEntry> entries;

        void push(const transport::WireTraceEntry& entry);
        [[nodiscard]] std::vector<transport::WireTraceEntry> recent(size_t max_count) const;
        void clear();
    };

    drivers::DriverRegistry registry_;
    EventBus event_bus_;
    AbortToken abort_token_;
    mutable std::mutex abort_mutex_;

    std::shared_ptr<WireTraceBuffer> wire_traces_;

    mutable std::mutex session_mutex_;
    std::unordered_map<Role, std::shared_ptr<drivers::IInstrument>> instruments_;
    std::unordered_map<Role, RoleAssignment> assignments_;
    cal::ScalarBenchCalibration scalar_cal_;
    std::optional<std::vector<cal::SoltErrorTerms>> vna_solt_cal_;
    // Session-wide bench safety envelope (plans are strictly intersected with this ceiling).
    SafetyLimits safety_limits_{25.0, 2.5, 0.1, 35.0, true, 25U};
    std::vector<BiasChannelConfig> live_bias_channels_;
    std::optional<ScanReport> latest_scan_;
    std::optional<SweepExecutionOutput> latest_output_;

    std::atomic<bool> sweep_running_{false};
};

} // namespace rflab::engine
