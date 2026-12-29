#include <rflab/engine/chronograph.hpp>

#include <rflab/core/units.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace rflab::engine {

namespace {

constexpr double kTimeEpsS = 1.0e-12;
constexpr double kRelEps = 1.0e-9;

void add_error(TimingValidationResult& res, std::string code, std::string message) {
    res.valid = false;
    res.violations.push_back(TimingViolation{std::move(code), "error", std::move(message)});
}

void add_warning(TimingValidationResult& res, std::string code, std::string message) {
    res.violations.push_back(TimingViolation{std::move(code), "warning", std::move(message)});
}

std::string format_pct(double pct) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(2) << pct << "%";
    return oss.str();
}

void check_instrument_pulse_caps(TimingValidationResult& res,
                                 const InstrumentCapabilities& caps,
                                 const std::string& role_label,
                                 const std::string& code_prefix,
                                 double required_min_width_s,
                                 double prf_hz,
                                 const std::string& width_desc,
                                 bool require_ext_trigger) {
    if (!caps.supports_pulse) {
        add_error(res,
                  code_prefix + "_NO_PULSE",
                  role_label + " does not support pulsed operation.");
        return;
    }

    const bool has_profile_metadata =
        !caps.profile_id.empty() || !caps.manufacturer.empty() ||
        !caps.model.empty() || !caps.supported_roles.empty();
    if (require_ext_trigger && has_profile_metadata && !caps.supports_ext_trigger) {
        add_error(res,
                  code_prefix + "_NO_EXT_TRIGGER",
                  role_label + " does not support external trigger synchronization required by the timing plan.");
    }

    if (std::isfinite(caps.min_pulse_width_s) && caps.min_pulse_width_s > 0.0 &&
        required_min_width_s + kTimeEpsS < caps.min_pulse_width_s) {
        add_error(res,
                  code_prefix + "_MIN_PULSE_WIDTH",
                  role_label + " minimum pulse width is " + format_time_s(caps.min_pulse_width_s) +
                      ", but " + width_desc + " is " + format_time_s(required_min_width_s) + ".");
    }

    if (std::isfinite(caps.max_prf_hz) && caps.max_prf_hz > 0.0 &&
        prf_hz > caps.max_prf_hz * (1.0 + kRelEps)) {
        add_error(res,
                  code_prefix + "_MAX_PRF",
                  role_label + " maximum PRF is " + format_freq_hz(caps.max_prf_hz) +
                      ", but plan PRF is " + format_freq_hz(prf_hz) + ".");
    }
}

} // namespace

