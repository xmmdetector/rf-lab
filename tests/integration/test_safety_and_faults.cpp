#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/cal/scalar_cal.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>
#include <rflab/engine/lab_session.hpp>
#include <rflab/engine/sweep_plan.hpp>
#include <rflab/sim/virtual_bench.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using rflab::BiasChannelConfig;
using rflab::ErrorCode;
using rflab::Role;
using rflab::cal::ScalarBenchCalibration;
using rflab::engine::LabSession;
using rflab::engine::StepKind;
using rflab::engine::SweepExecutionOutput;
using rflab::engine::SweepPlan;
using rflab::engine::SweepStep;

struct BenchFixture {
    rflab::sim::VirtualBenchServer bench;
    rflab::sim::VirtualBenchEndpoints ep;
    LabSession session;

    explicit BenchFixture(uint32_t pin_timeout_ms = 1500)
        : bench([] {
              rflab::sim::VirtualBenchConfig cfg{};
              cfg.base_port = 0;
              cfg.physics.noise_sigma_db = 0.0;
              return cfg;
          }()) {
        auto ep_res = bench.start();
        REQUIRE(ep_res.ok());
        ep = ep_res.value();

        REQUIRE(session.load_profiles_dir(RFLAB_PROFILES_DIR).ok());
        REQUIRE(session.assign_role(Role::Source, ep.source_addr, "keysight_n5182b_mxg", 1500).ok());
        REQUIRE(session.assign_role(Role::PinSensor, ep.pin_addr, "keysight_u2044xa", pin_timeout_ms).ok());
        REQUIRE(session.assign_role(Role::PoutSensor, ep.pout_addr, "rs_nrp8s", 1500).ok());
        // Dual-channel SCPI SMU profile (Ch1 Gate + Ch2 Drain) matching VirtualBench dual-ch bias SMU
        REQUIRE(session.assign_role(Role::BiasSupply, ep.bias_addr, "keysight_b2902a", 1500).ok());

        ScalarBenchCalibration cal{};
        auto pin_tbl = rflab::cal::ScalarLossTable::from_touchstone_s21(
            bench.state().generate_pin_cal_s2p(100e6, 10e9, 21));
        auto pout_tbl = rflab::cal::ScalarLossTable::from_touchstone_s21(
            bench.state().generate_pout_cal_s2p(100e6, 10e9, 21));
        REQUIRE(pin_tbl.ok());
        REQUIRE(pout_tbl.ok());
        cal.pin_path_loss = pin_tbl.value();
        cal.pout_path_loss = pout_tbl.value();
        cal.calibrated_timestamp_ms = rflab::current_timestamp_ms();
        session.set_scalar_cal(cal);
    }

    ~BenchFixture() {
        bench.stop();
    }
};

std::vector<BiasChannelConfig> make_gan_bias_channels() {
    BiasChannelConfig gate{};
    gate.channel = 1;
    gate.label = "Gate";
    gate.is_gate = true;
    gate.pinch_off_v = -4.0;
    gate.target_voltage_v = -2.2;
    gate.current_limit_a = 0.05;
    gate.ramp_step_v = 0.6;
    gate.ramp_delay_s = 0.001;

    BiasChannelConfig drain{};
    drain.channel = 2;
    drain.label = "Drain";
    drain.is_gate = false;
    drain.pinch_off_v = 0.0;
    drain.target_voltage_v = 28.0;
    drain.current_limit_a = 1.5;
    drain.ramp_step_v = 7.0;
    drain.ramp_delay_s = 0.001;

    return {gate, drain};
}

SweepPlan make_biased_power_plan(int32_t power_points = 5) {
    SweepPlan plan{};
    plan.name = "Biased GaN PA Safety Test";
    plan.safety.max_source_dbm = 20.0;
    plan.safety.max_drain_current_a = 2.0;
    plan.safety.max_gate_current_a = 0.05;
    plan.safety.max_drain_voltage_v = 32.0;
    plan.safety.enforce_pinch_off_sequence = true;
    plan.safety.watchdog_poll_ms = 10;

    SweepStep bias_step{};
    bias_step.kind = StepKind::SetBias;
    bias_step.name = "GaN Bias Up";
    bias_step.bias_channels = make_gan_bias_channels();

    SweepStep cw_step{};
    cw_step.kind = StepKind::CwPowerSweep;
    cw_step.name = "Biased CW Sweep";
    cw_step.start_freq_hz = 2.4e9;
    cw_step.stop_freq_hz = 2.4e9;
    cw_step.freq_points = 1;
    cw_step.start_pin_dbm = -10.0;
    cw_step.stop_pin_dbm = 5.0;
    cw_step.power_points = power_points;
    cw_step.enable_power_leveling = true;
    cw_step.level_tol_db = 0.05;

    plan.steps = {bias_step, cw_step};
    return plan;
}

