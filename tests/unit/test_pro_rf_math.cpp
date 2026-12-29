#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/cal/pro_rf_math.hpp>
#include <rflab/cal/vna_cal.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/driver_registry.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace {

using rflab::Complex;
using rflab::LoadPullPoint;
using rflab::PhaseNoisePoint;
using rflab::Role;
using rflab::Vna4PortPoint;
using rflab::cal::S2Matrix;
using rflab::cal::T2Matrix;
using rflab::drivers::DriverRegistry;

constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kRadToDeg = 180.0 / kPi;

S2Matrix cascade_s2(const S2Matrix& a, const S2Matrix& b, const S2Matrix& c) {
    return rflab::cal::apply_fixtures(a, b, c);
}

std::vector<Complex> run_nonlinear_memory_pa(const std::vector<Complex>& input) {
    constexpr double kAsat = 2.05;
    constexpr double kSmooth = 2.0;
    const Complex kMemTap{0.04, -0.025};

    std::vector<Complex> out;
    out.reserve(input.size());
    for (std::size_t i = 0U; i < input.size(); ++i) {
        const Complex x = input[i];
        const Complex x_prev = (i > 0U) ? input[i - 1U] : Complex{0.0, 0.0};
        const Complex u = x + kMemTap * x_prev;
        const double r = std::abs(u);
        const double am_gain = 1.0 / std::pow(1.0 + std::pow(r / kAsat, 2.0 * kSmooth), 1.0 / (2.0 * kSmooth));
        const double am_pm_rad = 0.12 * (r * r) / (1.0 + 0.30 * r * r);
        out.push_back(u * am_gain * std::polar(1.0, am_pm_rad));
    }
    return out;
}

double complex_error_mag(const S2Matrix& a, const S2Matrix& b) {
    double e = 0.0;
    e = std::max(e, std::abs(a.s11 - b.s11));
    e = std::max(e, std::abs(a.s21 - b.s21));
    e = std::max(e, std::abs(a.s12 - b.s12));
    e = std::max(e, std::abs(a.s22 - b.s22));
    return e;
}

} // namespace

TEST_CASE("Noise Figure Y-Factor and Friis 2nd-stage de-embedding match analytical formulas",
          "[unit][pro_rf]") {
    constexpr double kEnrDb = 15.0;
    constexpr double kTargetNfDb = 3.0;
    const double enr_lin = std::pow(10.0, kEnrDb / 10.0);
    const double f_lin = std::pow(10.0, kTargetNfDb / 10.0);

    SECTION("Standard T_cold = 290 K Y-factor recovers exact NF") {
        const double y_lin = 1.0 + enr_lin / f_lin;
        const double p_cold_dbm = -100.0;
        const double p_hot_dbm = p_cold_dbm + 10.0 * std::log10(y_lin);

        const auto nf = rflab::cal::compute_nf_yfactor_db(kEnrDb, p_hot_dbm, p_cold_dbm, 290.0);
        REQUIRE(nf.ok());
        REQUIRE(nf.value() == Catch::Approx(kTargetNfDb).margin(1e-9));
    }

    SECTION("Non-290 K ambient cold load temperature correction is exact") {
        constexpr double kTCold = 305.0;
        // F = (ENR - Y * (T_cold/T0 - 1)) / (Y - 1)  =>  Y = (ENR + F) / (F + T_cold/T0 - 1)
        const double ratio = kTCold / 290.0;
        const double y_lin = (enr_lin + f_lin) / (f_lin + ratio - 1.0);
        const double p_cold_dbm = -95.0;
        const double p_hot_dbm = p_cold_dbm + 10.0 * std::log10(y_lin);

        const auto nf = rflab::cal::compute_nf_yfactor_db(kEnrDb, p_hot_dbm, p_cold_dbm, kTCold);
        REQUIRE(nf.ok());
        REQUIRE(nf.value() == Catch::Approx(kTargetNfDb).margin(1e-9));
    }

    SECTION("Invalid Y <= 1 and bad cold temperatures are rejected") {
        REQUIRE(!rflab::cal::compute_nf_yfactor_db(15.0, -90.0, -90.0).ok());
        REQUIRE(!rflab::cal::compute_nf_yfactor_db(15.0, -92.0, -90.0).ok());
        REQUIRE(!rflab::cal::compute_nf_yfactor_db(15.0, -80.0, -90.0, 0.0).ok());
        REQUIRE(!rflab::cal::compute_nf_yfactor_db(15.0, -80.0, -90.0, -10.0).ok());
        REQUIRE(!rflab::cal::compute_nf_yfactor_db(std::numeric_limits<double>::quiet_NaN(), -80.0, -90.0).ok());
    }

    SECTION("Friis 2nd-stage de-embedding recovers exact DUT NF and rejects unphysical inputs") {
        constexpr double kDutNfDb = 2.0;
        constexpr double kRxNfDb = 7.5;
        constexpr double kDutGainDb = 18.0;
        const double f_dut = std::pow(10.0, kDutNfDb / 10.0);
        const double f_rx = std::pow(10.0, kRxNfDb / 10.0);
        const double g_dut = std::pow(10.0, kDutGainDb / 10.0);
        const double nf_total_db = 10.0 * std::log10(f_dut + (f_rx - 1.0) / g_dut);

        const auto deemb = rflab::cal::deembed_friis_nf_db(nf_total_db, kRxNfDb, kDutGainDb);
        REQUIRE(deemb.ok());
        REQUIRE(deemb.value() == Catch::Approx(kDutNfDb).margin(1e-9));

        // Unphysical negative DUT noise factor (receiver noise dominates total) must fail
        REQUIRE(!rflab::cal::deembed_friis_nf_db(1.0, 10.0, 0.0).ok());
    }
}

