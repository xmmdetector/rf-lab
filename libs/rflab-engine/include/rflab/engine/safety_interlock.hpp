#pragma once

#include <rflab/core/event_bus.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/roles.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace rflab::engine {

/// Hardware safety envelope for GaN/GaAs PA bias sequencing and RF power protection.
struct SafetyLimits {
    double max_source_dbm{15.0};
    double max_drain_current_a{2.0};
    double max_gate_current_a{0.05};
    double max_drain_voltage_v{32.0};
    bool enforce_pinch_off_sequence{true};
    uint32_t watchdog_poll_ms{25};
};

/// Coordinates GaN/GaAs safe bias power-up/power-down sequencing, live compliance
/// watchdogs, RF drive ceilings, and emergency abort shutoffs.
class SafetyController {
public:
    SafetyController(std::shared_ptr<drivers::IRfSource> source,
                     std::shared_ptr<drivers::IBiasSupply> bias,
                     std::shared_ptr<drivers::IPulseTiming> timing,
                     SafetyLimits limits,
                     AbortToken& abort_token,
                     EventBus& event_bus,
                     std::shared_ptr<drivers::IRfSource> aux_source = nullptr,
                     std::shared_ptr<drivers::IAwg> awg = nullptr,
                     std::shared_ptr<drivers::INoiseSource> noise_source = nullptr,
                     std::shared_ptr<drivers::IVna> vna = nullptr);

    SafetyController(const SafetyController&) = delete;
    SafetyController& operator=(const SafetyController&) = delete;

    /// Attach optional auxiliary RF emitters (AuxSource, AWG, NoiseSource, VNA) so
    /// bias sequencing, safe power-down, and emergency abort de-energize every RF path.
    void set_aux_emitters(std::shared_ptr<drivers::IRfSource> aux_source,
                          std::shared_ptr<drivers::IAwg> awg,
                          std::shared_ptr<drivers::INoiseSource> noise_source,
                          std::shared_ptr<drivers::IVna> vna = nullptr) noexcept;

    /// Strict GaN/GaAs safe bias power-up sequence:
    ///   1. Disable RF Source output first.
    ///   2. Ramp/set Gate channels to pinch-off voltage, enable outputs, check compliance.
    ///   3. Ramp Drain channels in ramp_step_v increments from 0 V to target_voltage_v,
    ///      checking AbortToken and compliance/current limits at every step.
    ///   4. Ramp Gate channels smoothly from pinch-off to target_voltage_v, verifying
    ///      quiescent current remains within safety limits.
    [[nodiscard]] Result<void> power_up_bias(const std::vector<BiasChannelConfig>& channels);

    /// Exact reverse safe power-down sequence:
    ///   RF OFF immediately -> Gate to pinch-off -> Drain ramp to 0 V & OFF -> Gate OFF.
    /// Guaranteed never to throw.
    void safe_power_down() noexcept;

    /// Immediately trip AbortToken, execute emergency_off() on Source, PulseTiming, and
    /// BiasSupply, and publish a LogLevel::Safety event. Never throws.
    void trigger_emergency_abort(const std::string& reason) noexcept;

    /// Poll live bias readings on all supplied channels. If any channel is in compliance
    /// or exceeds its configured/global safety current or voltage limit, immediately fires
    /// trigger_emergency_abort(...) and returns ErrorCode::SafetyInterlock.
    [[nodiscard]] Result<void> check_compliance_and_abort_if_tripped(
        const std::vector<BiasChannelConfig>& channels);

    /// Validate requested RF source level against SafetyLimits::max_source_dbm.
    [[nodiscard]] Result<void> check_source_power_limit(double power_dbm);

    [[nodiscard]] const SafetyLimits& limits() const noexcept { return limits_; }
    [[nodiscard]] bool is_aborted() const noexcept { return abort_token_.is_aborted(); }
    [[nodiscard]] std::string abort_reason() const;

private:
    [[nodiscard]] Result<void> validate_safety_limits() const;
    [[nodiscard]] Result<void> validate_channel_limits(const std::vector<BiasChannelConfig>& channels) const;
    [[nodiscard]] Result<void> sleep_interruptible(double seconds) const;
    [[nodiscard]] Result<void> verify_single_channel_reading(const BiasChannelConfig& ch,
                                                             const BiasReading& reading);

    std::shared_ptr<drivers::IRfSource> source_;
    std::shared_ptr<drivers::IBiasSupply> bias_;
    std::shared_ptr<drivers::IPulseTiming> timing_;
    std::shared_ptr<drivers::IRfSource> aux_source_;
    std::shared_ptr<drivers::IAwg> awg_;
    std::shared_ptr<drivers::INoiseSource> noise_source_;
    std::shared_ptr<drivers::IVna> vna_;
    SafetyLimits limits_{};
    AbortToken& abort_token_;
    EventBus& event_bus_;

    mutable std::mutex state_mutex_;
    std::vector<BiasChannelConfig> active_channels_;
    bool ever_attempted_bias_enable_{false};
    std::string last_abort_reason_;
};

/// RAII scope guard that guarantees SafetyController::safe_power_down() runs on
/// any scope exit (normal return, error path, abort, or exception).
class BenchSafeGuard {
public:
    explicit BenchSafeGuard(SafetyController& controller) noexcept
        : controller_(&controller) {}

    BenchSafeGuard(const BenchSafeGuard&) = delete;
    BenchSafeGuard& operator=(const BenchSafeGuard&) = delete;

    BenchSafeGuard(BenchSafeGuard&& other) noexcept
        : controller_(std::exchange(other.controller_, nullptr)) {}

    BenchSafeGuard& operator=(BenchSafeGuard&& other) noexcept {
        if (this != &other) {
            disarm_and_power_down();
            controller_ = std::exchange(other.controller_, nullptr);
        }
        return *this;
    }

    ~BenchSafeGuard() noexcept {
        disarm_and_power_down();
    }

    void release() noexcept { controller_ = nullptr; }

private:
    void disarm_and_power_down() noexcept {
        if (controller_ != nullptr) {
            controller_->safe_power_down();
            controller_ = nullptr;
        }
    }

    SafetyController* controller_{nullptr};
};

} // namespace rflab::engine
