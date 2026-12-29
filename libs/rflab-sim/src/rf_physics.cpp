#include "rflab/sim/rf_physics.hpp"

#include "rflab/cal/pro_rf_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace rflab::sim {

namespace {

constexpr double kNoiseFloorDbm = -120.0;
constexpr double kOffLeakageDb = -28.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr double kPi = std::numbers::pi;
constexpr double kBoltzmann = 1.380649e-23;
constexpr double kRefTempK = 290.0;
constexpr double kRxNfDb = 7.5;
constexpr double kNominalOip3Dbm = 41.5;

double eval_phase_noise_leeson_dbc(double offset_hz) noexcept {
    // Anchor points: (-88 @ 1 kHz, -115 @ 10 kHz, -135 @ 100 kHz, -148 @ 1 MHz, -152 @ 10 MHz)
    struct PnAnchor {
        double log_f;
        double dbc;
    };
    constexpr std::array<PnAnchor, 7> kAnchors = {{
        {2.0,  -58.0},  // 100 Hz (-30 dB/dec flicker FM)
        {3.0,  -88.0},  // 1 kHz
        {4.0, -115.0},  // 10 kHz
        {5.0, -135.0},  // 100 kHz
        {6.0, -148.0},  // 1 MHz
        {7.0, -152.0},  // 10 MHz
        {8.0, -153.0}   // 100 MHz thermal floor
    }};

    const double lf = std::log10(std::max(offset_hz, 1.0));
    if (lf <= kAnchors.front().log_f) {
        return kAnchors.front().dbc + (-30.0) * (lf - kAnchors.front().log_f);
    }
    if (lf >= kAnchors.back().log_f) {
        return kAnchors.back().dbc;
    }
    for (std::size_t i = 0; i + 1 < kAnchors.size(); ++i) {
        if (lf >= kAnchors[i].log_f && lf <= kAnchors[i + 1].log_f) {
            const double t = (lf - kAnchors[i].log_f) / (kAnchors[i + 1].log_f - kAnchors[i].log_f);
            return kAnchors[i].dbc + t * (kAnchors[i + 1].dbc - kAnchors[i].dbc);
        }
    }
    return kAnchors.back().dbc;
}

bool iequals_std(const std::string& a, const char* b) noexcept {
    std::size_t i = 0;
    for (; i < a.size() && b[i] != '\0'; ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'a' && ca <= 'z') {
            ca = static_cast<char>(ca - 'a' + 'A');
        }
        if (cb >= 'a' && cb <= 'z') {
            cb = static_cast<char>(cb - 'a' + 'A');
        }
        if (ca != cb) {
            return false;
        }
    }
    return i == a.size() && b[i] == '\0';
}

cal::TouchstoneData make_path_loss_s2p(double base_loss_db,
                                       double slope_db_per_ghz,
                                       double electrical_delay_s,
                                       double match_mag,
                                       double f_start,
                                       double f_stop,
                                       int n) {
    cal::TouchstoneData data;
    data.num_ports = 2;
    data.z0_ohms = 50.0;
    data.comment = "RF Lab Virtual Bench synthetic path calibration S2P";

    const int count = std::max(n, 2);
    data.freqs_hz.reserve(static_cast<std::size_t>(count));
    data.s2.reserve(static_cast<std::size_t>(count));

    for (int i = 0; i < count; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(count - 1);
        const double f = f_start + (f_stop - f_start) * t;
        const double loss_db = base_loss_db + slope_db_per_ghz * (f / 1.0e9);
        const double thru_mag = db_to_lin_mag(-loss_db);
        const double thru_phase = -kTwoPi * f * electrical_delay_s;
        const Complex s21 = std::polar(thru_mag, thru_phase);
        const Complex s11 = std::polar(match_mag, -kTwoPi * f * (0.25 * electrical_delay_s) + 0.35);
        const Complex s22 = std::polar(match_mag, -kTwoPi * f * (0.30 * electrical_delay_s) - 0.55);

        data.freqs_hz.push_back(f);
        data.s2.push_back(cal::S2Matrix{s11, s21, s21, s22});
    }
    return data;
}

double rapp_output_watts(double p_lin_w, double p_sat_w, double smoothness) noexcept {
    if (p_lin_w <= 0.0 || p_sat_w <= 0.0) {
        return 0.0;
    }
    const double p = std::max(smoothness, 0.1);
    if (p_lin_w <= p_sat_w) {
        const double ratio = p_lin_w / p_sat_w;
        return p_lin_w / std::pow(1.0 + std::pow(ratio, p), 1.0 / p);
    }
    const double inv_ratio = p_sat_w / p_lin_w;
    return p_sat_w / std::pow(1.0 + std::pow(inv_ratio, p), 1.0 / p);
}

} // namespace

double SharedBenchState::pin_path_loss_db_locked(double freq_hz) const noexcept {
    return params.pin_coupler_loss_db_base +
           params.pin_coupler_slope_db_per_ghz * (freq_hz / 1.0e9);
}

double SharedBenchState::pout_path_loss_db_locked(double freq_hz) const noexcept {
    return params.pout_attenuator_loss_db_base +
           params.pout_attenuator_slope_db_per_ghz * (freq_hz / 1.0e9);
}