TEST_CASE("Two-tone IMD3, OIP3, IIP3, and SFDR match exact third-order interception math",
          "[unit][pro_rf]") {
    SECTION("Symmetric tones") {
        const auto pt = rflab::cal::compute_imd3_metrics(
            2.4e9, 1.0e6, 0.0, 18.0, 18.0, -30.0, -30.0, -115.0);
        REQUIRE(pt.center_freq_hz == Catch::Approx(2.4e9));
        REQUIRE(pt.tone_spacing_hz == Catch::Approx(1.0e6));
        REQUIRE(pt.imd3_dbc == Catch::Approx(-48.0).margin(1e-9));
        REQUIRE(pt.oip3_dbm == Catch::Approx(42.0).margin(1e-9));
        REQUIRE(pt.iip3_dbm == Catch::Approx(24.0).margin(1e-9));
        REQUIRE(pt.sfdr_db == Catch::Approx((2.0 / 3.0) * (42.0 + 115.0)).margin(1e-9));
    }

    SECTION("Asymmetric tones use average fundamental and worst-case IM3 spur") {
        const auto pt = rflab::cal::compute_imd3_metrics(
            2.4e9, 2.0e6, -2.0, 17.5, 18.5, -32.0, -28.0, -110.0);
        // Average fund = 18.0 dBm, worst IM3 = -28.0 dBm, gain = 20.0 dB
        REQUIRE(pt.imd3_dbc == Catch::Approx(-46.0).margin(1e-9));
        REQUIRE(pt.oip3_dbm == Catch::Approx(41.0).margin(1e-9));
        REQUIRE(pt.iip3_dbm == Catch::Approx(21.0).margin(1e-9));
        REQUIRE(pt.sfdr_db == Catch::Approx((2.0 / 3.0) * (41.0 + 110.0)).margin(1e-9));
    }
}

