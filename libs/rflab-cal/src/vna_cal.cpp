#include "rflab/cal/vna_cal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>

namespace rflab::cal {

namespace {

constexpr double kSingularityEps = 1e-15;
constexpr double kPivotEps = 1e-14;

bool is_finite_complex(const Complex& c) noexcept {
    return std::isfinite(c.real()) && std::isfinite(c.imag());
}

bool is_finite_s2(const S2Matrix& s) noexcept {
    return is_finite_complex(s.s11) && is_finite_complex(s.s21) &&
           is_finite_complex(s.s12) && is_finite_complex(s.s22);
}

bool is_finite_t2(const T2Matrix& t) noexcept {
    return is_finite_complex(t.t11) && is_finite_complex(t.t12) &&
           is_finite_complex(t.t21) && is_finite_complex(t.t22);
}

bool is_finite_solt_terms(const SoltErrorTerms& e) noexcept {
    return is_finite_complex(e.edf) && is_finite_complex(e.esf) &&
           is_finite_complex(e.erf) && is_finite_complex(e.elf) &&
           is_finite_complex(e.etf) && is_finite_complex(e.exf) &&
           is_finite_complex(e.edr) && is_finite_complex(e.esr) &&
           is_finite_complex(e.err) && is_finite_complex(e.elr) &&
           is_finite_complex(e.etr) && is_finite_complex(e.exr);
}

/// Solve a 3x3 complex linear system A * x = b using Gaussian elimination with partial pivoting.
bool solve_3x3_complex(std::array<std::array<Complex, 4>, 3> aug,
                       std::array<Complex, 3>& x_out) {
    for (std::size_t col = 0; col < 3U; ++col) {
        std::size_t pivot_row = col;
        double max_mag = std::abs(aug[col][col]);
        for (std::size_t r = col + 1U; r < 3U; ++r) {
            const double mag = std::abs(aug[r][col]);
            if (mag > max_mag) {
                max_mag = mag;
                pivot_row = r;
            }
        }
        if (!std::isfinite(max_mag) || max_mag <= kPivotEps) {
            return false;
        }
        if (pivot_row != col) {
            std::swap(aug[col], aug[pivot_row]);
        }

        const Complex pivot = aug[col][col];
        for (std::size_t r = col + 1U; r < 3U; ++r) {
            const Complex factor = aug[r][col] / pivot;
            aug[r][col] = Complex{0.0, 0.0};
            for (std::size_t c = col + 1U; c < 4U; ++c) {
                aug[r][c] -= factor * aug[col][c];
            }
        }
    }

    for (int row = 2; row >= 0; --row) {
        const auto r = static_cast<std::size_t>(row);
        Complex rhs = aug[r][3];
        for (std::size_t c = r + 1U; c < 3U; ++c) {
            rhs -= aug[r][c] * x_out[c];
        }
        if (std::abs(aug[r][r]) <= kPivotEps) {
            return false;
        }
        x_out[r] = rhs / aug[r][r];
        if (!is_finite_complex(x_out[r])) {
            return false;
        }
    }
    return true;
}

S2Matrix redheffer_star_unchecked(const S2Matrix& a, const S2Matrix& b, const Complex& denom) {
    return S2Matrix{
        a.s11 + (a.s12 * a.s21 * b.s11) / denom,
        (a.s21 * b.s21) / denom,
        (a.s12 * b.s12) / denom,
        b.s22 + (a.s22 * b.s12 * b.s21) / denom
    };
}

} // namespace

Result<T2Matrix> s_to_t(const S2Matrix& s) {
    if (!is_finite_s2(s)) {
        return Error::make(ErrorCode::InvalidArgument, "S2Matrix contains non-finite entries",
                           "s_to_t");
    }
    if (std::abs(s.s21) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Cannot convert S to T matrix: S21 is zero or near-singular",
                           "s_to_t");
    }
    const Complex delta_s = s.s11 * s.s22 - s.s21 * s.s12;
    return T2Matrix{
        -delta_s / s.s21,
         s.s11 / s.s21,
        -s.s22 / s.s21,
         Complex{1.0, 0.0} / s.s21
    };
}

