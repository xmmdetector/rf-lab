#include "rflab/cal/pro_rf_math.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <numeric>
#include <random>
#include <sstream>
#include <utility>
#include <vector>

namespace rflab::cal {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr double kRefTempK = 290.0;
constexpr double kSpeedOfLightMps = 299792458.0;
constexpr double kEps = 1e-14;

bool is_finite_complex(const Complex& c) noexcept {
    return std::isfinite(c.real()) && std::isfinite(c.imag());
}

bool is_finite_s2(const S2Matrix& s) noexcept {
    return is_finite_complex(s.s11) && is_finite_complex(s.s21) &&
           is_finite_complex(s.s12) && is_finite_complex(s.s22);
}

/// Extract a unit-normalized eigenvector of a 2x2 complex matrix M for eigenvalue `lam`.
std::array<Complex, 2> eigenvector_2x2(const T2Matrix& m, const Complex& lam) {
    // Nullspace of (M - lam * I):
    // Row 0 -> [-m12, m11 - lam], Row 1 -> [m22 - lam, -m21]
    const std::array<Complex, 2> cand0{-m.t12, m.t11 - lam};
    const std::array<Complex, 2> cand1{m.t22 - lam, -m.t21};

    const double norm0 = std::norm(cand0[0]) + std::norm(cand0[1]);
    const double norm1 = std::norm(cand1[0]) + std::norm(cand1[1]);

    const auto& best = (norm0 >= norm1) ? cand0 : cand1;
    const double mag = std::sqrt(std::max(norm0, norm1));
    if (mag <= kEps) {
        return {Complex{1.0, 0.0}, Complex{0.0, 0.0}};
    }
    return {best[0] / mag, best[1] / mag};
}

/// In-place radix-2 Cooley-Tukey inverse FFT (normalized by 1/N).
void radix2_ifft(std::vector<Complex>& buf) {
    const std::size_t n = buf.size();
    if (n <= 1U) {
        return;
    }

    // Bit-reversal permutation
    for (std::size_t i = 1U, j = 0U; i < n; ++i) {
        std::size_t bit = n >> 1U;
        for (; (j & bit) != 0U; bit >>= 1U) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(buf[i], buf[j]);
        }
    }

    // Iterative butterfly stages (positive angle for inverse DFT)
    for (std::size_t len = 2U; len <= n; len <<= 1U) {
        const double angle = kTwoPi / static_cast<double>(len);
        const Complex wlen{std::cos(angle), std::sin(angle)};
        const std::size_t half = len >> 1U;
        for (std::size_t i = 0U; i < n; i += len) {
            Complex w{1.0, 0.0};
            for (std::size_t j = 0U; j < half; ++j) {
                const Complex u = buf[i + j];
                const Complex v = buf[i + j + half] * w;
                buf[i + j] = u + v;
                buf[i + j + half] = u - v;
                w *= wlen;
            }
        }
    }

    const double inv_n = 1.0 / static_cast<double>(n);
    for (Complex& c : buf) {
        c *= inv_n;
    }
}

/// Solve an N x N complex linear system A * x = b using Gaussian elimination with partial pivoting.
bool solve_complex_linear_system(std::vector<std::vector<Complex>> a,
                                 std::vector<Complex> b,
                                 std::vector<Complex>& x_out) {
    const std::size_t n = b.size();
    if (n == 0U || a.size() != n) {
        return false;
    }
    for (const auto& row : a) {
        if (row.size() != n) {
            return false;
        }
    }

    for (std::size_t col = 0U; col < n; ++col) {
        std::size_t pivot_row = col;
        double max_mag = std::abs(a[col][col]);
        for (std::size_t r = col + 1U; r < n; ++r) {
            const double mag = std::abs(a[r][col]);
            if (mag > max_mag) {
                max_mag = mag;
                pivot_row = r;
            }
        }
        if (!std::isfinite(max_mag) || max_mag <= 1e-15) {
            return false;
        }
        if (pivot_row != col) {
            std::swap(a[col], a[pivot_row]);
            std::swap(b[col], b[pivot_row]);
        }

        const Complex pivot = a[col][col];
        for (std::size_t r = col + 1U; r < n; ++r) {
            const Complex factor = a[r][col] / pivot;
            a[r][col] = Complex{0.0, 0.0};
            for (std::size_t c = col + 1U; c < n; ++c) {
                a[r][c] -= factor * a[col][c];
            }
            b[r] -= factor * b[col];
        }
    }

    x_out.assign(n, Complex{0.0, 0.0});
    for (std::size_t rev = 0U; rev < n; ++rev) {
        const std::size_t r = n - 1U - rev;
        Complex rhs = b[r];
        for (std::size_t c = r + 1U; c < n; ++c) {
            rhs -= a[r][c] * x_out[c];
        }
        if (std::abs(a[r][r]) <= 1e-15) {
            return false;
        }
        x_out[r] = rhs / a[r][r];
        if (!is_finite_complex(x_out[r])) {
            return false;
        }
    }
    return true;
}

int32_t sanitize_odd_order(int32_t odd_order) noexcept {
    if (odd_order < 1) {
        return 1;
    }
    return ((odd_order % 2) == 0) ? (odd_order - 1) : odd_order;
}

int32_t sanitize_memory_depth(int32_t memory_depth) noexcept {
    return (memory_depth < 0) ? 0 : memory_depth;
}

double extract_load_pull_metric(const LoadPullPoint& p, const std::string& metric) noexcept {
    using detail::iequals_ascii;
    if (iequals_ascii(metric, "pout") || iequals_ascii(metric, "pout_dbm")) {
        return p.pout_dbm;
    }
    if (iequals_ascii(metric, "gain") || iequals_ascii(metric, "gain_db")) {
        return p.gain_db;
    }
    return p.pae_pct;
}

} // namespace

// ---------------------------------------------------------------------------
// Noise Figure Y-Factor & Friis 2nd-Stage De-embedding
// ---------------------------------------------------------------------------

