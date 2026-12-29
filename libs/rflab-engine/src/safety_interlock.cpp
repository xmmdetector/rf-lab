#include <rflab/engine/safety_interlock.hpp>

#include <rflab/core/units.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rflab::engine {

namespace {

constexpr double kVoltEps = 1.0e-6;
constexpr double kCurrentRelTol = 1.0e-6;
constexpr double kDefaultDrainStepV = 0.5;
constexpr double kDefaultGateStepV = 0.25;
constexpr double kMinGateVoltageV = -20.0;
constexpr double kMaxGateVoltageV = 5.0;

std::string channel_desc(const BiasChannelConfig& ch) {
    if (!ch.label.empty()) {
        return "CH" + std::to_string(ch.channel) + " (" + ch.label + ")";
    }
    return "CH" + std::to_string(ch.channel) + (ch.is_gate ? " (Gate)" : " (Drain)");
}

std::vector<double> build_voltage_ramp(double start_v, double end_v, double step_v) {
    std::vector<double> steps;
    if (!std::isfinite(start_v) || !std::isfinite(end_v) ||
        !std::isfinite(step_v) || step_v <= 0.0) {
        if (std::isfinite(end_v)) {
            steps.push_back(end_v);
        }
        return steps;
    }

    const double delta = end_v - start_v;
    if (!std::isfinite(delta) || std::abs(delta) <= kVoltEps) {
        steps.push_back(end_v);
        return steps;
    }

    const double mag_step = std::max(step_v, kVoltEps);
    const double dir = (delta > 0.0) ? 1.0 : -1.0;

    double current = start_v;
    // Cap ramp iterations defensively to avoid pathological tiny steps freezing execution
    constexpr int kMaxRampSteps = 10000;
    for (int i = 0; i < kMaxRampSteps; ++i) {
        const double next = current + dir * mag_step;
        if (!std::isfinite(next) ||
            (dir > 0.0 && next >= end_v - kVoltEps) ||
            (dir < 0.0 && next <= end_v + kVoltEps)) {
            steps.push_back(end_v);
            return steps;
        }
        steps.push_back(next);
        current = next;
    }
    steps.push_back(end_v);
    return steps;
}

} // namespace

SafetyController::SafetyController(std::shared_ptr<drivers::IRfSource> source,
                                   std::shared_ptr<drivers::IBiasSupply> bias,
                                   std::shared_ptr<drivers::IPulseTiming> timing,
                                   SafetyLimits limits,
                                   AbortToken& abort_token,
                                   EventBus& event_bus,
                                   std::shared_ptr<drivers::IRfSource> aux_source,
                                   std::shared_ptr<drivers::IAwg> awg,
                                   std::shared_ptr<drivers::INoiseSource> noise_source,
                                   std::shared_ptr<drivers::IVna> vna)
    : source_(std::move(source)),
      bias_(std::move(bias)),
      timing_(std::move(timing)),
      aux_source_(std::move(aux_source)),
      awg_(std::move(awg)),
      noise_source_(std::move(noise_source)),
      vna_(std::move(vna)),
      limits_(limits),
      abort_token_(abort_token),
      event_bus_(event_bus) {}

void SafetyController::set_aux_emitters(std::shared_ptr<drivers::IRfSource> aux_source,
                                        std::shared_ptr<drivers::IAwg> awg,
                                        std::shared_ptr<drivers::INoiseSource> noise_source,
                                        std::shared_ptr<drivers::IVna> vna) noexcept {
    try {
        std::lock_guard<std::mutex> lock(state_mutex_);
        aux_source_ = std::move(aux_source);
        awg_ = std::move(awg);
        noise_source_ = std::move(noise_source);
        vna_ = std::move(vna);
    } catch (...) {
    }
}

std::string SafetyController::abort_reason() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (!last_abort_reason_.empty()) {
        return last_abort_reason_;
    }
    return abort_token_.reason();
}