SharedBenchState::DieVariation SharedBenchState::compute_die_variation_locked() const noexcept {
    // Exact zero variation at wafer home (0, 0) preserves Wave 1-4 tests bit-for-bit.
    if (prober.col == 0 && prober.row == 0) {
        return DieVariation{};
    }
    if (!prober.chuck_contact) {
        return DieVariation{-40.0, -30.0, 20.0};
    }

    uint64_t h = static_cast<uint64_t>(static_cast<uint32_t>(prober.col) * 2654435761U) ^
                 (static_cast<uint64_t>(static_cast<uint32_t>(prober.row) * 2246822519U) << 17U);
    h ^= (h >> 33U);
    h *= 0xff51afd7ed558ccdULL;
    h ^= (h >> 33U);
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= (h >> 33U);

    const double u1 = (static_cast<double>(h & 0xFFFFU) / 65535.0) * 2.0 - 1.0;
    const double u2 = (static_cast<double>((h >> 16U) & 0xFFFFU) / 65535.0) * 2.0 - 1.0;
    const double u3 = static_cast<double>((h >> 32U) & 0xFFFFU) / 65535.0;

    const double r2 = static_cast<double>(prober.col * prober.col + prober.row * prober.row);
    const double radial = r2 / 25.0;

    DieVariation dv{};
    dv.delta_gain_db = -0.25 * radial + 0.30 * u1;
    dv.delta_psat_db = -0.30 * radial + 0.30 * u2;
    dv.delta_nf_db = 0.16 * radial - 0.15 * u1;

    // Sparse realistic process defects (~5% fail, ~6% marginal -> ~88-90% wafer yield)
    if (u3 < 0.055) {
        dv.delta_gain_db -= 3.6;
        dv.delta_psat_db -= 3.0;
        dv.delta_nf_db += 2.2;
    } else if (u3 < 0.115) {
        dv.delta_gain_db -= 1.05;
        dv.delta_psat_db -= 0.85;
        dv.delta_nf_db += 0.65;
    }
    return dv;
}

double SharedBenchState::small_signal_gain_db_locked(double freq_hz) const noexcept {
    const double half_bw = std::max(params.bandwidth_hz * 0.5, 1.0);
    const double offset = (freq_hz - params.center_freq_hz) / half_bw;
    const DieVariation dv = compute_die_variation_locked();
    return params.nominal_gain_db - 10.0 * std::log10(1.0 + offset * offset) + dv.delta_gain_db;
}

double SharedBenchState::sample_noise_db_locked() const {
    if (params.noise_sigma_db <= 0.0) {
        return 0.0;
    }
    std::normal_distribution<double> dist(0.0, params.noise_sigma_db);
    return dist(rng);
}

double SharedBenchState::effective_duty_cycle_locked() const noexcept {
    double period = source.pulse_period_s;
    double width = source.pulse_width_s;
    if ((timing.outputs_enabled[1] || timing.all_outputs_enabled) && source.pulse_ext_trig) {
        period = timing.period_s;
        width = timing.width_s[1];
    }
    if (period <= 0.0) {
        return 1.0;
    }
    return std::clamp(width / period, 1.0e-6, 1.0);
}

double SharedBenchState::pulse_measurement_factor_locked(const PowerSensorState& sensor) const noexcept {
    if (!source.pulse_enabled) {
        return 1.0;
    }
    if (!sensor.pulsed_gate) {
        return effective_duty_cycle_locked();
    }

    double rf_delay = source.pulse_delay_s;
    double rf_width = source.pulse_width_s;
    double gate_delay = sensor.gate_delay_s;
    double gate_width = sensor.gate_width_s;

    if ((timing.outputs_enabled[1] || timing.all_outputs_enabled) && source.pulse_ext_trig) {
        rf_delay = timing.delay_s[1];
        rf_width = timing.width_s[1];
    }

    if (gate_width <= 0.0 || rf_width <= 0.0) {
        return 0.0;
    }

    const double overlap_start = std::max(rf_delay, gate_delay);
    const double overlap_end = std::min(rf_delay + rf_width, gate_delay + gate_width);
    const double overlap = overlap_end - overlap_start;
    if (overlap <= 0.0) {
        return 0.0;
    }
    return std::clamp(overlap / gate_width, 0.0, 1.0);
}

double SharedBenchState::bias_gate_factor_locked() const noexcept {
    if (!bias.ch1.enabled) {
        return 0.0;
    }
    if (bias.ch1.set_v <= params.pinch_off_vgs_v) {
        return 0.0;
    }
    const double span = params.nominal_vgs_v - params.pinch_off_vgs_v;
    if (std::abs(span) < 1.0e-9) {
        return 1.0;
    }
    return std::clamp((bias.ch1.set_v - params.pinch_off_vgs_v) / span, 0.0, 1.5);
}

double SharedBenchState::bias_drain_factor_locked() const noexcept {
    if (!bias.ch2.enabled || bias.ch2.set_v <= 0.5) {
        return 0.0;
    }
    if (std::abs(params.quiescent_vds_v) < 1.0e-9) {
        return 1.0;
    }
    return std::clamp(bias.ch2.set_v / params.quiescent_vds_v, 0.0, 1.25);
}

double SharedBenchState::compute_pin_dut_dbm_locked() const noexcept {
    if (!source.rf_enabled) {
        return kNoiseFloorDbm;
    }
    return source.power_dbm - pin_path_loss_db_locked(source.freq_hz);
}

double SharedBenchState::compute_pout_dut_dbm_locked() const noexcept {
    if (!source.rf_enabled) {
        return kNoiseFloorDbm;
    }
    const double pin_dut_dbm = compute_pin_dut_dbm_locked();
    double gate_f = bias_gate_factor_locked();
    double drain_f = bias_drain_factor_locked();
    const bool load_pull_active = (std::abs(tuner.gamma_load) > 1.0e-6);

    if (load_pull_active && !bias.ch1.enabled && !bias.ch2.enabled) {
        // Allow standalone load-pull fixture evaluation when optional external SMU is not energized
        gate_f = 1.0;
        drain_f = 1.0;
    }

    if (gate_f <= 0.0 || drain_f <= 0.0) {
        return std::max(kNoiseFloorDbm, pin_dut_dbm + kOffLeakageDb);
    }

    const DieVariation dv = compute_die_variation_locked();
    const double base_gain_db = small_signal_gain_db_locked(source.freq_hz);
    const double bias_gain_scale = std::min(gate_f, 1.15) * std::min(drain_f, 1.10);
    double eff_gain_db = base_gain_db + 20.0 * std::log10(std::max(bias_gain_scale, 1.0e-4));

    const double psat_scale = std::clamp(drain_f * drain_f, 0.05, 1.56);
    double psat_dbm = params.psat_dbm + dv.delta_psat_db;

    if (load_pull_active) {
        const double d_pout_sq = std::norm(tuner.gamma_load - tuner.opt_gamma_pout);
        eff_gain_db += 1.8 - 5.0 * d_pout_sq;
        psat_dbm += 1.4 - 4.8 * d_pout_sq;
    }

    const double eff_psat_w = dbm_to_watts(psat_dbm) * psat_scale;
    const double p_lin_w = dbm_to_watts(pin_dut_dbm + eff_gain_db);
    const double p_out_w = rapp_output_watts(p_lin_w, eff_psat_w, params.rapp_smoothness);

    return std::max(kNoiseFloorDbm, watts_to_dbm(p_out_w));
}

