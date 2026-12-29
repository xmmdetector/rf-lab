#pragma once

#include "rflab/cal/touchstone.hpp"
#include "rflab/cal/vna_cal.hpp"
#include "rflab/core/measurement_types.hpp"
#include "rflab/core/result.hpp"
#include "rflab/core/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rflab::cal {

// ---------------------------------------------------------------------------
// Noise Figure Y-Factor & Friis 2nd-Stage De-embedding
// ---------------------------------------------------------------------------

/// Compute Noise Figure (dB) via the IEEE / Keysight Y-factor method.
/// Reference temperature is T0 = 290.0 K; supports non-290 K ambient cold load temperature.
[[nodiscard]] Result<double> compute_nf_yfactor_db(double enr_db,
                                                   double p_hot_dbm,
                                                   double p_cold_dbm,
                                                   double t_cold_k = 290.0);

/// De-embed receiver (2nd-stage) Noise Figure from total cascaded NF using Friis' formula:
///   F_dut = F_total - (F_rx - 1) / G_dut
[[nodiscard]] Result<double> deembed_friis_nf_db(double nf_total_db,
                                                 double rx_nf_db,
                                                 double dut_gain_db);

// ---------------------------------------------------------------------------
// Two-Tone IMD3 / OIP3 / IIP3 / SFDR
// ---------------------------------------------------------------------------

/// Compute two-tone intermodulation metrics (IMD3 in negative dBc, OIP3, IIP3, and 3rd-order SFDR).
[[nodiscard]] Imd3Point compute_imd3_metrics(double center_hz,
                                             double spacing_hz,
                                             double pin_per_tone_dbm,
                                             double p_fund_low_dbm,
                                             double p_fund_high_dbm,
                                             double p_im3_low_dbm,
                                             double p_im3_high_dbm,
                                             double noise_floor_dbm = -115.0);

// ---------------------------------------------------------------------------
// Phase Noise Jitter Integration
// ---------------------------------------------------------------------------

struct PhaseNoiseSummary {
    double integrated_rad{0.0};
    double integrated_deg{0.0};
    double rms_jitter_s{0.0};
    double rms_jitter_fs{0.0};
};

/// Integrate SSB phase noise L(f) [dBc/Hz] over [f_start_hz, f_stop_hz] using exact
/// piecewise power-law integration on log-frequency / linear L(f), and convert to RMS jitter.
[[nodiscard]] Result<PhaseNoiseSummary> integrate_phase_noise(
    const std::vector<PhaseNoisePoint>& pts,
    double carrier_hz,
    double f_start_hz,
    double f_stop_hz);

// ---------------------------------------------------------------------------
// 4-Port Mixed-Mode S-Parameters & Touchstone .s4p Serialization
// ---------------------------------------------------------------------------

/// Transform a row-major 4x4 single-ended S-matrix into standard mixed-mode S-parameters
/// for differential port 1 = pair (1, 2) and differential port 2 = pair (3, 4).
[[nodiscard]] Vna4PortPoint compute_mixed_mode_s4(double freq_hz,
                                                  const std::array<Complex, 16>& se_row_major);

/// Serialize a 4-port VNA sweep result into Touchstone v1.1 .s4p format (Hz, S, RI).
[[nodiscard]] std::string serialize_s4p(const Vna4PortResult& res);

// ---------------------------------------------------------------------------
// 2-Port TRL (Thru-Reflect-Line) Calibration Solver
// ---------------------------------------------------------------------------

struct TrlCalResult {
    double freq_hz{0.0};
    Complex gamma_l_exp{};
    S2Matrix error_a{};
    S2Matrix error_b{};
};

/// Solve 8-term 2-port TRL calibration from measured flush Thru, symmetric unknown Reflect,
/// and matched Line standards. `reflect_phase_sign` disambiguates the square-root branch
/// (-1.0 for Short-like reflect with Re(Gamma_R) < 0; +1.0 for Open-like reflect with Re(Gamma_R) > 0).
[[nodiscard]] Result<TrlCalResult> solve_trl_2port(double freq_hz,
                                                   const S2Matrix& thru_m,
                                                   const S2Matrix& reflect_m,
                                                   const S2Matrix& line_m,
                                                   double reflect_phase_sign = -1.0);

/// Apply a solved 2-port TRL calibration to raw measured DUT S-parameters.
[[nodiscard]] Result<S2Matrix> apply_trl_2port(const TrlCalResult& cal,
                                               const S2Matrix& raw_dut);

// ---------------------------------------------------------------------------
// IFFT Time-Domain Reflectometry (TDR)
// ---------------------------------------------------------------------------

/// Compute step-response TDR trace rho(t) and impedance profile Z(t) = Z0*(1+rho)/(1-rho)
/// from frequency-domain S11 via Hermitian-symmetric Hann-windowed radix-2 IFFT.
[[nodiscard]] std::vector<TdrPoint> compute_tdr_from_s11(
    const std::vector<double>& freqs_hz,
    const std::vector<Complex>& s11,
    double z0_ohms = 50.0,
    double velocity_factor = 0.695);

// ---------------------------------------------------------------------------
// QAM Constellation, EVM / MER & Memory-Polynomial DPD
// ---------------------------------------------------------------------------

/// Generate deterministic square QAM (4/16/64/256-QAM) symbols normalized to unit average power.
[[nodiscard]] std::vector<Complex> generate_qam_constellation(int32_t qam_order,
                                                              std::size_t num_symbols,
                                                              uint32_t seed = 42);

struct EvmSummary {
    double rms_evm_pct{0.0};
    double mer_db{0.0};
};

/// Compute RMS EVM (%) and Modulation Error Ratio (dB) with unbiased 1-tap complex gain/phase alignment.
[[nodiscard]] EvmSummary compute_evm_mer(const std::vector<Complex>& ref_syms,
                                         const std::vector<Complex>& rx_syms);

/// Fit an odd-order memory-polynomial Digital Pre-Distortion (DPD) model via Indirect Learning
/// Architecture (complex least squares with Tikhonov stabilization).
[[nodiscard]] std::vector<Complex> fit_memory_poly_dpd(const std::vector<Complex>& tx_in,
                                                       const std::vector<Complex>& pa_out,
                                                       int32_t odd_order = 5,
                                                       int32_t memory_depth = 2);

/// Apply fitted memory-polynomial DPD coefficients to an input complex baseband symbol stream.
[[nodiscard]] std::vector<Complex> apply_memory_poly_dpd(const std::vector<Complex>& tx_in,
                                                         const std::vector<Complex>& coeffs,
                                                         int32_t odd_order = 5,
                                                         int32_t memory_depth = 2);

// ---------------------------------------------------------------------------
// Load-Pull Smith Chart Contours
// ---------------------------------------------------------------------------

/// Interpolate smooth closed Smith Chart contour rings around optimal Gamma for constant
/// PAE, Pout, or Gain levels.
[[nodiscard]] std::vector<LoadPullContour> build_load_pull_contours(
    const std::vector<LoadPullPoint>& pts,
    const std::string& metric,
    const std::vector<double>& levels,
    int32_t angular_bins = 48);

} // namespace rflab::cal