TimingValidationResult ChronographSolver::validate(
    const PulseTimingPlan& plan,
    const std::optional<InstrumentCapabilities>& source_caps,
    const std::optional<InstrumentCapabilities>& pin_caps,
    const std::optional<InstrumentCapabilities>& pout_caps,
    const std::optional<InstrumentCapabilities>& timing_caps,
    double max_duty_cycle_pct) {
    TimingValidationResult result{};
    result.valid = true;

    const bool all_finite =
        std::isfinite(plan.period_s) &&
        std::isfinite(plan.drain_delay_s) &&
        std::isfinite(plan.drain_width_s) &&
        std::isfinite(plan.rf_delay_s) &&
        std::isfinite(plan.rf_width_s) &&
        std::isfinite(plan.sensor_gate_delay_s) &&
        std::isfinite(plan.sensor_gate_width_s) &&
        std::isfinite(plan.ref_clock_hz) &&
        std::isfinite(max_duty_cycle_pct);

    if (!all_finite) {
        add_error(result,
                  "NON_FINITE_TIMING",
                  "Pulse timing plan contains NaN or infinite values.");
        return result;
    }

    if (plan.period_s <= 0.0) {
        add_error(result,
                  "INVALID_PERIOD",
                  "Pulse period must be strictly positive (got " + format_time_s(plan.period_s) + ").");
    }

    if (plan.ref_clock_hz <= 0.0) {
        add_error(result,
                  "INVALID_REF_CLOCK",
                  "Reference clock frequency must be strictly positive (got " +
                      format_freq_hz(plan.ref_clock_hz) + ").");
    }

    if (plan.rf_width_s <= 0.0) {
        add_error(result,
                  "INVALID_RF_WIDTH",
                  "RF pulse width must be strictly positive (got " + format_time_s(plan.rf_width_s) + ").");
    }

    if (plan.sensor_gate_width_s <= 0.0) {
        add_error(result,
                  "INVALID_SENSOR_GATE_WIDTH",
                  "Sensor measurement gate width must be strictly positive (got " +
                      format_time_s(plan.sensor_gate_width_s) + ").");
    }

    if (plan.rf_delay_s < 0.0) {
        add_error(result,
                  "NEGATIVE_RF_DELAY",
                  "RF pulse delay cannot be negative (got " + format_time_s(plan.rf_delay_s) + ").");
    }

    if (plan.sensor_gate_delay_s < 0.0) {
        add_error(result,
                  "NEGATIVE_SENSOR_GATE_DELAY",
                  "Sensor gate delay cannot be negative (got " +
                      format_time_s(plan.sensor_gate_delay_s) + ").");
    }

    if (plan.pulsed_drain) {
        if (plan.drain_delay_s < 0.0) {
            add_error(result,
                      "NEGATIVE_DRAIN_DELAY",
                      "Drain bias pulse delay cannot be negative (got " +
                          format_time_s(plan.drain_delay_s) + ").");
        }
        if (plan.drain_width_s <= 0.0) {
            add_error(result,
                      "INVALID_DRAIN_WIDTH",
                      "Drain bias pulse width must be strictly positive when pulsed_drain is enabled (got " +
                          format_time_s(plan.drain_width_s) + ").");
        }
    }

    if (plan.period_s > 0.0) {
        result.prf_hz = 1.0 / plan.period_s;
        if (plan.rf_width_s > 0.0) {
            result.duty_cycle_pct = 100.0 * plan.rf_width_s / plan.period_s;
        }
    }

    const double rf_start = plan.rf_delay_s;
    const double rf_end = plan.rf_delay_s + plan.rf_width_s;
    const double drain_start = plan.drain_delay_s;
    const double drain_end = plan.drain_delay_s + plan.drain_width_s;
    const double gate_start = plan.sensor_gate_delay_s;
    const double gate_end = plan.sensor_gate_delay_s + plan.sensor_gate_width_s;

    if (!std::isfinite(result.prf_hz) || !std::isfinite(result.duty_cycle_pct) ||
        !std::isfinite(rf_end) || !std::isfinite(drain_end) || !std::isfinite(gate_end)) {
        add_error(result,
                  "NON_FINITE_TIMING",
                  "Derived pulse timing values (PRF, duty cycle, or pulse end times) overflowed to non-finite values.");
        return result;
    }

    if (plan.period_s > 0.0) {
        if (rf_end > plan.period_s + kTimeEpsS) {
            add_error(result,
                      "RF_EXCEEDS_PERIOD",
                      "RF pulse end (" + format_time_s(rf_end) + ") exceeds pulse period (" +
                          format_time_s(plan.period_s) + ").");
        }

        if (plan.pulsed_drain && drain_end > plan.period_s + kTimeEpsS) {
            add_error(result,
                      "DRAIN_EXCEEDS_PERIOD",
                      "Drain bias pulse end (" + format_time_s(drain_end) +
                          ") exceeds pulse period (" + format_time_s(plan.period_s) + ").");
        }

        if (gate_end > plan.period_s + kTimeEpsS) {
            add_error(result,
                      "SENSOR_GATE_EXCEEDS_PERIOD",
                      "Sensor gate end (" + format_time_s(gate_end) +
                          ") exceeds pulse period (" + format_time_s(plan.period_s) + ").");
        }
    }

    // Critical GaN / GaAs pulsed drain envelope check:
    // Drain bias must be ON before or at RF ON, and remain ON until at or after RF OFF.
    if (plan.pulsed_drain && plan.drain_width_s > 0.0 && plan.rf_width_s > 0.0) {
        if (drain_start > rf_start + kTimeEpsS) {
            add_error(result,
                      "DRAIN_STARTS_AFTER_RF",
                      "Drain bias turns ON at " + format_time_s(drain_start) +
                          " after RF turns ON at " + format_time_s(rf_start) +
                          " — prevents driving RF into an unpowered GaN/GaAs PA.");
        }
        if (drain_end + kTimeEpsS < rf_end) {
            add_error(result,
                      "DRAIN_ENDS_BEFORE_RF",
                      "Drain bias turns OFF at " + format_time_s(drain_end) +
                          " before RF turns OFF at " + format_time_s(rf_end) +
                          " — risk of RF overdrive during drain collapse.");
        }
    }

    // Sensor measurement gate must fall strictly inside the RF pulse flat top.
    if (plan.rf_width_s > 0.0 && plan.sensor_gate_width_s > 0.0) {
        const bool starts_before_rf = (gate_start + kTimeEpsS < rf_start);
        const bool ends_after_rf = (gate_end > rf_end + kTimeEpsS);

        if (starts_before_rf) {
            add_error(result,
                      "SENSOR_GATE_BEFORE_RF",
                      "Sensor gate starts at " + format_time_s(gate_start) +
                          " before RF pulse turns ON at " + format_time_s(rf_start) + ".");
        }
        if (ends_after_rf) {
            add_error(result,
                      "SENSOR_GATE_AFTER_RF",
                      "Sensor gate ends at " + format_time_s(gate_end) +
                          " after RF pulse turns OFF at " + format_time_s(rf_end) + ".");
        }

        if (!starts_before_rf && !ends_after_rf) {
            const double rising_margin_s = gate_start - rf_start;
            const double falling_margin_s = rf_end - gate_end;

            if (rising_margin_s + kTimeEpsS < kMinSensorEdgeMarginS) {
                add_warning(result,
                            "SENSOR_GATE_RISING_MARGIN_LOW",
                            "Sensor gate rising-edge margin (" + format_time_s(rising_margin_s) +
                                ") is below 200 ns; measurement may include RF turn-on transient.");
            }
            if (falling_margin_s + kTimeEpsS < kMinSensorEdgeMarginS) {
                add_warning(result,
                            "SENSOR_GATE_FALLING_MARGIN_LOW",
                            "Sensor gate falling-edge margin (" + format_time_s(falling_margin_s) +
                                ") is below 200 ns; measurement may include RF turn-off transient.");
            }
        }
    }

    // Thermal duty cycle limit check
    if (max_duty_cycle_pct <= 0.0 || max_duty_cycle_pct > 100.0) {
        add_error(result,
                  "INVALID_MAX_DUTY_CYCLE",
                  "Maximum duty cycle limit must be in (0%, 100%] (got " +
                      format_pct(max_duty_cycle_pct) + ").");
    } else if (plan.period_s > 0.0 && plan.rf_width_s > 0.0 &&
               result.duty_cycle_pct > max_duty_cycle_pct + kRelEps) {
        add_error(result,
                  "DUTY_CYCLE_EXCEEDED",
                  "RF duty cycle (" + format_pct(result.duty_cycle_pct) +
                      ") exceeds maximum allowed thermal duty cycle (" +
                      format_pct(max_duty_cycle_pct) + ").");
    }

    // Hardware capability checks (Source, PinSensor, PoutSensor, PulseTiming)
    if (plan.period_s > 0.0) {
        if (source_caps.has_value()) {
            check_instrument_pulse_caps(result,
                                        *source_caps,
                                        "RF Source",
                                        "SOURCE",
                                        plan.rf_width_s,
                                        result.prf_hz,
                                        "RF pulse width",
                                        plan.use_external_trigger);
        }
        if (pin_caps.has_value()) {
            check_instrument_pulse_caps(result,
                                        *pin_caps,
                                        "Pin Power Sensor",
                                        "PIN_SENSOR",
                                        plan.sensor_gate_width_s,
                                        result.prf_hz,
                                        "sensor gate width",
                                        plan.use_external_trigger);
        }
        if (pout_caps.has_value()) {
            check_instrument_pulse_caps(result,
                                        *pout_caps,
                                        "Pout Power Sensor",
                                        "POUT_SENSOR",
                                        plan.sensor_gate_width_s,
                                        result.prf_hz,
                                        "sensor gate width",
                                        plan.use_external_trigger);
        }
        if (timing_caps.has_value()) {
            double narrowest_width_s = std::min(plan.rf_width_s, plan.sensor_gate_width_s);
            if (plan.pulsed_drain && plan.drain_width_s > 0.0) {
                narrowest_width_s = std::min(narrowest_width_s, plan.drain_width_s);
            }
            check_instrument_pulse_caps(result,
                                        *timing_caps,
                                        "Pulse Timing Generator",
                                        "TIMING_GEN",
                                        narrowest_width_s,
                                        result.prf_hz,
                                        "narrowest pulse width",
                                        plan.use_external_trigger);
        }
    }

    return result;
}