Result<S2Matrix> t_to_s(const T2Matrix& t) {
    if (!is_finite_t2(t)) {
        return Error::make(ErrorCode::InvalidArgument, "T2Matrix contains non-finite entries",
                           "t_to_s");
    }
    if (std::abs(t.t22) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Cannot convert T to S matrix: t22 is zero or near-singular",
                           "t_to_s");
    }
    const Complex det_t = t.t11 * t.t22 - t.t12 * t.t21;
    return S2Matrix{
         t.t12 / t.t22,
         Complex{1.0, 0.0} / t.t22,
         det_t / t.t22,
        -t.t21 / t.t22
    };
}

T2Matrix mat_mul(const T2Matrix& a, const T2Matrix& b) {
    return T2Matrix{
        a.t11 * b.t11 + a.t12 * b.t21,
        a.t11 * b.t12 + a.t12 * b.t22,
        a.t21 * b.t11 + a.t22 * b.t21,
        a.t21 * b.t12 + a.t22 * b.t22
    };
}

Result<T2Matrix> mat_inv(const T2Matrix& m) {
    if (!is_finite_t2(m)) {
        return Error::make(ErrorCode::InvalidArgument, "T2Matrix contains non-finite entries",
                           "mat_inv");
    }
    const Complex det = m.t11 * m.t22 - m.t12 * m.t21;
    if (!is_finite_complex(det) || std::abs(det) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular 2x2 transfer matrix (determinant near zero)",
                           "mat_inv");
    }
    return T2Matrix{
         m.t22 / det,
        -m.t12 / det,
        -m.t21 / det,
         m.t11 / det
    };
}

Result<S2Matrix> cascade_s2(const S2Matrix& left, const S2Matrix& right) {
    if (!is_finite_s2(left) || !is_finite_s2(right)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "cascade_s2 received non-finite S-parameters",
                           "cascade_s2");
    }
    const Complex denom = Complex{1.0, 0.0} - left.s22 * right.s11;
    if (!is_finite_complex(denom) || std::abs(denom) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular junction denominator (1 - A22*B11 ~ 0) in cascade_s2",
                           "cascade_s2");
    }
    return redheffer_star_unchecked(left, right, denom);
}

S2Matrix apply_fixtures(const S2Matrix& fixture_in,
                        const S2Matrix& dut,
                        const S2Matrix& fixture_out) {
    const Complex d1 = Complex{1.0, 0.0} - fixture_in.s22 * dut.s11;
    const S2Matrix left_dut = redheffer_star_unchecked(fixture_in, dut, d1);
    const Complex d2 = Complex{1.0, 0.0} - left_dut.s22 * fixture_out.s11;
    return redheffer_star_unchecked(left_dut, fixture_out, d2);
}