bool is_rf_off_cmd(const std::string& payload) {
    return payload.find(":OUTP OFF") != std::string::npos ||
           payload.find(":OUTP 0") != std::string::npos;
}

bool is_rf_on_cmd(const std::string& payload) {
    return payload.find(":OUTP ON") != std::string::npos ||
           payload.find(":OUTP 1") != std::string::npos;
}

} // namespace

TEST_CASE("Safety Test 1: Strict GaN/GaAs pinch-off power-up and reverse power-down sequence audit",
          "[integration][safety]") {
    BenchFixture fix;
    fix.session.clear_wire_traces();

    const SweepPlan plan = make_biased_power_plan(3);
    auto res = fix.session.run_plan(plan);
    REQUIRE(res.ok());
    REQUIRE(!res.value().aborted);

    // Snapshot hardware states and history under lock
    std::vector<rflab::sim::BiasTransition> bias_history;
    std::vector<std::string> rf_log;
    bool rf_enabled = true;
    bool ch1_enabled = true;
    bool ch2_enabled = true;
    {
        std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
        bias_history = fix.bench.state().bias.history;
        rf_log = fix.bench.state().source.rf_command_log;
        rf_enabled = fix.bench.state().source.rf_enabled;
        ch1_enabled = fix.bench.state().bias.ch1.enabled;
        ch2_enabled = fix.bench.state().bias.ch2.enabled;
    }

    // Final hardware state must be completely de-energized
    REQUIRE(!rf_enabled);
    REQUIRE(!ch1_enabled);
    REQUIRE(!ch2_enabled);
    REQUIRE(!bias_history.empty());
    REQUIRE(!rf_log.empty());

    // 1. Audit power-up order in bias.history:
    //    Gate pinch-off (-4V) -> Gate OUTP ON -> Drain ramp up (>0V) -> Drain target (28V) -> Gate ramp up (>-3.9V)
    constexpr std::size_t kNotFound = static_cast<std::size_t>(-1);
    std::size_t idx_gate_pinch = kNotFound;
    std::size_t idx_gate_on = kNotFound;
    std::size_t idx_drain_ramp_start = kNotFound;
    std::size_t idx_drain_target = kNotFound;
    std::size_t idx_gate_quiescent = kNotFound;

    for (std::size_t i = 0; i < bias_history.size(); ++i) {
        const auto& t = bias_history[i];
        if (idx_gate_pinch == kNotFound && t.channel == 1 && t.action == "VOLT" && t.value <= -3.99) {
            idx_gate_pinch = i;
        }
        if (idx_gate_pinch != kNotFound && idx_gate_on == kNotFound &&
            t.channel == 1 && t.action == "OUTP ON") {
            idx_gate_on = i;
        }
        if (idx_drain_ramp_start == kNotFound && t.channel == 2 && t.action == "VOLT" && t.value > 0.1) {
            idx_drain_ramp_start = i;
        }
        if (idx_drain_target == kNotFound && t.channel == 2 && t.action == "VOLT" && t.value >= 27.99) {
            idx_drain_target = i;
        }
        if (idx_gate_on != kNotFound && idx_gate_quiescent == kNotFound &&
            t.channel == 1 && t.action == "VOLT" && t.value > -3.9) {
            idx_gate_quiescent = i;
        }
    }

    REQUIRE(idx_gate_pinch != kNotFound);
    REQUIRE(idx_gate_on != kNotFound);
    REQUIRE(idx_drain_ramp_start != kNotFound);
    REQUIRE(idx_drain_target != kNotFound);
    REQUIRE(idx_gate_quiescent != kNotFound);

    REQUIRE(idx_gate_pinch < idx_gate_on);
    REQUIRE(idx_gate_on < idx_drain_ramp_start);
    REQUIRE(idx_drain_ramp_start < idx_drain_target);
    REQUIRE(idx_drain_target < idx_gate_quiescent);

    // 2. Audit reverse safe power-down order in bias.history:
    //    Gate returns to pinch-off -> Drain ramps down (<27.9V) -> Drain OUTP OFF -> Gate OUTP OFF
    std::size_t idx_gate_repinch = kNotFound;
    std::size_t idx_drain_ramp_down = kNotFound;
    std::size_t idx_drain_off = kNotFound;
    std::size_t idx_gate_off = kNotFound;

    for (std::size_t i = idx_gate_quiescent + 1; i < bias_history.size(); ++i) {
        const auto& t = bias_history[i];
        if (idx_gate_repinch == kNotFound && t.channel == 1 && t.action == "VOLT" && t.value <= -3.99) {
            idx_gate_repinch = i;
        }
        if (idx_drain_ramp_down == kNotFound && t.channel == 2 && t.action == "VOLT" && t.value < 27.9) {
            idx_drain_ramp_down = i;
        }
        if (idx_drain_off == kNotFound && t.channel == 2 && t.action == "OUTP OFF") {
            idx_drain_off = i;
        }
        if (idx_gate_off == kNotFound && t.channel == 1 && t.action == "OUTP OFF") {
            idx_gate_off = i;
        }
    }

    REQUIRE(idx_gate_repinch != kNotFound);
    REQUIRE(idx_drain_ramp_down != kNotFound);
    REQUIRE(idx_drain_off != kNotFound);
    REQUIRE(idx_gate_off != kNotFound);

    REQUIRE(idx_gate_repinch < idx_drain_ramp_down);
    REQUIRE(idx_drain_ramp_down < idx_drain_off);
    REQUIRE(idx_drain_off < idx_gate_off);

    // 3. Audit RF command log & cross-instrument wire traces to prove RF turned OFF BEFORE Drain ramped down
    REQUIRE(std::any_of(rf_log.begin(), rf_log.end(), is_rf_on_cmd));
    REQUIRE(is_rf_off_cmd(rf_log.back()));

    const auto traces = fix.session.recent_wire_traces();
    std::size_t wire_last_rf_on = kNotFound;
    for (std::size_t i = 0; i < traces.size(); ++i) {
        if (traces[i].is_tx && traces[i].resource == fix.ep.source_addr &&
            is_rf_on_cmd(traces[i].payload)) {
            wire_last_rf_on = i;
        }
    }
    REQUIRE(wire_last_rf_on != kNotFound);

    std::size_t wire_rf_off_after_sweep = kNotFound;
    std::size_t wire_drain_ramp_down = kNotFound;
    for (std::size_t i = wire_last_rf_on + 1; i < traces.size(); ++i) {
        if (!traces[i].is_tx) {
            continue;
        }
        if (wire_rf_off_after_sweep == kNotFound &&
            traces[i].resource == fix.ep.source_addr &&
            is_rf_off_cmd(traces[i].payload)) {
            wire_rf_off_after_sweep = i;
        }
        if (wire_drain_ramp_down == kNotFound &&
            traces[i].resource == fix.ep.bias_addr &&
            (traces[i].payload.find(":SOUR2:VOLT") != std::string::npos ||
             traces[i].payload.find(":OUTP2 OFF") != std::string::npos)) {
            wire_drain_ramp_down = i;
        }
    }
    REQUIRE(wire_rf_off_after_sweep != kNotFound);
    REQUIRE(wire_drain_ramp_down != kNotFound);
    REQUIRE(wire_rf_off_after_sweep < wire_drain_ramp_down);
}