Result<double> compute_nf_yfactor_db(double enr_db,
                                     double p_hot_dbm,
                                     double p_cold_dbm,
                                     double t_cold_k) {
    if (!std::isfinite(enr_db) || !std::isfinite(p_hot_dbm) ||
        !std::isfinite(p_cold_dbm) || !std::isfinite(t_cold_k)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Noise figure Y-factor inputs must be finite",
                           "compute_nf_yfactor_db");
    }
    if (t_cold_k <= 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Cold load temperature t_cold_k must be positive",
                           "compute_nf_yfactor_db");
    }
    const double y_db = p_hot_dbm - p_cold_dbm;
    if (y_db <= 0.0) {
        return Error::make(ErrorCode::CalibrationError,
                           "Hot noise power must exceed cold noise power (Y-factor <= 1)",
                           "compute_nf_yfactor_db");
    }

    const double enr_lin = std::pow(10.0, enr_db / 10.0);
    const double y_lin = std::pow(10.0, y_db / 10.0);
    if (!std::isfinite(enr_lin) || !std::isfinite(y_lin) || (y_lin - 1.0) <= kEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Degenerate Y-factor or ENR value",
                           "compute_nf_yfactor_db");
    }

    // Exact IEEE / Keysight AN 57-1 Y-factor equation with ambient cold temperature correction:
    //   F = (ENR - Y * (T_cold / T0 - 1)) / (Y - 1)
    // Reduces identically to ENR / (Y - 1) when T_cold == 290 K.
    const double f_lin = (enr_lin - y_lin * (t_cold_k / kRefTempK - 1.0)) / (y_lin - 1.0);
    if (!std::isfinite(f_lin) || f_lin <= 0.0) {
        return Error::make(ErrorCode::CalibrationError,
                           "Y-factor calculation produced non-positive linear noise factor",
                           "compute_nf_yfactor_db");
    }

    return 10.0 * std::log10(f_lin);
}

Result<double> deembed_friis_nf_db(double nf_total_db,
                                   double rx_nf_db,
                                   double dut_gain_db) {
    if (!std::isfinite(nf_total_db) || !std::isfinite(rx_nf_db) || !std::isfinite(dut_gain_db)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Friis de-embedding inputs must be finite",
                           "deembed_friis_nf_db");
    }

    const double f_total = std::pow(10.0, nf_total_db / 10.0);
    const double f_rx = std::pow(10.0, rx_nf_db / 10.0);
    const double g_dut = std::pow(10.0, dut_gain_db / 10.0);
    if (!std::isfinite(f_total) || !std::isfinite(f_rx) || !std::isfinite(g_dut) || g_dut <= 1e-30) {
        return Error::make(ErrorCode::CalibrationError,
                           "Invalid linear noise factor or DUT gain in Friis de-embedding",
                           "deembed_friis_nf_db");
    }

    const double f_dut = f_total - (f_rx - 1.0) / g_dut;
    if (!std::isfinite(f_dut) || f_dut <= 0.0) {
        return Error::make(ErrorCode::CalibrationError,
                           "Friis 2nd-stage de-embedding yielded non-positive DUT noise factor",
                           "deembed_friis_nf_db");
    }

    return 10.0 * std::log10(f_dut);
}

// ---------------------------------------------------------------------------
// Two-Tone IMD3 / OIP3 / IIP3 / SFDR
// ---------------------------------------------------------------------------

Imd3Point compute_imd3_metrics(double center_hz,
                               double spacing_hz,
                               double pin_per_tone_dbm,
                               double p_fund_low_dbm,
                               double p_fund_high_dbm,
                               double p_im3_low_dbm,
                               double p_im3_high_dbm,
                               double noise_floor_dbm) {
    Imd3Point pt;
    pt.center_freq_hz = center_hz;
    pt.tone_spacing_hz = spacing_hz;
    pt.pin_per_tone_dbm = pin_per_tone_dbm;
    pt.p_fund_low_dbm = p_fund_low_dbm;
    pt.p_fund_high_dbm = p_fund_high_dbm;
    pt.p_im3_low_dbm = p_im3_low_dbm;
    pt.p_im3_high_dbm = p_im3_high_dbm;

    const double p_fund_avg = 0.5 * (p_fund_low_dbm + p_fund_high_dbm);
    const double p_im3_worst = std::max(p_im3_low_dbm, p_im3_high_dbm);

    // Negative dBc relative to fundamental tone power (consistent with ACPR & harmonics)
    pt.imd3_dbc = p_im3_worst - p_fund_avg;
    const double delta_db = p_fund_avg - p_im3_worst;

    pt.oip3_dbm = p_fund_avg + 0.5 * delta_db;
    const double gain_db = p_fund_avg - pin_per_tone_dbm;
    pt.iip3_dbm = pt.oip3_dbm - gain_db;
    pt.sfdr_db = std::max(0.0, (2.0 / 3.0) * (pt.oip3_dbm - noise_floor_dbm));
    return pt;
}

// ---------------------------------------------------------------------------
// Phase Noise Jitter Integration
// ---------------------------------------------------------------------------

