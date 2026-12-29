#pragma once

#include <rflab/cal/touchstone.hpp>
#include <rflab/cal/vna_cal.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rflab::sim {

/// Physical parameters for the coupled RF Power Amplifier + coupler/attenuator bench model.
struct DutPhysicsParams {
    double center_freq_hz{2.4e9};
    double bandwidth_hz{3.0e9};
    double nominal_gain_db{18.0};
    double psat_dbm{32.0};
    double rapp_smoothness{2.0};
    double quiescent_vds_v{28.0};
    double nominal_vgs_v{-2.2};
    double pinch_off_vgs_v{-4.0};
    double quiescent_ids_a{0.12};
    double max_rf_ids_a{0.65};
    double noise_sigma_db{0.0};
    double pin_coupler_loss_db_base{1.5};
    double pin_coupler_slope_db_per_ghz{0.35};
    double pout_attenuator_loss_db_base{20.0};
    double pout_attenuator_slope_db_per_ghz{0.40};
};

/// Lock-free atomic boolean flag backed by C++20 std::atomic_ref<bool>.
/// Supports concurrent cross-thread fault injection without data races while
/// preserving aggregate/default initialization, value copyability, ADL JSON
/// serialization, and single-threaded local-copy bool* UI widget bindings.
class AtomicFaultFlag {
public:
    constexpr AtomicFaultFlag() noexcept = default;
    constexpr AtomicFaultFlag(bool initial) noexcept : value_(initial) {}

    AtomicFaultFlag(const AtomicFaultFlag& other) noexcept
        : value_(other.load(std::memory_order_acquire)) {}

    AtomicFaultFlag& operator=(const AtomicFaultFlag& other) noexcept {
        store(other.load(std::memory_order_acquire), std::memory_order_release);
        return *this;
    }

    bool operator=(bool desired) noexcept {
        store(desired, std::memory_order_release);
        return desired;
    }

    [[nodiscard]] operator bool() const noexcept {
        return load(std::memory_order_acquire);
    }

    [[nodiscard]] bool load(std::memory_order order = std::memory_order_acquire) const noexcept {
        return std::atomic_ref<bool>(value_).load(order);
    }

    void store(bool desired, std::memory_order order = std::memory_order_release) noexcept {
        std::atomic_ref<bool>(value_).store(desired, order);
    }

    [[nodiscard]] bool exchange(bool desired,
                                std::memory_order order = std::memory_order_acq_rel) noexcept {
        return std::atomic_ref<bool>(value_).exchange(desired, order);
    }

    /// Address-of operator returning bool* for single-threaded local-copy UI bindings.
    [[nodiscard]] bool* operator&() noexcept { return &value_; }
    [[nodiscard]] const bool* operator&() const noexcept { return &value_; }

private:
    alignas(std::atomic_ref<bool>::required_alignment) mutable bool value_{false};
};

template <typename BasicJsonType>
inline void to_json(BasicJsonType& j, const AtomicFaultFlag& flag) {
    j = flag.load(std::memory_order_acquire);
}

/// Controllable fault-injection flags for negative-path and calibration testing.
struct FaultInjectionState {
    AtomicFaultFlag inject_drain_overcurrent{false};     ///< Forces drain Ids = 5.0 A and compliance trip.
    AtomicFaultFlag inject_overrange_sentinel{false};    ///< Power sensors return +9.91000000E+37.
    AtomicFaultFlag inject_pin_disconnect{false};        ///< Force-closes Pin sensor TCP socket on next command.
    AtomicFaultFlag inject_vna_systematic_errors{true};  ///< Applies known 12-term SOLT error terms to raw VNA S-params.
};

struct SourceState {
    double freq_hz{2.4e9};
    double power_dbm{-20.0};
    bool rf_enabled{false};
    bool pulse_enabled{false};
    double pulse_period_s{100e-6};
    double pulse_width_s{15e-6};
    double pulse_delay_s{5e-6};
    bool pulse_ext_trig{false};
    std::vector<std::string> rf_command_log;
};

struct PowerSensorState {
    double freq_hz{2.4e9};
    double gate_delay_s{8e-6};
    double gate_width_s{8e-6};
    bool pulsed_gate{false};
    bool zeroed{true};
    bool init_cont{false};
    std::string trig_source{"IMM"};
    std::string power_unit{"DBM"};
    double last_reading_dbm{-120.0};
    bool has_triggered_reading{false};
};

struct BiasChannelState {
    double set_v{0.0};
    double ilim_a{0.1};
    bool enabled{false};
    bool in_compliance{false};
    bool pulse_mode{false};
};

