#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/cal/rf_metrics.hpp>
#include <rflab/cal/scalar_cal.hpp>
#include <rflab/cal/touchstone.hpp>
#include <rflab/cal/vna_cal.hpp>
#include <rflab/core/types.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

namespace {

using rflab::AbortToken;
using rflab::Complex;
using rflab::ErrorCode;
using rflab::Result;
using namespace rflab::cal;

constexpr double kPi = std::numbers::pi;
constexpr double kRadToDeg = 180.0 / kPi;

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& tag) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("rflab_test_" + tag + "_" + std::to_string(rflab::current_timestamp_ms()) +
                "_" + std::to_string(id));
        std::filesystem::create_directories(dir_);
    }

    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    [[nodiscard]] std::string file(const std::string& name) const {
        return (dir_ / name).string();
    }

private:
    std::filesystem::path dir_;
};

double phase_error_deg(const Complex& measured, const Complex& truth) {
    if (std::abs(truth) <= 1e-15 && std::abs(measured) <= 1e-15) {
        return 0.0;
    }
    const Complex ratio = measured / truth;
    return std::abs(std::arg(ratio) * kRadToDeg);
}

void require_s2_close(const S2Matrix& a, const S2Matrix& b, double tol) {
    REQUIRE(std::abs(a.s11 - b.s11) < tol);
    REQUIRE(std::abs(a.s21 - b.s21) < tol);
    REQUIRE(std::abs(a.s12 - b.s12) < tol);
    REQUIRE(std::abs(a.s22 - b.s22) < tol);
}

} // namespace