double SharedBenchState::compute_pin_sensor_dbm_locked() const {
    if (!source.rf_enabled) {
        return kNoiseFloorDbm + sample_noise_db_locked();
    }
    const double factor = pulse_measurement_factor_locked(pin_sensor);
    if (factor <= 0.0) {
        return kNoiseFloorDbm + sample_noise_db_locked();
    }
    const double pin_dut_dbm = compute_pin_dut_dbm_locked();
    const double loss_db = pin_path_loss_db_locked(pin_sensor.freq_hz);
    const double pulse_delta_db = 10.0 * std::log10(factor);
    return pin_dut_dbm - loss_db + pulse_delta_db + sample_noise_db_locked();
}

double SharedBenchState::compute_pout_sensor_dbm_locked() const {
    if (!source.rf_enabled) {
        return kNoiseFloorDbm + sample_noise_db_locked();
    }
    const double factor = pulse_measurement_factor_locked(pout_sensor);
    if (factor <= 0.0) {
        return kNoiseFloorDbm + sample_noise_db_locked();
    }
    const double pout_dut_dbm = compute_pout_dut_dbm_locked();
    const double loss_db = pout_path_loss_db_locked(pout_sensor.freq_hz);
    const double pulse_delta_db = 10.0 * std::log10(factor);
    return pout_dut_dbm - loss_db + pulse_delta_db + sample_noise_db_locked();
}

BiasReading SharedBenchState::compute_bias_reading_locked(int32_t channel) const noexcept {
    if (channel == 1) {
        BiasReading reading;
        reading.channel = 1;
        reading.output_enabled = bias.ch1.enabled;
        reading.voltage_v = bias.ch1.enabled ? bias.ch1.set_v : 0.0;
        if (!bias.ch1.enabled) {
            reading.current_a = 0.0;
            reading.in_compliance = false;
            return reading;
        }
        double igs = 1.0e-6 * (1.0 + 0.1 * std::abs(bias.ch1.set_v));
        if (bias.ch1.set_v > 0.0) {
            // Forward-biased Schottky gate diode current growth above 0 V.
            igs += 0.002 * (std::exp(std::min(bias.ch1.set_v * 4.0, 12.0)) - 1.0);
        }
        bool comp = bias.ch1.in_compliance;
        if (bias.ch1.ilim_a > 0.0 && igs > bias.ch1.ilim_a) {
            igs = bias.ch1.ilim_a;
            comp = true;
        }
        reading.current_a = igs;
        reading.in_compliance = comp;
        return reading;
    }

    // Channel 2: Drain (Vds)
    BiasReading reading;
    reading.channel = 2;
    reading.output_enabled = bias.ch2.enabled;

    if (faults.inject_drain_overcurrent) {
        reading.voltage_v = bias.ch2.enabled ? bias.ch2.set_v : 0.0;
        reading.current_a = 5.0;
        reading.in_compliance = true;
        return reading;
    }

    if (!bias.ch2.enabled || bias.ch2.set_v <= 0.0) {
        reading.voltage_v = 0.0;
        reading.current_a = 0.0;
        reading.in_compliance = false;
        return reading;
    }

    reading.voltage_v = bias.ch2.set_v;
    const double gate_f = bias_gate_factor_locked();
    const double drain_f = bias_drain_factor_locked();
    const double ids_q = (gate_f <= 0.0)
        ? 0.0002 * drain_f
        : params.quiescent_ids_a * gate_f * drain_f;

    double ids_rf = 0.0;
    if (source.rf_enabled && gate_f > 0.0 && drain_f > 0.0) {
        const double pout_w = dbm_to_watts(compute_pout_dut_dbm_locked());
        const double psat_w = std::max(dbm_to_watts(params.psat_dbm), 1.0e-12);
        const double env = std::sqrt(std::clamp(pout_w / psat_w, 0.0, 1.5));
        const double delta_ids = std::max(0.0, params.max_rf_ids_a - params.quiescent_ids_a);
        const double duty = (source.pulse_enabled && !bias.ch2.pulse_mode)
            ? effective_duty_cycle_locked()
            : 1.0;
        ids_rf = delta_ids * gate_f * env * duty;
    }

    double ids = ids_q + ids_rf;
    if (source.rf_enabled && gate_f > 0.0 && drain_f > 0.0 && std::abs(tuner.gamma_load) > 1.0e-6) {
        // High-efficiency tuned Class-AB/F load-pull drain current peaking PAE at opt_gamma_pae (~50%)
        const double d_pae_sq = std::norm(tuner.gamma_load - tuner.opt_gamma_pae);
        const double eta_rf = 0.565 / (1.0 + 1.35 * d_pae_sq);
        const double pout_w = dbm_to_watts(compute_pout_dut_dbm_locked());
        const double p_dc_q = 0.008 * bias.ch2.set_v;
        const double p_dc_w = p_dc_q + pout_w / std::max(eta_rf, 0.05);
        ids = p_dc_w / std::max(bias.ch2.set_v, 0.5);
    }
    bool comp = bias.ch2.in_compliance;
    if (bias.ch2.ilim_a > 0.0 && ids > bias.ch2.ilim_a) {
        ids = bias.ch2.ilim_a;
        comp = true;
    }
    reading.current_a = ids;
    reading.in_compliance = comp;
    return reading;
}

