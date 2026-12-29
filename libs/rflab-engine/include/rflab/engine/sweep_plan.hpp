#pragma once

#include <rflab/cal/scalar_cal.hpp>
#include <rflab/cal/vna_cal.hpp>
#include <rflab/core/event_bus.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/roles.hpp>
#include <rflab/engine/safety_interlock.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rflab::engine {

enum class StepKind : int32_t {
    SetBias = 0,
    Wait = 1,
    CwPowerSweep = 2,
    PulsedPowerSweep = 3,
    VnaSweep = 4,
    SpectrumCapture = 5,
    SwitchRoute = 6,
    NoiseFigureSweep = 7,
    TwoToneImd3Sweep = 8,
    PhaseNoiseSweep = 9,
    Vna4PortTdrSweep = 10,
    IqEvmDpdCapture = 11,
    LoadPullSweep = 12,
    WaferMapSweep = 13
};

[[nodiscard]] constexpr std::string_view step_kind_to_string(StepKind kind) noexcept {
    switch (kind) {
        case StepKind::SetBias:          return "SetBias";
        case StepKind::Wait:             return "Wait";
        case StepKind::CwPowerSweep:     return "CwPowerSweep";
        case StepKind::PulsedPowerSweep: return "PulsedPowerSweep";
        case StepKind::VnaSweep:         return "VnaSweep";
        case StepKind::SpectrumCapture:  return "SpectrumCapture";
        case StepKind::SwitchRoute:      return "SwitchRoute";
        case StepKind::NoiseFigureSweep: return "NoiseFigureSweep";
        case StepKind::TwoToneImd3Sweep: return "TwoToneImd3Sweep";
        case StepKind::PhaseNoiseSweep:  return "PhaseNoiseSweep";
        case StepKind::Vna4PortTdrSweep: return "Vna4PortTdrSweep";
        case StepKind::IqEvmDpdCapture:  return "IqEvmDpdCapture";
        case StepKind::LoadPullSweep:    return "LoadPullSweep";
        case StepKind::WaferMapSweep:    return "WaferMapSweep";
    }
    return "Unknown";
}

[[nodiscard]] constexpr std::optional<StepKind> step_kind_from_string(std::string_view s) noexcept {
    using rflab::detail::iequals_ascii;
    if (iequals_ascii(s, "SetBias") || iequals_ascii(s, "set_bias")) {
        return StepKind::SetBias;
    }
    if (iequals_ascii(s, "Wait") || iequals_ascii(s, "dwell")) {
        return StepKind::Wait;
    }
    if (iequals_ascii(s, "CwPowerSweep") || iequals_ascii(s, "cw_power_sweep") || iequals_ascii(s, "cw")) {
        return StepKind::CwPowerSweep;
    }
    if (iequals_ascii(s, "PulsedPowerSweep") || iequals_ascii(s, "pulsed_power_sweep") || iequals_ascii(s, "pulsed")) {
        return StepKind::PulsedPowerSweep;
    }
    if (iequals_ascii(s, "VnaSweep") || iequals_ascii(s, "vna_sweep") || iequals_ascii(s, "vna")) {
        return StepKind::VnaSweep;
    }
    if (iequals_ascii(s, "SpectrumCapture") || iequals_ascii(s, "spectrum_capture") || iequals_ascii(s, "spectrum")) {
        return StepKind::SpectrumCapture;
    }
    if (iequals_ascii(s, "SwitchRoute") || iequals_ascii(s, "switch_route") || iequals_ascii(s, "switch")) {
        return StepKind::SwitchRoute;
    }
    if (iequals_ascii(s, "NoiseFigureSweep") || iequals_ascii(s, "noise_figure") || iequals_ascii(s, "nf")) {
        return StepKind::NoiseFigureSweep;
    }
    if (iequals_ascii(s, "TwoToneImd3Sweep") || iequals_ascii(s, "imd3") || iequals_ascii(s, "oip3")) {
        return StepKind::TwoToneImd3Sweep;
    }
    if (iequals_ascii(s, "PhaseNoiseSweep") || iequals_ascii(s, "phase_noise")) {
        return StepKind::PhaseNoiseSweep;
    }
    if (iequals_ascii(s, "Vna4PortTdrSweep") || iequals_ascii(s, "vna4port") || iequals_ascii(s, "tdr")) {
        return StepKind::Vna4PortTdrSweep;
    }
    if (iequals_ascii(s, "IqEvmDpdCapture") || iequals_ascii(s, "iq_evm") || iequals_ascii(s, "evm")) {
        return StepKind::IqEvmDpdCapture;
    }
    if (iequals_ascii(s, "LoadPullSweep") || iequals_ascii(s, "load_pull")) {
        return StepKind::LoadPullSweep;
    }
    if (iequals_ascii(s, "WaferMapSweep") || iequals_ascii(s, "wafer_map")) {
        return StepKind::WaferMapSweep;
    }
    return std::nullopt;
}