TEST_CASE("Touchstone s1p and s2p round-trip across RI, MA, DB formats and interpolation",
          "[unit][cal]") {
    ScopedTempDir tmp("touchstone");

    SECTION("1-port .s1p round-trip across RI, MA, DB") {
        TouchstoneData orig{};
        orig.num_ports = 1;
        orig.z0_ohms = 50.0;
        orig.comment = "RF Lab 1-port calibration load\nSecond comment line";
        orig.freqs_hz = {1.0e9, 2.0e9, 4.0e9};
        orig.s11 = {
            std::polar(0.25, 0.40),
            std::polar(0.62, -1.75),
            std::polar(0.11, 2.85)
        };

        for (const TouchstoneFormat fmt :
             {TouchstoneFormat::RI, TouchstoneFormat::MA, TouchstoneFormat::DB}) {
            const std::string serialized = serialize_touchstone(orig, fmt);
            auto parsed = parse_touchstone_string(serialized, 1);
            REQUIRE(parsed.ok());
            const auto& d = parsed.value();
            REQUIRE(d.num_ports == 1);
            REQUIRE(d.z0_ohms == Catch::Approx(50.0));
            REQUIRE(d.freqs_hz.size() == orig.freqs_hz.size());
            REQUIRE(d.s11.size() == orig.s11.size());
            for (std::size_t i = 0; i < orig.freqs_hz.size(); ++i) {
                REQUIRE(d.freqs_hz[i] == Catch::Approx(orig.freqs_hz[i]).epsilon(1e-12));
                REQUIRE(std::abs(d.s11[i] - orig.s11[i]) < 1e-9);
            }

            const std::string path = tmp.file("test_roundtrip.s1p");
            REQUIRE(save_touchstone_file(path, orig, fmt).ok());
            auto loaded = load_touchstone_file(path);
            REQUIRE(loaded.ok());
            REQUIRE(loaded.value().num_ports == 1);
            for (std::size_t i = 0; i < orig.s11.size(); ++i) {
                REQUIRE(std::abs(loaded.value().s11[i] - orig.s11[i]) < 1e-9);
            }
        }
    }

    SECTION("2-port .s2p round-trip across RI, MA, DB") {
        TouchstoneData orig{};
        orig.num_ports = 2;
        orig.z0_ohms = 50.0;
        orig.comment = "Active PA 2-port S-parameters";
        orig.freqs_hz = {1.0e9, 2.4e9, 6.0e9};
        orig.s2 = {
            S2Matrix{std::polar(0.18, 0.9), std::polar(8.2, -0.8),
                     std::polar(0.04, -1.2), std::polar(0.22, -0.6)},
            S2Matrix{std::polar(0.14, -1.1), std::polar(7.9, -2.1),
                     std::polar(0.05, 1.7), std::polar(0.19, 0.5)},
            S2Matrix{std::polar(0.31, 2.4), std::polar(4.5, 2.7),
                     std::polar(0.08, -2.6), std::polar(0.27, -1.9)}
        };

        for (const TouchstoneFormat fmt :
             {TouchstoneFormat::RI, TouchstoneFormat::MA, TouchstoneFormat::DB}) {
            const std::string text = serialize_touchstone(orig, fmt);
            auto parsed = parse_touchstone_string(text, 2);
            REQUIRE(parsed.ok());
            const auto& d = parsed.value();
            REQUIRE(d.num_ports == 2);
            REQUIRE(d.s2.size() == orig.s2.size());
            for (std::size_t i = 0; i < orig.s2.size(); ++i) {
                REQUIRE(d.freqs_hz[i] == Catch::Approx(orig.freqs_hz[i]).epsilon(1e-12));
                require_s2_close(d.s2[i], orig.s2[i], 1e-9);
            }

            const std::string path = tmp.file("test_roundtrip.s2p");
            REQUIRE(save_touchstone_file(path, orig, fmt).ok());
            auto loaded = load_touchstone_file(path);
            REQUIRE(loaded.ok());
            REQUIRE(loaded.value().num_ports == 2);
            for (std::size_t i = 0; i < orig.s2.size(); ++i) {
                require_s2_close(loaded.value().s2[i], orig.s2[i], 1e-9);
            }
        }
    }

    SECTION("Frequency units HZ/KHZ/MHZ/GHZ and multi-line records") {
        const std::string s2p_ghz =
            "! Multi-line Touchstone test\r\n"
            "# ghz S ri R 75 ! inline comment\r\n"
            "2.0\t0.1 -0.2\r\n"
            "  0.8 0.1  0.05 -0.02\r\n"
            "  -0.15 0.05 ! end of first record\r\n"
            "1.0  0.2 0.0  0.9 -0.1  0.04 0.01  -0.1 0.02\r\n";

        auto parsed = parse_touchstone_string(s2p_ghz, 2);
        REQUIRE(parsed.ok());
        const auto& d = parsed.value();
        REQUIRE(d.z0_ohms == Catch::Approx(75.0));
        REQUIRE(d.freqs_hz.size() == 2U);
        // Unsorted frequencies should be sorted ascending
        REQUIRE(d.freqs_hz[0] == Catch::Approx(1.0e9));
        REQUIRE(d.freqs_hz[1] == Catch::Approx(2.0e9));
        REQUIRE(std::abs(d.s2[0].s11 - Complex{0.2, 0.0}) < 1e-12);
        REQUIRE(std::abs(d.s2[1].s22 - Complex{-0.15, 0.05}) < 1e-12);

        const std::string s1p_hz  = "# HZ S RI R 50\n1000000 0.5 0.1\n";
        const std::string s1p_khz = "# KHZ S RI R 50\n1000 0.5 0.1\n";
        const std::string s1p_mhz = "# MHZ S RI R 50\n1.0 0.5 0.1\n";
        const std::string s1p_ghz = "# GHZ S RI R 50\n0.001 0.5 0.1\n";
        for (const auto& txt : {s1p_hz, s1p_khz, s1p_mhz, s1p_ghz}) {
            auto r = parse_touchstone_string(txt, 1);
            REQUIRE(r.ok());
            REQUIRE(r.value().freqs_hz[0] == Catch::Approx(1.0e6).epsilon(1e-12));
        }
    }

    SECTION("Complex frequency interpolation and clamp behavior") {
        TouchstoneData d{};
        d.num_ports = 2;
        d.freqs_hz = {1.0e9, 3.0e9};
        d.s2 = {
            S2Matrix{{0.1, 0.2}, {0.8, 0.0}, {0.1, -0.1}, {0.0, 0.3}},
            S2Matrix{{0.3, 0.6}, {0.4, 0.4}, {0.3, 0.1}, {0.2, 0.1}}
        };

        auto mid = interpolate_s2(d, 2.0e9, false);
        REQUIRE(mid.ok());
        require_s2_close(mid.value(),
                         S2Matrix{{0.2, 0.4}, {0.6, 0.2}, {0.2, 0.0}, {0.1, 0.2}},
                         1e-12);

        auto s1_mid = interpolate_s1(d, 2.0e9, false);
        REQUIRE(s1_mid.ok());
        REQUIRE(std::abs(s1_mid.value() - Complex{0.2, 0.4}) < 1e-12);

        auto out_no_clamp = interpolate_s2(d, 5.0e9, false);
        REQUIRE(!out_no_clamp.ok());
        REQUIRE(out_no_clamp.error().code == ErrorCode::InvalidArgument);

        auto out_clamped = interpolate_s2(d, 5.0e9, true);
        REQUIRE(out_clamped.ok());
        require_s2_close(out_clamped.value(), d.s2[1], 1e-12);
    }
}