cal::S2Matrix SharedBenchState::compute_true_dut_s2_locked(double freq_hz) const noexcept {
    const double half_bw = std::max(params.bandwidth_hz * 0.5, 1.0);
    const double offset = (freq_hz - params.center_freq_hz) / half_bw;
    const double offset_sq = offset * offset;

    const double gain_db = small_signal_gain_db_locked(freq_hz);
    const double phi_s21 = -kTwoPi * freq_hz * 0.35e-9 - std::atan(offset);
    const Complex s21 = std::polar(db_to_lin_mag(gain_db), phi_s21);

    const double iso_gain_db = gain_db - 35.0;
    const Complex s12 = std::polar(db_to_lin_mag(iso_gain_db), phi_s21 - 0.4);

    const double s11_mag = 0.15 + 0.12 * (offset_sq / (1.0 + offset_sq));
    const double s22_mag = 0.20 + 0.12 * (offset_sq / (1.0 + offset_sq));
    const Complex s11 = std::polar(s11_mag, -kTwoPi * freq_hz * 0.12e-9 + 0.8);
    const Complex s22 = std::polar(s22_mag, -kTwoPi * freq_hz * 0.18e-9 - 1.1);

    return cal::S2Matrix{s11, s21, s12, s22};
}

cal::SoltErrorTerms SharedBenchState::vna_error_terms_locked(double freq_hz) const noexcept {
    const double f_ghz = freq_hz / 1.0e9;
    cal::SoltErrorTerms e;
    e.freq_hz = freq_hz;

    e.edf = std::polar(0.040, -0.70 * f_ghz + 0.30);
    e.esf = std::polar(0.120, -1.30 * f_ghz + 0.90);
    e.erf = std::polar(0.880 * std::exp(-0.020 * f_ghz), -kTwoPi * f_ghz * 0.80);
    e.elf = std::polar(0.090, -1.10 * f_ghz + 1.50);
    e.etf = std::polar(0.750 * std::exp(-0.035 * f_ghz), -kTwoPi * f_ghz * 1.10 + 0.10);
    e.exf = std::polar(0.001, 0.50 * f_ghz + 0.20);

    e.edr = std::polar(0.035, -0.65 * f_ghz - 0.40);
    e.esr = std::polar(0.110, -1.25 * f_ghz - 0.50);
    e.err = std::polar(0.860 * std::exp(-0.022 * f_ghz), -kTwoPi * f_ghz * 0.85 + 0.20);
    e.elr = std::polar(0.085, -1.05 * f_ghz - 1.20);
    e.etr = std::polar(0.740 * std::exp(-0.036 * f_ghz), -kTwoPi * f_ghz * 1.12 - 0.10);
    e.exr = std::polar(0.001, 0.45 * f_ghz - 0.30);

    return e;
}

cal::S2Matrix SharedBenchState::compute_vna_raw_s2_locked(double freq_hz) const {
    cal::S2Matrix active;
    if (iequals_std(vna.active_cal_standard, "OPEN")) {
        active = cal::S2Matrix{{1.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}, {1.0, 0.0}};
    } else if (iequals_std(vna.active_cal_standard, "SHORT")) {
        active = cal::S2Matrix{{-1.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}, {-1.0, 0.0}};
    } else if (iequals_std(vna.active_cal_standard, "LOAD") ||
               iequals_std(vna.active_cal_standard, "ISOL")) {
        active = cal::S2Matrix{{0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}};
    } else if (iequals_std(vna.active_cal_standard, "THRU")) {
        active = cal::S2Matrix{{0.0, 0.0}, {1.0, 0.0}, {1.0, 0.0}, {0.0, 0.0}};
    } else {
        active = compute_true_dut_s2_locked(freq_hz);
    }

    if (!faults.inject_vna_systematic_errors) {
        return active;
    }
    return cal::forward_solt_2port(vna_error_terms_locked(freq_hz), active);
}