Result<S2Matrix> deembed_fixtures(const S2Matrix& fixture_in,
                                  const S2Matrix& measured,
                                  const S2Matrix& fixture_out) {
    if (!is_finite_s2(fixture_in) || !is_finite_s2(measured) || !is_finite_s2(fixture_out)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "deembed_fixtures received non-finite S-parameters",
                           "deembed_fixtures");
    }

    auto t_in_res = s_to_t(fixture_in);
    if (!t_in_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Input fixture is singular (S21 ~ 0): " + t_in_res.error().message,
                           "deembed_fixtures");
    }
    auto t_in_inv_res = mat_inv(t_in_res.value());
    if (!t_in_inv_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Input fixture is non-invertible (S12 ~ 0)",
                           "deembed_fixtures");
    }

    auto t_out_res = s_to_t(fixture_out);
    if (!t_out_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Output fixture is singular (S21 ~ 0): " + t_out_res.error().message,
                           "deembed_fixtures");
    }
    auto t_out_inv_res = mat_inv(t_out_res.value());
    if (!t_out_inv_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Output fixture is non-invertible (S12 ~ 0)",
                           "deembed_fixtures");
    }

    auto deembed_mobius = [&]() -> Result<S2Matrix> {
        const Complex one{1.0, 0.0};
        const Complex dm1 = measured.s11 - fixture_in.s11;
        const Complex d1 = fixture_in.s22 * dm1 + fixture_in.s12 * fixture_in.s21;
        if (!is_finite_complex(d1) || std::abs(d1) <= kSingularityEps) {
            return Error::make(ErrorCode::CalibrationError,
                               "Singular input fixture Mobius denominator in deembed_fixtures",
                               "deembed_fixtures");
        }
        const Complex s11_d = dm1 / d1;

        const Complex dm2 = measured.s22 - fixture_out.s22;
        const Complex d2 = fixture_out.s11 * dm2 + fixture_out.s12 * fixture_out.s21;
        if (!is_finite_complex(d2) || std::abs(d2) <= kSingularityEps) {
            return Error::make(ErrorCode::CalibrationError,
                               "Singular output fixture Mobius denominator in deembed_fixtures",
                               "deembed_fixtures");
        }
        const Complex s22_d = dm2 / d2;

        const Complex den12 = fixture_in.s12 * fixture_out.s12;
        if (!is_finite_complex(den12) || std::abs(den12) <= kSingularityEps) {
            return Error::make(ErrorCode::CalibrationError,
                               "Singular reverse fixture transmission product in deembed_fixtures",
                               "deembed_fixtures");
        }
        const Complex den21 = fixture_in.s21 * fixture_out.s21;
        if (!is_finite_complex(den21) || std::abs(den21) <= kSingularityEps) {
            return Error::make(ErrorCode::CalibrationError,
                               "Singular forward fixture transmission product in deembed_fixtures",
                               "deembed_fixtures");
        }

        const Complex refl_factor =
            (one - fixture_in.s22 * s11_d) * (one - fixture_out.s11 * s22_d);
        const Complex s12_d = measured.s12 * refl_factor / den12;
        const Complex s21_d = measured.s21 * refl_factor / den21;

        const S2Matrix dut{s11_d, s21_d, s12_d, s22_d};
        if (!is_finite_s2(dut)) {
            return Error::make(ErrorCode::CalibrationError,
                               "Non-finite S-parameter produced in isolated deembed_fixtures",
                               "deembed_fixtures");
        }
        return dut;
    };

    // Exact Mobius de-embedding for isolated or near-zero S21 DUTs:
    // works even when det(fixture_in) == 0 or det(fixture_out) == 0 and avoids
    // catastrophic cancellation in S12 from dividing by near-zero measured.s21.
    const double s21_threshold =
        1.0e-10 * std::max(1.0, std::abs(fixture_in.s21 * fixture_out.s21));
    if (std::abs(measured.s21) <= s21_threshold) {
        return deembed_mobius();
    }

    // Standard T-matrix de-embedding for transmitting DUTs
    auto t_meas_res = s_to_t(measured);
    if (!t_meas_res) {
        return t_meas_res.error();
    }
    const T2Matrix t_dut = mat_mul(mat_mul(t_in_inv_res.value(), t_meas_res.value()),
                                   t_out_inv_res.value());
    if (std::abs(t_dut.t22) > kSingularityEps) {
        return t_to_s(t_dut);
    }

    return deembed_mobius();
}

Result<OsmErrorTerms> solve_osm_1port(double freq_hz,
                                      Complex m_open,
                                      Complex m_short,
                                      Complex m_load,
                                      Complex std_open,
                                      Complex std_short,
                                      Complex std_load) {
    if (!std::isfinite(freq_hz) ||
        !is_finite_complex(m_open) || !is_finite_complex(m_short) || !is_finite_complex(m_load) ||
        !is_finite_complex(std_open) || !is_finite_complex(std_short) || !is_finite_complex(std_load)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "OSM solver received non-finite frequency, standard, or measurement",
                           "solve_osm_1port");
    }

    // Linear system for each standard (Gamma_i, M_i):
    //   1 * e00 + (Gamma_i * M_i) * e11 - Gamma_i * delta_e = M_i
    const std::array<std::array<Complex, 4>, 3> aug = {{
        {Complex{1.0, 0.0}, std_open * m_open,   -std_open,  m_open},
        {Complex{1.0, 0.0}, std_short * m_short, -std_short, m_short},
        {Complex{1.0, 0.0}, std_load * m_load,   -std_load,  m_load}
    }};

    std::array<Complex, 3> sol{};
    if (!solve_3x3_complex(aug, sol)) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular OSM calibration system (standards or measurements not distinct)",
                           "solve_osm_1port");
    }

    OsmErrorTerms terms;
    terms.freq_hz = freq_hz;
    terms.e00 = sol[0];
    terms.e11 = sol[1];
    terms.delta_e = sol[2];

    if (std::abs(terms.reflection_tracking()) <= kPivotEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Degenerate OSM solution (reflection tracking e10*e01 ~ 0)",
                           "solve_osm_1port");
    }

    return terms;
}

