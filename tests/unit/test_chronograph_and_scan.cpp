#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/cal/scalar_cal.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>
#include <rflab/engine/capability_scanner.hpp>
#include <rflab/engine/chronograph.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using rflab::InstrumentCapabilities;
using rflab::MeasurementKind;
using rflab::PulseTimingPlan;
using rflab::ReadinessStatus;
using rflab::Role;
using rflab::RoleAssignment;
using rflab::ScanEntry;
using rflab::TimingValidationResult;
using rflab::cal::ScalarBenchCalibration;
using rflab::engine::CapabilityScanner;
using rflab::engine::ChronographSolver;
using rflab::engine::ScanRequirements;

PulseTimingPlan make_valid_gan_plan() {
    PulseTimingPlan plan{};
    plan.enabled = true;
    plan.period_s = 100.0e-6;         // 10 kHz PRF
    plan.drain_delay_s = 0.0;         // Drain ON at 0 us
    plan.drain_width_s = 25.0e-6;     // Drain OFF at 25 us
    plan.rf_delay_s = 5.0e-6;         // RF ON at 5 us
    plan.rf_width_s = 15.0e-6;        // RF OFF at 20 us -> 15% duty cycle
    plan.sensor_gate_delay_s = 8.0e-6;  // Gate ON at 8 us (3 us margin)
    plan.sensor_gate_width_s = 8.0e-6;  // Gate OFF at 16 us (4 us margin)
    plan.ref_clock_hz = 10.0e6;
    plan.use_external_trigger = true;
    plan.pulsed_drain = true;
    return plan;
}

bool has_violation_code(const TimingValidationResult& r,
                        const std::string& code,
                        const std::string& severity = "") {
    return std::any_of(r.violations.begin(), r.violations.end(), [&](const auto& v) {
        return v.code == code && (severity.empty() || v.severity == severity);
    });
}

const ScanEntry& find_entry(const rflab::ScanReport& report, MeasurementKind kind) {
    for (const auto& entry : report.measurements) {
        if (entry.kind == kind) {
            return entry;
        }
    }
    FAIL("Expected ScanEntry for MeasurementKind not found in ScanReport");
    return report.measurements.front();
}

bool has_missing_role(const ScanEntry& entry, Role role) {
    return std::find(entry.missing_roles.begin(), entry.missing_roles.end(), role) !=
           entry.missing_roles.end();
}

RoleAssignment make_assignment(Role role,
                               const std::string& profile_id,
                               double min_hz,
                               double max_hz,
                               double min_dbm,
                               double max_dbm,
                               bool supports_pulse = true) {
    RoleAssignment a{};
    a.role = role;
    a.resource_address = "TCPIP0::127.0.0.1::5025::SOCKET";
    a.profile_id = profile_id;
    a.connected = true;
    a.idn = "TestVendor," + profile_id + ",SN001,1.0";
    a.capabilities.profile_id = profile_id;
    a.capabilities.supported_roles = {role};
    a.capabilities.freq_range = {min_hz, max_hz};
    a.capabilities.power_range = {min_dbm, max_dbm};
    a.capabilities.supports_pulse = supports_pulse;
    a.capabilities.min_pulse_width_s = supports_pulse ? 50.0e-9 : 0.0;
    a.capabilities.max_prf_hz = supports_pulse ? 1.0e6 : 0.0;
    return a;
}

ScalarBenchCalibration make_valid_scalar_cal(double min_hz, double max_hz, int64_t ts_ms) {
    ScalarBenchCalibration cal{};
    cal.pin_path_loss.add_point(min_hz, 2.0);
    cal.pin_path_loss.add_point(max_hz, 3.0);
    cal.pout_path_loss.add_point(min_hz, 20.0);
    cal.pout_path_loss.add_point(max_hz, 22.0);
    cal.calibrated_timestamp_ms = ts_ms;
    cal.max_age_hours = 24.0;
    return cal;
}

} // namespace