std::pair<std::vector<double>, std::vector<double>> SharedBenchState::compute_spectrum_trace_locked() const {
    const int32_t n = std::clamp(spectrum.num_points, 2, 20001);
    const double f_start = spectrum.start_hz;
    const double f_stop = std::max(spectrum.stop_hz, f_start + 1.0);
    const double rbw = std::clamp(spectrum.rbw_hz, 1.0, 100.0e6);
    const double df = (f_stop - f_start) / static_cast<double>(n - 1);

    std::vector<double> freqs(static_cast<std::size_t>(n));
    std::vector<double> trace(static_cast<std::size_t>(n));

    const bool rf_on = source.rf_enabled;
    const bool aux_on = aux_source.rf_enabled;

    // Noise-figure Y-factor mode: no CW tones active, spectrum reflects Hot/Cold ENR noise power
    if (!rf_on && !aux_on) {
        for (int32_t i = 0; i < n; ++i) {
            const double f = f_start + df * static_cast<double>(i);
            freqs[static_cast<std::size_t>(i)] = f;
            double dbm = compute_noise_power_dbm_locked(f, noise_source.enr_enabled);
            if (params.noise_sigma_db > 0.0) {
                dbm += sample_noise_db_locked();
            }
            trace[static_cast<std::size_t>(i)] = dbm;
        }
        return {std::move(freqs), std::move(trace)};
    }

    const double noise_floor_dbm = std::clamp(-174.0 + 10.0 * std::log10(rbw) + 9.0, -145.0, -60.0);
    const double noise_floor_w = dbm_to_watts(noise_floor_dbm);
    const double sigma_tone = std::max(rbw / 2.354820045, df * 0.65);

    auto gaussian = [](double f, double fc, double sigma) noexcept -> double {
        const double x = (f - fc) / sigma;
        if (std::abs(x) > 9.0) {
            return 0.0;
        }
        return std::exp(-0.5 * x * x);
    };

    // Two-Tone IMD3 mode: both Source (Tone 1) and AuxSource (Tone 2) enabled
    if (rf_on && aux_on) {
        const double f1 = source.freq_hz;
        const double f2 = aux_source.freq_hz;
        const bool swap_order = (f2 < f1);
        const double f_low = swap_order ? f2 : f1;
        const double f_high = swap_order ? f1 : f2;

        const double pin1_dbm = source.power_dbm - pin_path_loss_db_locked(f1);
        const double pin2_dbm = aux_source.power_dbm - pin_path_loss_db_locked(f2);
        const double pin_low_dbm = swap_order ? pin2_dbm : pin1_dbm;
        const double pin_high_dbm = swap_order ? pin1_dbm : pin2_dbm;

        double gate_f = bias_gate_factor_locked();
        double drain_f = bias_drain_factor_locked();
        if (!bias.ch1.enabled && !bias.ch2.enabled) {
            gate_f = 1.0;
            drain_f = 1.0;
        }

        double p_low_dbm = std::max(kNoiseFloorDbm, pin_low_dbm + kOffLeakageDb);
        double p_high_dbm = std::max(kNoiseFloorDbm, pin_high_dbm + kOffLeakageDb);
        double p_im3_low_w = 0.0;
        double p_im3_high_w = 0.0;

        if (gate_f > 0.0 && drain_f > 0.0) {
            const DieVariation dv = compute_die_variation_locked();
            const double bias_gain_scale = std::min(gate_f, 1.15) * std::min(drain_f, 1.10);
            const double bias_db = 20.0 * std::log10(std::max(bias_gain_scale, 1.0e-4));
            const double g_low_db = small_signal_gain_db_locked(f_low) + bias_db;
            const double g_high_db = small_signal_gain_db_locked(f_high) + bias_db;

            const double psat_scale = std::clamp(drain_f * drain_f, 0.05, 1.56);
            const double psat_w = dbm_to_watts(params.psat_dbm + dv.delta_psat_db) * psat_scale;

            const double p_lin_low_w = dbm_to_watts(pin_low_dbm + g_low_db);
            const double p_lin_high_w = dbm_to_watts(pin_high_dbm + g_high_db);
            const double p_lin_tot_w = p_lin_low_w + p_lin_high_w;
            const double p_out_tot_w = rapp_output_watts(p_lin_tot_w, psat_w, params.rapp_smoothness);
            const double comp_ratio = (p_lin_tot_w > 1.0e-18) ? (p_out_tot_w / p_lin_tot_w) : 1.0;

            p_low_dbm = std::max(kNoiseFloorDbm, watts_to_dbm(p_lin_low_w * comp_ratio));
            p_high_dbm = std::max(kNoiseFloorDbm, watts_to_dbm(p_lin_high_w * comp_ratio));

            const double oip3_dbm = kNominalOip3Dbm + dv.delta_psat_db;
            const double p_im3_low_dbm = 2.0 * p_low_dbm + p_high_dbm - 2.0 * oip3_dbm;
            const double p_im3_high_dbm = 2.0 * p_high_dbm + p_low_dbm - 2.0 * oip3_dbm;
            p_im3_low_w = dbm_to_watts(p_im3_low_dbm);
            p_im3_high_w = dbm_to_watts(p_im3_high_dbm);
        }

        const double p_low_w = dbm_to_watts(p_low_dbm);
        const double p_high_w = dbm_to_watts(p_high_dbm);
        const double f_im3_low = 2.0 * f_low - f_high;
        const double f_im3_high = 2.0 * f_high - f_low;

        for (int32_t i = 0; i < n; ++i) {
            const double f = f_start + df * static_cast<double>(i);
            freqs[static_cast<std::size_t>(i)] = f;

            double pw = noise_floor_w;
            pw += p_low_w * gaussian(f, f_low, sigma_tone);
            pw += p_high_w * gaussian(f, f_high, sigma_tone);
            pw += p_im3_low_w * gaussian(f, f_im3_low, sigma_tone);
            pw += p_im3_high_w * gaussian(f, f_im3_high, sigma_tone);

            double dbm = watts_to_dbm(pw);
            if (params.noise_sigma_db > 0.0) {
                dbm += sample_noise_db_locked();
            }
            trace[static_cast<std::size_t>(i)] = dbm;
        }
        return {std::move(freqs), std::move(trace)};
    }

    // Aux-only tone mode
    if (!rf_on && aux_on) {
        const double f_aux = aux_source.freq_hz;
        const double pin_aux_dbm = aux_source.power_dbm - pin_path_loss_db_locked(f_aux);
        const double p_aux_w = dbm_to_watts(pin_aux_dbm + small_signal_gain_db_locked(f_aux));
        for (int32_t i = 0; i < n; ++i) {
            const double f = f_start + df * static_cast<double>(i);
            freqs[static_cast<std::size_t>(i)] = f;
            double pw = noise_floor_w + p_aux_w * gaussian(f, f_aux, sigma_tone);
            double dbm = watts_to_dbm(pw);
            if (params.noise_sigma_db > 0.0) {
                dbm += sample_noise_db_locked();
            }
            trace[static_cast<std::size_t>(i)] = dbm;
        }
        return {std::move(freqs), std::move(trace)};
    }

    // Single-tone CW / Harmonics / ACPR mode (preserves Wave 4 behavior bit-for-bit)
    const double f0 = source.freq_hz;
    double p_fund_w = 0.0;
    double p_hd2_w = 0.0;
    double p_hd3_w = 0.0;
    double p_adj_peak_w = 0.0;
    const double adj_offset_hz = 5.0e6;
    const double adj_sigma_hz = 1.5e6;

    {
        const double pout_dbm = compute_pout_dut_dbm_locked();
        const double pin_dbm = compute_pin_dut_dbm_locked();
        const double gate_f = bias_gate_factor_locked();
        const double drain_f = bias_drain_factor_locked();
        const bool active = (gate_f > 0.0 && drain_f > 0.0);

        p_fund_w = dbm_to_watts(pout_dbm);
        if (active) {
            const double bias_gain_scale = std::min(gate_f, 1.15) * std::min(drain_f, 1.10);
            const double eff_gain_db = small_signal_gain_db_locked(f0) +
                                       20.0 * std::log10(std::max(bias_gain_scale, 1.0e-4));
            const double expected_lin_dbm = pin_dbm + eff_gain_db;
            const double comp_db = std::max(0.0, expected_lin_dbm - pout_dbm);

            const double psat_scale = std::clamp(drain_f * drain_f, 0.05, 1.56);
            const double psat_w = std::max(dbm_to_watts(params.psat_dbm) * psat_scale, 1.0e-12);
            const double drive_norm = std::clamp(p_fund_w / psat_w, 1.0e-6, 2.0);

            const double hd2_dbc = std::min(-12.0, -42.0 + 10.0 * std::log10(drive_norm) + 3.5 * comp_db);
            const double hd3_dbc = std::min(-10.0, -34.0 + 20.0 * std::log10(drive_norm) + 4.0 * comp_db);
            p_hd2_w = p_fund_w * std::pow(10.0, hd2_dbc / 10.0);
            p_hd3_w = p_fund_w * std::pow(10.0, hd3_dbc / 10.0);

            const double acpr_dbc = std::min(-22.0, -42.0 + 16.0 * std::log10(drive_norm) + 4.0 * comp_db);
            const double adj_total_w = p_fund_w * std::pow(10.0, acpr_dbc / 10.0);
            const double density_scale = rbw / (adj_sigma_hz * std::sqrt(kTwoPi));
            p_adj_peak_w = std::min(adj_total_w, adj_total_w * density_scale);
        }
    }

    for (int32_t i = 0; i < n; ++i) {
        const double f = f_start + df * static_cast<double>(i);
        freqs[static_cast<std::size_t>(i)] = f;

        double pw = noise_floor_w;
        pw += p_fund_w * gaussian(f, f0, sigma_tone);
        pw += p_hd2_w * gaussian(f, 2.0 * f0, sigma_tone);
        pw += p_hd3_w * gaussian(f, 3.0 * f0, sigma_tone);
        pw += p_adj_peak_w * gaussian(f, f0 - adj_offset_hz, adj_sigma_hz);
        pw += p_adj_peak_w * gaussian(f, f0 + adj_offset_hz, adj_sigma_hz);

        double dbm = watts_to_dbm(pw);
        if (params.noise_sigma_db > 0.0) {
            dbm += sample_noise_db_locked();
        }
        trace[static_cast<std::size_t>(i)] = dbm;
    }

    return {std::move(freqs), std::move(trace)};
}