TEST_CASE("Phase noise integration matches closed-form white, 1/f flicker, and Leeson oscillator curves",
          "[unit][pro_rf]") {
    constexpr double kCarrierHz = 2.4e9;

    SECTION("Flat white phase noise floor (alpha = 0)") {
        const std::vector<PhaseNoisePoint> pts = {
            {1.0e3, -120.0},
            {1.0e6, -120.0}
        };
        const auto res = rflab::cal::integrate_phase_noise(pts, kCarrierHz, 1.0e3, 1.0e6);
        REQUIRE(res.ok());

        const double expected_ssb = 1.0e-12 * (1.0e6 - 1.0e3);
        const double expected_rad = std::sqrt(2.0 * expected_ssb);
        const double expected_fs = (expected_rad / (kTwoPi * kCarrierHz)) * 1.0e15;

        REQUIRE(res.value().integrated_rad == Catch::Approx(expected_rad).epsilon(1e-9));
        REQUIRE(res.value().integrated_deg == Catch::Approx(expected_rad * kRadToDeg).epsilon(1e-9));
        REQUIRE(res.value().rms_jitter_fs == Catch::Approx(expected_fs).epsilon(1e-9));
    }

    SECTION("Pure 1/f flicker segment (alpha = -1, -10 dB/dec) uses exact ln(f2/f1)") {
        const std::vector<PhaseNoisePoint> pts = {
            {100.0, -90.0},
            {1.0e5, -120.0}
        };
        const auto res = rflab::cal::integrate_phase_noise(pts, kCarrierHz, 100.0, 1.0e5);
        REQUIRE(res.ok());

        const double l1 = 1.0e-9;
        const double expected_ssb = l1 * 100.0 * std::log(1.0e5 / 100.0);
        const double expected_rad = std::sqrt(2.0 * expected_ssb);
        const double expected_fs = (expected_rad / (kTwoPi * kCarrierHz)) * 1.0e15;

        REQUIRE(res.value().integrated_rad == Catch::Approx(expected_rad).epsilon(1e-6));
        REQUIRE(res.value().rms_jitter_fs == Catch::Approx(expected_fs).epsilon(1e-6));
    }

    SECTION("Realistic multi-decade oscillator curve yields femtosecond RMS jitter") {
        const std::vector<PhaseNoisePoint> pts = {
            {1.0e3, -88.0},
            {1.0e4, -115.0},
            {1.0e5, -135.0},
            {1.0e6, -148.0},
            {1.0e7, -152.0}
        };
        const auto res = rflab::cal::integrate_phase_noise(pts, kCarrierHz, 1.0e3, 1.0e7);
        REQUIRE(res.ok());
        REQUIRE(res.value().rms_jitter_fs > 20.0);
        REQUIRE(res.value().rms_jitter_fs < 500.0);
        REQUIRE(res.value().integrated_deg ==
                Catch::Approx(res.value().integrated_rad * kRadToDeg).epsilon(1e-9));
    }
}

TEST_CASE("4-port Bockelman-Eisenstadt mixed-mode transform and Touchstone .s4p serializer",
          "[unit][pro_rf]") {
    SECTION("Ideal common-mode-rejecting differential pair gives |Sdd21|=1, |Scd21|=0, |Scc21|=0") {
        // S_se = M^T * diag(Sdd21=1) * M  ->  S31 = S42 = +0.5, S32 = S41 = -0.5
        std::array<Complex, 16> se{};
        se[2U * 4U + 0U] = Complex{0.5, 0.0};  // S31
        se[2U * 4U + 1U] = Complex{-0.5, 0.0}; // S32
        se[3U * 4U + 0U] = Complex{-0.5, 0.0}; // S41
        se[3U * 4U + 1U] = Complex{0.5, 0.0};  // S42

        const Vna4PortPoint mm = rflab::cal::compute_mixed_mode_s4(2.4e9, se);
        REQUIRE(std::abs(mm.sdd21) == Catch::Approx(1.0).margin(1e-12));
        REQUIRE(std::abs(mm.scd21) == Catch::Approx(0.0).margin(1e-12));
        REQUIRE(std::abs(mm.sdc21) == Catch::Approx(0.0).margin(1e-12));
        REQUIRE(std::abs(mm.scc21) == Catch::Approx(0.0).margin(1e-12));
    }

    SECTION("serialize_s4p emits valid Touchstone v1.1 4-port format") {
        std::array<Complex, 16> se{};
        se[2U * 4U + 0U] = Complex{0.5, -0.1};
        se[2U * 4U + 1U] = Complex{-0.5, 0.1};
        se[3U * 4U + 0U] = Complex{-0.5, 0.1};
        se[3U * 4U + 1U] = Complex{0.5, -0.1};

        rflab::Vna4PortResult res{};
        res.plan_name = "DiffPair";
        res.z0_ohms = 50.0;
        res.trl_calibrated = true;
        res.points.push_back(rflab::cal::compute_mixed_mode_s4(1.0e9, se));
        res.points.push_back(rflab::cal::compute_mixed_mode_s4(2.0e9, se));

        const std::string text = rflab::cal::serialize_s4p(res);
        REQUIRE(text.find("# Hz S RI R 50") != std::string::npos);

        std::istringstream iss(text);
        std::string line;
        std::vector<std::string> data_lines;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty() || line.front() == '!' || line.front() == '#') {
                continue;
            }
            data_lines.push_back(line);
        }

        // 2 frequency points x 4 rows per frequency = 8 data lines
        REQUIRE(data_lines.size() == 8U);
        for (std::size_t i = 0U; i < data_lines.size(); ++i) {
            std::istringstream ls(data_lines[i]);
            double val = 0.0;
            int count = 0;
            while (ls >> val) {
                ++count;
            }
            const int expected = ((i % 4U) == 0U) ? 9 : 8;
            REQUIRE(count == expected);
        }
    }
}