TEST_CASE("ChronographSolver enforces GaN/GaAs pulsed timing envelopes and hardware bounds",
          "[unit][engine]") {
    InstrumentCapabilities src_caps{};
    src_caps.supports_pulse = true;
    src_caps.min_pulse_width_s = 100.0e-9;
    src_caps.max_prf_hz = 100.0e3;

    SECTION("Valid GaN pulsed plan passes with exact duty cycle, PRF, and 4 timeline tracks") {
        const PulseTimingPlan plan = make_valid_gan_plan();
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(res.valid);
        REQUIRE(res.violations.empty());
        REQUIRE(res.duty_cycle_pct == Catch::Approx(15.0).margin(1e-9));
        REQUIRE(res.prf_hz == Catch::Approx(10000.0).margin(1e-6));

        const auto tracks = ChronographSolver::build_timeline(plan);
        REQUIRE(tracks.size() == 4U);
        REQUIRE(tracks[0].name == "Master Trigger");
        REQUIRE(tracks[1].name == "Drain Bias");
        REQUIRE(tracks[2].name == "RF Pulse");
        REQUIRE(tracks[3].name == "Sensor Gate");
    }

    SECTION("Sensor gate starting 1 ns BEFORE RF pulse is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.sensor_gate_delay_s = plan.rf_delay_s - 1.0e-9;
        plan.sensor_gate_width_s = 5.0e-6;
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "SENSOR_GATE_BEFORE_RF", "error"));
    }

    SECTION("Sensor gate ending 1 ns AFTER RF pulse is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.sensor_gate_delay_s = plan.rf_delay_s + 5.0e-6;
        plan.sensor_gate_width_s = (plan.rf_width_s - 5.0e-6) + 1.0e-9;
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "SENSOR_GATE_AFTER_RF", "error"));
    }

    SECTION("Sensor gate within < 200 ns of RF edges emits warnings while remaining valid") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.sensor_gate_delay_s = plan.rf_delay_s + 100.0e-9;
        plan.sensor_gate_width_s = plan.rf_width_s - 200.0e-9; // 100 ns rising & 100 ns falling margin
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(res.valid);
        REQUIRE(has_violation_code(res, "SENSOR_GATE_RISING_MARGIN_LOW", "warning"));
        REQUIRE(has_violation_code(res, "SENSOR_GATE_FALLING_MARGIN_LOW", "warning"));
    }

    SECTION("RF pulse turning ON before pulsed Drain bias turns ON is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.drain_delay_s = plan.rf_delay_s + 1.0e-6;
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "DRAIN_STARTS_AFTER_RF", "error"));
    }

    SECTION("RF pulse staying ON after pulsed Drain bias turns OFF is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.drain_delay_s = 0.0;
        plan.drain_width_s = plan.rf_delay_s + plan.rf_width_s - 1.0e-6;
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "DRAIN_ENDS_BEFORE_RF", "error"));
    }

    SECTION("Duty cycle exceeding max_duty_cycle_pct is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.period_s = 100.0e-6;
        plan.drain_delay_s = 0.0;
        plan.drain_width_s = 70.0e-6;
        plan.rf_delay_s = 5.0e-6;
        plan.rf_width_s = 60.0e-6; // 60% > 50% limit
        plan.sensor_gate_delay_s = 10.0e-6;
        plan.sensor_gate_width_s = 40.0e-6;
        const auto res = ChronographSolver::validate(plan, src_caps, std::nullopt,
                                                     std::nullopt, std::nullopt, 50.0);
        REQUIRE(!res.valid);
        REQUIRE(res.duty_cycle_pct == Catch::Approx(60.0));
        REQUIRE(has_violation_code(res, "DUTY_CYCLE_EXCEEDED", "error"));
    }

    SECTION("RF width below Source min_pulse_width_s is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.rf_width_s = 50.0e-9; // below 100 ns source limit
        plan.sensor_gate_delay_s = plan.rf_delay_s + 10.0e-9;
        plan.sensor_gate_width_s = 30.0e-9;
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "SOURCE_MIN_PULSE_WIDTH", "error"));
    }

    SECTION("PRF above Source max_prf_hz is rejected") {
        PulseTimingPlan plan = make_valid_gan_plan();
        plan.period_s = 5.0e-6; // 200 kHz PRF > 100 kHz max_prf_hz
        plan.drain_delay_s = 0.0;
        plan.drain_width_s = 2.0e-6;
        plan.rf_delay_s = 0.5e-6;
        plan.rf_width_s = 1.0e-6;
        plan.sensor_gate_delay_s = 0.8e-6;
        plan.sensor_gate_width_s = 0.4e-6;
        const auto res = ChronographSolver::validate(plan, src_caps);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "SOURCE_MAX_PRF", "error"));
    }

    SECTION("Non-pulsed source capability (supports_pulse == false) is rejected") {
        InstrumentCapabilities cw_only_src{};
        cw_only_src.supports_pulse = false;
        const PulseTimingPlan plan = make_valid_gan_plan();
        const auto res = ChronographSolver::validate(plan, cw_only_src);
        REQUIRE(!res.valid);
        REQUIRE(has_violation_code(res, "SOURCE_NO_PULSE", "error"));
    }
}

