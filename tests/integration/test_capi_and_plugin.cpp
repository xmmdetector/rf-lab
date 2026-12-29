#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab_capi.h>

#include <rflab/cal/touchstone.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/drivers/roles.hpp>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

struct CSessionDeleter {
    void operator()(rflab_session_t* s) const noexcept {
        rflab_session_destroy(s);
    }
};

using ScopedCSession = std::unique_ptr<rflab_session_t, CSessionDeleter>;

class ScopedTempDir {
public:
    explicit ScopedTempDir(const std::string& tag) {
        static std::atomic<uint64_t> counter{0};
        const auto id = counter.fetch_add(1, std::memory_order_relaxed);
        dir_ = std::filesystem::temp_directory_path() /
               ("rflab_capi_" + tag + "_" + std::to_string(rflab::current_timestamp_ms()) +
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

std::string write_flat_loss_s2p(const ScopedTempDir& tmp, const std::string& name, double loss_db) {
    rflab::cal::TouchstoneData ts{};
    ts.num_ports = 2;
    ts.z0_ohms = 50.0;
    ts.freqs_hz = {100.0e6, 20.0e9};
    const rflab::Complex s21{rflab::db_to_lin_mag(-loss_db), 0.0};
    ts.s2 = {
        rflab::cal::S2Matrix{{0.0, 0.0}, s21, s21, {0.0, 0.0}},
        rflab::cal::S2Matrix{{0.0, 0.0}, s21, s21, {0.0, 0.0}}
    };
    const std::string path = tmp.file(name);
    REQUIRE(rflab::cal::save_touchstone_file(path, ts).ok());
    return path;
}

std::string find_discovered_addr(const nlohmann::json& arr, const std::string& idn_substr) {
    for (const auto& item : arr) {
        const std::string idn = item.value("idn", "");
        if (idn.find(idn_substr) != std::string::npos) {
            return item.value("address", "");
        }
    }
    return {};
}

std::string find_scan_status(const nlohmann::json& scan_json, const std::string& kind) {
    for (const auto& m : scan_json.at("measurements")) {
        if (m.value("kind", "") == kind) {
            return m.value("status", "");
        }
    }
    return {};
}

} // namespace

TEST_CASE("C11 FFI (rflab_core.dll) full session lifecycle with VirtualBench",
          "[integration][capi]") {
    ScopedTempDir tmp("lifecycle");

    REQUIRE(rflab_version_string() != nullptr);
    REQUIRE(std::string(rflab_version_string()) == "1.0.0");

    // NULL safety checks
    rflab_session_destroy(nullptr);
    REQUIRE(rflab_start_virtual_bench(nullptr, 0) == RFLAB_ERR_INVALID_ARGUMENT);

    ScopedCSession session(rflab_session_create(RFLAB_PROFILES_DIR));
    REQUIRE(session != nullptr);

    std::vector<char> buf(256U * 1024U, '\0');

    // 1. List profiles + verify small-buffer error reporting via rflab_last_error
    char tiny[8]{};
    REQUIRE(rflab_list_profiles(session.get(), tiny, sizeof(tiny)) == RFLAB_ERR_INVALID_ARGUMENT);
    char err_buf[512]{};
    REQUIRE(rflab_last_error(session.get(), err_buf, sizeof(err_buf)) == RFLAB_OK);
    REQUIRE(std::string(err_buf).find("too small") != std::string::npos);

    REQUIRE(rflab_list_profiles(session.get(), buf.data(), buf.size()) == RFLAB_OK);
    const auto profiles_json = nlohmann::json::parse(buf.data());
    REQUIRE(profiles_json.is_array());
    REQUIRE(profiles_json.size() >= 30U);

    // 2. Start virtual bench on ephemeral ports and discover all 8 instruments
    REQUIRE(rflab_start_virtual_bench(session.get(), 0) == RFLAB_OK);

    REQUIRE(rflab_discover_resources(session.get(), nullptr, buf.data(), buf.size()) == RFLAB_OK);
    const auto resources_json = nlohmann::json::parse(buf.data());
    REQUIRE(resources_json.is_array());

    const std::string src_addr = find_discovered_addr(resources_json, "N5182B");
    const std::string pin_addr = find_discovered_addr(resources_json, "U2044XA");
    const std::string pout_addr = find_discovered_addr(resources_json, "NRP8S");
    const std::string timing_addr = find_discovered_addr(resources_json, "81150A");
    REQUIRE(!src_addr.empty());
    REQUIRE(!pin_addr.empty());
    REQUIRE(!pout_addr.empty());
    REQUIRE(!timing_addr.empty());

    // 3. Assign bench roles (including auto-IDN resolution with empty profile_id on Pout)
    REQUIRE(rflab_assign_role(session.get(), RFLAB_ROLE_SOURCE, src_addr.c_str(), "keysight_n5182b_mxg") == RFLAB_OK);
    REQUIRE(rflab_assign_role(session.get(), RFLAB_ROLE_PIN_SENSOR, pin_addr.c_str(), "keysight_u2044xa") == RFLAB_OK);
    REQUIRE(rflab_assign_role(session.get(), RFLAB_ROLE_POUT_SENSOR, pout_addr.c_str(), "") == RFLAB_OK);
    REQUIRE(rflab_assign_role(session.get(), RFLAB_ROLE_PULSE_TIMING, timing_addr.c_str(), "keysight_81150a") == RFLAB_OK);

    // 4. Scan capabilities before and after loading scalar .s2p calibrations
    REQUIRE(rflab_scan_capabilities(session.get(), buf.data(), buf.size()) == RFLAB_OK);
    const auto scan_pre = nlohmann::json::parse(buf.data());
    REQUIRE(scan_pre.at("measurements").size() == 14U);
    REQUIRE(find_scan_status(scan_pre, "CwPowerSweep") == "NeedsCalibration");

    const std::string pin_s2p = write_flat_loss_s2p(tmp, "capi_pin.s2p", 2.34);
    const std::string pout_s2p = write_flat_loss_s2p(tmp, "capi_pout.s2p", 20.96);
    REQUIRE(rflab_load_calibration_s2p(session.get(), 0, pin_s2p.c_str()) == RFLAB_OK);
    REQUIRE(rflab_load_calibration_s2p(session.get(), 1, pout_s2p.c_str()) == RFLAB_OK);

    REQUIRE(rflab_scan_capabilities(session.get(), buf.data(), buf.size()) == RFLAB_OK);
    const auto scan_post = nlohmann::json::parse(buf.data());
    REQUIRE(find_scan_status(scan_post, "CwPowerSweep") == "Available");

    // 5. Chronograph validation (valid and invalid plans)
    const nlohmann::json valid_timing = {
        {"enabled", true},
        {"period_s", 100.0e-6},
        {"drain_delay_s", 0.0},
        {"drain_width_s", 25.0e-6},
        {"rf_delay_s", 5.0e-6},
        {"rf_width_s", 15.0e-6},
        {"sensor_gate_delay_s", 8.0e-6},
        {"sensor_gate_width_s", 8.0e-6},
        {"use_external_trigger", true},
        {"pulsed_drain", true}
    };
    const std::string valid_timing_str = valid_timing.dump();
    REQUIRE(rflab_validate_chronograph(session.get(), valid_timing_str.c_str(), buf.data(), buf.size()) == RFLAB_OK);
    const auto chrono_ok = nlohmann::json::parse(buf.data());
    REQUIRE(chrono_ok.at("valid").get<bool>());
    REQUIRE(chrono_ok.at("duty_cycle_pct").get<double>() == Catch::Approx(15.0).margin(1e-6));

    nlohmann::json bad_timing = valid_timing;
    bad_timing["sensor_gate_delay_s"] = 4.0e-6; // Starts before RF pulse!
    const std::string bad_timing_str = bad_timing.dump();
    REQUIRE(rflab_validate_chronograph(session.get(), bad_timing_str.c_str(), buf.data(), buf.size()) == RFLAB_OK);
    const auto chrono_bad = nlohmann::json::parse(buf.data());
    REQUIRE(!chrono_bad.at("valid").get<bool>());
    REQUIRE(!chrono_bad.at("violations").empty());

    // 6. Execute JSON sweep plan through rflab_run_sweep_json
    const nlohmann::json sweep_plan = {
        {"name", "C-API CW Sweep"},
        {"safety", {
            {"max_source_dbm", 15.0},
            {"max_drain_current_a", 2.0},
            {"max_gate_current_a", 0.05},
            {"max_drain_voltage_v", 32.0}
        }},
        {"steps", nlohmann::json::array({
            {
                {"kind", "CwPowerSweep"},
                {"name", "C-API 2.4GHz Sweep"},
                {"start_freq_hz", 2.4e9},
                {"stop_freq_hz", 2.4e9},
                {"freq_points", 1},
                {"start_pin_dbm", -15.0},
                {"stop_pin_dbm", -5.0},
                {"power_points", 5},
                {"enable_power_leveling", true},
                {"level_tol_db", 0.05}
            }
        })}
    };
    const std::string plan_str = sweep_plan.dump();
    REQUIRE(rflab_run_sweep_json(session.get(), plan_str.c_str(), buf.data(), buf.size()) == RFLAB_OK);
    const auto sweep_out = nlohmann::json::parse(buf.data());
    REQUIRE(!sweep_out.at("aborted").get<bool>());
    REQUIRE(sweep_out.at("power_results").size() == 1U);
    REQUIRE(sweep_out.at("power_results")[0].at("points").size() == 5U);
    for (const auto& pt : sweep_out.at("power_results")[0].at("points")) {
        const double target = pt.at("target_pin_dbm").get<double>();
        const double actual = pt.at("pin_dut_dbm").get<double>();
        REQUIRE(std::abs(actual - target) < 0.1);
    }

    // 7. Emergency abort, role clearing, virtual bench stop, and clean destroy
    REQUIRE(rflab_emergency_abort(session.get()) == RFLAB_OK);
    REQUIRE(rflab_clear_role(session.get(), RFLAB_ROLE_SOURCE) == RFLAB_OK);
    REQUIRE(rflab_stop_virtual_bench(session.get()) == RFLAB_OK);
    session.reset();
}

TEST_CASE("Dynamic external C11 plugin DLL (sample_custom_driver.dll) via C API and C++ registry",
          "[integration][capi]") {
    ScopedTempDir tmp("plugin");
    const std::string dll_path = std::string(RFLAB_BIN_DIR) + "/sample_custom_driver.dll";
    REQUIRE(std::filesystem::exists(dll_path));

    SECTION("Full C API plugin load, role assignment, capability scan, and live sweep") {
        ScopedCSession session(rflab_session_create(nullptr));
        REQUIRE(session != nullptr);

        REQUIRE(rflab_load_plugin(session.get(), dll_path.c_str()) == RFLAB_OK);

        std::vector<char> buf(128U * 1024U, '\0');
        REQUIRE(rflab_list_profiles(session.get(), buf.data(), buf.size()) == RFLAB_OK);
        const auto profiles = nlohmann::json::parse(buf.data());
        REQUIRE(profiles.is_array());
        bool found_plugin_profile = false;
        for (const auto& p : profiles) {
            if (p.value("profile_id", "") == "custom_c_rf_combo") {
                found_plugin_profile = true;
                REQUIRE(p.value("dialect", "") == "plugin");
            }
        }
        REQUIRE(found_plugin_profile);

        // Assign custom_c_rf_combo to Source and Pout
        REQUIRE(rflab_assign_role(session.get(), RFLAB_ROLE_SOURCE, "custom://combo0", "custom_c_rf_combo") == RFLAB_OK);
        REQUIRE(rflab_assign_role(session.get(), RFLAB_ROLE_POUT_SENSOR, "custom://combo0", "custom_c_rf_combo") == RFLAB_OK);

        // Load flat 0 dB Touchstone cal so CwPowerSweep transitions to Available
        const std::string zero_s2p = write_flat_loss_s2p(tmp, "plugin_zero.s2p", 0.0);
        REQUIRE(rflab_load_calibration_s2p(session.get(), 0, zero_s2p.c_str()) == RFLAB_OK);
        REQUIRE(rflab_load_calibration_s2p(session.get(), 1, zero_s2p.c_str()) == RFLAB_OK);

        REQUIRE(rflab_scan_capabilities(session.get(), buf.data(), buf.size()) == RFLAB_OK);
        const auto scan = nlohmann::json::parse(buf.data());
        REQUIRE(find_scan_status(scan, "CwPowerSweep") == "Available");
        REQUIRE(scan.at("bench").size() == 2U);
        for (const auto& entry : scan.at("bench")) {
            REQUIRE(entry.at("connected").get<bool>());
            REQUIRE(entry.at("idn").get<std::string>() == "RF Lab SDK Example,CustomC11Combo,SN-0001,1.0.0");
        }

        // Run a live CW power sweep through the pure-C plugin vtable
        const nlohmann::json plan = {
            {"name", "Plugin C11 Sweep"},
            {"safety", {{"max_source_dbm", 15.0}}},
            {"steps", nlohmann::json::array({
                {
                    {"kind", "CwPowerSweep"},
                    {"name", "Custom Combo Sweep"},
                    {"start_freq_hz", 2.4e9},
                    {"stop_freq_hz", 2.4e9},
                    {"freq_points", 1},
                    {"start_pin_dbm", -15.0},
                    {"stop_pin_dbm", 0.0},
                    {"power_points", 4},
                    {"enable_power_leveling", false}
                }
            })}
        };
        const std::string plan_str = plan.dump();
        REQUIRE(rflab_run_sweep_json(session.get(), plan_str.c_str(), buf.data(), buf.size()) == RFLAB_OK);

        const auto out = nlohmann::json::parse(buf.data());
        REQUIRE(!out.at("aborted").get<bool>());
        REQUIRE(out.at("power_results").size() == 1U);
        const auto& pts = out.at("power_results")[0].at("points");
        REQUIRE(pts.size() == 4U);
        for (const auto& pt : pts) {
            const double src_dbm = pt.at("source_set_dbm").get<double>();
            const double pout_dbm = pt.at("pout_meas_dbm").get<double>();
            REQUIRE(std::isfinite(pout_dbm));
            // Separate per-role handles return SAMPLE_NOISE_DBM (-120 dBm); shared handles return src - 2 dB
            const bool matches_separate = std::abs(pout_dbm - (-120.0)) < 1e-6;
            const bool matches_loopback = std::abs(pout_dbm - (src_dbm - 2.0)) < 1e-6;
            REQUIRE((matches_separate || matches_loopback));
        }
    }

    SECTION("Direct combo plugin handle verifies exact -2.0 dB internal RF loopback and emergency_off") {
        rflab::drivers::DriverRegistry reg;
        auto pid = reg.load_plugin_dll(dll_path);
        REQUIRE(pid.ok());
        REQUIRE(pid.value() == "custom_c_rf_combo");

        auto inst_res = reg.instantiate("custom_c_rf_combo", "custom://loopback0");
        REQUIRE(inst_res.ok());
        auto inst = inst_res.value();
        REQUIRE(inst->connect().ok());

        auto idn = inst->identify();
        REQUIRE(idn.ok());
        REQUIRE(idn.value() == "RF Lab SDK Example,CustomC11Combo,SN-0001,1.0.0");

        auto src = std::dynamic_pointer_cast<rflab::drivers::IRfSource>(inst);
        auto sensor = std::dynamic_pointer_cast<rflab::drivers::IPowerSensor>(inst);
        REQUIRE(src != nullptr);
        REQUIRE(sensor != nullptr);

        // RF OFF -> noise floor (-120 dBm)
        REQUIRE(src->set_rf_enable(false).ok());
        auto p_off = sensor->measure_power_dbm();
        REQUIRE(p_off.ok());
        REQUIRE(p_off.value() == Catch::Approx(-120.0).margin(1e-9));

        // RF ON at -8.0 dBm -> exact -2.0 dB loopback (-10.0 dBm)
        REQUIRE(src->set_frequency_hz(2.4e9).ok());
        REQUIRE(src->set_power_dbm(-8.0).ok());
        REQUIRE(src->set_rf_enable(true).ok());
        auto p_on = sensor->measure_power_dbm();
        REQUIRE(p_on.ok());
        REQUIRE(p_on.value() == Catch::Approx(-10.0).margin(1e-9));

        // emergency_off immediately kills RF back to -120 dBm
        REQUIRE(inst->emergency_off().ok());
        auto p_estop = sensor->measure_power_dbm();
        REQUIRE(p_estop.ok());
        REQUIRE(p_estop.value() == Catch::Approx(-120.0).margin(1e-9));

        inst->disconnect();
    }
}