Result<PhaseNoiseSummary> integrate_phase_noise(const std::vector<PhaseNoisePoint>& pts,
                                                double carrier_hz,
                                                double f_start_hz,
                                                double f_stop_hz) {
    if (!std::isfinite(carrier_hz) || carrier_hz <= 0.0 ||
        !std::isfinite(f_start_hz) || f_start_hz <= 0.0 ||
        !std::isfinite(f_stop_hz) || f_stop_hz <= f_start_hz) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid carrier frequency or integration limits for phase noise",
                           "integrate_phase_noise");
    }

    std::vector<PhaseNoisePoint> sorted;
    sorted.reserve(pts.size());
    for (const auto& p : pts) {
        if (std::isfinite(p.offset_hz) && p.offset_hz > 0.0 && std::isfinite(p.dbc_per_hz)) {
            sorted.push_back(p);
        }
    }
    if (sorted.size() < 2U) {
        return Error::make(ErrorCode::InvalidArgument,
                           "At least 2 valid phase noise points are required for integration",
                           "integrate_phase_noise");
    }

    std::sort(sorted.begin(), sorted.end(), [](const PhaseNoisePoint& a, const PhaseNoisePoint& b) {
        return a.offset_hz < b.offset_hz;
    });

    const double eff_start = std::max(f_start_hz, sorted.front().offset_hz);
    const double eff_stop = std::min(f_stop_hz, sorted.back().offset_hz);
    if (eff_start >= eff_stop) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Phase noise dataset does not overlap [f_start_hz, f_stop_hz]",
                           "integrate_phase_noise");
    }

    // Exact piecewise power-law integral of linear SSB phase noise L(f) = 10^(L_dBc(f)/10)
    // across segments where L_dBc(f) is linear in log10(f):
    //   L(f) = L_a * (f / f_a)^alpha
    //   integral_{u1}^{u2} L(f) df = (L(u2)*u2 - L(u1)*u1) / (alpha + 1)
    //   with exact continuous limit L(u1)*u1*ln(u2/u1) as alpha -> -1 (1/f flicker noise).
    double integral_ssb = 0.0;
    for (std::size_t i = 0U; i + 1U < sorted.size(); ++i) {
        const double fa = sorted[i].offset_hz;
        const double fb = sorted[i + 1U].offset_hz;
        if (fb <= fa) {
            continue;
        }
        const double u1 = std::max(fa, eff_start);
        const double u2 = std::min(fb, eff_stop);
        if (u2 <= u1) {
            continue;
        }

        const double la_db = sorted[i].dbc_per_hz;
        const double lb_db = sorted[i + 1U].dbc_per_hz;
        const double log10_span = std::log10(fb / fa);
        const double slope_db_per_dec = (lb_db - la_db) / log10_span;
        const double alpha = slope_db_per_dec / 10.0;

        const double l1_db = la_db + slope_db_per_dec * std::log10(u1 / fa);
        const double l2_db = la_db + slope_db_per_dec * std::log10(u2 / fa);
        const double l1 = std::pow(10.0, l1_db / 10.0);
        const double l2 = std::pow(10.0, l2_db / 10.0);

        const double delta = alpha + 1.0;
        const double ln_ratio = std::log(u2 / u1);
        const double x = delta * ln_ratio;

        double seg_area = 0.0;
        if (std::abs(x) < 1e-6) {
            // Exact Taylor expansion of (exp(x) - 1) / x around x = 0
            const double poly = 1.0 + x * (0.5 + x * (1.0 / 6.0 + x * (1.0 / 24.0)));
            seg_area = l1 * u1 * ln_ratio * poly;
        } else if (std::abs(x) < 1.0) {
            seg_area = l1 * u1 * (std::expm1(x) / delta);
        } else {
            seg_area = (l2 * u2 - l1 * u1) / delta;
        }

        if (seg_area > 0.0 && std::isfinite(seg_area)) {
            integral_ssb += seg_area;
        }
    }

    PhaseNoiseSummary out;
    // Double-sided phase variance: sigma_phi^2 = 2 * integral L(f) df
    out.integrated_rad = std::sqrt(std::max(0.0, 2.0 * integral_ssb));
    out.integrated_deg = out.integrated_rad * kRadToDeg;
    out.rms_jitter_s = out.integrated_rad / (kTwoPi * carrier_hz);
    out.rms_jitter_fs = out.rms_jitter_s * 1e15;
    return out;
}

// ---------------------------------------------------------------------------
// 4-Port Mixed-Mode S-Parameters & Touchstone .s4p Serialization
// ---------------------------------------------------------------------------

Vna4PortPoint compute_mixed_mode_s4(double freq_hz,
                                    const std::array<Complex, 16>& se_row_major) {
    const auto S = [&](std::size_t row1, std::size_t col1) noexcept -> Complex {
        return se_row_major[(row1 - 1U) * 4U + (col1 - 1U)];
    };

    Vna4PortPoint pt;
    pt.freq_hz = freq_hz;
    pt.se = se_row_major;

    // Standard Bockelman & Eisenstadt mixed-mode transform:
    // Differential port 1 = (1, 2), Differential port 2 = (3, 4)
    pt.sdd11 = 0.5 * (S(1, 1) - S(1, 2) - S(2, 1) + S(2, 2));
    pt.sdd21 = 0.5 * (S(3, 1) - S(3, 2) - S(4, 1) + S(4, 2));
    pt.sdd12 = 0.5 * (S(1, 3) - S(1, 4) - S(2, 3) + S(2, 4));
    pt.sdd22 = 0.5 * (S(3, 3) - S(3, 4) - S(4, 3) + S(4, 4));
    pt.scd21 = 0.5 * (S(3, 1) - S(3, 2) + S(4, 1) - S(4, 2));
    pt.sdc21 = 0.5 * (S(3, 1) + S(3, 2) - S(4, 1) - S(4, 2));
    pt.scc21 = 0.5 * (S(3, 1) + S(3, 2) + S(4, 1) + S(4, 2));
    return pt;
}

std::string serialize_s4p(const Vna4PortResult& res) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "! RF Lab 4-Port Touchstone (.s4p)\n";
    if (!res.plan_name.empty()) {
        std::string safe_plan_name;
        safe_plan_name.reserve(res.plan_name.size());
        for (char ch : res.plan_name) {
            if (ch != '\r' && ch != '\n') {
                safe_plan_name.push_back(ch);
            }
        }
        if (!safe_plan_name.empty()) {
            oss << "! Plan: " << safe_plan_name << "\n";
        }
    }
    oss << "! TRL Calibrated: " << (res.trl_calibrated ? "true" : "false") << "\n";
    oss << std::setprecision(9);
    oss << "# Hz S RI R " << res.z0_ohms << "\n";

    // Touchstone v1.1 4-port layout: 4 complex pairs per row across 4 lines per frequency
    oss << std::scientific << std::setprecision(8);
    for (const auto& pt : res.points) {
        for (std::size_t row = 0U; row < 4U; ++row) {
            if (row == 0U) {
                oss << pt.freq_hz;
            } else {
                oss << "                ";
            }
            for (std::size_t col = 0U; col < 4U; ++col) {
                const Complex& c = pt.se[row * 4U + col];
                oss << ' ' << c.real() << ' ' << c.imag();
            }
            oss << '\n';
        }
    }
    return oss.str();
}