TEST_CASE("2-port Engen-Hoer TRL calibration recovers arbitrary active asymmetric DUT and rejects 180-deg line",
          "[unit][pro_rf]") {
    const S2Matrix error_a{
        std::polar(0.18, 0.70),
        std::polar(0.86, -0.55),
        std::polar(0.81, -0.62),
        std::polar(0.14, -1.20)
    };
    const S2Matrix error_b{
        std::polar(0.16, 1.05),
        std::polar(0.84, -0.40),
        std::polar(0.79, -0.48),
        std::polar(0.20, 0.85)
    };
    const S2Matrix true_dut{
        std::polar(0.24, -0.90),
        std::polar(3.15, -1.45), // Active forward gain (~10 dB)
        std::polar(0.08, 0.65),  // Non-reciprocal isolation
        std::polar(0.31, 1.15)
    };
    const S2Matrix ideal_thru{
        Complex{0.0, 0.0},
        Complex{1.0, 0.0},
        Complex{1.0, 0.0},
        Complex{0.0, 0.0}
    };
    const S2Matrix qwave_line{
        Complex{0.0, 0.0},
        std::polar(std::exp(-0.03), -kPi * 0.5),
        std::polar(std::exp(-0.03), -kPi * 0.5),
        Complex{0.0, 0.0}
    };

    const S2Matrix thru_m = cascade_s2(error_a, ideal_thru, error_b);
    const S2Matrix line_m = cascade_s2(error_a, qwave_line, error_b);
    const S2Matrix dut_m = cascade_s2(error_a, true_dut, error_b);

    SECTION("Short-like unknown symmetric reflect recovers exact DUT (< 1e-6)") {
        const Complex gamma_short = std::polar(0.95, kPi - 0.15);
        const S2Matrix reflect_std{gamma_short, Complex{0.0, 0.0}, Complex{0.0, 0.0}, gamma_short};
        const S2Matrix reflect_m = cascade_s2(error_a, reflect_std, error_b);

        const auto trl = rflab::cal::solve_trl_2port(5.0e9, thru_m, reflect_m, line_m, -1.0);
        REQUIRE(trl.ok());
        const auto recovered = rflab::cal::apply_trl_2port(trl.value(), dut_m);
        REQUIRE(recovered.ok());
        REQUIRE(complex_error_mag(recovered.value(), true_dut) < 1e-6);
    }

    SECTION("Open-like unknown symmetric reflect recovers exact DUT (< 1e-6)") {
        const Complex gamma_open = std::polar(0.92, -0.10);
        const S2Matrix reflect_std{gamma_open, Complex{0.0, 0.0}, Complex{0.0, 0.0}, gamma_open};
        const S2Matrix reflect_m = cascade_s2(error_a, reflect_std, error_b);

        const auto trl = rflab::cal::solve_trl_2port(5.0e9, thru_m, reflect_m, line_m, +1.0);
        REQUIRE(trl.ok());
        const auto recovered = rflab::cal::apply_trl_2port(trl.value(), dut_m);
        REQUIRE(recovered.ok());
        REQUIRE(complex_error_mag(recovered.value(), true_dut) < 1e-6);
    }

    SECTION("Half-wave 180-degree line singularity is rejected") {
        const S2Matrix half_wave_line{
            Complex{0.0, 0.0},
            std::polar(1.0, -kPi),
            std::polar(1.0, -kPi),
            Complex{0.0, 0.0}
        };
        const Complex gamma_short = std::polar(0.95, kPi - 0.15);
        const S2Matrix reflect_std{gamma_short, Complex{0.0, 0.0}, Complex{0.0, 0.0}, gamma_short};
        const S2Matrix reflect_m = cascade_s2(error_a, reflect_std, error_b);
        const S2Matrix bad_line_m = cascade_s2(error_a, half_wave_line, error_b);

        REQUIRE(!rflab::cal::solve_trl_2port(5.0e9, thru_m, reflect_m, bad_line_m, -1.0).ok());
    }
}