std::vector<ChronographTrackSegment> ChronographSolver::build_timeline(const PulseTimingPlan& plan) {
    std::vector<ChronographTrackSegment> tracks;
    tracks.reserve(4);

    auto sanitize_nonneg = [](double v) noexcept -> double {
        return (std::isfinite(v) && v >= 0.0) ? v : 0.0;
    };

    const double period_s = (std::isfinite(plan.period_s) && plan.period_s > 0.0) ? plan.period_s : 0.0;
    const double drain_delay = sanitize_nonneg(plan.drain_delay_s);
    const double drain_width = sanitize_nonneg(plan.drain_width_s);
    const double rf_delay = sanitize_nonneg(plan.rf_delay_s);
    const double rf_width = sanitize_nonneg(plan.rf_width_s);
    const double gate_delay = sanitize_nonneg(plan.sensor_gate_delay_s);
    const double gate_width = sanitize_nonneg(plan.sensor_gate_width_s);

    if (plan.use_external_trigger) {
        const double trig_width_s = (period_s > 0.0) ? std::min(period_s * 0.02, 1.0e-6) : 0.0;
        tracks.push_back(ChronographTrackSegment{
            "Master Trigger",
            0.0,
            trig_width_s,
            period_s,
            "#A855F7"
        });
    }

    if (plan.pulsed_drain) {
        tracks.push_back(ChronographTrackSegment{
            "Drain Bias",
            drain_delay,
            drain_width,
            period_s,
            "#F59E0B"
        });
    } else {
        tracks.push_back(ChronographTrackSegment{
            "Drain Bias (CW)",
            0.0,
            period_s,
            period_s,
            "#94A3B8"
        });
    }

    tracks.push_back(ChronographTrackSegment{
        "RF Pulse",
        rf_delay,
        rf_width,
        period_s,
        "#3B82F6"
    });

    tracks.push_back(ChronographTrackSegment{
        "Sensor Gate",
        gate_delay,
        gate_width,
        period_s,
        "#10B981"
    });

    return tracks;
}

} // namespace rflab::engine