TEST_CASE("CapabilityScanner evaluates readiness across bench configurations and edge cases",
          "[unit][engine]") {
    const int64_t now_ms = 2'000'000;
    const ScanRequirements default_reqs{1.0e9, 6.0e9, 5.0, false, {}};

    SECTION("Empty bench blocks all 14 workflows with explicit missing_roles") {
        const std::unordered_map<Role, RoleAssignment> empty_bench;
        const ScalarBenchCalibration empty_cal{};

        const auto report = CapabilityScanner::scan(empty_bench, empty_cal, false, default_reqs, now_ms);
        REQUIRE(report.measurements.size() == 14U);
        for (const auto& entry : report.measurements) {
            INFO("Workflow: " << entry.name);
            REQUIRE(entry.status == ReadinessStatus::Blocked);
            REQUIRE(!entry.missing_roles.empty());
            REQUIRE(!entry.reasons.empty());
        }
    }

    SECTION("Source + Pout transitions from NeedsCalibration to Available; P1dBAndPae misses Pin & Bias") {
        std::unordered_map<Role, RoleAssignment> bench;
        bench[Role::Source] = make_assignment(Role::Source, "keysight_n5182b_mxg",
                                              9.0e3, 6.0e9, -144.0, 19.0);
        bench[Role::PoutSensor] = make_assignment(Role::PoutSensor, "rs_nrp8s",
                                                  10.0e6, 8.0e9, -70.0, 23.0);

        const ScalarBenchCalibration empty_cal{};
        const auto uncal_report = CapabilityScanner::scan(bench, empty_cal, false, default_reqs, now_ms);

        const auto& cw_uncal = find_entry(uncal_report, MeasurementKind::CwPowerSweep);
        REQUIRE(cw_uncal.status == ReadinessStatus::NeedsCalibration);

        const auto& p1db_uncal = find_entry(uncal_report, MeasurementKind::P1dBAndPae);
        REQUIRE(p1db_uncal.status == ReadinessStatus::Blocked);
        REQUIRE(has_missing_role(p1db_uncal, Role::PinSensor));
        REQUIRE(has_missing_role(p1db_uncal, Role::BiasSupply));

        // Adding valid scalar calibration flips CwPowerSweep -> Available
        const auto valid_cal = make_valid_scalar_cal(1.0e9, 6.0e9, now_ms - 60'000);
        const auto cal_report = CapabilityScanner::scan(bench, valid_cal, false, default_reqs, now_ms);
        const auto& cw_cal = find_entry(cal_report, MeasurementKind::CwPowerSweep);
        REQUIRE(cw_cal.status == ReadinessStatus::Available);

        // Out-of-band frequency request (50 GHz on 6 GHz MXG) blocks with frequency diagnostic
        ScanRequirements mmwave_reqs = default_reqs;
        mmwave_reqs.max_freq_hz = 50.0e9;
        const auto oob_report = CapabilityScanner::scan(bench, valid_cal, false, mmwave_reqs, now_ms);
        const auto& cw_oob = find_entry(oob_report, MeasurementKind::CwPowerSweep);
        REQUIRE(cw_oob.status == ReadinessStatus::Blocked);
        REQUIRE(std::any_of(cw_oob.reasons.begin(), cw_oob.reasons.end(), [](const std::string& msg) {
            return msg.find("frequency") != std::string::npos;
        }));
    }

    SECTION("SpectrumAnalyzer with max_freq < 2 * min_freq blocks SpectrumHarmonics") {
        std::unordered_map<Role, RoleAssignment> bench;
        bench[Role::Source] = make_assignment(Role::Source, "keysight_n5182b_mxg",
                                              9.0e3, 6.0e9, -144.0, 19.0);
        bench[Role::SpectrumAnalyzer] = make_assignment(Role::SpectrumAnalyzer, "siglent_ssa3032x",
                                                        9.0e3, 3.2e9, -161.0, 30.0, false);

        // Fundamental band 2.0 - 3.0 GHz -> 2nd harmonic starts at 4.0 GHz > 3.2 GHz SA ceiling
        ScanRequirements harm_reqs{};
        harm_reqs.min_freq_hz = 2.0e9;
        harm_reqs.max_freq_hz = 3.0e9;
        harm_reqs.max_pin_dbm = 5.0;

        const auto report = CapabilityScanner::scan(bench, ScalarBenchCalibration{}, false, harm_reqs, now_ms);
        const auto& harm = find_entry(report, MeasurementKind::SpectrumHarmonics);
        REQUIRE(harm.status == ReadinessStatus::Blocked);
        REQUIRE(std::any_of(harm.reasons.begin(), harm.reasons.end(), [](const std::string& msg) {
            return msg.find("2nd harmonic") != std::string::npos;
        }));

        // ACPR within 2.0 - 3.0 GHz does not require 2nd harmonic and remains Available
        const auto& acpr = find_entry(report, MeasurementKind::AcprChannelPower);
        REQUIRE(acpr.status == ReadinessStatus::Available);
    }

    SECTION("VNA transitions from NeedsCalibration to Available once SOLT calibration is loaded") {
        std::unordered_map<Role, RoleAssignment> bench;
        bench[Role::Vna] = make_assignment(Role::Vna, "keysight_n5242b_pnax",
                                           10.0e6, 26.5e9, -90.0, 13.0);

        const auto uncal = CapabilityScanner::scan(bench, ScalarBenchCalibration{}, false, default_reqs, now_ms);
        REQUIRE(find_entry(uncal, MeasurementKind::VnaSParameters).status == ReadinessStatus::NeedsCalibration);

        const auto cal = CapabilityScanner::scan(bench, ScalarBenchCalibration{}, true, default_reqs, now_ms);
        REQUIRE(find_entry(cal, MeasurementKind::VnaSParameters).status == ReadinessStatus::Available);
    }
}
