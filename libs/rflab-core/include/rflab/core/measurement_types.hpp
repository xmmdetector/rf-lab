#pragma once

#include <rflab/core/types.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace rflab {

enum class MeasurementKind : int32_t {
    CwPowerSweep = 0,
    PulsedPowerSweep = 1,
    P1dBAndPae = 2,
    VnaSParameters = 3,
    SpectrumHarmonics = 4,
    AcprChannelPower = 5,
    MultiPortSwitchSweep = 6,
    NoiseFigureYFactor = 7,
    TwoToneImd3 = 8,
    PhaseNoise = 9,
    Vna4PortMixedModeTdr = 10,
    IqModulationEvmDpd = 11,
    LoadPullContours = 12,
    WaferMapSweep = 13
};

[[nodiscard]] constexpr std::string_view measurement_kind_to_string(MeasurementKind kind) noexcept {
    switch (kind) {
        case MeasurementKind::CwPowerSweep:         return "CwPowerSweep";
        case MeasurementKind::PulsedPowerSweep:     return "PulsedPowerSweep";
        case MeasurementKind::P1dBAndPae:           return "P1dBAndPae";
        case MeasurementKind::VnaSParameters:       return "VnaSParameters";
        case MeasurementKind::SpectrumHarmonics:    return "SpectrumHarmonics";
        case MeasurementKind::AcprChannelPower:     return "AcprChannelPower";
        case MeasurementKind::MultiPortSwitchSweep: return "MultiPortSwitchSweep";
        case MeasurementKind::NoiseFigureYFactor:   return "NoiseFigureYFactor";
        case MeasurementKind::TwoToneImd3:          return "TwoToneImd3";
        case MeasurementKind::PhaseNoise:           return "PhaseNoise";
        case MeasurementKind::Vna4PortMixedModeTdr: return "Vna4PortMixedModeTdr";
        case MeasurementKind::IqModulationEvmDpd:   return "IqModulationEvmDpd";
        case MeasurementKind::LoadPullContours:     return "LoadPullContours";
        case MeasurementKind::WaferMapSweep:        return "WaferMapSweep";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::optional<MeasurementKind> measurement_kind_from_string(std::string_view s) noexcept {
    using detail::iequals_ascii;
    if (iequals_ascii(s, "CwPowerSweep") || iequals_ascii(s, "cw_power_sweep") || iequals_ascii(s, "cw")) {
        return MeasurementKind::CwPowerSweep;
    }
    if (iequals_ascii(s, "PulsedPowerSweep") || iequals_ascii(s, "pulsed_power_sweep") || iequals_ascii(s, "pulsed")) {
        return MeasurementKind::PulsedPowerSweep;
    }
    if (iequals_ascii(s, "P1dBAndPae") || iequals_ascii(s, "p1db_and_pae") || iequals_ascii(s, "p1db") || iequals_ascii(s, "pae")) {
        return MeasurementKind::P1dBAndPae;
    }
    if (iequals_ascii(s, "VnaSParameters") || iequals_ascii(s, "vna_s_parameters") || iequals_ascii(s, "vna") || iequals_ascii(s, "sparam")) {
        return MeasurementKind::VnaSParameters;
    }
    if (iequals_ascii(s, "SpectrumHarmonics") || iequals_ascii(s, "spectrum_harmonics") || iequals_ascii(s, "harmonics")) {
        return MeasurementKind::SpectrumHarmonics;
    }
    if (iequals_ascii(s, "AcprChannelPower") || iequals_ascii(s, "acpr_channel_power") || iequals_ascii(s, "acpr")) {
        return MeasurementKind::AcprChannelPower;
    }
    if (iequals_ascii(s, "MultiPortSwitchSweep") || iequals_ascii(s, "multi_port_switch_sweep") || iequals_ascii(s, "switch_sweep")) {
        return MeasurementKind::MultiPortSwitchSweep;
    }
    if (iequals_ascii(s, "NoiseFigureYFactor") || iequals_ascii(s, "noise_figure_y_factor") ||
        iequals_ascii(s, "noise_figure") || iequals_ascii(s, "nf") || iequals_ascii(s, "yfactor")) {
        return MeasurementKind::NoiseFigureYFactor;
    }
    if (iequals_ascii(s, "TwoToneImd3") || iequals_ascii(s, "two_tone_imd3") ||
        iequals_ascii(s, "imd3") || iequals_ascii(s, "oip3") || iequals_ascii(s, "ip3")) {
        return MeasurementKind::TwoToneImd3;
    }
    if (iequals_ascii(s, "PhaseNoise") || iequals_ascii(s, "phase_noise") ||
        iequals_ascii(s, "pn") || iequals_ascii(s, "jitter")) {
        return MeasurementKind::PhaseNoise;
    }
    if (iequals_ascii(s, "Vna4PortMixedModeTdr") || iequals_ascii(s, "vna_4port_mixed_mode_tdr") ||
        iequals_ascii(s, "vna4port") || iequals_ascii(s, "mixed_mode") || iequals_ascii(s, "tdr")) {
        return MeasurementKind::Vna4PortMixedModeTdr;
    }
    if (iequals_ascii(s, "IqModulationEvmDpd") || iequals_ascii(s, "iq_modulation_evm_dpd") ||
        iequals_ascii(s, "iq_evm_dpd") || iequals_ascii(s, "evm") || iequals_ascii(s, "dpd")) {
        return MeasurementKind::IqModulationEvmDpd;
    }
    if (iequals_ascii(s, "LoadPullContours") || iequals_ascii(s, "load_pull_contours") ||
        iequals_ascii(s, "load_pull") || iequals_ascii(s, "loadpull")) {
        return MeasurementKind::LoadPullContours;
    }
    if (iequals_ascii(s, "WaferMapSweep") || iequals_ascii(s, "wafer_map_sweep") ||
        iequals_ascii(s, "wafer_map") || iequals_ascii(s, "wafermap") || iequals_ascii(s, "wafer")) {
        return MeasurementKind::WaferMapSweep;
    }
    return std::nullopt;
}

enum class SpecOutcome : int32_t {
    Pass = 0,
    Marginal = 1,
    Fail = 2,
    NotEvaluated = 3
};

[[nodiscard]] constexpr std::string_view spec_outcome_to_string(SpecOutcome outcome) noexcept {
    switch (outcome) {
        case SpecOutcome::Pass:         return "Pass";
        case SpecOutcome::Marginal:     return "Marginal";
        case SpecOutcome::Fail:         return "Fail";
        case SpecOutcome::NotEvaluated: return "NotEvaluated";
    }
    return "NotEvaluated";
}

[[nodiscard]] constexpr std::optional<SpecOutcome> spec_outcome_from_string(std::string_view s) noexcept {
    using detail::iequals_ascii;
    if (iequals_ascii(s, "Pass")) {
        return SpecOutcome::Pass;
    }
    if (iequals_ascii(s, "Marginal")) {
        return SpecOutcome::Marginal;
    }
    if (iequals_ascii(s, "Fail")) {
        return SpecOutcome::Fail;
    }
    if (iequals_ascii(s, "NotEvaluated") || iequals_ascii(s, "not_evaluated")) {
        return SpecOutcome::NotEvaluated;
    }
    return std::nullopt;
}

struct RoleAssignment {
    Role role{Role::Source};
    std::string resource_address;
    std::string profile_id;
    bool connected{false};
    std::string idn;
    InstrumentCapabilities capabilities{};
};

struct ScanEntry {
    MeasurementKind kind{MeasurementKind::CwPowerSweep};
    std::string name;
    ReadinessStatus status{ReadinessStatus::Blocked};
    std::vector<std::string> reasons;
    std::vector<Role> required_roles;
    std::vector<Role> missing_roles;
};

struct ScanReport {
    int64_t timestamp_ms{0};
    std::vector<RoleAssignment> bench;
    std::vector<ScanEntry> measurements;
};

struct BiasChannelConfig {
    int32_t channel{1};
    std::string label;
    double target_voltage_v{0.0};
    double current_limit_a{0.1};
    double pinch_off_v{0.0};
    double ramp_step_v{0.5};
    double ramp_delay_s{0.005};
    bool is_gate{false};
};

struct BiasReading {
    int32_t channel{1};
    double voltage_v{0.0};
    double current_a{0.0};
    bool output_enabled{false};
    bool in_compliance{false};
};

struct PulseTimingPlan {
    bool enabled{false};
    double period_s{100e-6};
    double drain_delay_s{0.0};
    double drain_width_s{25e-6};
    double rf_delay_s{5e-6};
    double rf_width_s{15e-6};
    double sensor_gate_delay_s{8e-6};
    double sensor_gate_width_s{8e-6};
    double ref_clock_hz{10e6};
    bool use_external_trigger{true};
    bool pulsed_drain{true};
};

struct TimingViolation {
    std::string code;
    std::string severity;
    std::string message;
};

struct TimingValidationResult {
    bool valid{true};
    double duty_cycle_pct{0.0};
    double prf_hz{0.0};
    std::vector<TimingViolation> violations;
};

struct PowerSweepPoint {
    double freq_hz{0.0};
    double target_pin_dbm{0.0};
    double source_set_dbm{0.0};
    double pin_meas_dbm{0.0};
    double pout_meas_dbm{0.0};
    double pin_dut_dbm{0.0};
    double pout_dut_dbm{0.0};
    double gain_db{0.0};
    double vds_v{0.0};
    double ids_a{0.0};
    double vgs_v{0.0};
    double igs_a{0.0};
    double dc_power_w{0.0};
    double pae_pct{0.0};
    double drain_eff_pct{0.0};
    bool pulsed{false};
    double duty_cycle{1.0};
};

struct PowerSweepResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    std::vector<PowerSweepPoint> points;
    double small_signal_gain_db{0.0};
    double p1db_in_dbm{0.0};
    double p1db_out_dbm{0.0};
    double psat_dbm{0.0};
    double max_pae_pct{0.0};
    bool aborted{false};
    std::string abort_reason;
};

struct VnaPoint {
    double freq_hz{0.0};
    Complex s11{0.0, 0.0};
    Complex s21{0.0, 0.0};
    Complex s12{0.0, 0.0};
    Complex s22{0.0, 0.0};
};

struct VnaSweepResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    double z0_ohms{50.0};
    bool calibrated{false};
    std::vector<VnaPoint> points;
};