Result<void> SafetyController::validate_safety_limits() const {
    if (!std::isfinite(limits_.max_source_dbm)) {
        const std::string msg = "SafetyLimits::max_source_dbm is not finite; failing closed.";
        event_bus_.log(LogLevel::Safety, "SafetyController", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg,
                           "SafetyController::validate_safety_limits");
    }
    if (!(std::isfinite(limits_.max_drain_voltage_v) && limits_.max_drain_voltage_v >= 0.0)) {
        const std::string msg = "SafetyLimits::max_drain_voltage_v is invalid or non-finite; failing closed.";
        event_bus_.log(LogLevel::Safety, "SafetyController", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg,
                           "SafetyController::validate_safety_limits");
    }
    if (!(std::isfinite(limits_.max_drain_current_a) && limits_.max_drain_current_a > 0.0)) {
        const std::string msg = "SafetyLimits::max_drain_current_a is invalid or non-finite; failing closed.";
        event_bus_.log(LogLevel::Safety, "SafetyController", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg,
                           "SafetyController::validate_safety_limits");
    }
    if (!(std::isfinite(limits_.max_gate_current_a) && limits_.max_gate_current_a > 0.0)) {
        const std::string msg = "SafetyLimits::max_gate_current_a is invalid or non-finite; failing closed.";
        event_bus_.log(LogLevel::Safety, "SafetyController", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg,
                           "SafetyController::validate_safety_limits");
    }
    return Result<void>::success();
}

Result<void> SafetyController::validate_channel_limits(
    const std::vector<BiasChannelConfig>& channels) const {
    if (auto lim_res = validate_safety_limits(); !lim_res) {
        return lim_res.error();
    }

    std::unordered_set<int32_t> seen_channels;
    seen_channels.reserve(channels.size());
    bool has_gate = false;
    bool has_drain = false;

    for (const auto& ch : channels) {
        if (ch.channel <= 0) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Bias channel index must be positive (got " +
                                   std::to_string(ch.channel) + ").",
                               "SafetyController::validate_channel_limits");
        }
        if (!seen_channels.insert(ch.channel).second) {
            const std::string msg =
                "Duplicate bias channel index CH" + std::to_string(ch.channel) +
                " in bias configuration.";
            event_bus_.log(LogLevel::Safety, "SafetyController", msg);
            return Error::make(ErrorCode::InvalidArgument, msg,
                               "SafetyController::validate_channel_limits");
        }
        if (!std::isfinite(ch.target_voltage_v) ||
            !std::isfinite(ch.current_limit_a) ||
            !std::isfinite(ch.pinch_off_v) ||
            !std::isfinite(ch.ramp_step_v) ||
            !std::isfinite(ch.ramp_delay_s)) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Non-finite bias parameter on " + channel_desc(ch) + ".",
                               "SafetyController::validate_channel_limits");
        }
        if (!(ch.current_limit_a > 0.0)) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Current limit must be positive on " + channel_desc(ch) + ".",
                               "SafetyController::validate_channel_limits");
        }
        if (!(ch.ramp_delay_s >= 0.0)) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Ramp delay cannot be negative on " + channel_desc(ch) + ".",
                               "SafetyController::validate_channel_limits");
        }

        if (ch.is_gate) {
            has_gate = true;
            if (!(std::isfinite(ch.pinch_off_v) &&
                  ch.pinch_off_v >= kMinGateVoltageV - kVoltEps &&
                  ch.pinch_off_v <= kMaxGateVoltageV + kVoltEps)) {
                const std::string msg =
                    channel_desc(ch) + " pinch-off voltage (" + format_voltage_v(ch.pinch_off_v) +
                    ") is outside safe gate envelope [" + format_voltage_v(kMinGateVoltageV) +
                    ", " + format_voltage_v(kMaxGateVoltageV) + "].";
                event_bus_.log(LogLevel::Safety, "SafetyController", msg);
                return Error::make(ErrorCode::SafetyInterlock, msg,
                                   "SafetyController::validate_channel_limits");
            }
            if (!(std::isfinite(ch.target_voltage_v) &&
                  ch.target_voltage_v >= kMinGateVoltageV - kVoltEps &&
                  ch.target_voltage_v <= kMaxGateVoltageV + kVoltEps)) {
                const std::string msg =
                    channel_desc(ch) + " target gate voltage (" +
                    format_voltage_v(ch.target_voltage_v) +
                    ") is outside safe gate envelope [" + format_voltage_v(kMinGateVoltageV) +
                    ", " + format_voltage_v(kMaxGateVoltageV) + "].";
                event_bus_.log(LogLevel::Safety, "SafetyController", msg);
                return Error::make(ErrorCode::SafetyInterlock, msg,
                                   "SafetyController::validate_channel_limits");
            }
            if (!(std::isfinite(ch.current_limit_a) &&
                  std::isfinite(limits_.max_gate_current_a) &&
                  ch.current_limit_a <= limits_.max_gate_current_a * (1.0 + kCurrentRelTol))) {
                const std::string msg =
                    channel_desc(ch) + " current limit (" + format_current_a(ch.current_limit_a) +
                    ") exceeds SafetyLimits::max_gate_current_a (" +
                    format_current_a(limits_.max_gate_current_a) + ").";
                event_bus_.log(LogLevel::Safety, "SafetyController", msg);
                return Error::make(ErrorCode::SafetyInterlock, msg,
                                   "SafetyController::validate_channel_limits");
            }
        } else {
            has_drain = true;
            if (!(std::isfinite(ch.target_voltage_v) &&
                  std::isfinite(limits_.max_drain_voltage_v) &&
                  std::abs(ch.target_voltage_v) <= limits_.max_drain_voltage_v + kVoltEps)) {
                const std::string msg =
                    channel_desc(ch) + " target voltage (" + format_voltage_v(ch.target_voltage_v) +
                    ") exceeds SafetyLimits::max_drain_voltage_v (" +
                    format_voltage_v(limits_.max_drain_voltage_v) + ").";
                event_bus_.log(LogLevel::Safety, "SafetyController", msg);
                return Error::make(ErrorCode::SafetyInterlock, msg,
                                   "SafetyController::validate_channel_limits");
            }
            if (!(std::isfinite(ch.current_limit_a) &&
                  std::isfinite(limits_.max_drain_current_a) &&
                  ch.current_limit_a <= limits_.max_drain_current_a * (1.0 + kCurrentRelTol))) {
                const std::string msg =
                    channel_desc(ch) + " current limit (" + format_current_a(ch.current_limit_a) +
                    ") exceeds SafetyLimits::max_drain_current_a (" +
                    format_current_a(limits_.max_drain_current_a) + ").";
                event_bus_.log(LogLevel::Safety, "SafetyController", msg);
                return Error::make(ErrorCode::SafetyInterlock, msg,
                                   "SafetyController::validate_channel_limits");
            }
        }
    }

    if (limits_.enforce_pinch_off_sequence && has_drain && !has_gate) {
        bool active_gate_present = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            active_gate_present = std::any_of(
                active_channels_.begin(), active_channels_.end(),
                [](const BiasChannelConfig& existing) { return existing.is_gate; });
        }
        if (!active_gate_present) {
            const std::string msg =
                "SafetyLimits::enforce_pinch_off_sequence requires at least one Gate channel "
                "before energizing Drain rail(s).";
            event_bus_.log(LogLevel::Safety, "SafetyController", msg);
            return Error::make(ErrorCode::SafetyInterlock, msg,
                               "SafetyController::validate_channel_limits");
        }
    }

    return Result<void>::success();
}

