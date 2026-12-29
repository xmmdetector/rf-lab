#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/cal/touchstone.hpp>
#include <rflab/cal/vna_cal.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/roles.hpp>
#include <rflab/engine/data_recorder.hpp>
#include <rflab/engine/lab_session.hpp>
#include <rflab/engine/sweep_plan.hpp>
#include <rflab/sim/virtual_bench.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace {

using rflab::BiasChannelConfig;
using rflab::Complex;
using rflab::MeasurementKind;
using rflab::PulseTimingPlan;
using rflab::ReadinessStatus;
using rflab::Role;
using rflab::engine::DataRecorder;
using rflab::engine::LabSession;
using rflab::engine::StepKind;
using rflab::engine::SweepExecutionOutput;
using rflab::engine::SweepPlan;
using rflab::engine::SweepStep;

constexpr double kRadToDeg = 180.0 / std::numbers::pi;

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& tag) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("rflab_e2e_" + tag + "_" + std::to_string(rflab::current_timestamp_ms()) +
                "_" + std::to_string(id));
        std::filesystem::create_directories(dir_);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    [[nodiscard]] std::string path() const { return dir_.string(); }
    [[nodiscard]] std::string file(const std::string& name) const {
        return (dir_ / name).string();
    }

private:
    std::filesystem::path dir_;
};

double phase_error_deg(const Complex& measured, const Complex& truth) {
    const Complex ratio = measured / truth;
    return std::abs(std::arg(ratio) * kRadToDeg);
}

std::vector<BiasChannelConfig> make_pa_bias_channels() {
    BiasChannelConfig gate{};
    gate.channel = 1;
    gate.label = "Gate";
    gate.is_gate = true;
    gate.pinch_off_v = -4.0;
    gate.target_voltage_v = -2.2;
    gate.current_limit_a = 0.05;
    gate.ramp_step_v = 0.9;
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

} // namespace