struct SweepStep {
    StepKind kind{StepKind::CwPowerSweep};
    std::string name;
    double wait_s{0.0};
    std::vector<BiasChannelConfig> bias_channels;
    double start_freq_hz{2.0e9};
    double stop_freq_hz{2.0e9};
    int32_t freq_points{1};
    double start_pin_dbm{-20.0};
    double stop_pin_dbm{5.0};
    int32_t power_points{11};
    bool enable_power_leveling{true};
    double level_tol_db{0.1};
    PulseTimingPlan pulse_plan{};
    double if_bw_hz{10e3};
    double rbw_hz{100e3};
    int32_t trace_points{201};
    double vna_power_dbm{-10.0};
    double fundamental_hz{2.0e9};
    double main_bw_hz{20e6};
    double adj_offset_hz{25e6};
    double adj_bw_hz{20e6};
    SwitchRoute switch_route{};

    // Pro RF step parameters (Wave 6)
    double tone_spacing_hz{1.0e6};
    double pn_start_offset_hz{1.0e3};
    double pn_stop_offset_hz{10.0e6};
    int32_t qam_order{64};
    double iq_sample_rate_hz{100.0e6};
    int32_t iq_num_symbols{256};
    bool enable_dpd{true};
    double load_pull_max_gamma{0.72};
    int32_t load_pull_rings{4};
    int32_t load_pull_angles{12};
    int32_t wafer_radius_dies{4};
    std::string wafer_id{"GAN-W04"};
    double velocity_factor{0.695};
};

struct SweepPlan {
    std::string name{"Default Sweep Plan"};
    std::string dut_serial{"GAN-W04-D12-08"};
    SafetyLimits safety{};
    std::vector<SpecLimit> spec_limits;
    std::vector<SweepStep> steps;
};

struct SweepExecutionOutput {
    std::string plan_name;
    std::string dut_serial;
    int64_t timestamp_ms{0};
    double total_duration_ms{0.0};
    bool aborted{false};
    std::string abort_reason;
    bool overall_pass{true};
    std::vector<PowerSweepResult> power_results;
    std::vector<VnaSweepResult> vna_results;
    std::vector<SpectrumResult> spectrum_results;
    std::vector<NoiseFigureResult> noise_figure_results;
    std::vector<Imd3Result> imd3_results;
    std::vector<PhaseNoiseResult> phase_noise_results;
    std::vector<Vna4PortResult> vna4port_results;
    std::vector<IqEvmResult> iq_evm_results;
    std::vector<LoadPullResult> load_pull_results;
    std::vector<WaferMapResult> wafer_map_results;
    std::vector<MeasurementEvaluation> evaluations;
};

/// Typed instrument handles resolved from a bench role assignment map.
struct BenchHandles {
    std::shared_ptr<drivers::IRfSource> source;
    std::shared_ptr<drivers::IRfSource> aux_source;
    std::shared_ptr<drivers::IPowerSensor> pin_sensor;
    std::shared_ptr<drivers::IPowerSensor> pout_sensor;
    std::shared_ptr<drivers::IBiasSupply> bias_supply;
    std::shared_ptr<drivers::IPulseTiming> pulse_timing;
    std::shared_ptr<drivers::IVna> vna;
    std::shared_ptr<drivers::ISpectrumAnalyzer> spectrum_analyzer;
    std::shared_ptr<drivers::ISwitchMatrix> switch_matrix;
    std::shared_ptr<drivers::INoiseSource> noise_source;
    std::shared_ptr<drivers::IOscilloscope> oscilloscope;
    std::shared_ptr<drivers::IAwg> awg;
    std::shared_ptr<drivers::ILoadPullTuner> load_pull_tuner;
    std::shared_ptr<drivers::IWaferProber> wafer_prober;