Result<void> SafetyController::sleep_interruptible(double seconds) const {
    if (!std::isfinite(seconds) || seconds <= 0.0) {
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort_reason(), "SafetyController");
        }
        return Result<void>::success();
    }

    const auto total_dur = std::chrono::duration<double>(seconds);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(total_dur);
    const auto slice = std::chrono::milliseconds(
        std::clamp<uint32_t>(limits_.watchdog_poll_ms, 1U, 25U));

    while (true) {
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort_reason(), "SafetyController");
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const auto remaining = deadline - now;
        std::this_thread::sleep_for(std::min(remaining, std::chrono::steady_clock::duration(slice)));
    }

    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, abort_reason(), "SafetyController");
    }
    return Result<void>::success();
}

Result<void> SafetyController::verify_single_channel_reading(
    const BiasChannelConfig& ch,
    const BiasReading& reading) {
    if (!std::isfinite(reading.current_a) || !std::isfinite(reading.voltage_v)) {
        const std::string reason =
            "Bias interlock tripped on " + channel_desc(ch) +
            ": non-finite voltage/current telemetry reading [FAIL-CLOSED].";
        trigger_emergency_abort(reason);
        return Error::make(ErrorCode::SafetyInterlock, reason,
                           "SafetyController::check_compliance_and_abort_if_tripped");
    }

    const double global_i_limit = ch.is_gate ? limits_.max_gate_current_a : limits_.max_drain_current_a;
    if (!(std::isfinite(global_i_limit) && global_i_limit > 0.0)) {
        const std::string reason =
            "Bias interlock tripped on " + channel_desc(ch) +
            ": invalid/non-finite safety current ceiling [FAIL-CLOSED].";
        trigger_emergency_abort(reason);
        return Error::make(ErrorCode::SafetyInterlock, reason,
                           "SafetyController::check_compliance_and_abort_if_tripped");
    }

    const double effective_i_limit =
        (std::isfinite(ch.current_limit_a) && ch.current_limit_a > 0.0)
            ? std::min(ch.current_limit_a, global_i_limit)
            : global_i_limit;

    const bool over_current =
        !(std::isfinite(reading.current_a) &&
          std::isfinite(effective_i_limit) &&
          effective_i_limit > 0.0 &&
          std::abs(reading.current_a) <= effective_i_limit * (1.0 + kCurrentRelTol));

    const bool over_voltage =
        (!ch.is_gate) &&
        !(std::isfinite(reading.voltage_v) &&
          std::isfinite(limits_.max_drain_voltage_v) &&
          limits_.max_drain_voltage_v >= 0.0 &&
          std::abs(reading.voltage_v) <= limits_.max_drain_voltage_v + 0.25);

    if (reading.in_compliance || over_current || over_voltage) {
        std::string reason = "Bias interlock tripped on " + channel_desc(ch) + ": V=" +
                             format_voltage_v(reading.voltage_v) + ", I=" +
                             format_current_a(reading.current_a) + " (limit " +
                             format_current_a(effective_i_limit) + ")";
        if (reading.in_compliance) {
            reason += " [IN COMPLIANCE]";
        }
        if (over_voltage) {
            reason += " [OVER-VOLTAGE > " + format_voltage_v(limits_.max_drain_voltage_v) + "]";
        }
        trigger_emergency_abort(reason);
        return Error::make(ErrorCode::SafetyInterlock, reason,
                           "SafetyController::check_compliance_and_abort_if_tripped");
    }

    return Result<void>::success();
}

