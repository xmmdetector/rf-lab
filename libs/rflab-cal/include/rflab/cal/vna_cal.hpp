#pragma once

#include "rflab/cal/touchstone.hpp"
#include "rflab/core/result.hpp"
#include "rflab/core/types.hpp"

namespace rflab::cal {

/// 2x2 complex wave transfer (T-parameter) matrix using the standard Keysight / Pozar
/// Port-1-from-Port-2 cascade convention:
///
///   [ b1 ]   [ t11  t12 ] [ a2 ]
///   [ a1 ] = [ t21  t22 ] [ b2 ]
///
/// Cascade property: for Network A (left) connected to Network B (right),
///   T_cascade = T_A * T_B
///
/// Exact S <-> T relations (with Delta_S = S11*S22 - S21*S12):
///   t11 = -Delta_S / S21 = (S12*S21 - S11*S22) / S21
///   t12 =  S11 / S21
///   t21 = -S22 / S21
///   t22 =  1 / S21
///
///   S11 =  t12 / t22
///   S21 =  1 / t22
///   S12 = (t11*t22 - t12*t21) / t22
///   S22 = -t21 / t22
struct T2Matrix {
    Complex t11{1.0, 0.0};
    Complex t12{0.0, 0.0};
    Complex t21{0.0, 0.0};
    Complex t22{1.0, 0.0};
};

/// Convert 2-port S-parameters to wave transfer T-parameters (requires |S21| > 0).
[[nodiscard]] Result<T2Matrix> s_to_t(const S2Matrix& s);

/// Convert wave transfer T-parameters to 2-port S-parameters (requires |t22| > 0).
[[nodiscard]] Result<S2Matrix> t_to_s(const T2Matrix& t);

/// Exact 2x2 complex matrix multiplication: A * B.
[[nodiscard]] T2Matrix mat_mul(const T2Matrix& a, const T2Matrix& b);

/// Exact 2x2 complex matrix inverse (requires |det(m)| > 0).
[[nodiscard]] Result<T2Matrix> mat_inv(const T2Matrix& m);

/// Cascade two 2-port S-parameter blocks (`left` port 2 connected to `right` port 1)
/// using the exact Redheffer star product (works even when S21 == 0 or S12 == 0).
[[nodiscard]] Result<S2Matrix> cascade_s2(const S2Matrix& left, const S2Matrix& right);

/// De-embed input and output test fixtures from a measured 2-port S-matrix:
///   T_dut = inv(T_fixture_in) * T_measured * inv(T_fixture_out)
/// Also handles isolated DUTs (measured.s21 == 0) via inverse-fixture star product.
[[nodiscard]] Result<S2Matrix> deembed_fixtures(const S2Matrix& fixture_in,
                                                const S2Matrix& measured,
                                                const S2Matrix& fixture_out);

/// Forward fixture embedding model: cascade fixture_in -> dut -> fixture_out.
[[nodiscard]] S2Matrix apply_fixtures(const S2Matrix& fixture_in,
                                      const S2Matrix& dut,
                                      const S2Matrix& fixture_out);

/// 1-port 3-term OSM (Open-Short-Match) VNA error model:
///   e00     = Directivity
///   e11     = Source match
///   delta_e = e00 * e11 - e10*e01   (so reflection tracking e10*e01 = e00*e11 - delta_e)
///
/// Forward model:
///   S_meas = (e00 - delta_e * Gamma) / (1 - e11 * Gamma)
/// Exact inverse:
///   Gamma  = (S_meas - e00) / (e11 * S_meas - delta_e)
struct OsmErrorTerms {
    double freq_hz{0.0};
    Complex e00{0.0, 0.0};
    Complex e11{0.0, 0.0};
    Complex delta_e{0.0, 0.0};

    [[nodiscard]] Complex reflection_tracking() const noexcept {
        return e00 * e11 - delta_e;
    }
};

/// Solve 1-port 3-term OSM error terms from three known calibration standards (arbitrary complex Gamma).
[[nodiscard]] Result<OsmErrorTerms> solve_osm_1port(
    double freq_hz,
    Complex m_open,
    Complex m_short,
    Complex m_load,
    Complex std_open = {1.0, 0.0},
    Complex std_short = {-1.0, 0.0},
    Complex std_load = {0.0, 0.0});

/// Apply 1-port OSM error correction to raw measured S11 to recover true DUT Gamma.
[[nodiscard]] Result<Complex> apply_osm_1port(const OsmErrorTerms& err, Complex s11_meas);

/// Forward 1-port OSM error model mapping true DUT Gamma to raw VNA measurement.
[[nodiscard]] Complex forward_osm_1port(const OsmErrorTerms& err, Complex gamma_true);

/// 2-port 12-term SOLT (Short-Open-Load-Thru) VNA error model (Rytting / Keysight convention).
///
/// Forward terms (source driving Port 1):
///   edf: Port-1 directivity,     esf: Port-1 source match,  erf: Port-1 reflection tracking
///   elf: Port-2 load match,      etf: forward transmission tracking, exf: forward isolation
///
/// Reverse terms (source driving Port 2):
///   edr: Port-2 directivity,     esr: Port-2 source match,  err: Port-2 reflection tracking
///   elr: Port-1 load match,      etr: reverse transmission tracking, exr: reverse isolation
struct SoltErrorTerms {
    double freq_hz{0.0};
    Complex edf{0.0, 0.0}, esf{0.0, 0.0}, erf{1.0, 0.0}, elf{0.0, 0.0}, etf{1.0, 0.0}, exf{0.0, 0.0};
    Complex edr{0.0, 0.0}, esr{0.0, 0.0}, err{1.0, 0.0}, elr{0.0, 0.0}, etr{1.0, 0.0}, exr{0.0, 0.0};
};

/// Raw calibration standard measurements at a single frequency for 2-port 12-term SOLT calibration.
/// `thru` represents an ideal flush thru (S11=S22=0, S21=S12=1).
/// `isol_s21` and `isol_s12` default to 0 (isolation omitted).
struct SoltMeasurements {
    double freq_hz{0.0};
    Complex p1_open{0.0, 0.0}, p1_short{0.0, 0.0}, p1_load{0.0, 0.0};
    Complex p2_open{0.0, 0.0}, p2_short{0.0, 0.0}, p2_load{0.0, 0.0};
    S2Matrix thru{};
    Complex isol_s21{0.0, 0.0}, isol_s12{0.0, 0.0};
};

/// Solve all 12 SOLT error terms from Port-1 OSM, Port-2 OSM, Flush Thru, and optional Isolation.
[[nodiscard]] Result<SoltErrorTerms> solve_solt_2port(
    const SoltMeasurements& meas,
    Complex std_open = {1.0, 0.0},
    Complex std_short = {-1.0, 0.0},
    Complex std_load = {0.0, 0.0});

/// Apply exact 12-term SOLT inverse correction to raw 2-port VNA measurements.
[[nodiscard]] Result<S2Matrix> apply_solt_2port(const SoltErrorTerms& e, const S2Matrix& raw_meas);

/// Exact 12-term SOLT forward error model mapping true DUT S-parameters to raw VNA measurements.
/// Satisfies apply_solt_2port(e, forward_solt_2port(e, S)) == S to IEEE-754 double precision.
[[nodiscard]] S2Matrix forward_solt_2port(const SoltErrorTerms& e, const S2Matrix& dut_true);

} // namespace rflab::cal