// ---------------------------------------------------------------------------
// 2-Port TRL (Thru-Reflect-Line) Calibration Solver
// ---------------------------------------------------------------------------

Result<TrlCalResult> solve_trl_2port(double freq_hz,
                                     const S2Matrix& thru_m,
                                     const S2Matrix& reflect_m,
                                     const S2Matrix& line_m,
                                     double reflect_phase_sign) {
    if (!std::isfinite(freq_hz) || !std::isfinite(reflect_phase_sign) ||
        !is_finite_s2(thru_m) || !is_finite_s2(reflect_m) || !is_finite_s2(line_m)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TRL solver received non-finite inputs",
                           "solve_trl_2port");
    }

    auto tt_res = s_to_t(thru_m);
    if (!tt_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "TRL thru standard is singular: " + tt_res.error().message,
                           "solve_trl_2port");
    }
    auto tl_res = s_to_t(line_m);
    if (!tl_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "TRL line standard is singular: " + tl_res.error().message,
                           "solve_trl_2port");
    }

    const T2Matrix& tt = tt_res.value();
    const T2Matrix& tl = tl_res.value();

    auto tt_inv_res = mat_inv(tt);
    if (!tt_inv_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "TRL thru transfer matrix is non-invertible",
                           "solve_trl_2port");
    }

    // Similarity matrix M = T_line * inv(T_thru) = T_A * diag(exp(-gamma*l), exp(+gamma*l)) * inv(T_A)
    const T2Matrix m = mat_mul(tl, tt_inv_res.value());
    const Complex trace = m.t11 + m.t22;
    const Complex det = m.t11 * m.t22 - m.t12 * m.t21;
    const Complex disc = std::sqrt(trace * trace - Complex{4.0, 0.0} * det);
    const Complex lam_a = 0.5 * (trace + disc);
    const Complex lam_b = 0.5 * (trace - disc);

    if (!is_finite_complex(lam_a) || !is_finite_complex(lam_b) ||
        std::abs(lam_a - lam_b) <= 1e-6) {
        return Error::make(ErrorCode::CalibrationError,
                           "TRL line electrical length is near a multiple of 180 deg (degenerate eigenvalues)",
                           "solve_trl_2port");
    }

    const auto vec_a = eigenvector_2x2(m, lam_a);
    const auto vec_b = eigenvector_2x2(m, lam_b);

    // Pair (lam1, v1) -> exp(-gamma*l) (column 1 of T_A), (lam2, v2) -> exp(+gamma*l) (column 2 of T_A).
    // For lossy lines |exp(-gamma*l)| < |exp(+gamma*l)|; for lossless lines |v1[0]/v1[1]| > |v2[0]/v2[1]|.
    bool a_is_col1 = false;
    const double mag_a = std::abs(lam_a);
    const double mag_b = std::abs(lam_b);
    if (std::abs(mag_a - mag_b) > 1e-4) {
        a_is_col1 = (mag_a < mag_b);
    } else {
        const double lhs = std::abs(vec_a[0]) * std::abs(vec_b[1]);
        const double rhs = std::abs(vec_b[0]) * std::abs(vec_a[1]);
        a_is_col1 = (lhs >= rhs);
    }

    const Complex lam1 = a_is_col1 ? lam_a : lam_b;
    const auto& v1 = a_is_col1 ? vec_a : vec_b;
    const auto& v2 = a_is_col1 ? vec_b : vec_a;

    if (std::abs(v1[0]) <= kEps || std::abs(v2[1]) <= kEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Degenerate TRL eigenvector components for error box A",
                           "solve_trl_2port");
    }

    // Parameterize normalized T_A_tilde = [[a, b], [q*a, 1]] where:
    //   q = c/a = v1[1]/v1[0],  b = v2[0]/v2[1]
    const Complex q = v1[1] / v1[0];
    const Complex b = v2[0] / v2[1];
    const Complex one{1.0, 0.0};

    // Port-1 reflect equation: P = a * Gamma_R = (w1 - b) / (1 - q * w1)
    const Complex w1 = reflect_m.s11;
    const Complex p_denom = one - q * w1;
    if (std::abs(p_denom) <= kEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular Port-1 reflect denominator in TRL solver",
                           "solve_trl_2port");
    }
    const Complex p_val = (w1 - b) / p_denom;

    // Port-2 reflect equation through T_B_tilde = inv(T_A_tilde) * T_thru:
    //   Q = Gamma_R / a = ((g21 - q*g11) + (g22 - q*g12)*w2) / ((g11 - b*g21) + (g12 - b*g22)*w2)
    const Complex w2 = reflect_m.s22;
    const Complex n2 = (tt.t21 - q * tt.t11) + (tt.t22 - q * tt.t12) * w2;
    const Complex d2 = (tt.t11 - b * tt.t21) + (tt.t12 - b * tt.t22) * w2;
    if (std::abs(d2) <= kEps || std::abs(n2) <= kEps || std::abs(p_val) <= kEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "TRL reflect standard has near-zero reflection or singular Port-2 match",
                           "solve_trl_2port");
    }
    const Complex q_val = n2 / d2;

    // a^2 = P / Q,  Gamma_R = P / a
    Complex a = std::sqrt(p_val / q_val);
    if (!is_finite_complex(a) || std::abs(a) <= kEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Degenerate TRL reflection tracking parameter a",
                           "solve_trl_2port");
    }
    const Complex gamma_r = p_val / a;
    const bool expect_negative_re = (reflect_phase_sign < 0.0);
    if ((expect_negative_re && gamma_r.real() > 0.0) ||
        (!expect_negative_re && gamma_r.real() < 0.0)) {
        a = -a;
    }

    // Choose scalar scale kappa so det(T_A) = 1 (canonical reciprocal error-box A gauge;
    // any nonzero kappa cancels identically in T_dut = inv(T_A) * T_meas * inv(T_B)).
    const Complex det_a_tilde = a * (one - b * q);
    if (!is_finite_complex(det_a_tilde) || std::abs(det_a_tilde) <= kEps) {
        return Error::make(ErrorCode::CalibrationError,
                           "Singular TRL error box A determinant",
                           "solve_trl_2port");
    }
    const Complex kappa = one / std::sqrt(det_a_tilde);
    const T2Matrix ta{kappa * a, kappa * b, kappa * q * a, kappa};

    auto ta_inv_res = mat_inv(ta);
    if (!ta_inv_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Failed to invert solved TRL error box A",
                           "solve_trl_2port");
    }
    const T2Matrix tb = mat_mul(ta_inv_res.value(), tt);

    auto sa_res = t_to_s(ta);
    if (!sa_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Failed to convert TRL error box A to S-parameters: " + sa_res.error().message,
                           "solve_trl_2port");
    }
    auto sb_res = t_to_s(tb);
    if (!sb_res) {
        return Error::make(ErrorCode::CalibrationError,
                           "Failed to convert TRL error box B to S-parameters: " + sb_res.error().message,
                           "solve_trl_2port");
    }

    TrlCalResult result;
    result.freq_hz = freq_hz;
    result.gamma_l_exp = lam1;
    result.error_a = sa_res.value();
    result.error_b = sb_res.value();
    return result;
}