Result<void> SafetyController::power_up_bias(const std::vector<BiasChannelConfig>& channels) {
    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, abort_reason(), "SafetyController::power_up_bias");
    }
    if (channels.empty()) {
        return Result<void>::success();
    }
    if (!bias_) {
        return Error::make(ErrorCode::NotConnected,
                           "Cannot power up bias: BiasSupply is not assigned.",
                           "SafetyController::power_up_bias");
    }

    if (auto valid_res = validate_channel_limits(channels); !valid_res) {
        return valid_res.error();
    }

    std::shared_ptr<drivers::IRfSource> aux_src;
    std::shared_ptr<drivers::IAwg> awg;
    std::shared_ptr<drivers::INoiseSource> noise_src;
    std::shared_ptr<drivers::IVna> vna;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        aux_src = aux_source_;
        awg = awg_;
        noise_src = noise_source_;
        vna = vna_;
    }

    // Step 1: Ensure ALL RF emitters are OFF first before touching bias rails.
    if (source_) {
        if (auto rf_off = source_->set_rf_enable(false); !rf_off) {
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "Failed to disable RF source before bias power-up: " + rf_off.error().message);
            return rf_off.error();
        }
    }
    if (aux_src) {
        if (auto r = aux_src->set_rf_enable(false); !r) {
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "Failed to disable Aux RF source before bias power-up: " + r.error().message);
            return r.error();
        }
    }
    if (awg) {
        if (auto r = awg->set_awg_enable(false); !r) {
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "Failed to disable AWG output before bias power-up: " + r.error().message);
            return r.error();
        }
    }
    if (noise_src) {
        if (auto r = noise_src->set_enr_enable(false); !r) {
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "Failed to disable NoiseSource ENR before bias power-up: " + r.error().message);
            return r.error();
        }
    }
    if (vna) {
        if (auto r = vna->emergency_off(); !r) {
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "Failed to disable VNA RF output before bias power-up: " + r.error().message);
            return r.error();
        }
    }
    event_bus_.log(LogLevel::Safety, "SafetyController",
                   "Bias power-up Step 1/4: All RF emitters confirmed OFF.");

    std::vector<BiasChannelConfig> gate_channels;
    std::vector<BiasChannelConfig> drain_channels;
    for (const auto& ch : channels) {
        if (ch.is_gate) {
            gate_channels.push_back(ch);
        } else {
            drain_channels.push_back(ch);
        }
    }

    auto register_active_channel = [this](const BiasChannelConfig& ch) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        ever_attempted_bias_enable_ = true;
        const auto it = std::find_if(
            active_channels_.begin(), active_channels_.end(),
            [&ch](const BiasChannelConfig& existing) { return existing.channel == ch.channel; });
        if (it == active_channels_.end()) {
            active_channels_.push_back(ch);
        } else {
            *it = ch;
        }
    };

    std::vector<BiasChannelConfig> energized_so_far;
    energized_so_far.reserve(channels.size());

    // Step 2: Gate channels to pinch-off voltage first (if enforce_pinch_off_sequence), enable outputs,
    //         and verify zero gate compliance trips.
    if (!gate_channels.empty()) {
        event_bus_.log(LogLevel::Safety, "SafetyController",
                       limits_.enforce_pinch_off_sequence
                           ? "Bias power-up Step 2/4: Driving gate rail(s) to pinch-off."
                           : "Bias power-up Step 2/4: Enabling gate rail(s) directly to target.");

        for (const auto& ch : gate_channels) {
            if (abort_token_.is_aborted()) {
                safe_power_down();
                return Error::make(ErrorCode::Aborted, abort_reason(), "SafetyController::power_up_bias");
            }

            const double initial_gate_v =
                limits_.enforce_pinch_off_sequence ? ch.pinch_off_v : ch.target_voltage_v;

            if (auto r = bias_->set_channel(ch.channel, initial_gate_v, ch.current_limit_a); !r) {
                safe_power_down();
                return r.error();
            }

            // Register BEFORE set_output_enable(true) so timeout-after-energize is still tracked for teardown
            register_active_channel(ch);
            if (auto r = bias_->set_output_enable(ch.channel, true); !r) {
                safe_power_down();
                return r.error();
            }

            energized_so_far.push_back(ch);

            if (auto sleep_res = sleep_interruptible(ch.ramp_delay_s); !sleep_res) {
                safe_power_down();
                return sleep_res.error();
            }

            auto rd = bias_->read_channel(ch.channel);
            if (!rd) {
                trigger_emergency_abort("Failed to read gate " + channel_desc(ch) +
                                        " after pinch-off enable: " + rd.error().message);
                return Error::make(ErrorCode::SafetyInterlock, rd.error().message,
                                   "SafetyController::power_up_bias");
            }
            if (auto chk = verify_single_channel_reading(ch, rd.value()); !chk) {
                return chk.error();
            }
        }
    }

    // Step 3: Ramp Drain channels from 0 V to target_voltage_v in ramp_step_v increments,
    //         checking AbortToken and current limits at every single step.
    if (!drain_channels.empty()) {
        event_bus_.log(LogLevel::Safety, "SafetyController",
                       "Bias power-up Step 3/4: Ramping drain rail(s) smoothly from 0 V to target.");

        for (const auto& ch : drain_channels) {
            if (abort_token_.is_aborted()) {
                safe_power_down();
                return Error::make(ErrorCode::Aborted, abort_reason(), "SafetyController::power_up_bias");
            }

            if (auto r = bias_->set_channel(ch.channel, 0.0, ch.current_limit_a); !r) {
                safe_power_down();
                return r.error();
            }

            // Register BEFORE set_output_enable(true) so timeout-after-energize is still tracked for teardown
            register_active_channel(ch);
            if (auto r = bias_->set_output_enable(ch.channel, true); !r) {
                safe_power_down();
                return r.error();
            }

            energized_so_far.push_back(ch);

            const double step_v =
                (std::isfinite(ch.ramp_step_v) && ch.ramp_step_v > kVoltEps)
                    ? ch.ramp_step_v
                    : kDefaultDrainStepV;
            const std::vector<double> ramp_pts = build_voltage_ramp(0.0, ch.target_voltage_v, step_v);

            for (const double v : ramp_pts) {
                if (abort_token_.is_aborted()) {
                    safe_power_down();
                    return Error::make(ErrorCode::Aborted, abort_reason(),
                                       "SafetyController::power_up_bias");
                }

                if (auto r = bias_->set_channel(ch.channel, v, ch.current_limit_a); !r) {
                    safe_power_down();
                    return r.error();
                }

                if (auto sleep_res = sleep_interruptible(ch.ramp_delay_s); !sleep_res) {
                    safe_power_down();
                    return sleep_res.error();
                }

                // Check all energized channels (drain + gate) at every ramp step
                if (auto chk = check_compliance_and_abort_if_tripped(energized_so_far); !chk) {
                    return chk.error();
                }
            }
        }
    }

    // Step 4: Ramp Gate channels smoothly from pinch_off_v to target_voltage_v, verifying
    //         quiescent drain and gate currents stay within limits.
    if (limits_.enforce_pinch_off_sequence && !gate_channels.empty()) {
        event_bus_.log(LogLevel::Safety, "SafetyController",
                       "Bias power-up Step 4/4: Ramping gate rail(s) from pinch-off to quiescent target.");

        for (const auto& ch : gate_channels) {
            const double step_v =
                (std::isfinite(ch.ramp_step_v) && ch.ramp_step_v > kVoltEps)
                    ? ch.ramp_step_v
                    : kDefaultGateStepV;
            const std::vector<double> ramp_pts =
                build_voltage_ramp(ch.pinch_off_v, ch.target_voltage_v, step_v);

            for (const double v : ramp_pts) {
                if (abort_token_.is_aborted()) {
                    safe_power_down();
                    return Error::make(ErrorCode::Aborted, abort_reason(),
                                       "SafetyController::power_up_bias");
                }

                if (auto r = bias_->set_channel(ch.channel, v, ch.current_limit_a); !r) {
                    safe_power_down();
                    return r.error();
                }

                if (auto sleep_res = sleep_interruptible(ch.ramp_delay_s); !sleep_res) {
                    safe_power_down();
                    return sleep_res.error();
                }

                if (auto chk = check_compliance_and_abort_if_tripped(energized_so_far); !chk) {
                    return chk.error();
                }
            }
        }
    }

    // Final quiescent verification across all channels
    if (auto chk = check_compliance_and_abort_if_tripped(channels); !chk) {
        return chk.error();
    }

    event_bus_.log(LogLevel::Safety, "SafetyController",
                   "GaN/GaAs bias power-up sequence completed safely.");
    return Result<void>::success();
}