TEST_CASE("2-port T-parameter cascade and fixture de-embedding (active and isolated DUTs)",
          "[unit][cal]") {
    const S2Matrix fixture_in{
        std::polar(0.14, 0.65),
        std::polar(0.84, -1.15),
        std::polar(0.84, -1.15),
        std::polar(0.16, -0.92)
    };
    const S2Matrix fixture_out{
        std::polar(0.12, -0.44),
        std::polar(0.87, -0.78),
        std::polar(0.87, -0.78),
        std::polar(0.15, 1.05)
    };

    SECTION("Cascade consistency between Redheffer star and T-parameter multiplication") {
        auto cas = cascade_s2(fixture_in, fixture_out);
        REQUIRE(cas.ok());

        auto t_in = s_to_t(fixture_in);
        auto t_out = s_to_t(fixture_out);
        REQUIRE(t_in.ok());
        REQUIRE(t_out.ok());
        auto s_from_t = t_to_s(mat_mul(t_in.value(), t_out.value()));
        REQUIRE(s_from_t.ok());

        require_s2_close(cas.value(), s_from_t.value(), 1e-12);

        auto inv_t = mat_inv(t_in.value());
        REQUIRE(inv_t.ok());
        const T2Matrix ident = mat_mul(t_in.value(), inv_t.value());
        REQUIRE(std::abs(ident.t11 - Complex{1.0, 0.0}) < 1e-12);
        REQUIRE(std::abs(ident.t12) < 1e-12);
        REQUIRE(std::abs(ident.t21) < 1e-12);
        REQUIRE(std::abs(ident.t22 - Complex{1.0, 0.0}) < 1e-12);
    }

    SECTION("Exact de-embedding of active non-reciprocal amplifier (S21 != 0)") {
        const S2Matrix dut_active{
            std::polar(0.21, 1.25),
            std::polar(8.40, -1.85), // +18.5 dB forward gain
            std::polar(0.06, 0.72),  // -24.4 dB reverse isolation
            std::polar(0.26, -1.40)
        };

        const S2Matrix embedded = apply_fixtures(fixture_in, dut_active, fixture_out);
        auto recovered = deembed_fixtures(fixture_in, embedded, fixture_out);
        REQUIRE(recovered.ok());
        require_s2_close(recovered.value(), dut_active, 1e-10);
    }

    SECTION("Exact de-embedding of isolated DUT (S21 == 0 Redheffer star fallback)") {
        const S2Matrix dut_isolated{
            std::polar(0.42, -0.83),
            Complex{0.0, 0.0},
            Complex{0.0, 0.0},
            std::polar(0.35, 1.91)
        };

        const S2Matrix embedded = apply_fixtures(fixture_in, dut_isolated, fixture_out);
        REQUIRE(std::abs(embedded.s21) < 1e-15);
        REQUIRE(std::abs(embedded.s12) < 1e-15);

        auto recovered = deembed_fixtures(fixture_in, embedded, fixture_out);
        REQUIRE(recovered.ok());
        require_s2_close(recovered.value(), dut_isolated, 1e-10);
    }
}