// -----------------------------------------------------------------------------
// Pro RF Physics (Wave 6)
// -----------------------------------------------------------------------------

double SharedBenchState::compute_enr_db_locked(double freq_hz) const noexcept {
    const double f_ghz = std::max(0.0, freq_hz) / 1.0e9;
    return noise_source.base_enr_db + noise_source.enr_slope_db_per_ghz * f_ghz;
}

double SharedBenchState::compute_noise_power_dbm_locked(double freq_hz, bool enr_on) const noexcept {
    const double rbw = std::clamp(spectrum.rbw_hz, 1.0, 100.0e6);
    const double g_dut_db = small_signal_gain_db_locked(freq_hz);
    const double g_dut_lin = std::pow(10.0, g_dut_db / 10.0);

    const DieVariation dv = compute_die_variation_locked();
    const double df_ghz = (freq_hz - params.center_freq_hz) / 1.0e9;
    const double nf_dut_db = std::max(0.5, 2.0 + 0.12 * df_ghz * df_ghz + dv.delta_nf_db);
    const double f_dut = std::pow(10.0, nf_dut_db / 10.0);
    const double f_rx = std::pow(10.0, kRxNfDb / 10.0);
    const double f_total = f_dut + (f_rx - 1.0) / std::max(g_dut_lin, 1.0e-9);

    const double enr_lin = enr_on ? std::pow(10.0, compute_enr_db_locked(freq_hz) / 10.0) : 0.0;
    const double noise_w = kBoltzmann * kRefTempK * rbw * g_dut_lin * (f_total + enr_lin);
    return watts_to_dbm(noise_w);
}

std::pair<std::vector<double>, std::vector<double>> SharedBenchState::compute_phase_noise_trace_locked(
    double carrier_hz,
    double start_off,
    double stop_off) const {
    (void)carrier_hz;
    constexpr std::size_t kNumPoints = 41U;
    const double f_lo = std::max(start_off, 10.0);
    const double f_hi = std::max(stop_off, f_lo * 10.0);
    const double log_lo = std::log10(f_lo);
    const double log_hi = std::log10(f_hi);

    std::vector<double> offsets;
    std::vector<double> dbc_hz;
    offsets.reserve(kNumPoints);
    dbc_hz.reserve(kNumPoints);

    for (std::size_t i = 0U; i < kNumPoints; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(kNumPoints - 1U);
        const double off = std::pow(10.0, log_lo + t * (log_hi - log_lo));
        double val = eval_phase_noise_leeson_dbc(off);
        if (params.noise_sigma_db > 0.0) {
            val += sample_noise_db_locked();
        }
        offsets.push_back(off);
        dbc_hz.push_back(val);
    }
    return {std::move(offsets), std::move(dbc_hz)};
}