void SafetyController::safe_power_down() noexcept {
    try {
        std::shared_ptr<drivers::IRfSource> aux_src;
        std::shared_ptr<drivers::IAwg> awg;
        std::shared_ptr<drivers::INoiseSource> noise_src;
        std::shared_ptr<drivers::IVna> vna;
        std::vector<BiasChannelConfig> channels;
        bool previously_attempted_bias = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            aux_src = aux_source_;
            awg = awg_;
            noise_src = noise_source_;
            vna = vna_;
            // Keep active_channels_ intact until bias shutdown succeeds
            channels = active_channels_;
            previously_attempted_bias = ever_attempted_bias_enable_;
        }

        // 1. ALL RF emitters OFF immediately (log Safety + invoke emergency_off() fallback on any failure)
        if (source_) {
            if (auto r = source_->set_rf_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: RF source disable failed (" + r.error().message +
                                   "); invoking emergency_off().");
                (void)source_->emergency_off();
            }
        }
        if (aux_src) {
            if (auto r = aux_src->set_rf_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: Aux RF source disable failed (" + r.error().message +
                                   "); invoking emergency_off().");
                (void)aux_src->emergency_off();
            }
        }
        if (awg) {
            if (auto r = awg->set_awg_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: AWG disable failed (" + r.error().message +
                                   "); invoking emergency_off().");
                (void)awg->emergency_off();
            }
        }
        if (noise_src) {
            if (auto r = noise_src->set_enr_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: NoiseSource disable failed (" + r.error().message +
                                   "); invoking emergency_off().");
                (void)noise_src->emergency_off();
            }
        }
        if (vna) {
            if (auto r = vna->emergency_off(); !r) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: VNA RF disable failed (" + r.error().message + ").");
            }
        }
        if (timing_) {
            if (auto r = timing_->set_trigger_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: PulseTiming trigger disable failed (" + r.error().message +
                                   "); invoking emergency_off().");
                (void)timing_->emergency_off();
            }
        }

        if (!bias_) {
            return;
        }

        if (channels.empty()) {
            if (previously_attempted_bias && bias_->is_connected()) {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "safe_power_down: no tracked channels after prior bias enable attempt; "
                               "invoking bias emergency_off().");
                if (auto r = bias_->emergency_off(); r) {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    ever_attempted_bias_enable_ = false;
                }
            }
            return;
        }

        std::vector<BiasChannelConfig> gate_channels;
        std::vector<BiasChannelConfig> drain_channels;
        for (const auto& ch : channels) {
            if (ch.is_gate) {
                gate_channels.push_back(ch);
            } else {
                drain_channels.push_back(ch);
            }
        }

        const bool fast_shutdown = abort_token_.is_aborted();
        bool shutdown_ok = true;
        const bool supports_pulsed_bias = bias_->capabilities().supports_pulse;

        // 2. Drive Gate channels back to pinch-off FIRST while drain is still powered
        if (limits_.enforce_pinch_off_sequence) {
            for (const auto& ch : gate_channels) {
                const double target_pinch = std::isfinite(ch.pinch_off_v) ? ch.pinch_off_v : -4.0;
                if (fast_shutdown) {
                    if (auto r = bias_->set_channel(ch.channel, target_pinch, ch.current_limit_a); !r) {
                        shutdown_ok = false;
                    }
                } else {
                    const double step_v =
                        (std::isfinite(ch.ramp_step_v) && ch.ramp_step_v > kVoltEps)
                            ? ch.ramp_step_v
                            : kDefaultGateStepV;
                    double start_v = std::isfinite(ch.target_voltage_v) ? ch.target_voltage_v : target_pinch;
                    if (auto rd = bias_->read_channel(ch.channel); rd && std::isfinite(rd.value().voltage_v)) {
                        start_v = rd.value().voltage_v;
                    }
                    const auto ramp_pts = build_voltage_ramp(start_v, target_pinch, step_v);
                    for (const double v : ramp_pts) {
                        if (auto r = bias_->set_channel(ch.channel, v, ch.current_limit_a); !r) {
                            shutdown_ok = false;
                        }
                        if (std::isfinite(ch.ramp_delay_s) && ch.ramp_delay_s > 0.0) {
                            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::duration<double>(std::min(ch.ramp_delay_s, 0.02)));
                            std::this_thread::sleep_for(us);
                        }
                    }
                }
            }
        }

        // 3. Disable pulsed bias on drain channels, ramp Drain smoothly down to 0 V, and disable outputs
        for (const auto& ch : drain_channels) {
            if (supports_pulsed_bias) {
                if (auto pr = bias_->configure_pulsed_bias(
                        ch.channel, 0.0, 0.0, 100.0e-6, 25.0e-6, 0.0, false);
                    !pr && pr.error().code != ErrorCode::CapabilityBlocked) {
                    event_bus_.log(LogLevel::Safety, "SafetyController",
                                   "safe_power_down: failed to disable pulsed bias on " +
                                       channel_desc(ch) + ": " + pr.error().message);
                }
            }

            if (fast_shutdown) {
                if (auto r = bias_->set_channel(ch.channel, 0.0, ch.current_limit_a); !r) {
                    shutdown_ok = false;
                }
            } else {
                const double step_v =
                    (std::isfinite(ch.ramp_step_v) && ch.ramp_step_v > kVoltEps)
                        ? ch.ramp_step_v
                        : kDefaultDrainStepV;
                double start_v = std::isfinite(ch.target_voltage_v) ? ch.target_voltage_v : 0.0;
                if (auto rd = bias_->read_channel(ch.channel); rd && std::isfinite(rd.value().voltage_v)) {
                    start_v = rd.value().voltage_v;
                }
                const auto ramp_pts = build_voltage_ramp(start_v, 0.0, step_v);
                for (const double v : ramp_pts) {
                    if (auto r = bias_->set_channel(ch.channel, v, ch.current_limit_a); !r) {
                        shutdown_ok = false;
                    }
                    if (std::isfinite(ch.ramp_delay_s) && ch.ramp_delay_s > 0.0) {
                        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::duration<double>(std::min(ch.ramp_delay_s, 0.02)));
                        std::this_thread::sleep_for(us);
                    }
                }
            }
            if (auto r = bias_->set_output_enable(ch.channel, false); !r) {
                shutdown_ok = false;
            }
        }

        // 4. Disable Gate channels ONLY after Drain rails are 0 V & OFF
        for (const auto& ch : gate_channels) {
            if (auto r = bias_->set_output_enable(ch.channel, false); !r) {
                shutdown_ok = false;
            }
            if (auto r = bias_->set_channel(ch.channel, 0.0, ch.current_limit_a); !r) {
                shutdown_ok = false;
            }
        }

        if (!shutdown_ok) {
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "safe_power_down encountered bias command error(s); invoking bias emergency_off().");
            if (auto r = bias_->emergency_off(); r) {
                shutdown_ok = true;
            } else {
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "Bias emergency_off() fallback failed: " + r.error().message);
            }
        }

        if (shutdown_ok) {
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                active_channels_.clear();
                ever_attempted_bias_enable_ = false;
            }
            event_bus_.log(LogLevel::Safety, "SafetyController",
                           "Safe reverse bias power-down completed (RF OFF -> Gate Pinch-Off -> Drain 0V OFF -> Gate OFF).");
        }
    } catch (...) {
        // Never allow exceptions to escape safe_power_down / RAII destructor.
    }
}