struct HarmonicPeak {
    int32_t order{1};
    double freq_hz{0.0};
    double power_dbm{0.0};
    double dbc{0.0};
};

struct SpectrumResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    double start_hz{0.0};
    double stop_hz{0.0};
    double rbw_hz{10e3};
    std::vector<double> freqs_hz;
    std::vector<double> power_dbm;
    std::vector<HarmonicPeak> harmonics;
    double channel_power_dbm{-150.0};
    double acpr_lower_dbc{0.0};
    double acpr_upper_dbc{0.0};
};

struct SwitchRoute {
    int32_t bank{1};
    int32_t port{1};
    std::string label;
};

struct SpecLimit {
    std::string metric_name;
    std::string unit;
    std::optional<double> min_val;
    std::optional<double> max_val;
};

struct MeasurementEvaluation {
    std::string phase_name;
    std::string metric_name;
    std::string unit;
    double measured_value{0.0};
    std::optional<double> min_limit;
    std::optional<double> max_limit;
    double normalized_pos{0.5};
    double duration_ms{0.0};
    SpecOutcome outcome{SpecOutcome::Pass};
    std::string plot_ref;
};

struct NoiseFigurePoint {
    double freq_hz{0.0};
    double enr_db{15.0};
    double y_factor_db{0.0};
    double nf_total_db{0.0};
    double rx_nf_db{0.0};
    double dut_gain_db{0.0};
    double nf_dut_db{0.0};
};