Result<S2Matrix> apply_trl_2port(const TrlCalResult& cal, const S2Matrix& raw_dut) {
    return deembed_fixtures(cal.error_a, raw_dut, cal.error_b);
}

// ---------------------------------------------------------------------------
// IFFT Time-Domain Reflectometry (TDR)
// ---------------------------------------------------------------------------

std::vector<TdrPoint> compute_tdr_from_s11(const std::vector<double>& freqs_hz,
                                           const std::vector<Complex>& s11,
                                           double z0_ohms,
                                           double velocity_factor) {
    if (freqs_hz.size() != s11.size() || freqs_hz.size() < 2U ||
        !std::isfinite(z0_ohms) || z0_ohms <= 0.0 ||
        !std::isfinite(velocity_factor) || velocity_factor <= 0.0) {
        return {};
    }

    std::vector<std::pair<double, Complex>> samples;
    samples.reserve(freqs_hz.size());
    for (std::size_t i = 0U; i < freqs_hz.size(); ++i) {
        if (std::isfinite(freqs_hz[i]) && freqs_hz[i] >= 0.0 && is_finite_complex(s11[i])) {
            samples.emplace_back(freqs_hz[i], s11[i]);
        }
    }
    if (samples.size() < 2U) {
        return {};
    }

    std::sort(samples.begin(), samples.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    const double f_min = samples.front().first;
    const double f_max = samples.back().first;
    const double df = (f_max - f_min) / static_cast<double>(samples.size() - 1U);
    if (!std::isfinite(df) || df <= 0.0) {
        return {};
    }

    std::size_t k_start = 0U;
    if (f_min > 0.5 * df) {
        const double est_start = std::round(f_min / df);
        if (est_start >= 1.0 && est_start + static_cast<double>(samples.size()) <= 8192.0) {
            k_start = static_cast<std::size_t>(est_start);
        }
    }
    if (k_start == 0U && f_min > 0.5 * df) {
        return {};
    }

    const std::size_t k_max = k_start + samples.size() - 1U;
    if (k_max == 0U) {
        return {};
    }

    // Build uniform harmonic frequency grid [0 .. k_max]
    std::vector<Complex> s_grid(k_max + 1U, Complex{0.0, 0.0});
    auto eval_sorted_s11 = [&](double f_query) -> Complex {
        if (f_query <= samples.front().first) {
            return samples.front().second;
        }
        if (f_query >= samples.back().first) {
            return samples.back().second;
        }
        const auto it = std::lower_bound(
            samples.begin(), samples.end(), f_query,
            [](const auto& elem, double val) { return elem.first < val; });
        if (it == samples.begin()) {
            return it->second;
        }
        const auto prev = it - 1;
        const double span = it->first - prev->first;
        if (span <= 0.0) {
            return it->second;
        }
        const double t = (f_query - prev->first) / span;
        return prev->second + t * (it->second - prev->second);
    };

    for (std::size_t k = k_start; k <= k_max; ++k) {
        const double f_k = static_cast<double>(k) * df;
        s_grid[k] = eval_sorted_s11(f_k);
    }

    // Phase-consistent backward extrapolation from k_start down to DC (k = 0)
    if (k_start > 0U) {
        const Complex s0 = s_grid[k_start];
        const double mag0 = std::abs(s0);
        const double phi0 = std::arg(s0);
        double dphi = 0.0;
        if (k_start + 1U <= k_max && mag0 > 1e-12 && std::abs(s_grid[k_start + 1U]) > 1e-12) {
            dphi = std::arg(s_grid[k_start + 1U] * std::conj(s0));
        }
        for (std::size_t k = 0U; k < k_start; ++k) {
            const double steps_back = static_cast<double>(k_start - k);
            s_grid[k] = std::polar(mag0, phi0 - steps_back * dphi);
        }
    }
    s_grid[0] = Complex{s_grid[0].real(), 0.0};

    // Power-of-2 FFT size with >= 4x oversampling (capped at 32768, always > 2 * k_max)
    std::size_t n_fft = 256U;
    const std::size_t min_n = 2U * (k_max + 1U);
    const std::size_t target_n = std::min<std::size_t>(32768U, std::max<std::size_t>(256U, 4U * (k_max + 1U)));
    while (n_fft < target_n) {
        n_fft <<= 1U;
    }
    while (n_fft < min_n) {
        n_fft <<= 1U;
    }

    // Build Hermitian-symmetric spectrum with smooth low-pass Hann window (W[0] = 1, W[k_max] = 0)
    std::vector<Complex> spec(n_fft, Complex{0.0, 0.0});
    spec[0] = s_grid[0];
    for (std::size_t k = 1U; k <= k_max; ++k) {
        const double w = 0.5 * (1.0 + std::cos(kPi * static_cast<double>(k) / static_cast<double>(k_max)));
        const Complex val = s_grid[k] * w;
        spec[k] = val;
        spec[n_fft - k] = std::conj(val);
    }

    radix2_ifft(spec);

    // Integrate impulse response -> step response rho(t), including pre-zero wrap-around lobe
    // so reflections near t = 0 integrate cleanly to full step amplitude.
    const std::size_t pre_bins = std::min<std::size_t>(
        n_fft / 8U, std::max<std::size_t>(1U, (2U * n_fft) / std::max<std::size_t>(1U, k_max)));
    double rho = 0.0;
    for (std::size_t m = n_fft - pre_bins; m < n_fft; ++m) {
        rho += spec[m].real();
    }

    const std::size_t out_count = n_fft / 2U;
    const double dt_s = 1.0 / (static_cast<double>(n_fft) * df);

    std::vector<TdrPoint> trace;
    trace.reserve(out_count);
    for (std::size_t n = 0U; n < out_count; ++n) {
        rho += spec[n].real();
        const double rho_clamped = std::clamp(rho, -0.999, 0.999);
        const double t_s = static_cast<double>(n) * dt_s;

        TdrPoint pt;
        pt.time_ns = t_s * 1e9;
        pt.distance_mm = 0.5 * kSpeedOfLightMps * velocity_factor * t_s * 1e3;
        pt.rho = rho;
        pt.impedance_ohm = z0_ohms * (1.0 + rho_clamped) / (1.0 - rho_clamped);
        trace.push_back(pt);
    }
    return trace;
}

// ---------------------------------------------------------------------------
// QAM Constellation, EVM / MER & Memory-Polynomial DPD
// ---------------------------------------------------------------------------

std::vector<Complex> generate_qam_constellation(int32_t qam_order,
                                                std::size_t num_symbols,
                                                uint32_t seed) {
    if (num_symbols == 0U) {
        return {};
    }

    int32_t levels_per_axis = 8; // Default 64-QAM
    if (qam_order <= 4) {
        levels_per_axis = 2; // 4-QAM (QPSK)
    } else if (qam_order <= 16) {
        levels_per_axis = 4; // 16-QAM
    } else if (qam_order <= 64) {
        levels_per_axis = 8; // 64-QAM
    } else if (qam_order <= 256) {
        levels_per_axis = 16; // 256-QAM
    } else {
        const int64_t root = static_cast<int64_t>(std::llround(std::sqrt(static_cast<double>(qam_order))));
        if (root >= 2 && (root % 2) == 0 && root * root == static_cast<int64_t>(qam_order)) {
            levels_per_axis = static_cast<int32_t>(root);
        } else {
            levels_per_axis = 16;
        }
    }

    const int64_t levels_i64 = static_cast<int64_t>(levels_per_axis);
    const double avg_power = (2.0 * static_cast<double>(levels_i64 * levels_i64 - 1)) / 3.0;
    const double norm_scale = 1.0 / std::sqrt(avg_power);

    std::mt19937 rng(seed);
    std::uniform_int_distribution<int32_t> dist(0, levels_per_axis - 1);

    std::vector<Complex> syms;
    syms.reserve(num_symbols);
    for (std::size_t i = 0U; i < num_symbols; ++i) {
        const int32_t idx_i = dist(rng);
        const int32_t idx_q = dist(rng);
        const double val_i = static_cast<double>(2 * idx_i - (levels_per_axis - 1)) * norm_scale;
        const double val_q = static_cast<double>(2 * idx_q - (levels_per_axis - 1)) * norm_scale;
        syms.emplace_back(val_i, val_q);
    }
    return syms;
}

EvmSummary compute_evm_mer(const std::vector<Complex>& ref_syms,
                           const std::vector<Complex>& rx_syms) {
    const std::size_t n = std::min(ref_syms.size(), rx_syms.size());
    if (n == 0U) {
        return EvmSummary{};
    }

    // Unbiased 1-tap complex channel gain/phase estimation: h_hat = sum(rx * conj(ref)) / sum(|ref|^2)
    double ref_power = 0.0;
    Complex cross_corr{0.0, 0.0};
    for (std::size_t i = 0U; i < n; ++i) {
        ref_power += std::norm(ref_syms[i]);
        cross_corr += rx_syms[i] * std::conj(ref_syms[i]);
    }
    if (ref_power <= 1e-30) {
        return EvmSummary{};
    }

    const Complex h_hat = cross_corr / ref_power;
    const bool use_eq = is_finite_complex(h_hat) && (std::abs(h_hat) > 1e-12);

    double err_power = 0.0;
    for (std::size_t i = 0U; i < n; ++i) {
        const Complex rx_aligned = use_eq ? (rx_syms[i] / h_hat) : rx_syms[i];
        err_power += std::norm(rx_aligned - ref_syms[i]);
    }

    EvmSummary out;
    if (err_power <= 1e-18 * ref_power) {
        out.rms_evm_pct = 0.0;
        out.mer_db = 120.0;
        return out;
    }

    const double evm_lin = std::sqrt(err_power / ref_power);
    out.rms_evm_pct = 100.0 * evm_lin;
    out.mer_db = 10.0 * std::log10(ref_power / err_power);
    return out;
}

std::vector<Complex> fit_memory_poly_dpd(const std::vector<Complex>& tx_in,
                                         const std::vector<Complex>& pa_out,
                                         int32_t odd_order,
                                         int32_t memory_depth) {
    const std::size_t n = std::min(tx_in.size(), pa_out.size());
    if (n == 0U) {
        return {};
    }

    const int32_t max_odd = sanitize_odd_order(odd_order);
    const int32_t mem = sanitize_memory_depth(memory_depth);
    const std::size_t num_orders = static_cast<std::size_t>((max_odd + 1) / 2);
    const std::size_t num_taps = static_cast<std::size_t>(mem + 1);
    const std::size_t num_params = num_orders * num_taps;

    // Normalize PA output by its average complex linear gain G so the post-distorter input
    // matches tx_in's amplitude scale (standard Ding et al. ILA DPD formulation).
    double tx_power = 0.0;
    Complex cross{0.0, 0.0};
    for (std::size_t i = 0U; i < n; ++i) {
        tx_power += std::norm(tx_in[i]);
        cross += pa_out[i] * std::conj(tx_in[i]);
    }
    Complex gain_norm{1.0, 0.0};
    if (tx_power > 1e-30) {
        const Complex g = cross / tx_power;
        if (is_finite_complex(g) && std::abs(g) > 1e-12) {
            gain_norm = g;
        }
    }

    std::vector<Complex> z(n, Complex{0.0, 0.0});
    for (std::size_t i = 0U; i < n; ++i) {
        z[i] = pa_out[i] / gain_norm;
    }

    // Assemble Hermitian normal equations: (Phi^H * Phi + lambda * I) * w = Phi^H * tx_in
    std::vector<std::vector<Complex>> ata(num_params, std::vector<Complex>(num_params, Complex{0.0, 0.0}));
    std::vector<Complex> atb(num_params, Complex{0.0, 0.0});
    std::vector<Complex> row(num_params, Complex{0.0, 0.0});

    const std::size_t start_n = (n > static_cast<std::size_t>(mem) + num_params)
                                    ? static_cast<std::size_t>(mem)
                                    : 0U;
    for (std::size_t i = start_n; i < n; ++i) {
        std::size_t col = 0U;
        for (std::size_t ord = 0U; ord < num_orders; ++ord) {
            for (std::size_t q = 0U; q < num_taps; ++q) {
                if (i >= q) {
                    const Complex s = z[i - q];
                    const double mag2 = std::norm(s);
                    double env = 1.0;
                    for (std::size_t p = 0U; p < ord; ++p) {
                        env *= mag2;
                    }
                    row[col] = s * env;
                } else {
                    row[col] = Complex{0.0, 0.0};
                }
                ++col;
            }
        }

        const Complex target = tx_in[i];
        for (std::size_t r = 0U; r < num_params; ++r) {
            const Complex rc = std::conj(row[r]);
            atb[r] += rc * target;
            for (std::size_t c = r; c < num_params; ++c) {
                ata[r][c] += rc * row[c];
            }
        }
    }

    // Fill lower triangle by Hermitian symmetry and apply mild Tikhonov regularization
    double max_diag = 0.0;
    for (std::size_t r = 0U; r < num_params; ++r) {
        max_diag = std::max(max_diag, std::abs(ata[r][r]));
        for (std::size_t c = 0U; c < r; ++c) {
            ata[r][c] = std::conj(ata[c][r]);
        }
    }
    const double reg = std::max(1e-12, 1e-9 * max_diag);
    for (std::size_t r = 0U; r < num_params; ++r) {
        ata[r][r] += Complex{reg, 0.0};
    }

    std::vector<Complex> coeffs;
    if (!solve_complex_linear_system(std::move(ata), std::move(atb), coeffs)) {
        coeffs.assign(num_params, Complex{0.0, 0.0});
        coeffs[0] = Complex{1.0, 0.0};
    }
    return coeffs;
}

std::vector<Complex> apply_memory_poly_dpd(const std::vector<Complex>& tx_in,
                                           const std::vector<Complex>& coeffs,
                                           int32_t odd_order,
                                           int32_t memory_depth) {
    if (tx_in.empty()) {
        return {};
    }
    if (coeffs.empty()) {
        return tx_in;
    }

    const int32_t max_odd = sanitize_odd_order(odd_order);
    const int32_t mem = sanitize_memory_depth(memory_depth);
    const std::size_t num_orders = static_cast<std::size_t>((max_odd + 1) / 2);
    const std::size_t num_taps = static_cast<std::size_t>(mem + 1);

    std::vector<Complex> out(tx_in.size(), Complex{0.0, 0.0});
    for (std::size_t i = 0U; i < tx_in.size(); ++i) {
        Complex acc{0.0, 0.0};
        std::size_t col = 0U;
        for (std::size_t ord = 0U; ord < num_orders; ++ord) {
            for (std::size_t q = 0U; q < num_taps; ++q) {
                if (col >= coeffs.size()) {
                    break;
                }
                if (i >= q) {
                    const Complex s = tx_in[i - q];
                    const double mag2 = std::norm(s);
                    double env = 1.0;
                    for (std::size_t p = 0U; p < ord; ++p) {
                        env *= mag2;
                    }
                    acc += coeffs[col] * s * env;
                }
                ++col;
            }
        }
        out[i] = acc;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Load-Pull Smith Chart Contours
// ---------------------------------------------------------------------------

std::vector<LoadPullContour> build_load_pull_contours(const std::vector<LoadPullPoint>& pts,
                                                      const std::string& metric,
                                                      const std::vector<double>& levels,
                                                      int32_t angular_bins) {
    if (pts.size() < 2U || levels.empty() || angular_bins < 3) {
        return {};
    }

    std::vector<Complex> gammas;
    std::vector<double> values;
    gammas.reserve(pts.size());
    values.reserve(pts.size());
    for (const auto& p : pts) {
        const double val = extract_load_pull_metric(p, metric);
        if (is_finite_complex(p.gamma_load) && std::isfinite(val)) {
            gammas.push_back(p.gamma_load);
            values.push_back(val);
        }
    }
    if (gammas.size() < 2U) {
        return {};
    }

    // Locate optimal Gamma (maximum metric value)
    std::size_t best_idx = 0U;
    double v_max = values[0];
    for (std::size_t i = 1U; i < values.size(); ++i) {
        if (values[i] > v_max) {
            v_max = values[i];
            best_idx = i;
        }
    }
    const Complex gamma_opt = gammas[best_idx];

    // Estimate median nearest-neighbor spacing for smooth Shepard IDW kernel
    std::vector<double> nn_dists;
    nn_dists.reserve(gammas.size());
    for (std::size_t i = 0U; i < gammas.size(); ++i) {
        double best_d2 = std::numeric_limits<double>::infinity();
        for (std::size_t j = 0U; j < gammas.size(); ++j) {
            if (i == j) {
                continue;
            }
            const double d2 = std::norm(gammas[i] - gammas[j]);
            if (d2 > 1e-18 && d2 < best_d2) {
                best_d2 = d2;
            }
        }
        if (std::isfinite(best_d2)) {
            nn_dists.push_back(std::sqrt(best_d2));
        }
    }
    double h_nn = 0.1;
    if (!nn_dists.empty()) {
        std::nth_element(nn_dists.begin(), nn_dists.begin() + static_cast<std::ptrdiff_t>(nn_dists.size() / 2U),
                         nn_dists.end());
        h_nn = std::max(1e-4, nn_dists[nn_dists.size() / 2U]);
    }
    const double eps2 = (0.05 * h_nn) * (0.05 * h_nn);

    auto eval_field = [&](const Complex& g) -> double {
        double w_sum = 0.0;
        double v_sum = 0.0;
        for (std::size_t i = 0U; i < gammas.size(); ++i) {
            const double d2 = std::norm(g - gammas[i]);
            if (d2 <= 1e-18) {
                return values[i];
            }
            const double denom = d2 + eps2;
            const double w = 1.0 / (denom * denom);
            w_sum += w;
            v_sum += w * values[i];
        }
        return (w_sum > 0.0) ? (v_sum / w_sum) : v_max;
    };

    const std::size_t n_bins = static_cast<std::size_t>(angular_bins);
    const double r_smith = std::max(0.98, std::min(0.999, std::abs(gamma_opt) + 0.01));
    const double c_r = gamma_opt.real();
    const double c_i = gamma_opt.imag();
    const double c0 = c_r * c_r + c_i * c_i - r_smith * r_smith;

    std::vector<Complex> ray_dirs(n_bins);
    std::vector<double> ray_r_max(n_bins, 0.0);
    for (std::size_t b = 0U; b < n_bins; ++b) {
        const double theta = kTwoPi * static_cast<double>(b) / static_cast<double>(n_bins);
        const double ux = std::cos(theta);
        const double uy = std::sin(theta);
        ray_dirs[b] = Complex{ux, uy};

        const double b_dot = c_r * ux + c_i * uy;
        const double rad = std::sqrt(std::max(0.0, b_dot * b_dot - c0));
        ray_r_max[b] = std::max(0.0, -b_dot + rad);
    }

    std::vector<LoadPullContour> contours;
    contours.reserve(levels.size());

    constexpr int kMarchSteps = 48;
    constexpr int kBisectSteps = 16;

    for (double level : levels) {
        if (!std::isfinite(level) || level >= v_max) {
            continue;
        }

        std::vector<double> radii(n_bins, 0.0);
        for (std::size_t b = 0U; b < n_bins; ++b) {
            const double r_lim = ray_r_max[b];
            if (r_lim <= 1e-9) {
                radii[b] = 0.0;
                continue;
            }

            const Complex dir = ray_dirs[b];
            double r_lo = 0.0;
            double r_hi = r_lim;
            bool crossed = false;

            for (int s = 1; s <= kMarchSteps; ++s) {
                const double r_cur = r_lim * static_cast<double>(s) / static_cast<double>(kMarchSteps);
                const double v_cur = eval_field(gamma_opt + r_cur * dir);
                if (v_cur < level) {
                    r_hi = r_cur;
                    crossed = true;
                    break;
                }
                r_lo = r_cur;
            }

            if (crossed) {
                for (int it = 0; it < kBisectSteps; ++it) {
                    const double r_mid = 0.5 * (r_lo + r_hi);
                    if (eval_field(gamma_opt + r_mid * dir) >= level) {
                        r_lo = r_mid;
                    } else {
                        r_hi = r_mid;
                    }
                }
                radii[b] = 0.5 * (r_lo + r_hi);
            } else {
                radii[b] = r_lim;
            }
        }

        // Periodic 3-tap smoothing for clean closed Smith Chart rings
        std::vector<double> smooth_r(n_bins, 0.0);
        for (std::size_t b = 0U; b < n_bins; ++b) {
            const std::size_t prev = (b + n_bins - 1U) % n_bins;
            const std::size_t next = (b + 1U) % n_bins;
            const double val = 0.2 * radii[prev] + 0.6 * radii[b] + 0.2 * radii[next];
            smooth_r[b] = std::clamp(val, 0.0, ray_r_max[b]);
        }

        LoadPullContour contour;
        contour.level_value = level;
        contour.metric = metric;
        contour.gamma_ring.reserve(n_bins + 1U);
        for (std::size_t b = 0U; b < n_bins; ++b) {
            contour.gamma_ring.push_back(gamma_opt + smooth_r[b] * ray_dirs[b]);
        }
        contour.gamma_ring.push_back(contour.gamma_ring.front());
        contours.push_back(std::move(contour));
    }

    return contours;
}

} // namespace rflab::cal