Result<Complex> apply_osm_1port(const OsmErrorTerms& err, Complex s11_meas) {
    if (!is_finite_complex(s11_meas) || !is_finite_complex(err.e00) ||
        !is_finite_complex(err.e11) || !is_finite_complex(err.delta_e)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "OSM error correction received non-finite complex value",
                           "apply_osm_1port");
    }
    const Complex denom = err.e11 * s11_meas - err.delta_e;
    if (!is_finite_complex(denom) || std::abs(denom) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular denominator in 1-port OSM error correction",
                           "apply_osm_1port");
    }
    return (s11_meas - err.e00) / denom;
}

Complex forward_osm_1port(const OsmErrorTerms& err, Complex gamma_true) {
    const Complex denom = Complex{1.0, 0.0} - err.e11 * gamma_true;
    return (err.e00 - err.delta_e * gamma_true) / denom;
}

Result<SoltErrorTerms> solve_solt_2port(const SoltMeasurements& meas,
                                        Complex std_open,
                                        Complex std_short,
                                        Complex std_load) {
    if (!std::isfinite(meas.freq_hz) || !is_finite_s2(meas.thru) ||
        !is_finite_complex(meas.isol_s21) || !is_finite_complex(meas.isol_s12)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "SOLT solver received non-finite measurements",
                           "solve_solt_2port");
    }

    // 1. Port 1 3-term OSM -> edf, esf, erf
    auto p1_osm = solve_osm_1port(meas.freq_hz,
                                  meas.p1_open, meas.p1_short, meas.p1_load,
                                  std_open, std_short, std_load);
    if (!p1_osm) {
        return Error::make(ErrorCode::CalibrationError,
                           "Port-1 OSM solve failed: " + p1_osm.error().message,
                           "solve_solt_2port");
    }

    // 2. Port 2 3-term OSM -> edr, esr, err
    auto p2_osm = solve_osm_1port(meas.freq_hz,
                                  meas.p2_open, meas.p2_short, meas.p2_load,
                                  std_open, std_short, std_load);
    if (!p2_osm) {
        return Error::make(ErrorCode::CalibrationError,
                           "Port-2 OSM solve failed: " + p2_osm.error().message,
                           "solve_solt_2port");
    }

    SoltErrorTerms e;
    e.freq_hz = meas.freq_hz;

    e.edf = p1_osm.value().e00;
    e.esf = p1_osm.value().e11;
    e.erf = p1_osm.value().reflection_tracking();

    e.edr = p2_osm.value().e00;
    e.esr = p2_osm.value().e11;
    e.err = p2_osm.value().reflection_tracking();

    // 3. Isolation / crosstalk terms
    e.exf = meas.isol_s21;
    e.exr = meas.isol_s12;

    // 4. Load match from flush thru reflection measurements:
    //    elf = (S11m_thru - edf) / (esf * (S11m_thru - edf) + erf)
    //    elr = (S22m_thru - edr) / (esr * (S22m_thru - edr) + err)
    const Complex d_s11_thru = meas.thru.s11 - e.edf;
    const Complex elf_denom = e.esf * d_s11_thru + e.erf;
    if (!is_finite_complex(elf_denom) || std::abs(elf_denom) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular denominator solving forward load match elf",
                           "solve_solt_2port");
    }
    e.elf = d_s11_thru / elf_denom;

    const Complex d_s22_thru = meas.thru.s22 - e.edr;
    const Complex elr_denom = e.esr * d_s22_thru + e.err;
    if (!is_finite_complex(elr_denom) || std::abs(elr_denom) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular denominator solving reverse load match elr",
                           "solve_solt_2port");
    }
    e.elr = d_s22_thru / elr_denom;

    // 5. Transmission tracking from flush thru transmission measurements:
    //    etf = (S21m_thru - exf) * (1 - esf * elf)
    //    etr = (S12m_thru - exr) * (1 - esr * elr)
    e.etf = (meas.thru.s21 - e.exf) * (Complex{1.0, 0.0} - e.esf * e.elf);
    e.etr = (meas.thru.s12 - e.exr) * (Complex{1.0, 0.0} - e.esr * e.elr);

    if (!is_finite_complex(e.etf) || std::abs(e.etf) <= kPivotEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Degenerate forward transmission tracking etf ~ 0 (check thru connection)",
                           "solve_solt_2port");
    }
    if (!is_finite_complex(e.etr) || std::abs(e.etr) <= kPivotEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Degenerate reverse transmission tracking etr ~ 0 (check thru connection)",
                           "solve_solt_2port");
    }

    return e;
}