struct NoiseFigureResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    std::vector<NoiseFigurePoint> points;
    double avg_nf_db{0.0};
    double min_nf_db{0.0};
    double max_nf_db{0.0};
};

struct Imd3Point {
    double center_freq_hz{0.0};
    double tone_spacing_hz{1e6};
    double pin_per_tone_dbm{0.0};
    double p_fund_low_dbm{0.0};
    double p_fund_high_dbm{0.0};
    double p_im3_low_dbm{0.0};
    double p_im3_high_dbm{0.0};
    double imd3_dbc{0.0};
    double oip3_dbm{0.0};
    double iip3_dbm{0.0};
    double sfdr_db{0.0};
};

struct Imd3Result {
    std::string plan_name;
    int64_t timestamp_ms{0};
    std::vector<Imd3Point> points;
    double avg_oip3_dbm{0.0};
    double avg_iip3_dbm{0.0};
};

struct PhaseNoisePoint {
    double offset_hz{0.0};
    double dbc_per_hz{-100.0};
};

struct PhaseNoiseResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    double carrier_hz{2.4e9};
    double integrate_start_hz{1e3};
    double integrate_stop_hz{10e6};
    std::vector<PhaseNoisePoint> points;
    double rms_jitter_fs{0.0};
    double integrated_phase_deg{0.0};
    double spot_10khz_dbc{-100.0};
    double spot_1mhz_dbc{-130.0};
};