TEST_CASE("1-port 3-term OSM calibration exact recovery with non-ideal offset standards",
          "[unit][cal]") {
    OsmErrorTerms truth{};
    truth.freq_hz = 2.4e9;
    truth.e00 = std::polar(0.045, 0.82);
    truth.e11 = std::polar(0.135, -1.14);
    const Complex tracking_true = std::polar(0.89, -1.62);
    truth.delta_e = truth.e00 * truth.e11 - tracking_true;

    // Realistic non-ideal offset open/short/load standards
    const Complex std_open = std::polar(0.992, -0.34);
    const Complex std_short = std::polar(0.995, kPi - 0.29);
    const Complex std_load{0.018, -0.011};

    const Complex m_open = forward_osm_1port(truth, std_open);
    const Complex m_short = forward_osm_1port(truth, std_short);
    const Complex m_load = forward_osm_1port(truth, std_load);

    auto solved_res = solve_osm_1port(truth.freq_hz, m_open, m_short, m_load,
                                      std_open, std_short, std_load);
    REQUIRE(solved_res.ok());
    const auto& solved = solved_res.value();

    REQUIRE(std::abs(solved.e00 - truth.e00) < 1e-11);
    REQUIRE(std::abs(solved.e11 - truth.e11) < 1e-11);
    REQUIRE(std::abs(solved.delta_e - truth.delta_e) < 1e-11);
    REQUIRE(std::abs(solved.reflection_tracking() - tracking_true) < 1e-11);

    const std::vector<Complex> test_gammas = {
        {0.0, 0.0},
        std::polar(0.25, 0.7),
        std::polar(0.78, -2.2),
        std::polar(0.95, 2.95)
    };
    for (const Complex& g_true : test_gammas) {
        const Complex raw = forward_osm_1port(truth, g_true);
        auto corr = apply_osm_1port(solved, raw);
        REQUIRE(corr.ok());
        REQUIRE(std::abs(corr.value() - g_true) < 1e-11);
    }
}

TEST_CASE("2-port 12-term SOLT calibration exact algebraic recovery on active amplifier",
          "[unit][cal]") {
    SoltErrorTerms e_true{};
    e_true.freq_hz = 2.4e9;
    e_true.edf = std::polar(0.042, 0.38);
    e_true.esf = std::polar(0.125, -1.05);
    e_true.erf = std::polar(0.865, -2.10);
    e_true.elf = std::polar(0.095, 1.42);
    e_true.etf = std::polar(0.735, -2.75);
    e_true.exf = std::polar(0.0025, 0.61);

    e_true.edr = std::polar(0.038, -0.52);
    e_true.esr = std::polar(0.118, 0.94);
    e_true.err = std::polar(0.855, -2.25);
    e_true.elr = std::polar(0.088, -1.33);
    e_true.etr = std::polar(0.725, -2.81);
    e_true.exr = std::polar(0.0021, -0.44);

    // Non-ideal offset OSL standards + flush thru + isolation
    const Complex std_open = std::polar(0.994, -0.25);
    const Complex std_short = std::polar(0.996, kPi - 0.22);
    const Complex std_load{0.012, -0.009};

    const S2Matrix s_open{std_open, {0.0, 0.0}, {0.0, 0.0}, std_open};
    const S2Matrix s_short{std_short, {0.0, 0.0}, {0.0, 0.0}, std_short};
    const S2Matrix s_load{std_load, {0.0, 0.0}, {0.0, 0.0}, std_load};
    const S2Matrix s_thru{{0.0, 0.0}, {1.0, 0.0}, {1.0, 0.0}, {0.0, 0.0}};
    const S2Matrix s_isol{{0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}};

    const S2Matrix m_open = forward_solt_2port(e_true, s_open);
    const S2Matrix m_short = forward_solt_2port(e_true, s_short);
    const S2Matrix m_load = forward_solt_2port(e_true, s_load);
    const S2Matrix m_thru = forward_solt_2port(e_true, s_thru);
    const S2Matrix m_isol = forward_solt_2port(e_true, s_isol);

    SoltMeasurements meas{};
    meas.freq_hz = e_true.freq_hz;
    meas.p1_open = m_open.s11;
    meas.p1_short = m_short.s11;
    meas.p1_load = m_load.s11;
    meas.p2_open = m_open.s22;
    meas.p2_short = m_short.s22;
    meas.p2_load = m_load.s22;
    meas.thru = m_thru;
    meas.isol_s21 = m_isol.s21;
    meas.isol_s12 = m_isol.s12;

    auto solved_res = solve_solt_2port(meas, std_open, std_short, std_load);
    REQUIRE(solved_res.ok());
    const auto& e_sol = solved_res.value();

    // Verify all 12 solved terms match ground truth
    REQUIRE(std::abs(e_sol.edf - e_true.edf) < 1e-11);
    REQUIRE(std::abs(e_sol.esf - e_true.esf) < 1e-11);
    REQUIRE(std::abs(e_sol.erf - e_true.erf) < 1e-11);
    REQUIRE(std::abs(e_sol.elf - e_true.elf) < 1e-11);
    REQUIRE(std::abs(e_sol.etf - e_true.etf) < 1e-11);
    REQUIRE(std::abs(e_sol.exf - e_true.exf) < 1e-11);
    REQUIRE(std::abs(e_sol.edr - e_true.edr) < 1e-11);
    REQUIRE(std::abs(e_sol.esr - e_true.esr) < 1e-11);
    REQUIRE(std::abs(e_sol.err - e_true.err) < 1e-11);
    REQUIRE(std::abs(e_sol.elr - e_true.elr) < 1e-11);
    REQUIRE(std::abs(e_sol.etr - e_true.etr) < 1e-11);
    REQUIRE(std::abs(e_sol.exr - e_true.exr) < 1e-11);

    // Active, non-reciprocal GaN power amplifier DUT
    const S2Matrix dut_true{
        std::polar(0.24, 1.05),
        std::polar(9.12, -1.72), // +19.2 dB gain
        std::polar(0.052, 0.85), // -25.7 dB reverse isolation
        std::polar(0.28, -0.95)
    };

    const S2Matrix raw = forward_solt_2port(e_true, dut_true);
    // Raw uncalibrated S21 differs significantly (> 2 dB)
    REQUIRE(std::abs(rflab::complex_to_db(raw.s21) - rflab::complex_to_db(dut_true.s21)) > 1.5);

    auto corr_res = apply_solt_2port(e_sol, raw);
    REQUIRE(corr_res.ok());
    const auto& dut_rec = corr_res.value();

    REQUIRE(std::abs(dut_rec.s11 - dut_true.s11) < 1e-10);
    REQUIRE(std::abs(dut_rec.s21 - dut_true.s21) < 1e-10);
    REQUIRE(std::abs(dut_rec.s12 - dut_true.s12) < 1e-10);
    REQUIRE(std::abs(dut_rec.s22 - dut_true.s22) < 1e-10);

    REQUIRE(phase_error_deg(dut_rec.s11, dut_true.s11) < 1e-7);
    REQUIRE(phase_error_deg(dut_rec.s21, dut_true.s21) < 1e-7);
    REQUIRE(phase_error_deg(dut_rec.s12, dut_true.s12) < 1e-7);
    REQUIRE(phase_error_deg(dut_rec.s22, dut_true.s22) < 1e-7);
}