Result<S2Matrix> apply_solt_2port(const SoltErrorTerms& e, const S2Matrix& raw_meas) {
    if (!is_finite_s2(raw_meas) || !is_finite_solt_terms(e)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "apply_solt_2port received non-finite S-parameters or SOLT error terms",
                           "apply_solt_2port");
    }
    if (std::abs(e.erf) <= kSingularityEps || std::abs(e.etf) <= kSingularityEps ||
        std::abs(e.err) <= kSingularityEps || std::abs(e.etr) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "SOLT error terms contain zero tracking coefficient",
                           "apply_solt_2port");
    }

    // Normalized error-subtracted measurements:
    //   A = (S11m - edf) / erf
    //   B = (S21m - exf) / etf
    //   C = (S12m - exr) / etr
    //   E = (S22m - edr) / err
    const Complex A = (raw_meas.s11 - e.edf) / e.erf;
    const Complex B = (raw_meas.s21 - e.exf) / e.etf;
    const Complex C = (raw_meas.s12 - e.exr) / e.etr;
    const Complex E = (raw_meas.s22 - e.edr) / e.err;

    const Complex one{1.0, 0.0};
    const Complex term_f = one + e.esf * A;
    const Complex term_r = one + e.esr * E;
    const Complex bc = B * C;

    // Exact Rytting / Keysight 12-term common denominator:
    //   K = (1 + esf*A)*(1 + esr*E) - elf*elr*B*C
    const Complex K = term_f * term_r - e.elf * e.elr * bc;
    if (!is_finite_complex(K) || std::abs(K) <= kSingularityEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular denominator K in 12-term SOLT inverse correction",
                           "apply_solt_2port");
    }

    S2Matrix dut;
    dut.s11 = (A * term_r - e.elf * bc) / K;
    dut.s21 = (B * (one + (e.esr - e.elf) * E)) / K;
    dut.s12 = (C * (one + (e.esf - e.elr) * A)) / K;
    dut.s22 = (E * term_f - e.elr * bc) / K;

    if (!is_finite_s2(dut)) {
        return Error::make(ErrorCode::CalibrationError,
                           "Non-finite S-parameter produced by 12-term SOLT correction",
                           "apply_solt_2port");
    }
    return dut;
}

S2Matrix forward_solt_2port(const SoltErrorTerms& e, const S2Matrix& dut_true) {
    const Complex one{1.0, 0.0};
    const Complex delta_s = dut_true.s11 * dut_true.s22 - dut_true.s21 * dut_true.s12;

    // Forward error model (source at Port 1)
    const Complex df = one - e.esf * dut_true.s11 - e.elf * dut_true.s22 +
                       e.esf * e.elf * delta_s;

    // Reverse error model (source at Port 2)
    const Complex dr = one - e.elr * dut_true.s11 - e.esr * dut_true.s22 +
                       e.elr * e.esr * delta_s;

    S2Matrix meas;
    meas.s11 = e.edf + e.erf * (dut_true.s11 - e.elf * delta_s) / df;
    meas.s21 = e.exf + e.etf * dut_true.s21 / df;
    meas.s12 = e.exr + e.etr * dut_true.s12 / dr;
    meas.s22 = e.edr + e.err * (dut_true.s22 - e.elr * delta_s) / dr;
    return meas;
}

} // namespace rflab::cal