void SafetyController::trigger_emergency_abort(const std::string& reason) noexcept {
    try {
        const std::string final_reason = reason.empty() ? "Emergency safety abort" : reason;
        std::shared_ptr<drivers::IRfSource> aux_src;
        std::shared_ptr<drivers::IAwg> awg;
        std::shared_ptr<drivers::INoiseSource> noise_src;
        std::shared_ptr<drivers::IVna> vna;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (last_abort_reason_.empty()) {
                last_abort_reason_ = final_reason;
            }
            aux_src = aux_source_;
            awg = awg_;
            noise_src = noise_source_;
            vna = vna_;
            abort_token_.request_abort(final_reason);
        }

        // Immediately de-energize ALL RF emitters & Pulse Timing BEFORE killing Bias Supply
        if (source_) {
            (void)source_->emergency_off();
        }
        if (aux_src) {
            (void)aux_src->emergency_off();
        }
        if (awg) {
            (void)awg->emergency_off();
        }
        if (noise_src) {
            (void)noise_src->emergency_off();
        }
        if (timing_) {
            (void)timing_->emergency_off();
        }
        if (vna) {
            (void)vna->emergency_off();
        }

        bool bias_killed = true;
        if (bias_) {
            if (auto r = bias_->emergency_off(); !r) {
                bias_killed = false;
                event_bus_.log(LogLevel::Safety, "SafetyController",
                               "EMERGENCY ABORT: bias emergency_off() failed: " + r.error().message);
            }
        }

        // Only clear tracked active channels once bias emergency_off() succeeded
        if (bias_killed) {
            std::lock_guard<std::mutex> lock(state_mutex_);
            active_channels_.clear();
            ever_attempted_bias_enable_ = false;
        }

        event_bus_.log(LogLevel::Safety, "SafetyController", "EMERGENCY ABORT: " + final_reason);
    } catch (...) {
        // Never throw from emergency abort path.
    }
}