TEST_CASE("ScalarLossTable, ScalarBenchCalibration de-embedding, and closed-loop power leveling",
          "[unit][cal]") {
    ScopedTempDir tmp("scalar_cal");

    SECTION("ScalarLossTable from Touchstone S21 and JSON round-trip") {
        TouchstoneData s2p{};
        s2p.num_ports = 2;
        s2p.freqs_hz = {1.0e9, 3.0e9, 5.0e9};
        s2p.s2 = {
            S2Matrix{{}, std::polar(rflab::db_to_lin_mag(-2.0), -0.5), {}, {}},
            S2Matrix{{}, std::polar(rflab::db_to_lin_mag(-3.0), -1.5), {}, {}},
            S2Matrix{{}, std::polar(rflab::db_to_lin_mag(-4.0), -2.5), {}, {}}
        };

        auto tbl_res = ScalarLossTable::from_touchstone_s21(s2p);
        REQUIRE(tbl_res.ok());
        const auto& tbl = tbl_res.value();
        REQUIRE(tbl.size() == 3U);
        REQUIRE(tbl.loss_at_hz(2.0e9).value() == Catch::Approx(2.5).margin(1e-9));
        REQUIRE(!tbl.loss_at_hz(6.0e9, false).ok());
        REQUIRE(tbl.loss_at_hz(6.0e9, true).value() == Catch::Approx(4.0).margin(1e-9));

        const std::string json_path = tmp.file("loss_table.json");
        REQUIRE(tbl.save_json(json_path).ok());
        auto loaded = ScalarLossTable::load_json(json_path);
        REQUIRE(loaded.ok());
        REQUIRE(loaded.value().size() == 3U);
        REQUIRE(loaded.value().loss_at_hz(4.0e9).value() == Catch::Approx(3.5).margin(1e-9));
    }

    SECTION("ScalarBenchCalibration sign conventions, validity window, and JSON persistence") {
        ScalarLossTable cable_in;
        cable_in.add_point(1.0e9, 1.5);
        cable_in.add_point(6.0e9, 2.5);

        ScalarLossTable pout_atten;
        pout_atten.add_point(1.0e9, 31.0);
        pout_atten.add_point(6.0e9, 32.0);

        ScalarBenchCalibration bench_cal{};
        bench_cal.set_input_coupler_loss(20.0, cable_in);
        bench_cal.pout_path_loss = pout_atten;
        bench_cal.calibrated_timestamp_ms = 1'000'000;
        bench_cal.max_age_hours = 24.0;

        // At 1 GHz: pin_offset = 20.0 - 1.5 = +18.5 dB; pout_offset = +31.0 dB
        REQUIRE(bench_cal.pin_offset_db(1.0e9).value() == Catch::Approx(18.5).margin(1e-9));
        REQUIRE(bench_cal.deembed_pin_dbm(1.0e9, -20.0).value() == Catch::Approx(-1.5).margin(1e-9));
        REQUIRE(bench_cal.deembed_pout_dbm(1.0e9, -1.0).value() == Catch::Approx(30.0).margin(1e-9));

        REQUIRE(bench_cal.is_valid_for(1.0e9, 6.0e9, 1'000'000 + 3'600'000));
        REQUIRE(!bench_cal.is_valid_for(1.0e9, 6.0e9, 1'000'000 + 25LL * 3'600'000LL));
        REQUIRE(!bench_cal.is_valid_for(0.5e9, 6.0e9, 1'000'000));

        const std::string cal_path = tmp.file("bench_cal.json");
        REQUIRE(bench_cal.save_json(cal_path).ok());
        auto reloaded = ScalarBenchCalibration::load_json(cal_path);
        REQUIRE(reloaded.ok());
        REQUIRE(reloaded.value().deembed_pin_dbm(6.0e9, -20.0).value() ==
                Catch::Approx(-2.5).margin(1e-9));

        // Inline cable after Pin sensor reference plane -> negative offset (Pin_dut = Pin_meas - loss)
        bench_cal.set_input_inline_cable_loss(cable_in);
        REQUIRE(bench_cal.pin_offset_db(1.0e9).value() == Catch::Approx(-1.5).margin(1e-9));
        REQUIRE(bench_cal.deembed_pin_dbm(1.0e9, 0.0).value() == Catch::Approx(-1.5).margin(1e-9));
    }

    SECTION("run_power_leveling convergence, overdrive clamping, and AbortToken abort") {
        PowerLevelerConfig cfg{};
        cfg.tolerance_db = 0.005;
        cfg.max_iterations = 15;
        cfg.min_source_dbm = -60.0;
        cfg.max_source_dbm = 15.0;
        cfg.damping = 0.85;

        // 1. Nonlinear compressing pre-driver + 3.2 dB cable loss converges < 0.01 dB
        double src_dbm = -10.0;
        auto set_src = [&](double v) -> Result<void> {
            src_dbm = v;
            return Result<void>::success();
        };
        auto meas_pin = [&]() -> Result<double> {
            const double linear_pin = src_dbm - 3.2;
            const double compression = 0.04 * std::max(0.0, src_dbm - 2.0);
            return linear_pin - compression;
        };

        auto res = run_power_leveling(5.0, 0.0, cfg, set_src, meas_pin);
        REQUIRE(res.ok());
        REQUIRE(res.value().converged);
        REQUIRE(std::abs(res.value().residual_db) < 0.01);
        REQUIRE(res.value().final_source_dbm <= cfg.max_source_dbm);

        // 2. Overdrive target clamps safely at max_source_dbm without exceeding ceiling
        double max_commanded = -100.0;
        auto set_src_track = [&](double v) -> Result<void> {
            max_commanded = std::max(max_commanded, v);
            src_dbm = v;
            return Result<void>::success();
        };
        auto clamped = run_power_leveling(25.0, 5.0, cfg, set_src_track, meas_pin);
        REQUIRE(clamped.ok());
        REQUIRE(!clamped.value().converged);
        REQUIRE(max_commanded <= cfg.max_source_dbm + 1e-12);
        REQUIRE(clamped.value().final_source_dbm == Catch::Approx(cfg.max_source_dbm));

        // 3. Cooperative AbortToken cancels mid-iteration
        AbortToken abort;
        int call_count = 0;
        auto meas_with_abort = [&]() -> Result<double> {
            ++call_count;
            if (call_count == 2) {
                abort.request_abort("Mid-leveling E-stop");
            }
            return src_dbm - 3.2;
        };
        auto aborted = run_power_leveling(5.0, -20.0, cfg, set_src, meas_with_abort, &abort);
        REQUIRE(!aborted.ok());
        REQUIRE(aborted.error().code == ErrorCode::Aborted);
        REQUIRE(call_count == 2);
    }
}