struct Vna4PortPoint {
    double freq_hz{0.0};
    std::array<Complex, 16> se{};
    Complex sdd11{}, sdd21{}, sdd12{}, sdd22{}, scd21{}, sdc21{}, scc21{};
};

struct TdrPoint {
    double time_ns{0.0};
    double distance_mm{0.0};
    double rho{0.0};
    double impedance_ohm{50.0};
};

struct Vna4PortResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    double z0_ohms{50.0};
    bool trl_calibrated{false};
    std::vector<Vna4PortPoint> points;
    std::vector<TdrPoint> tdr_trace;
    double min_sdd21_db{0.0};
    double max_scd21_db{-60.0};
    double peak_tdr_ohm{50.0};
};

struct IqEvmResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    int32_t qam_order{64};
    double sample_rate_hz{100e6};
    double evm_no_dpd_pct{0.0};
    double evm_dpd_pct{0.0};
    double mer_db{0.0};
    double eye_height_norm{0.0};
    double eye_width_ui{0.0};
    std::vector<Complex> rx_symbols_raw;
    std::vector<Complex> rx_symbols_dpd;
    std::vector<Complex> dpd_coeffs;
    std::vector<double> eye_time_ui;
    std::vector<double> eye_trace_v;
};

struct LoadPullPoint {
    Complex gamma_load{0.0, 0.0};
    Complex z_load_ohm{50.0, 0.0};
    double pout_dbm{0.0};
    double gain_db{0.0};
    double pae_pct{0.0};
};

struct LoadPullContour {
    double level_value{0.0};
    std::string metric;
    std::vector<Complex> gamma_ring;
};

struct LoadPullResult {
    std::string plan_name;
    int64_t timestamp_ms{0};
    double freq_hz{2.4e9};
    double pin_dbm{12.0};
    std::vector<LoadPullPoint> points;
    Complex opt_gamma_pae{0.0, 0.0};
    double max_pae_pct{0.0};
    Complex opt_gamma_pout{0.0, 0.0};
    double max_pout_dbm{0.0};
    std::vector<LoadPullContour> pae_contours;
    std::vector<LoadPullContour> pout_contours;
};

struct WaferDieResult {
    int32_t col{0};
    int32_t row{0};
    double gain_db{0.0};
    double p1db_dbm{0.0};
    double pae_pct{0.0};
    double nf_db{0.0};
    SpecOutcome outcome{SpecOutcome::Pass};
};

struct WaferMapResult {
    std::string plan_name;
    std::string wafer_id;
    int64_t timestamp_ms{0};
    int32_t wafer_radius_dies{6};
    std::vector<WaferDieResult> dies;
    int32_t pass_count{0};
    int32_t marginal_count{0};
    int32_t fail_count{0};
    double yield_pct{0.0};
};

} // namespace rflab
