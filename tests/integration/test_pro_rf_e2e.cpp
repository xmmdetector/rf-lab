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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using rflab::BiasChannelConfig;
using rflab::ReadinessStatus;
using rflab::Role;
using rflab::SpecOutcome;
using rflab::engine::DataRecorder;
using rflab::engine::LabSession;
using rflab::engine::StepKind;
using rflab::engine::SweepPlan;
using rflab::engine::SweepStep;

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& tag) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("rflab_pro_e2e_" + tag + "_" + std::to_string(rflab::current_timestamp_ms()) +
                "_" + std::to_string(id));
        std::filesystem::create_directories(dir_);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    [[nodiscard]] std::string file(const std::string& name) const {
        return (dir_ / name).string();
    }

private:
    std::filesystem::path dir_;
};

std::vector<BiasChannelConfig> make_pa_bias_channels() {
    BiasChannelConfig gate{};
    gate.channel = 1;
    gate.label = "Gate";
    gate.is_gate = true;
    gate.pinch_off_v = -4.0;
    gate.target_voltage_v = -2.2;
    gate.current_limit_a = 0.05;
    gate.ramp_step_v = 1.0;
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

bool has_file_matching(const std::vector<std::string>& files,
                       const std::string& prefix,
                       const std::string& ext) {
    return std::any_of(files.begin(), files.end(), [&](const std::string& f) {
        const std::filesystem::path p(f);
        const std::string name = p.filename().string();
        return name.rfind(prefix, 0) == 0 && p.extension().string() == ext &&
               std::filesystem::exists(p) && std::filesystem::file_size(p) > 0U;
    });
}

} // namespace