struct BiasTransition {
    int64_t timestamp_ms{0};
    int32_t channel{1};
    std::string action;
    double value{0.0};
};

struct BiasSupplyState {
    BiasChannelState ch1{0.0, 0.05, false, false, false}; ///< Gate (Vgs)
    BiasChannelState ch2{0.0, 1.5, false, false, false};  ///< Drain (Vds)
    int32_t selected_channel{1};
    bool inst_nsel_used{false};
    std::vector<BiasTransition> history;
};

struct PulseTimingState {
    double period_s{100e-6};
    std::array<double, 3> delay_s{0.0, 5e-6, 8e-6};       ///< ch1=drain, ch2=RF, ch3=sensor gate
    std::array<double, 3> width_s{25e-6, 15e-6, 8e-6};
    std::array<bool, 3> outputs_enabled{false, false, false};
    bool all_outputs_enabled{false};
};

struct VnaState {
    double start_hz{1.0e9};
    double stop_hz{4.0e9};
    int32_t num_points{101};
    double if_bw_hz{1.0e3};
    double power_dbm{-10.0};
    bool init_cont{false};
    std::string data_format{"ASC"};
    std::string byte_order{"NORM"};
    std::string active_cal_standard{"DUT"}; ///< "DUT", "OPEN", "SHORT", "LOAD", "THRU", "ISOL"
};

struct SpectrumState {
    double start_hz{1.0e9};
    double stop_hz{10.0e9};
    double rbw_hz{100.0e3};
    int32_t num_points{1001};
    bool init_cont{false};
    double pn_carrier_hz{2.4e9};
    double pn_start_offset_hz{1.0e3};
    double pn_stop_offset_hz{10.0e6};
    double iq_center_hz{2.4e9};
    double iq_sample_rate_hz{100.0e6};
    int32_t iq_num_samples{256};
};

struct SwitchMatrixState {
    /// Maps bank -> closed port (bank 1: 1=DUT, 2=THRU, 3=OPEN, 4=SHORT, 5=LOAD, 6=ISOL).
    std::unordered_map<int32_t, int32_t> bank_routes;
};

struct AuxSourceState {
    double freq_hz{2.401e9};
    double power_dbm{-10.0};
    bool rf_enabled{false};
    bool pulse_enabled{false};
    double pulse_period_s{100e-6};
    double pulse_width_s{15e-6};
    double pulse_delay_s{5e-6};
    bool pulse_ext_trig{false};
    std::vector<std::string> rf_command_log;
};

struct NoiseSourceState {
    bool enr_enabled{false};
    double base_enr_db{15.2};
    double enr_slope_db_per_ghz{-0.08};
};

struct ScopeState {
    double sample_rate_hz{20.0e9};
    int32_t num_samples{256};
    double v_range{2.0};
};

struct AwgState {
    double sample_rate_hz{100.0e6};
    int32_t num_points{256};
    bool enabled{false};
    int32_t qam_order{64};
};

struct LoadPullTunerState {
    Complex gamma_load{0.0, 0.0};
    double freq_hz{2.4e9};
    Complex opt_gamma_pae{0.36, 0.24};
    Complex opt_gamma_pout{0.28, 0.16};
};

struct WaferProberState {
    int32_t col{0};
    int32_t row{0};
    bool chuck_contact{true};
};

/// Shared coupled state for all 14 virtual instruments.
///
/// Threading contract:
/// - Public `compute_*` and `generate_*` methods acquire `mutex` internally.
/// - Callers directly reading/writing fields while `VirtualBenchServer` is running
///   must lock `mutex` first and use `*_locked` helpers if invoking physics inside the lock.
struct SharedBenchState {
    mutable std::mutex mutex;
    DutPhysicsParams params{};
    FaultInjectionState faults{};

    SourceState source{};
    PowerSensorState pin_sensor{};
    PowerSensorState pout_sensor{};
    BiasSupplyState bias{};
    PulseTimingState timing{};
    VnaState vna{};
    SpectrumState spectrum{};
    SwitchMatrixState switches{};
    AuxSourceState aux_source{};
    NoiseSourceState noise_source{};
    ScopeState scope{};
    AwgState awg{};
    LoadPullTunerState tuner{};
    WaferProberState prober{};

    mutable std::mt19937_64 rng{0x52464C414253494DULL};

    [[nodiscard]] double pin_path_loss_db(double freq_hz) const;
    [[nodiscard]] double pout_path_loss_db(double freq_hz) const;