    [[nodiscard]] static BenchHandles from_instrument_map(
        const std::unordered_map<Role, std::shared_ptr<drivers::IInstrument>>& instruments);
};

// ADL JSON serialization for engine types
void to_json(nlohmann::json& j, StepKind v);
void from_json(const nlohmann::json& j, StepKind& v);

void to_json(nlohmann::json& j, const SafetyLimits& v);
void from_json(const nlohmann::json& j, SafetyLimits& v);

void to_json(nlohmann::json& j, const SweepStep& v);
void from_json(const nlohmann::json& j, SweepStep& v);

void to_json(nlohmann::json& j, const SweepPlan& v);
void from_json(const nlohmann::json& j, SweepPlan& v);

void to_json(nlohmann::json& j, const SweepExecutionOutput& v);
void from_json(const nlohmann::json& j, SweepExecutionOutput& v);

// Explicit JSON conversion helpers
[[nodiscard]] Result<SweepPlan> sweep_plan_from_json(const nlohmann::json& j);
[[nodiscard]] Result<SweepPlan> sweep_plan_from_json_string(std::string_view json_text);
[[nodiscard]] nlohmann::json sweep_plan_to_json(const SweepPlan& plan);
[[nodiscard]] nlohmann::json execution_output_to_json(const SweepExecutionOutput& output);

/// Deterministic sweep execution engine supporting bias sequencing, CW/Pulsed power sweeps
/// with closed-loop leveling and scalar de-embedding, VNA SOLT-corrected sweeps, spectrum
/// harmonics/ACPR capture, switch routing, live telemetry, and hardware safety interlocks.
class SweepExecutor {
public:
    SweepExecutor(BenchHandles bench,
                  const cal::ScalarBenchCalibration& scalar_cal,
                  std::optional<std::vector<cal::SoltErrorTerms>> vna_solt_cal,
                  AbortToken& abort_token,
                  EventBus& event_bus);

    [[nodiscard]] Result<SweepExecutionOutput> execute(const SweepPlan& plan);

private:
    [[nodiscard]] Result<void> execute_wait_step(
        const SweepStep& step,
        const std::string& step_label,
        const std::vector<BiasChannelConfig>& active_bias_channels,
        SafetyController& safety);

    [[nodiscard]] Result<void> execute_power_sweep_step(
        const SweepPlan& plan,
        const SweepStep& step,
        const std::string& step_label,
        const std::vector<BiasChannelConfig>& active_bias_channels,
        SafetyController& safety,
        SweepExecutionOutput& output);

    [[nodiscard]] Result<void> execute_vna_sweep_step(
        const SweepPlan& plan,
        const SweepStep& step,
        const std::string& step_label,
        const std::vector<BiasChannelConfig>& active_bias_channels,
        SafetyController& safety,
        SweepExecutionOutput& output);

    [[nodiscard]] Result<void> execute_spectrum_step(
        const SweepPlan& plan,
        const SweepStep& step,
        const std::string& step_label,
        const std::vector<BiasChannelConfig>& active_bias_channels,
        SafetyController& safety,
        SweepExecutionOutput& output);

    [[nodiscard]] Result<void> execute_switch_route_step(
        const SweepStep& step,
        const std::string& step_label,
        const std::vector<BiasChannelConfig>& active_bias_channels,
        SafetyController& safety);

    BenchHandles bench_;
    cal::ScalarBenchCalibration scalar_cal_;
    std::optional<std::vector<cal::SoltErrorTerms>> vna_solt_cal_;
    AbortToken& abort_token_;
    EventBus& event_bus_;
};

} // namespace rflab::engine