TEST_CASE("End-to-end 8-instrument VirtualBench workflow over live TCP SCPI sockets",
          "[integration]") {
    ScopedTempDir tmp("virtual_bench");

    rflab::sim::VirtualBenchConfig vcfg{};
    vcfg.base_port = 0; // Ephemeral WinSock2 ports (zero port collisions)
    vcfg.physics.noise_sigma_db = 0.0;

    rflab::sim::VirtualBenchServer bench(vcfg);
    auto ep_res = bench.start();
    REQUIRE(ep_res.ok());
    REQUIRE(bench.is_running());
    const auto& ep = ep_res.value();

    const std::vector<std::string> all_8_endpoints = {
        ep.source_addr,
        ep.pin_addr,
        ep.pout_addr,
        ep.bias_addr,
        ep.timing_addr,
        ep.vna_addr,
        ep.spectrum_addr,
        ep.switch_addr
    };

    LabSession session;
    auto prof_res = session.load_profiles_dir(RFLAB_PROFILES_DIR);
    REQUIRE(prof_res.ok());
    REQUIRE(prof_res.value() >= 30U);

    // 1. Live TCP SCPI discovery across all 8 mixed-brand instruments
    const auto discovered = session.discover_resources(all_8_endpoints, 500);
    for (const auto& addr : all_8_endpoints) {
        const auto it = std::find_if(discovered.begin(), discovered.end(), [&](const auto& r) {
            return r.address == addr;
        });
        INFO("Checking discovered endpoint: " << addr);
        REQUIRE(it != discovered.end());
        REQUIRE(it->reachable);
        REQUIRE(!it->idn.empty());
    }

    // 2. Assign all 8 bench roles and verify live *OPT? capability probing + wire traces
    auto src_assign = session.assign_role(Role::Source, ep.source_addr, "keysight_n5182b_mxg", 1500);
    REQUIRE(src_assign.ok());
    REQUIRE(session.assign_role(Role::PinSensor, ep.pin_addr, "keysight_u2044xa", 1500).ok());
    REQUIRE(session.assign_role(Role::PoutSensor, ep.pout_addr, "rs_nrp8s", 1500).ok());
    REQUIRE(session.assign_role(Role::BiasSupply, ep.bias_addr, "keithley_2450", 1500).ok());
    REQUIRE(session.assign_role(Role::PulseTiming, ep.timing_addr, "keysight_81150a", 1500).ok());
    REQUIRE(session.assign_role(Role::Vna, ep.vna_addr, "keysight_n5242b_pnax", 1500).ok());
    REQUIRE(session.assign_role(Role::SpectrumAnalyzer, ep.spectrum_addr, "rs_fsw26", 1500).ok());
    REQUIRE(session.assign_role(Role::SwitchMatrix, ep.switch_addr, "keysight_34980a", 1500).ok());

    auto src_inst = session.get_instrument(Role::Source);
    REQUIRE(src_inst != nullptr);
    auto opts_res = src_inst->installed_options();
    REQUIRE(opts_res.ok());
    const auto& opts = opts_res.value();
    REQUIRE(std::find(opts.begin(), opts.end(), "506") != opts.end());
    REQUIRE(std::find(opts.begin(), opts.end(), "UNW") != opts.end());
    REQUIRE(std::find(opts.begin(), opts.end(), "1E1") != opts.end());
    // UNW option override enables pulse modulation and :SOUR:POW? MAX probes 25 dBm
    REQUIRE(src_assign.value().capabilities.supports_pulse);
    REQUIRE(src_assign.value().capabilities.power_range.max_dbm == Catch::Approx(25.0).margin(0.01));

    const auto wire_traces = session.recent_wire_traces();
    REQUIRE(!wire_traces.empty());
    REQUIRE(std::any_of(wire_traces.begin(), wire_traces.end(), [](const auto& t) { return t.is_tx; }));
    REQUIRE(std::any_of(wire_traces.begin(), wire_traces.end(), [](const auto& t) { return !t.is_tx; }));

    // 3. Generate ground-truth Pin/Pout .s2p fixture files and load into LabSession
    const std::string pin_s2p_path = tmp.file("pin_path.s2p");
    const std::string pout_s2p_path = tmp.file("pout_path.s2p");
    REQUIRE(rflab::cal::save_touchstone_file(
        pin_s2p_path, bench.state().generate_pin_cal_s2p(100e6, 20e9, 101)).ok());
    REQUIRE(rflab::cal::save_touchstone_file(
        pout_s2p_path, bench.state().generate_pout_cal_s2p(100e6, 20e9, 101)).ok());
    REQUIRE(session.load_pin_cal_s2p(pin_s2p_path).ok());
    REQUIRE(session.load_pout_cal_s2p(pout_s2p_path).ok());

    const auto pre_vna_scan = session.scan();
    for (const auto& m : pre_vna_scan.measurements) {
        if (m.kind == MeasurementKind::CwPowerSweep ||
            m.kind == MeasurementKind::P1dBAndPae ||
            m.kind == MeasurementKind::SpectrumHarmonics ||
            m.kind == MeasurementKind::AcprChannelPower) {
            REQUIRE(m.status == ReadinessStatus::Available);
        } else if (m.kind == MeasurementKind::VnaSParameters) {
            REQUIRE(m.status == ReadinessStatus::NeedsCalibration);
        }
    }

    // 4. CW Power Sweep + P1dB + PAE over TCP SCPI
    SweepPlan cw_plan{};
    cw_plan.name = "CW PA Characterization 2.4 GHz";
    cw_plan.safety.max_source_dbm = 23.0;
    cw_plan.safety.max_drain_current_a = 2.0;
    cw_plan.safety.max_gate_current_a = 0.05;
    cw_plan.safety.max_drain_voltage_v = 32.0;

    SweepStep bias_step{};
    bias_step.kind = StepKind::SetBias;
    bias_step.name = "GaN Bias Up";
    bias_step.bias_channels = make_pa_bias_channels();

    SweepStep cw_step{};
    cw_step.kind = StepKind::CwPowerSweep;
    cw_step.name = "CW Pin Sweep 2.4GHz";
    cw_step.start_freq_hz = 2.4e9;
    cw_step.stop_freq_hz = 2.4e9;
    cw_step.freq_points = 1;
    cw_step.start_pin_dbm = -10.0;
    cw_step.stop_pin_dbm = 18.0;
    cw_step.power_points = 15;
    cw_step.enable_power_leveling = true;
    cw_step.level_tol_db = 0.02;

    cw_plan.steps = {bias_step, cw_step};

    auto cw_out_res = session.run_plan(cw_plan);
    REQUIRE(cw_out_res.ok());
    const auto& cw_out = cw_out_res.value();
    REQUIRE(!cw_out.aborted);
    REQUIRE(cw_out.power_results.size() == 1U);

    const auto& cw_psr = cw_out.power_results.front();
    REQUIRE(cw_psr.points.size() == 15U);
    for (const auto& pt : cw_psr.points) {
        REQUIRE(!pt.pulsed);
        REQUIRE(std::abs(pt.pin_dut_dbm - pt.target_pin_dbm) < 0.1);
        REQUIRE(pt.vds_v == Catch::Approx(28.0).margin(0.1));
        REQUIRE(pt.ids_a > 0.05);
    }
    REQUIRE(cw_psr.small_signal_gain_db == Catch::Approx(18.0).margin(0.15));
    // Analytical Rapp P1dB for G=18 dB, Psat=32 dBm, p=2 is ~12.835 dBm in / ~29.835 dBm out
    REQUIRE(cw_psr.p1db_in_dbm == Catch::Approx(12.835).margin(0.4));
    REQUIRE(cw_psr.p1db_out_dbm == Catch::Approx(29.835).margin(0.4));
    REQUIRE(cw_psr.psat_dbm > 31.0);
    REQUIRE(cw_psr.max_pae_pct > 5.0);
    REQUIRE(cw_psr.max_pae_pct < 90.0);

    // 5. Pulsed PA Power Sweep with valid Chronograph plan
    PulseTimingPlan pulse_plan{};
    pulse_plan.enabled = true;
    pulse_plan.period_s = 100.0e-6;
    pulse_plan.drain_delay_s = 0.0;
    pulse_plan.drain_width_s = 25.0e-6;
    pulse_plan.rf_delay_s = 5.0e-6;
    pulse_plan.rf_width_s = 15.0e-6; // 15% duty cycle
    pulse_plan.sensor_gate_delay_s = 8.0e-6;
    pulse_plan.sensor_gate_width_s = 8.0e-6;
    pulse_plan.use_external_trigger = true;
    pulse_plan.pulsed_drain = false; // CW drain bias + externally triggered pulsed RF + gated sensors

    const auto timing_val = session.validate_chronograph(pulse_plan);
    REQUIRE(timing_val.valid);
    REQUIRE(timing_val.duty_cycle_pct == Catch::Approx(15.0).margin(1e-6));

    SweepPlan pulsed_plan{};
    pulsed_plan.name = "Pulsed PA Sweep 2.4 GHz";
    pulsed_plan.safety = cw_plan.safety;

    SweepStep pulsed_step{};
    pulsed_step.kind = StepKind::PulsedPowerSweep;
    pulsed_step.name = "Pulsed 15pct Sweep";
    pulsed_step.start_freq_hz = 2.4e9;
    pulsed_step.stop_freq_hz = 2.4e9;
    pulsed_step.freq_points = 1;
    pulsed_step.start_pin_dbm = -10.0;
    pulsed_step.stop_pin_dbm = 16.0;
    pulsed_step.power_points = 8;
    pulsed_step.enable_power_leveling = true;
    pulsed_step.level_tol_db = 0.02;
    pulsed_step.pulse_plan = pulse_plan;

    pulsed_plan.steps = {bias_step, pulsed_step};

    auto pulsed_out_res = session.run_plan(pulsed_plan);
    REQUIRE(pulsed_out_res.ok());
    const auto& pulsed_out = pulsed_out_res.value();
    REQUIRE(!pulsed_out.aborted);
    REQUIRE(pulsed_out.power_results.size() == 1U);

    const auto& pulsed_psr = pulsed_out.power_results.front();
    REQUIRE(pulsed_psr.points.size() == 8U);
    for (const auto& pt : pulsed_psr.points) {
        REQUIRE(pt.pulsed);
        REQUIRE(pt.duty_cycle == Catch::Approx(0.15).margin(1e-6));
        REQUIRE(std::abs(pt.pin_dut_dbm - pt.target_pin_dbm) < 0.1);
    }
    REQUIRE(pulsed_psr.small_signal_gain_db == Catch::Approx(18.0).margin(0.15));
    REQUIRE(pulsed_psr.max_pae_pct > 0.5);
    REQUIRE(pulsed_psr.max_pae_pct < 90.0);

    // 6. Full 2-Port VNA SOLT Calibration via SwitchMatrix
    auto vna = std::dynamic_pointer_cast<rflab::drivers::IVna>(session.get_instrument(Role::Vna));
    auto sw = std::dynamic_pointer_cast<rflab::drivers::ISwitchMatrix>(
        session.get_instrument(Role::SwitchMatrix));
    REQUIRE(vna != nullptr);
    REQUIRE(sw != nullptr);

    constexpr double kVnaStartHz = 1.0e9;
    constexpr double kVnaStopHz = 4.0e9;
    constexpr int32_t kVnaPoints = 11;

    // Raw uncalibrated VNA measurement of DUT must exhibit > 1 dB systematic error
    REQUIRE(sw->set_route(1, 1).ok()); // Bank 1, Port 1 = DUT
    SweepPlan vna_plan{};
    vna_plan.name = "VNA 2-Port S-Param Sweep";
    vna_plan.safety = cw_plan.safety;
    SweepStep vna_step{};
    vna_step.kind = StepKind::VnaSweep;
    vna_step.name = "DUT S-Parameters";
    vna_step.start_freq_hz = kVnaStartHz;
    vna_step.stop_freq_hz = kVnaStopHz;
    vna_step.trace_points = kVnaPoints;
    vna_step.if_bw_hz = 10.0e3;
    vna_step.vna_power_dbm = -10.0;
    vna_plan.steps = {vna_step};

    auto raw_vna_res = session.run_plan(vna_plan);
    REQUIRE(raw_vna_res.ok());
    REQUIRE(raw_vna_res.value().vna_results.size() == 1U);
    const auto& raw_vsr = raw_vna_res.value().vna_results.front();
    REQUIRE(!raw_vsr.calibrated);
    double max_raw_s21_err_db = 0.0;
    for (const auto& pt : raw_vsr.points) {
        const auto truth = bench.state().compute_true_dut_s2(pt.freq_hz);
        max_raw_s21_err_db = std::max(
            max_raw_s21_err_db,
            std::abs(rflab::complex_to_db(pt.s21) - rflab::complex_to_db(truth.s21)));
    }
    REQUIRE(max_raw_s21_err_db > 1.0);

    // Route Bank 1 through all 5 SOLT standards: 3=OPEN, 4=SHORT, 5=LOAD, 2=THRU, 6=ISOL, then 1=DUT
    REQUIRE(vna->configure_sweep(kVnaStartHz, kVnaStopHz, kVnaPoints, 10.0e3, -10.0).ok());

    auto measure_std = [&](int32_t port) {
        REQUIRE(sw->set_route(1, port).ok());
        auto m = vna->measure_s_parameters();
        REQUIRE(m.ok());
        REQUIRE(m.value().size() == static_cast<std::size_t>(kVnaPoints));
        return m.value();
    };

    const auto m_open = measure_std(3);
    const auto m_short = measure_std(4);
    const auto m_load = measure_std(5);
    const auto m_thru = measure_std(2);
    const auto m_isol = measure_std(6);
    REQUIRE(sw->set_route(1, 1).ok()); // Back to DUT

    std::vector<rflab::cal::SoltMeasurements> solt_meas;
    solt_meas.reserve(static_cast<std::size_t>(kVnaPoints));
    for (std::size_t i = 0; i < static_cast<std::size_t>(kVnaPoints); ++i) {
        rflab::cal::SoltMeasurements sm{};
        sm.freq_hz = m_thru[i].freq_hz;
        sm.p1_open = m_open[i].s11;
        sm.p1_short = m_short[i].s11;
        sm.p1_load = m_load[i].s11;
        sm.p2_open = m_open[i].s22;
        sm.p2_short = m_short[i].s22;
        sm.p2_load = m_load[i].s22;
        sm.thru = rflab::cal::S2Matrix{m_thru[i].s11, m_thru[i].s21, m_thru[i].s12, m_thru[i].s22};
        sm.isol_s21 = m_isol[i].s21;
        sm.isol_s12 = m_isol[i].s12;
        solt_meas.push_back(sm);
    }

    auto solt_res = session.run_vna_solt_calibration(solt_meas);
    REQUIRE(solt_res.ok());
    REQUIRE(session.has_vna_solt_cal());

    // Calibrated VNA sweep recovers exact DUT S-matrix (< 0.01 dB mag, < 0.05 deg phase)
    auto cal_vna_res = session.run_plan(vna_plan);
    REQUIRE(cal_vna_res.ok());
    REQUIRE(cal_vna_res.value().vna_results.size() == 1U);
    const auto& cal_vsr = cal_vna_res.value().vna_results.front();
    REQUIRE(cal_vsr.calibrated);
    REQUIRE(cal_vsr.points.size() == static_cast<std::size_t>(kVnaPoints));

    for (const auto& pt : cal_vsr.points) {
        const auto truth = bench.state().compute_true_dut_s2(pt.freq_hz);
        INFO("VNA calibrated point freq_hz=" << pt.freq_hz);

        REQUIRE(std::abs(rflab::complex_to_db(pt.s11) - rflab::complex_to_db(truth.s11)) < 0.01);
        REQUIRE(std::abs(rflab::complex_to_db(pt.s21) - rflab::complex_to_db(truth.s21)) < 0.01);
        REQUIRE(std::abs(rflab::complex_to_db(pt.s12) - rflab::complex_to_db(truth.s12)) < 0.01);
        REQUIRE(std::abs(rflab::complex_to_db(pt.s22) - rflab::complex_to_db(truth.s22)) < 0.01);

        REQUIRE(phase_error_deg(pt.s11, truth.s11) < 0.05);
        REQUIRE(phase_error_deg(pt.s21, truth.s21) < 0.05);
        REQUIRE(phase_error_deg(pt.s12, truth.s12) < 0.05);
        REQUIRE(phase_error_deg(pt.s22, truth.s22) < 0.05);
    }

    // 7. Spectrum Harmonics & ACPR Capture at 2.4 GHz under drive
    SweepPlan sa_plan{};
    sa_plan.name = "Spectrum Harmonics & ACPR";
    sa_plan.safety = cw_plan.safety;

    SweepStep sa_step{};
    sa_step.kind = StepKind::SpectrumCapture;
    sa_step.name = "Harmonics 1-8 GHz";
    sa_step.start_freq_hz = 1.0e9;
    sa_step.stop_freq_hz = 8.0e9;
    sa_step.trace_points = 7001; // 1 MHz bin grid hitting 2.4, 4.8, 7.2 GHz + +-5 MHz ACPR cleanly
    sa_step.rbw_hz = 500.0e3;
    sa_step.fundamental_hz = 2.4e9;
    sa_step.start_pin_dbm = 12.0; // Drive near compression for realistic HD2/HD3 & ACPR
    sa_step.main_bw_hz = 4.0e6;
    sa_step.adj_offset_hz = 5.0e6;
    sa_step.adj_bw_hz = 4.0e6;

    sa_plan.steps = {bias_step, sa_step};

    auto sa_out_res = session.run_plan(sa_plan);
    REQUIRE(sa_out_res.ok());
    REQUIRE(!sa_out_res.value().aborted);
    REQUIRE(sa_out_res.value().spectrum_results.size() == 1U);

    const auto& sr = sa_out_res.value().spectrum_results.front();
    REQUIRE(sr.freqs_hz.size() == 7001U);
    REQUIRE(sr.harmonics.size() >= 3U);

    REQUIRE(sr.harmonics[0].order == 1);
    REQUIRE(sr.harmonics[0].freq_hz == Catch::Approx(2.4e9).margin(2.0e6));
    REQUIRE(sr.harmonics[0].power_dbm > 20.0);
    REQUIRE(sr.harmonics[0].dbc == Catch::Approx(0.0).margin(1e-6));

    REQUIRE(sr.harmonics[1].order == 2);
    REQUIRE(sr.harmonics[1].freq_hz == Catch::Approx(4.8e9).margin(2.0e6));
    REQUIRE(sr.harmonics[1].dbc < -10.0);
    REQUIRE(sr.harmonics[1].power_dbm > -60.0);

    REQUIRE(sr.harmonics[2].order == 3);
    REQUIRE(sr.harmonics[2].freq_hz == Catch::Approx(7.2e9).margin(2.0e6));
    REQUIRE(sr.harmonics[2].dbc < -10.0);
    REQUIRE(sr.harmonics[2].power_dbm > -60.0);

    REQUIRE(sr.acpr_lower_dbc < -15.0);
    REQUIRE(sr.acpr_upper_dbc < -15.0);

    // 8. Export full measurement bundle (CSV, .s2p, JSON, Markdown)
    SweepExecutionOutput combined{};
    combined.plan_name = "Full E2E Virtual Bench Suite";
    combined.power_results = {cw_psr, pulsed_psr};
    combined.vna_results = {cal_vsr};
    combined.spectrum_results = {sr};

    const std::string export_dir = tmp.file("export_bundle");
    auto bundle_res = DataRecorder::export_bundle(export_dir, combined);
    REQUIRE(bundle_res.ok());
    const auto& files = bundle_res.value();
    REQUIRE(files.size() >= 5U);

    bool saw_json = false;
    bool saw_md = false;
    bool saw_s2p = false;
    int csv_count = 0;

    for (const auto& fpath : files) {
        const std::filesystem::path p(fpath);
        REQUIRE(std::filesystem::exists(p));
        REQUIRE(std::filesystem::file_size(p) > 0U);
        const std::string ext = p.extension().string();
        if (ext == ".json") {
            saw_json = true;
            std::ifstream ifs(p);
            const auto parsed = nlohmann::json::parse(ifs);
            REQUIRE(parsed["plan_name"] == "Full E2E Virtual Bench Suite");
        } else if (ext == ".md") {
            saw_md = true;
        } else if (ext == ".s2p") {
            saw_s2p = true;
            auto ts = rflab::cal::load_touchstone_file(fpath);
            REQUIRE(ts.ok());
            REQUIRE(ts.value().freqs_hz.size() == static_cast<std::size_t>(kVnaPoints));
        } else if (ext == ".csv") {
            ++csv_count;
        }
    }

    REQUIRE(saw_json);
    REQUIRE(saw_md);
    REQUIRE(saw_s2p);
    REQUIRE(csv_count >= 3); // 2 power sweeps + 1 spectrum trace

    bench.stop();
}