Result<void> SafetyController::check_compliance_and_abort_if_tripped(
    const std::vector<BiasChannelConfig>& channels) {
    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, abort_reason(),
                           "SafetyController::check_compliance_and_abort_if_tripped");
    }
    if (!bias_ || channels.empty()) {
        return Result<void>::success();
    }

    for (const auto& ch : channels) {
        auto rd = bias_->read_channel(ch.channel);
        if (!rd) {
            const std::string msg =
                "Bias telemetry read failure on " + channel_desc(ch) + ": " + rd.error().message;
            trigger_emergency_abort(msg);
            return Error::make(ErrorCode::SafetyInterlock, msg,
                               "SafetyController::check_compliance_and_abort_if_tripped");
        }
        if (auto chk = verify_single_channel_reading(ch, rd.value()); !chk) {
            return chk.error();
        }
    }

    return Result<void>::success();
}

Result<void> SafetyController::check_source_power_limit(double power_dbm) {
    if (auto lim_res = validate_safety_limits(); !lim_res) {
        return lim_res.error();
    }
    if (!std::isfinite(power_dbm)) {
        const std::string msg = "Requested RF source power is not finite.";
        event_bus_.log(LogLevel::Safety, "SafetyController", msg);
        return Error::make(ErrorCode::InvalidArgument, msg,
                           "SafetyController::check_source_power_limit");
    }
    if (!(std::isfinite(power_dbm) &&
          std::isfinite(limits_.max_source_dbm) &&
          power_dbm <= limits_.max_source_dbm + 1.0e-6)) {
        const std::string msg =
            "Requested RF source power (" + format_power_dbm(power_dbm) +
            ") exceeds SafetyLimits::max_source_dbm (" +
            format_power_dbm(limits_.max_source_dbm) + ").";
        event_bus_.log(LogLevel::Safety, "SafetyController", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg,
                           "SafetyController::check_source_power_limit");
    }
    return Result<void>::success();
}

} // namespace rflab::engine