    [[nodiscard]] cal::TouchstoneData generate_pin_cal_s2p(double f_start = 100e6,
                                                           double f_stop = 20e9,
                                                           int n = 101) const;
    [[nodiscard]] cal::TouchstoneData generate_pout_cal_s2p(double f_start = 100e6,
                                                            double f_stop = 20e9,
                                                            int n = 101) const;

    [[nodiscard]] double compute_pin_dut_dbm() const;
    [[nodiscard]] double compute_pout_dut_dbm() const;
    [[nodiscard]] double compute_pin_sensor_dbm() const;
    [[nodiscard]] double compute_pout_sensor_dbm() const;
    [[nodiscard]] BiasReading compute_bias_reading(int32_t channel) const;

    [[nodiscard]] cal::S2Matrix compute_true_dut_s2(double freq_hz) const;
    [[nodiscard]] cal::SoltErrorTerms vna_error_terms(double freq_hz) const;
    [[nodiscard]] cal::S2Matrix compute_vna_raw_s2(double freq_hz) const;

    [[nodiscard]] std::pair<std::vector<double>, std::vector<double>> compute_spectrum_trace() const;

    // Pro RF physics (Wave 6)
    [[nodiscard]] double compute_enr_db(double freq_hz) const;
    [[nodiscard]] double compute_noise_power_dbm(double freq_hz, bool enr_on) const;
    [[nodiscard]] std::pair<std::vector<double>, std::vector<double>> compute_phase_noise_trace(
        double carrier_hz, double start_off, double stop_off) const;
    [[nodiscard]] std::array<Complex, 16> compute_vna_4port_s4(double freq_hz) const;
    [[nodiscard]] std::pair<std::vector<double>, std::vector<double>> compute_scope_waveform(
        int32_t channel) const;
    [[nodiscard]] std::vector<Complex> compute_iq_capture(
        double center_hz, double srate, int32_t n_samples) const;

    // Unlocked variants for callers already holding `this->mutex`.
    [[nodiscard]] double pin_path_loss_db_locked(double freq_hz) const noexcept;
    [[nodiscard]] double pout_path_loss_db_locked(double freq_hz) const noexcept;
    [[nodiscard]] double small_signal_gain_db_locked(double freq_hz) const noexcept;
    [[nodiscard]] double compute_pin_dut_dbm_locked() const noexcept;
    [[nodiscard]] double compute_pout_dut_dbm_locked() const noexcept;
    [[nodiscard]] double compute_pin_sensor_dbm_locked() const;
    [[nodiscard]] double compute_pout_sensor_dbm_locked() const;
    [[nodiscard]] BiasReading compute_bias_reading_locked(int32_t channel) const noexcept;
    [[nodiscard]] cal::S2Matrix compute_true_dut_s2_locked(double freq_hz) const noexcept;
    [[nodiscard]] cal::SoltErrorTerms vna_error_terms_locked(double freq_hz) const noexcept;
    [[nodiscard]] cal::S2Matrix compute_vna_raw_s2_locked(double freq_hz) const;
    [[nodiscard]] std::pair<std::vector<double>, std::vector<double>> compute_spectrum_trace_locked() const;

    [[nodiscard]] double compute_enr_db_locked(double freq_hz) const noexcept;
    [[nodiscard]] double compute_noise_power_dbm_locked(double freq_hz, bool enr_on) const noexcept;
    [[nodiscard]] std::pair<std::vector<double>, std::vector<double>> compute_phase_noise_trace_locked(
        double carrier_hz, double start_off, double stop_off) const;
    [[nodiscard]] std::array<Complex, 16> compute_vna_4port_s4_locked(double freq_hz) const noexcept;
    [[nodiscard]] std::pair<std::vector<double>, std::vector<double>> compute_scope_waveform_locked(
        int32_t channel) const;
    [[nodiscard]] std::vector<Complex> compute_iq_capture_locked(
        double center_hz, double srate, int32_t n_samples) const;

private:
    struct DieVariation {
        double delta_gain_db{0.0};
        double delta_psat_db{0.0};
        double delta_nf_db{0.0};
    };

    [[nodiscard]] DieVariation compute_die_variation_locked() const noexcept;
    [[nodiscard]] double sample_noise_db_locked() const;
    [[nodiscard]] double pulse_measurement_factor_locked(const PowerSensorState& sensor) const noexcept;
    [[nodiscard]] double effective_duty_cycle_locked() const noexcept;
    [[nodiscard]] double bias_gate_factor_locked() const noexcept;
    [[nodiscard]] double bias_drain_factor_locked() const noexcept;
};

} // namespace rflab::sim
