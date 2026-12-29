#pragma once

#include "rflab/core/result.hpp"
#include "rflab/core/types.hpp"

#include <cstdint>
#include <vector>

namespace rflab::cal {

/// Power amplifier gain compression metrics extracted from a Pin-vs-Pout sweep.
struct CompressionSummary {
    double small_signal_gain_db{0.0};
    double p1db_in_dbm{0.0};
    double p1db_out_dbm{0.0};
    bool p1db_found{false};
    double p3db_in_dbm{0.0};
    double p3db_out_dbm{0.0};
    bool p3db_found{false};
    double psat_dbm{0.0};
};

/// Extract small-signal gain, linearly interpolated P1dB / P3dB compression points,
/// and saturated output power (Psat) from a Pin-vs-Pout sweep (in dBm).
[[nodiscard]] CompressionSummary extract_compression(const std::vector<double>& pin_dbm,
                                                     const std::vector<double>& pout_dbm);

/// Compute Power-Added Efficiency (PAE) in percent:
///   PAE (%) = 100 * duty_cycle * (Pout_W - Pin_W) / Pdc_W
/// where pin_dbm / pout_dbm are pulse-top (or CW when duty_cycle == 1.0) RF powers
/// and p_dc_watts is average DC supply power.
/// Returns 0.0 when p_dc_watts <= 0 or inputs are invalid.
[[nodiscard]] double compute_pae_pct(double pin_dbm,
                                     double pout_dbm,
                                     double p_dc_watts,
                                     double duty_cycle = 1.0);

/// Compute Drain Efficiency in percent:
///   eta_D (%) = 100 * duty_cycle * Pout_W / Pdc_W
/// where pout_dbm is pulse-top (or CW when duty_cycle == 1.0) RF output power
/// and p_dc_watts is average DC supply power.
/// Returns 0.0 when p_dc_watts <= 0 or inputs are invalid.
[[nodiscard]] double compute_drain_eff_pct(double pout_dbm,
                                           double p_dc_watts,
                                           double duty_cycle = 1.0);

/// Compute Voltage Standing Wave Ratio: VSWR = (1 + |gamma|) / (1 - |gamma|).
/// Returns +infinity when |gamma| >= 1.
[[nodiscard]] double compute_vswr(const Complex& gamma);

/// Compute Return Loss in positive dB for passive devices: RL_dB = -20 * log10(|gamma|).
/// (e.g. |gamma| = 0.1 -> +20.0 dB; |gamma| = 1.0 -> 0.0 dB; |gamma| = 0 -> +300.0 dB).
[[nodiscard]] double compute_return_loss_db(const Complex& gamma);

/// Adjacent Channel Power Ratio (ACPR) metrics integrated from a spectrum trace.
/// acpr_lower_dbc / acpr_upper_dbc use standard negative-dBc convention:
///   acpr_dbc = P_adj_dBm - P_main_dBm (e.g., -45.0 dBc).
struct AcprMetrics {
    double main_power_dbm{-150.0};
    double lower_adj_dbm{-150.0};
    double upper_adj_dbm{-150.0};
    double acpr_lower_dbc{0.0};
    double acpr_upper_dbc{0.0};
};

/// Integrate linear channel power in main, lower-adjacent, and upper-adjacent channels
/// from a spectrum analyzer trace (freqs_hz, power_dbm).
[[nodiscard]] Result<AcprMetrics> compute_acpr(const std::vector<double>& freqs_hz,
                                               const std::vector<double>& power_dbm,
                                               double center_hz,
                                               double main_bw_hz,
                                               double adj_offset_hz,
                                               double adj_bw_hz);

/// Single harmonic peak extracted from a spectrum trace.
/// dbc = power_dbm - fundamental_power_dbm (0.0 for order 1; negative for suppressed harmonics).
struct HarmonicEntry {
    int32_t order{1};
    double freq_hz{0.0};
    double power_dbm{-150.0};
    double dbc{0.0};
};

/// Extract peak powers for harmonics n = 1 .. max_order by searching within
/// [n * fundamental_hz - search_window_hz, n * fundamental_hz + search_window_hz].
/// Orders with no trace samples inside their search window are omitted.
[[nodiscard]] std::vector<HarmonicEntry> extract_harmonics(
    const std::vector<double>& freqs_hz,
    const std::vector<double>& power_dbm,
    double fundamental_hz,
    int max_order = 5,
    double search_window_hz = 2e6);

} // namespace rflab::cal