TEST_CASE("RF metrics: compression, PAE/drain efficiency, VSWR, return loss, ACPR, harmonics",
          "[unit][cal]") {
    SECTION("extract_compression exact P1dB, P3dB, Psat on analytical Rapp PA curve") {
        const double g_ss_db = 20.0;
        const double psat_dbm = 30.0;
        const double p_smooth = 2.0;
        const double psat_w = rflab::dbm_to_watts(psat_dbm);

        std::vector<double> pin;
        std::vector<double> pout;
        for (double p = -20.0; p <= 24.0 + 1e-9; p += 0.25) {
            const double p_lin_w = rflab::dbm_to_watts(p + g_ss_db);
            const double ratio = p_lin_w / psat_w;
            const double p_out_w = p_lin_w / std::pow(1.0 + std::pow(ratio, p_smooth), 1.0 / p_smooth);
            pin.push_back(p);
            pout.push_back(rflab::watts_to_dbm(p_out_w));
        }

        // Exact analytical Rapp compression points
        const double c1 = std::pow(10.0, 0.1);
        const double c3 = std::pow(10.0, 0.3);
        const double expected_p1db_in =
            psat_dbm - g_ss_db + 10.0 * std::log10(std::sqrt(c1 * c1 - 1.0));
        const double expected_p1db_out = expected_p1db_in + (g_ss_db - 1.0);
        const double expected_p3db_in =
            psat_dbm - g_ss_db + 10.0 * std::log10(std::sqrt(c3 * c3 - 1.0));
        const double expected_p3db_out = expected_p3db_in + (g_ss_db - 3.0);

        const CompressionSummary comp = extract_compression(pin, pout);
        REQUIRE(comp.small_signal_gain_db == Catch::Approx(g_ss_db).margin(0.01));
        REQUIRE(comp.p1db_found);
        REQUIRE(comp.p1db_in_dbm == Catch::Approx(expected_p1db_in).margin(0.02));
        REQUIRE(comp.p1db_out_dbm == Catch::Approx(expected_p1db_out).margin(0.02));
        REQUIRE(comp.p3db_found);
        REQUIRE(comp.p3db_in_dbm == Catch::Approx(expected_p3db_in).margin(0.02));
        REQUIRE(comp.p3db_out_dbm == Catch::Approx(expected_p3db_out).margin(0.02));
        REQUIRE(comp.psat_dbm == Catch::Approx(psat_dbm).margin(0.02));

        // Non-compressing linear DUT edge case
        const std::vector<double> lin_pin = {-20.0, -15.0, -10.0, -5.0, 0.0, 5.0};
        const std::vector<double> lin_pout = {-5.0, 0.0, 5.0, 10.0, 15.0, 20.0};
        const CompressionSummary lin_comp = extract_compression(lin_pin, lin_pout);
        REQUIRE(lin_comp.small_signal_gain_db == Catch::Approx(15.0).margin(1e-9));
        REQUIRE(!lin_comp.p1db_found);
        REQUIRE(!lin_comp.p3db_found);
        REQUIRE(lin_comp.psat_dbm == Catch::Approx(20.0).margin(1e-9));
    }

    SECTION("PAE and Drain Efficiency (CW, pulsed duty cycle, zero DC edge case)") {
        // Pin = 20 dBm (0.1 W), Pout = 30 dBm (1.0 W), Pdc = 2.0 W
        REQUIRE(compute_pae_pct(20.0, 30.0, 2.0, 1.0) == Catch::Approx(45.0).margin(1e-9));
        REQUIRE(compute_drain_eff_pct(30.0, 2.0, 1.0) == Catch::Approx(50.0).margin(1e-9));

        // Pulsed 10% duty cycle with average Pdc = 0.2 W -> identical PAE/eta_D
        REQUIRE(compute_pae_pct(20.0, 30.0, 0.2, 0.1) == Catch::Approx(45.0).margin(1e-9));
        REQUIRE(compute_drain_eff_pct(30.0, 0.2, 0.1) == Catch::Approx(50.0).margin(1e-9));

        // Zero or negative DC power edge cases
        REQUIRE(compute_pae_pct(20.0, 30.0, 0.0, 1.0) == 0.0);
        REQUIRE(compute_pae_pct(20.0, 30.0, -1.0, 1.0) == 0.0);
        REQUIRE(compute_drain_eff_pct(30.0, 0.0, 1.0) == 0.0);
        REQUIRE(compute_drain_eff_pct(30.0, 2.0, 0.0) == 0.0);
    }

    SECTION("VSWR and Return Loss") {
        REQUIRE(compute_vswr(Complex{0.0, 0.0}) == Catch::Approx(1.0));
        REQUIRE(compute_vswr(Complex{1.0 / 3.0, 0.0}) == Catch::Approx(2.0).margin(1e-12));
        REQUIRE(std::isinf(compute_vswr(Complex{1.0, 0.0})));

        REQUIRE(compute_return_loss_db(Complex{0.1, 0.0}) == Catch::Approx(20.0).margin(1e-12));
        REQUIRE(compute_return_loss_db(Complex{0.0, -1.0}) == Catch::Approx(0.0).margin(1e-12));
        REQUIRE(compute_return_loss_db(Complex{0.0, 0.0}) == Catch::Approx(300.0).margin(1e-12));
    }

    SECTION("ACPR and Harmonics extraction") {
        std::vector<double> freqs;
        std::vector<double> powers;
        for (double f = 2.35e9; f <= 2.45e9 + 1.0; f += 1.0e6) {
            freqs.push_back(f);
            double p_dbm = -110.0;
            if (std::abs(f - 2.40e9) <= 5.0e6) {
                p_dbm = 0.0; // Main channel: 11 bins @ 0 dBm
            } else if (std::abs(f - 2.38e9) <= 5.0e6) {
                p_dbm = -40.0; // Lower adj: 11 bins @ -40 dBm -> -40 dBc
            } else if (std::abs(f - 2.42e9) <= 5.0e6) {
                p_dbm = -42.0; // Upper adj: 11 bins @ -42 dBm -> -42 dBc
            }
            powers.push_back(p_dbm);
        }

        auto acpr_res = compute_acpr(freqs, powers, 2.40e9, 10.0e6, 20.0e6, 10.0e6);
        REQUIRE(acpr_res.ok());
        REQUIRE(acpr_res.value().acpr_lower_dbc == Catch::Approx(-40.0).margin(0.01));
        REQUIRE(acpr_res.value().acpr_upper_dbc == Catch::Approx(-42.0).margin(0.01));

        std::vector<double> h_freqs;
        std::vector<double> h_powers;
        for (double f = 1.0e9; f <= 8.0e9 + 1.0; f += 10.0e6) {
            h_freqs.push_back(f);
            double p = -100.0;
            if (std::abs(f - 2.4e9) < 1.0) p = 25.0;
            if (std::abs(f - 4.8e9) < 1.0) p = -5.0;
            if (std::abs(f - 7.2e9) < 1.0) p = -12.0;
            h_powers.push_back(p);
        }

        const auto harmonics = extract_harmonics(h_freqs, h_powers, 2.4e9, 4, 2.0e6);
        REQUIRE(harmonics.size() == 3U);
        REQUIRE(harmonics[0].order == 1);
        REQUIRE(harmonics[0].freq_hz == Catch::Approx(2.4e9));
        REQUIRE(harmonics[0].power_dbm == Catch::Approx(25.0));
        REQUIRE(harmonics[0].dbc == Catch::Approx(0.0));

        REQUIRE(harmonics[1].order == 2);
        REQUIRE(harmonics[1].freq_hz == Catch::Approx(4.8e9));
        REQUIRE(harmonics[1].dbc == Catch::Approx(-30.0));

        REQUIRE(harmonics[2].order == 3);
        REQUIRE(harmonics[2].freq_hz == Catch::Approx(7.2e9));
        REQUIRE(harmonics[2].dbc == Catch::Approx(-37.0));
    }
}