TEST_CASE("IFFT TDR reconstructs 50-to-75 Ohm impedance step at 0.4 ns", "[unit][pro_rf]") {
    constexpr double kZ0 = 50.0;
    constexpr double kZ1 = 75.0;
    constexpr double kGammaStep = (kZ1 - kZ0) / (kZ1 + kZ0); // +0.2
    constexpr double kDelayS = 0.4e-9;
    constexpr std::size_t kNumFreqs = 401U;
    constexpr double kFMaxHz = 20.0e9;

    std::vector<double> freqs(kNumFreqs);
    std::vector<Complex> s11(kNumFreqs);
    for (std::size_t i = 0U; i < kNumFreqs; ++i) {
        const double f = (kFMaxHz * static_cast<double>(i)) / static_cast<double>(kNumFreqs - 1U);
        freqs[i] = f;
        s11[i] = std::polar(kGammaStep, -kTwoPi * f * kDelayS);
    }

    const auto tdr = rflab::cal::compute_tdr_from_s11(freqs, s11, kZ0, 0.695);
    REQUIRE(tdr.size() >= 128U);

    double early_sum = 0.0;
    int early_cnt = 0;
    double late_sum = 0.0;
    int late_cnt = 0;
    bool crossed_mid = false;

    for (const auto& pt : tdr) {
        if (pt.time_ns < 0.18) {
            early_sum += pt.impedance_ohm;
            ++early_cnt;
        } else if (pt.time_ns >= 1.0 && pt.time_ns <= 4.0) {
            late_sum += pt.impedance_ohm;
            ++late_cnt;
        }
        if (pt.time_ns >= 0.25 && pt.time_ns <= 0.55 &&
            pt.impedance_ohm >= 58.0 && pt.impedance_ohm <= 67.0) {
            crossed_mid = true;
        }
    }

    REQUIRE(early_cnt > 0);
    REQUIRE(late_cnt > 0);
    REQUIRE((early_sum / static_cast<double>(early_cnt)) == Catch::Approx(50.0).margin(1.5));
    REQUIRE((late_sum / static_cast<double>(late_cnt)) == Catch::Approx(75.0).margin(1.5));
    REQUIRE(crossed_mid);
}

TEST_CASE("64-QAM constellation, EVM/MER, and indirect-learning memory-polynomial DPD",
          "[unit][pro_rf]") {
    const auto tx = rflab::cal::generate_qam_constellation(64, 1024U, 42U);
    REQUIRE(tx.size() == 1024U);

    double avg_pwr = 0.0;
    for (const auto& s : tx) {
        avg_pwr += std::norm(s);
    }
    avg_pwr /= static_cast<double>(tx.size());
    REQUIRE(avg_pwr == Catch::Approx(1.0).margin(0.15));

    const auto pa_raw = run_nonlinear_memory_pa(tx);
    const auto raw_metrics = rflab::cal::compute_evm_mer(tx, pa_raw);
    REQUIRE(raw_metrics.rms_evm_pct > 3.0);
    REQUIRE(raw_metrics.mer_db ==
            Catch::Approx(-20.0 * std::log10(raw_metrics.rms_evm_pct / 100.0)).margin(1e-6));

    const auto dpd_coeffs = rflab::cal::fit_memory_poly_dpd(tx, pa_raw, 5, 2);
    REQUIRE(dpd_coeffs.size() == 9U); // 3 odd orders (1,3,5) x 3 memory taps (0,1,2)

    const auto tx_predistorted = rflab::cal::apply_memory_poly_dpd(tx, dpd_coeffs, 5, 2);
    const auto pa_dpd = run_nonlinear_memory_pa(tx_predistorted);
    const auto dpd_metrics = rflab::cal::compute_evm_mer(tx, pa_dpd);

    REQUIRE(dpd_metrics.rms_evm_pct < 1.5);
    REQUIRE(raw_metrics.rms_evm_pct > 2.0 * dpd_metrics.rms_evm_pct);
    REQUIRE(dpd_metrics.mer_db > raw_metrics.mer_db + 6.0);
}