TEST_CASE("Full 14-instrument Pro RF VirtualBench end-to-end characterization and bundle export",
          "[integration][pro_rf]") {
    ScopedTempDir tmp("pro14");

    rflab::sim::VirtualBenchConfig vcfg{};
    vcfg.base_port = 0; // Collision-free ephemeral WinSock2 ports
    vcfg.physics.noise_sigma_db = 0.0;

    rflab::sim::VirtualBenchServer bench(vcfg);
    auto ep_res = bench.start();
    REQUIRE(ep_res.ok());
    REQUIRE(bench.is_running());
    const auto& ep = ep_res.value();

    const std::array<std::pair<Role, std::string>, 14> role_addrs = {{
        {Role::Source,           ep.source_addr},
        {Role::PinSensor,        ep.pin_addr},
        {Role::PoutSensor,       ep.pout_addr},
        {Role::BiasSupply,       ep.bias_addr},
        {Role::PulseTiming,      ep.timing_addr},
        {Role::Vna,              ep.vna_addr},
        {Role::SpectrumAnalyzer, ep.spectrum_addr},
        {Role::SwitchMatrix,     ep.switch_addr},
        {Role::NoiseSource,      ep.noise_source_addr},
        {Role::Oscilloscope,     ep.scope_addr},
        {Role::Awg,              ep.awg_addr},
        {Role::LoadPullTuner,    ep.tuner_addr},
        {Role::WaferProber,      ep.prober_addr},
        {Role::AuxSource,        ep.aux_source_addr}
    }};

    std::vector<std::string> all_14_endpoints;
    all_14_endpoints.reserve(role_addrs.size());
    for (const auto& [role, addr] : role_addrs) {
        (void)role;
        REQUIRE(!addr.empty());
        all_14_endpoints.push_back(addr);
    }

    LabSession session;
    auto prof_res = session.load_profiles_dir(RFLAB_PROFILES_DIR);
    REQUIRE(prof_res.ok());
    REQUIRE(prof_res.value() >= 200U);

    // 1. Discover all 14 virtual TCP SCPI endpoints
    const auto discovered = session.discover_resources(all_14_endpoints, 600);
    for (const auto& addr : all_14_endpoints) {
        const auto it = std::find_if(discovered.begin(), discovered.end(), [&](const auto& r) {
            return r.address == addr;
        });
        INFO("Checking discovered endpoint: " << addr);
        REQUIRE(it != discovered.end());
        REQUIRE(it->reachable);
        REQUIRE(!it->idn.empty());
    }

    // 2. Assign all 14 mixed-brand roles via automatic *IDN? profile matching
    for (const auto& [role, addr] : role_addrs) {
        INFO("Auto-matching role=" << rflab::role_to_string(role) << " addr=" << addr);
        const auto assign_res = session.assign_role(role, addr, "", 1500);
        REQUIRE(assign_res.ok());
        REQUIRE(assign_res.value().connected);
        REQUIRE(!assign_res.value().profile_id.empty());
    }

    // 3. Generate and load Pin/Pout .s2p scalar path calibration
    const std::string pin_s2p = tmp.file("pin_path.s2p");
    const std::string pout_s2p = tmp.file("pout_path.s2p");
    REQUIRE(rflab::cal::save_touchstone_file(
        pin_s2p, bench.state().generate_pin_cal_s2p(100e6, 20e9, 101)).ok());
    REQUIRE(rflab::cal::save_touchstone_file(
        pout_s2p, bench.state().generate_pout_cal_s2p(100e6, 20e9, 101)).ok());
    REQUIRE(session.load_pin_cal_s2p(pin_s2p).ok());
    REQUIRE(session.load_pout_cal_s2p(pout_s2p).ok());

    // 4. SwitchMatrix-automated 2-port 12-term VNA SOLT calibration across 1..6 GHz
    auto vna = std::dynamic_pointer_cast<rflab::drivers::IVna>(session.get_instrument(Role::Vna));
    auto sw = std::dynamic_pointer_cast<rflab::drivers::ISwitchMatrix>(
        session.get_instrument(Role::SwitchMatrix));
    REQUIRE(vna != nullptr);
    REQUIRE(sw != nullptr);

    constexpr double kVnaStartHz = 1.0e9;
    constexpr double kVnaStopHz = 6.0e9;
    constexpr int32_t kVnaPts = 21;
    REQUIRE(vna->configure_sweep(kVnaStartHz, kVnaStopHz, kVnaPts, 10.0e3, -10.0).ok());

    auto capture_std = [&](int32_t port) {
        REQUIRE(sw->set_route(1, port).ok());
        auto m = vna->measure_s_parameters();
        REQUIRE(m.ok());
        REQUIRE(m.value().size() == static_cast<std::size_t>(kVnaPts));
        return m.value();
    };

    const auto m_open = capture_std(3);
    const auto m_short = capture_std(4);
    const auto m_load = capture_std(5);
    const auto m_thru = capture_std(2);
    const auto m_isol = capture_std(6);
    REQUIRE(sw->set_route(1, 1).ok());

    std::vector<rflab::cal::SoltMeasurements> solt_meas;
    solt_meas.reserve(static_cast<std::size_t>(kVnaPts));
    for (std::size_t i = 0U; i < static_cast<std::size_t>(kVnaPts); ++i) {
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

    REQUIRE(session.run_vna_solt_calibration(solt_meas).ok());
    REQUIRE(session.has_vna_solt_cal());

    // 5. Capability scan must report ALL 14/14 workflows Available
    const auto scan_report = session.scan();
    REQUIRE(scan_report.measurements.size() == 14U);
    for (const auto& entry : scan_report.measurements) {
        INFO("Workflow readiness check: " << entry.name);
        REQUIRE(entry.status == ReadinessStatus::Available);
    }

    // 6. Execute compact full Pro RF characterization SweepPlan
    SweepPlan plan{};
    plan.name = "Pro RF 14-Instrument E2E";
    plan.dut_serial = "GAN-W04-PRO-E2E";
    plan.safety.max_source_dbm = 20.0;
    plan.safety.max_drain_current_a = 2.0;
    plan.safety.max_gate_current_a = 0.05;
    plan.safety.max_drain_voltage_v = 32.0;

    SweepStep bias_step{};
    bias_step.kind = StepKind::SetBias;
    bias_step.name = "GaN Bias Up";
    bias_step.bias_channels = make_pa_bias_channels();

    SweepStep nf_step{};
    nf_step.kind = StepKind::NoiseFigureSweep;
    nf_step.name = "NF Y-Factor";
    nf_step.start_freq_hz = 1.0e9;
    nf_step.stop_freq_hz = 4.0e9;
    nf_step.freq_points = 5;

    SweepStep imd3_step{};
    imd3_step.kind = StepKind::TwoToneImd3Sweep;
    imd3_step.name = "Two-Tone IMD3";
    imd3_step.start_freq_hz = 2.4e9;
    imd3_step.stop_freq_hz = 2.4e9;
    imd3_step.freq_points = 1;
    imd3_step.start_pin_dbm = -5.0;
    imd3_step.stop_pin_dbm = 5.0;
    imd3_step.power_points = 3;
    imd3_step.tone_spacing_hz = 1.0e6;

    SweepStep pn_step{};
    pn_step.kind = StepKind::PhaseNoiseSweep;
    pn_step.name = "Phase Noise";
    pn_step.fundamental_hz = 2.4e9;
    pn_step.pn_start_offset_hz = 1.0e3;
    pn_step.pn_stop_offset_hz = 10.0e6;

    SweepStep vna4p_step{};
    vna4p_step.kind = StepKind::Vna4PortTdrSweep;
    vna4p_step.name = "4P Mixed-Mode TDR";
    vna4p_step.start_freq_hz = kVnaStartHz;
    vna4p_step.stop_freq_hz = kVnaStopHz;
    vna4p_step.trace_points = kVnaPts;
    vna4p_step.if_bw_hz = 10.0e3;
    vna4p_step.vna_power_dbm = -10.0;
    vna4p_step.velocity_factor = 0.695;

    SweepStep iq_step{};
    iq_step.kind = StepKind::IqEvmDpdCapture;
    iq_step.name = "64-QAM EVM & DPD";
    iq_step.fundamental_hz = 2.4e9;
    iq_step.qam_order = 64;
    iq_step.iq_sample_rate_hz = 100.0e6;
    iq_step.iq_num_symbols = 256;
    iq_step.enable_dpd = true;

    SweepStep lp_step{};
    lp_step.kind = StepKind::LoadPullSweep;
    lp_step.name = "Load-Pull Contours";
    lp_step.start_freq_hz = 2.4e9;
    lp_step.fundamental_hz = 2.4e9;
    lp_step.start_pin_dbm = 12.0;
    lp_step.load_pull_max_gamma = 0.72;
    lp_step.load_pull_rings = 3;
    lp_step.load_pull_angles = 10;

    SweepStep wafer_step{};
    wafer_step.kind = StepKind::WaferMapSweep;
    wafer_step.name = "Wafer Die Map";
    wafer_step.wafer_id = "GAN-W04";
    wafer_step.wafer_radius_dies = 2;

    plan.steps = {
        bias_step, nf_step, imd3_step, pn_step,
        vna4p_step, iq_step, lp_step, wafer_step
    };

    const auto out_res = session.run_plan(plan);
    REQUIRE(out_res.ok());
    const auto& out = out_res.value();
    REQUIRE(!out.aborted);

    // 7. Verify all Pro RF measurement results
    REQUIRE(out.noise_figure_results.size() == 1U);
    REQUIRE(out.noise_figure_results.front().points.size() == 5U);
    REQUIRE(out.noise_figure_results.front().avg_nf_db >= 1.7);
    REQUIRE(out.noise_figure_results.front().avg_nf_db <= 2.7);

    REQUIRE(out.imd3_results.size() == 1U);
    REQUIRE(out.imd3_results.front().points.size() == 3U);
    REQUIRE(out.imd3_results.front().avg_oip3_dbm >= 39.0);
    REQUIRE(out.imd3_results.front().avg_oip3_dbm <= 44.0);

    REQUIRE(out.phase_noise_results.size() == 1U);
    REQUIRE(!out.phase_noise_results.front().points.empty());
    REQUIRE(out.phase_noise_results.front().rms_jitter_fs >= 20.0);
    REQUIRE(out.phase_noise_results.front().rms_jitter_fs <= 250.0);

    REQUIRE(out.vna4port_results.size() == 1U);
    const auto& v4 = out.vna4port_results.front();
    REQUIRE(v4.points.size() == static_cast<std::size_t>(kVnaPts));
    REQUIRE(!v4.tdr_trace.empty());
    REQUIRE(v4.min_sdd21_db > 14.0);
    REQUIRE(v4.max_scd21_db < -30.0);
    REQUIRE(v4.peak_tdr_ohm > 53.0);

    REQUIRE(out.iq_evm_results.size() == 1U);
    const auto& iq = out.iq_evm_results.front();
    REQUIRE(iq.evm_dpd_pct < iq.evm_no_dpd_pct);
    REQUIRE(iq.evm_dpd_pct < 2.0);

    REQUIRE(out.load_pull_results.size() == 1U);
    const auto& lp = out.load_pull_results.front();
    REQUIRE(!lp.points.empty());
    REQUIRE(lp.max_pae_pct > 45.0);
    REQUIRE(!lp.pae_contours.empty());

    REQUIRE(out.wafer_map_results.size() == 1U);
    const auto& wm = out.wafer_map_results.front();
    REQUIRE(!wm.dies.empty());
    REQUIRE(wm.yield_pct > 40.0);
    REQUIRE(wm.pass_count > 0);

    // 8. Verify TofuPilot pass/fail evaluations
    REQUIRE(!out.evaluations.empty());
    for (const auto& ev : out.evaluations) {
        INFO("TofuPilot eval metric=" << ev.metric_name);
        REQUIRE(std::isfinite(ev.normalized_pos));
        REQUIRE(ev.outcome != SpecOutcome::NotEvaluated);
    }

    // 9. Verify DataRecorder exports .s4p and all Pro RF CSVs + JSON + Markdown
    const std::string export_dir = tmp.file("pro_bundle");
    const auto bundle_res = DataRecorder::export_bundle(export_dir, out);
    REQUIRE(bundle_res.ok());
    const auto& files = bundle_res.value();

    REQUIRE(has_file_matching(files, "execution_output", ".json"));
    REQUIRE(has_file_matching(files, "summary_report", ".md"));
    REQUIRE(has_file_matching(files, "noise_figure_", ".csv"));
    REQUIRE(has_file_matching(files, "imd3_", ".csv"));
    REQUIRE(has_file_matching(files, "phase_noise_", ".csv"));
    REQUIRE(has_file_matching(files, "vna4port_", ".s4p"));
    REQUIRE(has_file_matching(files, "tdr_", ".csv"));
    REQUIRE(has_file_matching(files, "iq_evm_", ".csv"));
    REQUIRE(has_file_matching(files, "load_pull_", ".csv"));
    REQUIRE(has_file_matching(files, "wafer_map_", ".csv"));

    bench.stop();
}