TEST_CASE("Safety Test 2: Mid-sweep drain overcurrent trips SafetyInterlock and shuts down bench",
          "[integration][safety]") {
    BenchFixture fix;

    std::atomic<int> telemetry_points{0};
    auto sub = fix.session.event_bus().subscribe_telemetry_scoped([&](const rflab::TelemetryEvent&) {
        if (telemetry_points.fetch_add(1, std::memory_order_relaxed) == 0) {
            std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
            fix.bench.faults().inject_drain_overcurrent = true;
        }
    });

    const SweepPlan plan = make_biased_power_plan(10);
    auto res = fix.session.run_plan(plan);

    // Mid-sweep overcurrent must immediately trip safety abort and halt before all 10 points
    if (res.ok()) {
        REQUIRE(res.value().aborted);
        REQUIRE(!res.value().abort_reason.empty());
        REQUIRE(!res.value().power_results.empty());
        REQUIRE(res.value().power_results.front().points.size() < 10U);
    } else {
        REQUIRE((res.error().code == ErrorCode::SafetyInterlock ||
                 res.error().code == ErrorCode::Aborted));
    }
    REQUIRE(fix.session.is_aborted());

    {
        std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
        REQUIRE(!fix.bench.state().source.rf_enabled);
        REQUIRE(!fix.bench.state().bias.ch1.enabled);
        REQUIRE(!fix.bench.state().bias.ch2.enabled);
    }
}