std::array<Complex, 16> SharedBenchState::compute_vna_4port_s4_locked(double freq_hz) const noexcept {
    // Wideband differential amplifier gain (~18 dB at 2.4 GHz, >= 15 dB across 0.1-8 GHz for wideband TDR)
    const DieVariation dv = compute_die_variation_locked();
    const double wb_offset = (freq_hz - params.center_freq_hz) / 4.0e9;
    const double gain_db = params.nominal_gain_db - 1.5 * wb_offset * wb_offset + dv.delta_gain_db;
    const double f_ghz = freq_hz / 1.0e9;

    // Mixed-mode 4x4 matrix ordered (d1, d2, c1, c2)
    // Reflection discontinuity ~0.10 at 0.35 ns delay -> IFFT TDR bump ~61.1 Ohm (58-62 Ohm)
    const Complex sdd11 = std::polar(0.10, -kTwoPi * freq_hz * 0.35e-9);
    const Complex scc11 = std::polar(0.10, -kTwoPi * freq_hz * 0.35e-9);
    const Complex sdd22 = std::polar(0.12, -kTwoPi * freq_hz * 0.42e-9 - 0.30);
    const Complex scc22 = std::polar(0.18, -kTwoPi * freq_hz * 0.25e-9 + 0.50);

    const double phi_sdd21 = -kTwoPi * freq_hz * 0.35e-9 - std::atan(wb_offset);
    const Complex sdd21 = std::polar(db_to_lin_mag(gain_db), phi_sdd21);
    const Complex sdd12 = std::polar(db_to_lin_mag(gain_db - 36.0), phi_sdd21 - 0.40);
    const Complex scc21 = std::polar(db_to_lin_mag(-14.0), -kTwoPi * freq_hz * 0.30e-9 + 0.20);
    const Complex scc12 = std::polar(db_to_lin_mag(-24.0), -kTwoPi * freq_hz * 0.30e-9 - 0.20);

    // Realistic differential-to-common mode conversion well below -36 dB
    const double mc_db = std::min(-37.5, -44.0 + 0.75 * f_ghz);
    const Complex scd21 = std::polar(db_to_lin_mag(mc_db), -kTwoPi * freq_hz * 0.33e-9 + 0.60);
    const Complex sdc21 = std::polar(db_to_lin_mag(mc_db - 1.5), -kTwoPi * freq_hz * 0.33e-9 - 0.50);
    const Complex scd11 = std::polar(db_to_lin_mag(-46.0), -kTwoPi * freq_hz * 0.20e-9);
    const Complex sdc11 = scd11;
    const Complex scd12 = std::polar(db_to_lin_mag(-50.0), -kTwoPi * freq_hz * 0.33e-9);
    const Complex sdc12 = scd12;
    const Complex scd22 = std::polar(db_to_lin_mag(-45.0), -kTwoPi * freq_hz * 0.22e-9);
    const Complex sdc22 = scd22;

    // S_mm[r][c] with basis [d1, d2, c1, c2]
    const std::array<std::array<Complex, 4>, 4> s_mm = {{
        {{sdd11, sdd12, sdc11, sdc12}},
        {{sdd21, sdd22, sdc21, sdc22}},
        {{scd11, scd12, scc11, scc12}},
        {{scd21, scd22, scc21, scc22}}
    }};

    // Orthogonal mixed-mode transform M (M^T * M = I):
    //   d1 = (1,-1,0,0)/sqrt(2), d2 = (0,0,1,-1)/sqrt(2),
    //   c1 = (1, 1,0,0)/sqrt(2), c2 = (0,0,1, 1)/sqrt(2)
    constexpr double kInvSqrt2 = 0.70710678118654752440;
    constexpr std::array<std::array<double, 4>, 4> kM = {{
        {{ kInvSqrt2, -kInvSqrt2,  0.0,        0.0       }},
        {{ 0.0,        0.0,        kInvSqrt2, -kInvSqrt2 }},
        {{ kInvSqrt2,  kInvSqrt2,  0.0,        0.0       }},
        {{ 0.0,        0.0,        kInvSqrt2,  kInvSqrt2 }}
    }};

    // S_se = M^T * S_mm * M
    std::array<std::array<Complex, 4>, 4> tmp{};
    for (std::size_t r = 0U; r < 4U; ++r) {
        for (std::size_t c = 0U; c < 4U; ++c) {
            Complex acc{0.0, 0.0};
            for (std::size_t k = 0U; k < 4U; ++k) {
                acc += s_mm[r][k] * kM[k][c];
            }
            tmp[r][c] = acc;
        }
    }

    std::array<Complex, 16> se{};
    for (std::size_t r = 0U; r < 4U; ++r) {
        for (std::size_t c = 0U; c < 4U; ++c) {
            Complex acc{0.0, 0.0};
            for (std::size_t k = 0U; k < 4U; ++k) {
                acc += kM[k][r] * tmp[k][c];
            }
            se[r * 4U + c] = acc;
        }
    }
    return se;
}

std::pair<std::vector<double>, std::vector<double>> SharedBenchState::compute_scope_waveform_locked(
    int32_t channel) const {
    const int32_t n = std::clamp(scope.num_samples, 16, 16384);
    const double srate = std::max(scope.sample_rate_hz, 1.0);
    const double dt = 1.0 / srate;
    const double v_amp = 0.35 * std::max(scope.v_range, 0.1);

    constexpr int32_t kSamplesPerUi = 16;
    const int32_t num_syms = (n / kSamplesPerUi) + 3;

    // Deterministic PRBS-like bipolar symbol sequence per channel
    std::mt19937 local_rng(static_cast<uint32_t>(0x53434F50U + static_cast<uint32_t>(channel) * 1013U));
    std::vector<double> syms(static_cast<std::size_t>(num_syms), 1.0);
    for (int32_t k = 0; k < num_syms; ++k) {
        syms[static_cast<std::size_t>(k)] = ((local_rng() & 1U) != 0U) ? 1.0 : -1.0;
    }

    std::normal_distribution<double> noise_dist(0.0, 0.025 * v_amp);
    std::vector<double> time_s(static_cast<std::size_t>(n));
    std::vector<double> volts(static_cast<std::size_t>(n));

    for (int32_t i = 0; i < n; ++i) {
        const int32_t ui_idx = i / kSamplesPerUi;
        const double frac = static_cast<double>(i % kSamplesPerUi) / static_cast<double>(kSamplesPerUi);
        const double prev_sym = syms[static_cast<std::size_t>(ui_idx)];
        const double curr_sym = syms[static_cast<std::size_t>(ui_idx + 1)];

        // Raised-cosine edge transition over first 40% of UI + realistic mild ISI
        double level = curr_sym;
        if (frac < 0.40) {
            const double u = frac / 0.40;
            const double blend = 0.5 * (1.0 - std::cos(kPi * u));
            level = prev_sym + (curr_sym - prev_sym) * blend;
        }
        const double isi = 0.04 * prev_sym * std::exp(-3.0 * frac);
        time_s[static_cast<std::size_t>(i)] = static_cast<double>(i) * dt;
        volts[static_cast<std::size_t>(i)] = v_amp * (level + isi) + noise_dist(local_rng);
    }

    return {std::move(time_s), std::move(volts)};
}