TEST_CASE("Load-pull contour extraction produces closed Smith rings inside the unit circle",
          "[unit][pro_rf]") {
    const Complex gamma_opt{0.36, 0.24};
    std::vector<LoadPullPoint> pts;
    pts.reserve(1U + 5U * 16U);

    auto add_point = [&](const Complex& g) {
        const double d2 = std::norm(g - gamma_opt);
        LoadPullPoint p{};
        p.gamma_load = g;
        const Complex denom = Complex{1.0, 0.0} - g;
        p.z_load_ohm = Complex{50.0, 0.0} * (Complex{1.0, 0.0} + g) / denom;
        p.pae_pct = 55.0 * std::exp(-1.1 * d2);
        p.pout_dbm = 32.0 - 4.0 * d2;
        p.gain_db = 18.0 - 3.0 * d2;
        pts.push_back(p);
    };

    add_point(Complex{0.0, 0.0});
    for (int ring = 1; ring <= 5; ++ring) {
        const double radius = 0.80 * static_cast<double>(ring) / 5.0;
        for (int ang = 0; ang < 16; ++ang) {
            const double theta = kTwoPi * static_cast<double>(ang) / 16.0;
            add_point(std::polar(radius, theta));
        }
    }

    const auto contours = rflab::cal::build_load_pull_contours(pts, "pae", {52.0, 48.0, 44.0}, 48);
    REQUIRE(contours.size() == 3U);

    std::vector<double> mean_radii;
    for (const auto& c : contours) {
        REQUIRE(c.metric == "pae");
        REQUIRE(c.gamma_ring.size() == 49U);
        REQUIRE(std::abs(c.gamma_ring.front() - c.gamma_ring.back()) < 1e-12);

        double r_sum = 0.0;
        for (std::size_t i = 0U; i + 1U < c.gamma_ring.size(); ++i) {
            const Complex& g = c.gamma_ring[i];
            REQUIRE(std::abs(g) <= 1.0);
            r_sum += std::abs(g - gamma_opt);
        }
        mean_radii.push_back(r_sum / static_cast<double>(c.gamma_ring.size() - 1U));
    }

    // Tighter (higher PAE) contour rings must sit strictly inside looser rings
    REQUIRE(mean_radii[0] < mean_radii[1]);
    REQUIRE(mean_radii[1] < mean_radii[2]);
}

TEST_CASE("Driver profile catalog contains >= 200 unique profiles covering all 14 instrument roles",
          "[unit][pro_rf]") {
    DriverRegistry registry;
    const auto load_res = registry.load_profiles_from_directory(RFLAB_PROFILES_DIR);
    REQUIRE(load_res.ok());
    REQUIRE(load_res.value() >= 200U);

    const auto profiles = registry.list_profiles();
    REQUIRE(profiles.size() >= 200U);

    std::unordered_set<std::string> ids;
    std::unordered_set<Role> covered_roles;
    for (const auto& p : profiles) {
        INFO("Auditing profile_id=" << p.profile_id);
        REQUIRE(!p.profile_id.empty());
        REQUIRE(ids.insert(p.profile_id).second);
        REQUIRE(!p.manufacturer.empty());
        REQUIRE(!p.model.empty());
        REQUIRE(!p.idn_match.empty());
        REQUIRE(!p.capabilities.supported_roles.empty());
        REQUIRE(p.capabilities.freq_range.min_hz <= p.capabilities.freq_range.max_hz);
        REQUIRE(p.capabilities.power_range.min_dbm <= p.capabilities.power_range.max_dbm);

        for (Role r : p.capabilities.supported_roles) {
            covered_roles.insert(r);
        }
    }

    for (Role r : rflab::all_roles()) {
        INFO("Checking role coverage: " << rflab::role_to_string(r));
        REQUIRE(covered_roles.contains(r));
    }
}