TEST_CASE("Safety Test 3: IEEE 488.2 overrange sentinel (+9.91E+37) aborts cleanly with RAII safe shutdown",
          "[integration][safety]") {
    BenchFixture fix;

    {
        std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
        fix.bench.faults().inject_overrange_sentinel = true;
    }

    const SweepPlan plan = make_biased_power_plan(5);
    auto res = fix.session.run_plan(plan);

    REQUIRE(!res.ok());
    REQUIRE(res.error().code == ErrorCode::InstrumentError);

    // RAII BenchSafeGuard must turn RF and both bias rails OFF on error unwind
    {
        std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
        REQUIRE(!fix.bench.state().source.rf_enabled);
        REQUIRE(!fix.bench.state().bias.ch1.enabled);
        REQUIRE(!fix.bench.state().bias.ch2.enabled);
    }
}

TEST_CASE("Safety Test 4: Mid-sweep Pin sensor socket drop fails cleanly without hang and shuts down bench",
          "[integration][safety]") {
    BenchFixture fix(/*pin_timeout_ms=*/500);

    std::atomic<int> telemetry_points{0};
    auto sub = fix.session.event_bus().subscribe_telemetry_scoped([&](const rflab::TelemetryEvent&) {
        if (telemetry_points.fetch_add(1, std::memory_order_relaxed) == 0) {
            std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
            fix.bench.faults().inject_pin_disconnect = true;
        }
    });

    const SweepPlan plan = make_biased_power_plan(8);

    const auto t0 = std::chrono::steady_clock::now();
    auto res = fix.session.run_plan(plan);
    const double elapsed_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    REQUIRE(elapsed_s < 3.0); // No hang on dropped TCP socket
    REQUIRE(!res.ok());
    REQUIRE((res.error().code == ErrorCode::TransportIo ||
             res.error().code == ErrorCode::Timeout ||
             res.error().code == ErrorCode::NotConnected));

    // RAII BenchSafeGuard must safely de-energize RF & Bias
    {
        std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
        REQUIRE(!fix.bench.state().source.rf_enabled);
        REQUIRE(!fix.bench.state().bias.ch1.enabled);
        REQUIRE(!fix.bench.state().bias.ch2.enabled);
    }
}

TEST_CASE("Safety Test 5: Concurrent async emergency_abort halts worker sweep rapidly and de-energizes bench",
          "[integration][safety]") {
    BenchFixture fix;

    SweepPlan plan = make_biased_power_plan(4);
    // Append an interruptible wait + follow-up sweep so the worker is guaranteed active when abort fires
    SweepStep dwell{};
    dwell.kind = StepKind::Wait;
    dwell.name = "Thermal Dwell";
    dwell.wait_s = 3.0;
    plan.steps.push_back(dwell);

    SweepStep follow_up = plan.steps[1];
    follow_up.name = "Post-Dwell Sweep";
    follow_up.power_points = 10;
    plan.steps.push_back(follow_up);

    std::atomic<bool> sweep_hot{false};
    auto sub = fix.session.event_bus().subscribe_telemetry_scoped([&](const rflab::TelemetryEvent&) {
        sweep_hot.store(true, std::memory_order_release);
    });

    rflab::Result<SweepExecutionOutput> worker_res =
        rflab::Error::make(ErrorCode::InternalError, "Worker did not execute");
    std::thread worker([&]() {
        worker_res = fix.session.run_plan(plan);
    });

    // Wait until bias is energized and at least one RF sweep point has executed
    const auto wait_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!sweep_hot.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < wait_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REQUIRE(sweep_hot.load(std::memory_order_acquire));

    const auto abort_t0 = std::chrono::steady_clock::now();
    fix.session.emergency_abort("Concurrent E-Stop from supervisor thread");
    worker.join();
    const double halt_s =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - abort_t0).count();

    REQUIRE(halt_s < 1.5);
    REQUIRE(fix.session.is_aborted());
    if (worker_res.ok()) {
        REQUIRE(worker_res.value().aborted);
    } else {
        REQUIRE(worker_res.error().code == ErrorCode::Aborted);
    }

    {
        std::lock_guard<std::mutex> lock(fix.bench.state().mutex);
        REQUIRE(!fix.bench.state().source.rf_enabled);
        REQUIRE(!fix.bench.state().bias.ch1.enabled);
        REQUIRE(!fix.bench.state().bias.ch2.enabled);
    }
}