std::vector<Complex> SharedBenchState::compute_iq_capture_locked(
    double center_hz,
    double srate,
    int32_t n_samples) const {
    (void)center_hz;
    (void)srate;
    const int32_t count = std::clamp(n_samples, 16, 16384);
    const int32_t qam_order = (awg.qam_order >= 4) ? awg.qam_order : 64;
    const auto tx_syms = cal::generate_qam_constellation(qam_order, static_cast<std::size_t>(count), 42U);

    // Deterministic thermal noise floor (~0.85% EVM) + Rapp PA AM/AM + AM/PM + 1-tap memory
    // Produces ~4.5% raw EVM that drops cleanly below 1.2% (< 1.8%) after Memory-Polynomial DPD
    std::mt19937 local_rng(0x49514450U);
    std::normal_distribution<double> awgn(0.0, 0.006);

    constexpr double kAsat = 2.35;
    constexpr double kSmooth = 2.0;
    const Complex kMemTap{0.025, -0.015};

    std::vector<Complex> rx;
    rx.reserve(tx_syms.size());
    for (std::size_t i = 0U; i < tx_syms.size(); ++i) {
        const Complex x = tx_syms[i];
        const Complex x_prev = (i > 0U) ? tx_syms[i - 1U] : Complex{0.0, 0.0};
        const Complex u = x + kMemTap * x_prev;

        const double r = std::abs(u);
        const double am_gain = 1.0 / std::pow(1.0 + std::pow(r / kAsat, 2.0 * kSmooth), 1.0 / (2.0 * kSmooth));
        const double am_pm_rad = 0.10 * (r * r) / (1.0 + 0.35 * r * r);
        const Complex y = u * am_gain * std::polar(1.0, am_pm_rad) + Complex{awgn(local_rng), awgn(local_rng)};
        rx.push_back(y);
    }
    return rx;
}

// Thread-safe public wrappers
double SharedBenchState::pin_path_loss_db(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return pin_path_loss_db_locked(freq_hz);
}

double SharedBenchState::pout_path_loss_db(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return pout_path_loss_db_locked(freq_hz);
}

cal::TouchstoneData SharedBenchState::generate_pin_cal_s2p(double f_start, double f_stop, int n) const {
    std::lock_guard<std::mutex> lock(mutex);
    return make_path_loss_s2p(params.pin_coupler_loss_db_base,
                              params.pin_coupler_slope_db_per_ghz,
                              0.45e-9,
                              0.056, // ~ -25 dB return loss
                              f_start,
                              f_stop,
                              n);
}

cal::TouchstoneData SharedBenchState::generate_pout_cal_s2p(double f_start, double f_stop, int n) const {
    std::lock_guard<std::mutex> lock(mutex);
    return make_path_loss_s2p(params.pout_attenuator_loss_db_base,
                              params.pout_attenuator_slope_db_per_ghz,
                              0.65e-9,
                              0.056, // ~ -25 dB return loss
                              f_start,
                              f_stop,
                              n);
}

double SharedBenchState::compute_pin_dut_dbm() const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_pin_dut_dbm_locked();
}

double SharedBenchState::compute_pout_dut_dbm() const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_pout_dut_dbm_locked();
}

double SharedBenchState::compute_pin_sensor_dbm() const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_pin_sensor_dbm_locked();
}

double SharedBenchState::compute_pout_sensor_dbm() const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_pout_sensor_dbm_locked();
}

BiasReading SharedBenchState::compute_bias_reading(int32_t channel) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_bias_reading_locked(channel);
}

cal::S2Matrix SharedBenchState::compute_true_dut_s2(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_true_dut_s2_locked(freq_hz);
}

cal::SoltErrorTerms SharedBenchState::vna_error_terms(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return vna_error_terms_locked(freq_hz);
}

cal::S2Matrix SharedBenchState::compute_vna_raw_s2(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_vna_raw_s2_locked(freq_hz);
}

std::pair<std::vector<double>, std::vector<double>> SharedBenchState::compute_spectrum_trace() const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_spectrum_trace_locked();
}

double SharedBenchState::compute_enr_db(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_enr_db_locked(freq_hz);
}

double SharedBenchState::compute_noise_power_dbm(double freq_hz, bool enr_on) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_noise_power_dbm_locked(freq_hz, enr_on);
}

std::pair<std::vector<double>, std::vector<double>> SharedBenchState::compute_phase_noise_trace(
    double carrier_hz,
    double start_off,
    double stop_off) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_phase_noise_trace_locked(carrier_hz, start_off, stop_off);
}

std::array<Complex, 16> SharedBenchState::compute_vna_4port_s4(double freq_hz) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_vna_4port_s4_locked(freq_hz);
}

std::pair<std::vector<double>, std::vector<double>> SharedBenchState::compute_scope_waveform(
    int32_t channel) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_scope_waveform_locked(channel);
}

std::vector<Complex> SharedBenchState::compute_iq_capture(
    double center_hz,
    double srate,
    int32_t n_samples) const {
    std::lock_guard<std::mutex> lock(mutex);
    return compute_iq_capture_locked(center_hz, srate, n_samples);
}

} // namespace rflab::sim
