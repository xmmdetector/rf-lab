#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <rflab/core/types.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/transport/pxi_dll_host.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using rflab::ErrorCode;
using rflab::Role;
using rflab::drivers::DriverProfile;
using rflab::drivers::DriverRegistry;
using rflab::drivers::QuirkConfig;
using rflab::drivers::ScpiOutputParser;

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

template <typename FloatT>
std::vector<uint8_t> encode_ieee_floats(const std::vector<FloatT>& vals, bool big_endian) {
    constexpr bool host_big = (std::endian::native == std::endian::big);
    const bool reverse_bytes = (big_endian != host_big);
    std::vector<uint8_t> bytes;
    bytes.reserve(vals.size() * sizeof(FloatT));
    for (FloatT v : vals) {
        uint8_t raw[sizeof(FloatT)]{};
        std::memcpy(raw, &v, sizeof(FloatT));
        if (reverse_bytes) {
            std::reverse(std::begin(raw), std::end(raw));
        }
        bytes.insert(bytes.end(), std::begin(raw), std::end(raw));
    }
    return bytes;
}

bool has_role(const std::vector<Role>& roles, Role target) {
    return std::find(roles.begin(), roles.end(), target) != roles.end();
}

} // namespace

TEST_CASE("DriverRegistry loads all JSON profiles and matches real-world *IDN? strings",
          "[unit][quirks]") {
    DriverRegistry registry;
    auto loaded_res = registry.load_profiles_from_directory(RFLAB_PROFILES_DIR);
    REQUIRE(loaded_res.ok());
    REQUIRE(loaded_res.value() >= 30U);

    const auto profiles = registry.list_profiles();
    REQUIRE(profiles.size() >= 30U);

    for (const auto& p : profiles) {
        INFO("Validating profile: " << p.profile_id);
        REQUIRE(!p.profile_id.empty());
        REQUIRE(!p.manufacturer.empty());
        REQUIRE(!p.model.empty());
        REQUIRE(!p.idn_match.empty());
        REQUIRE(!p.capabilities.supported_roles.empty());

        // Frequency and power bounds must always be ordered and non-negative for frequency
        REQUIRE(p.capabilities.freq_range.min_hz >= 0.0);
        REQUIRE(p.capabilities.freq_range.min_hz <= p.capabilities.freq_range.max_hz);
        REQUIRE(p.capabilities.power_range.min_dbm <= p.capabilities.power_range.max_dbm);

        const bool is_rf_role =
            has_role(p.capabilities.supported_roles, Role::Source) ||
            has_role(p.capabilities.supported_roles, Role::PinSensor) ||
            has_role(p.capabilities.supported_roles, Role::PoutSensor) ||
            has_role(p.capabilities.supported_roles, Role::Vna) ||
            has_role(p.capabilities.supported_roles, Role::SpectrumAnalyzer);
        if (is_rf_role) {
            REQUIRE(p.capabilities.freq_range.max_hz > p.capabilities.freq_range.min_hz);
            REQUIRE(p.capabilities.power_range.max_dbm > p.capabilities.power_range.min_dbm);
        }
        if (has_role(p.capabilities.supported_roles, Role::BiasSupply)) {
            REQUIRE(p.capabilities.max_voltage_v > 0.0);
            REQUIRE(p.capabilities.max_current_a > 0.0);
        }
    }

    SECTION("match_idn across 11 mixed-vendor RF bench instruments") {
        struct IdnCase {
            const char* idn;
            const char* expected_profile;
        };
        const std::vector<IdnCase> cases = {
            {"Keysight Technologies,N5182B,MY59001234,B.01.90", "keysight_n5182b_mxg"},
            {"Keysight Technologies,U2044XA,MY59100001,A.02.10", "keysight_u2044xa"},
            {"Rohde&Schwarz,NRP8S,104512,02.30", "rs_nrp8s"},
            {"KEITHLEY INSTRUMENTS,MODEL 2450,04501234,1.7.10", "keithley_2450"},
            {"Keithley Instruments Inc., Model 2602B, 4100123, 3.0.4", "keithley_2602b"},
            {"Keysight Technologies,81150A,MY58002211,2.0.5", "keysight_81150a"},
            {"Keysight Technologies,N5242B,MY59205544,A.15.20", "keysight_n5242b_pnax"},
            {"Rohde&Schwarz,FSW-26,101234,5.10", "rs_fsw26"},
            {"Rohde&Schwarz,FSW26,101234,5.10", "rs_fsw26"},
            {"Keysight Technologies,34980A,MY57009988,2.45", "keysight_34980a"},
            {"ANRITSU,MG3690C,123456,4.02", "anritsu_mg3690c"},
            {"Rigol Technologies,DSG836,DSG8A190001,00.01.05", "rigol_dsg836"}
        };

        for (const auto& c : cases) {
            INFO("Testing *IDN?: " << c.idn);
            const auto matched = registry.match_idn(c.idn);
            REQUIRE(matched.has_value());
            REQUIRE(matched->profile_id == c.expected_profile);
        }

        REQUIRE(!registry.match_idn("Unknown Vendor,MysteryBox9999,000,1.0").has_value());
    }
}

TEST_CASE("ScpiOutputParser quirk fuzz matrix: ASCII, units, CSV, regex, sentinels, binary",
          "[unit][quirks]") {
    SECTION("Whitespace, CRLF/LF, leading +, scientific notation, and trailing engineering units") {
        auto r1 = ScpiOutputParser::parse_scalar_double(" \t +12.345 \r\n");
        REQUIRE(r1.ok());
        REQUIRE(r1.value() == Catch::Approx(12.345).margin(1e-12));

        auto r2 = ScpiOutputParser::parse_scalar_double("-1.2345E+01\n");
        REQUIRE(r2.ok());
        REQUIRE(r2.value() == Catch::Approx(-12.345).margin(1e-12));

        auto r3 = ScpiOutputParser::parse_scalar_double("  -12.5 dBm \r\n");
        REQUIRE(r3.ok());
        REQUIRE(r3.value() == Catch::Approx(-12.5).margin(1e-12));

        auto r4 = ScpiOutputParser::parse_scalar_double("2.4E9 Hz\n");
        REQUIRE(r4.ok());
        REQUIRE(r4.value() == Catch::Approx(2.4e9).epsilon(1e-12));

        auto r5 = ScpiOutputParser::parse_scalar_double("2.45 GHz");
        REQUIRE(r5.ok());
        REQUIRE(r5.value() == Catch::Approx(2.45e9).epsilon(1e-12));

        auto r6 = ScpiOutputParser::parse_scalar_double("15.5 us");
        REQUIRE(r6.ok());
        REQUIRE(r6.value() == Catch::Approx(15.5e-6).epsilon(1e-12));

        auto r7 = ScpiOutputParser::parse_scalar_double("\"+0.2500\"");
        REQUIRE(r7.ok());
        REQUIRE(r7.value() == Catch::Approx(0.25).margin(1e-12));
    }

    SECTION("Multi-column CSV extraction (csv_value_column = 0, 1, 2) and parse_csv_doubles") {
        const std::string row = "+1.500E+01, -23.45 dBm, +0.00125\r\n";

        QuirkConfig q0{};
        q0.csv_value_column = 0;
        auto c0 = ScpiOutputParser::parse_scalar_double(row, q0);
        REQUIRE(c0.ok());
        REQUIRE(c0.value() == Catch::Approx(15.0).margin(1e-12));

        QuirkConfig q1{};
        q1.csv_value_column = 1;
        auto c1 = ScpiOutputParser::parse_scalar_double(row, q1);
        REQUIRE(c1.ok());
        REQUIRE(c1.value() == Catch::Approx(-23.45).margin(1e-12));

        QuirkConfig q2{};
        q2.csv_value_column = 2;
        auto c2 = ScpiOutputParser::parse_scalar_double(row, q2);
        REQUIRE(c2.ok());
        REQUIRE(c2.value() == Catch::Approx(0.00125).margin(1e-12));

        QuirkConfig q_oob{};
        q_oob.csv_value_column = 5;
        auto c_oob = ScpiOutputParser::parse_scalar_double(row, q_oob);
        REQUIRE(!c_oob.ok());
        REQUIRE(c_oob.error().code == ErrorCode::ParseError);

        auto arr = ScpiOutputParser::parse_csv_doubles(" +1.0, -2.5E+01 , 3.25 , \r\n");
        REQUIRE(arr.ok());
        REQUIRE(arr.value().size() == 3U);
        REQUIRE(arr.value()[0] == Catch::Approx(1.0));
        REQUIRE(arr.value()[1] == Catch::Approx(-25.0));
        REQUIRE(arr.value()[2] == Catch::Approx(3.25));
    }

    SECTION("Custom response_regex capture group 1 override") {
        QuirkConfig q{};
        q.response_regex = R"(PWR=([-+]?[0-9]*\.?[0-9]+(?:[eE][-+]?[0-9]+)?))";
        auto r = ScpiOutputParser::parse_scalar_double("CH1 STATUS=OK PWR=-14.75dBm TEMP=32C\r\n", q);
        REQUIRE(r.ok());
        REQUIRE(r.value() == Catch::Approx(-14.75).margin(1e-12));

        auto bad = ScpiOutputParser::parse_scalar_double("CH1 NO_MATCH_HERE", q);
        REQUIRE(!bad.ok());
        REQUIRE(bad.error().code == ErrorCode::ParseError);
    }

    SECTION("IEEE 488.2 overrange and NaN/INF sentinels MUST return ErrorCode::InstrumentError") {
        const std::vector<const char*> sentinels = {
            "+9.91000000E+37\r\n",
            "-9.91E+37\n",
            "9.9E37",
            "NaN",
            "INF",
            "-INF"
        };

        for (const char* s : sentinels) {
            INFO("Checking sentinel: " << s);
            auto r = ScpiOutputParser::parse_scalar_double(s);
            REQUIRE(!r.ok());
            REQUIRE(r.error().code == ErrorCode::InstrumentError);
        }

        // Also rejected when hidden inside a CSV trace
        auto csv_sentinel = ScpiOutputParser::parse_csv_doubles("-12.1,-12.3,+9.91000000E+37,-12.5");
        REQUIRE(!csv_sentinel.ok());
        REQUIRE(csv_sentinel.error().code == ErrorCode::InstrumentError);
    }

    SECTION("Binary IEEE-754 float64 and float32 parsing in LE and BE + truncation rejection") {
        const std::vector<double> f64_expected = {-18.75, 0.0, 24.125, -120.5};
        for (const bool big_endian : {false, true}) {
            const auto bytes = encode_ieee_floats<double>(f64_expected, big_endian);
            auto parsed = ScpiOutputParser::parse_binary_floats(bytes, /*is_float64=*/true, big_endian);
            REQUIRE(parsed.ok());
            REQUIRE(parsed.value().size() == f64_expected.size());
            for (std::size_t i = 0; i < f64_expected.size(); ++i) {
                REQUIRE(parsed.value()[i] == Catch::Approx(f64_expected[i]).margin(1e-12));
            }
        }

        const std::vector<float> f32_expected = {-12.5f, 3.25f, 19.75f};
        for (const bool big_endian : {false, true}) {
            const auto bytes = encode_ieee_floats<float>(f32_expected, big_endian);
            auto parsed = ScpiOutputParser::parse_binary_floats(bytes, /*is_float64=*/false, big_endian);
            REQUIRE(parsed.ok());
            REQUIRE(parsed.value().size() == f32_expected.size());
            for (std::size_t i = 0; i < f32_expected.size(); ++i) {
                REQUIRE(parsed.value()[i] == Catch::Approx(static_cast<double>(f32_expected[i])).margin(1e-5));
            }
        }

        // Binary overrange sentinel rejected as InstrumentError
        const auto bad_f64 = encode_ieee_floats<double>({-10.0, 9.91e37}, false);
        auto bad_f64_res = ScpiOutputParser::parse_binary_floats(bad_f64, true, false);
        REQUIRE(!bad_f64_res.ok());
        REQUIRE(bad_f64_res.error().code == ErrorCode::InstrumentError);

        // Truncated byte counts rejected as ParseError
        const std::vector<uint8_t> trunc_f64(13, 0x00);
        auto trunc64_res = ScpiOutputParser::parse_binary_floats(trunc_f64, true, false);
        REQUIRE(!trunc64_res.ok());
        REQUIRE(trunc64_res.error().code == ErrorCode::ParseError);

        const std::vector<uint8_t> trunc_f32(5, 0x00);
        auto trunc32_res = ScpiOutputParser::parse_binary_floats(trunc_f32, false, true);
        REQUIRE(!trunc32_res.ok());
        REQUIRE(trunc32_res.error().code == ErrorCode::ParseError);
    }
}

TEST_CASE("DriverRegistry compile_profile_from_csv -> save_profile_json -> load_profile_file",
          "[unit][quirks]") {
    ScopedTempDir tmp("csv_profile");
    const std::string csv_path = tmp.file("custom_sg.csv");
    const std::string json_path = tmp.file("custom_sg.json");

    {
        std::ofstream ofs(csv_path, std::ios::binary | std::ios::trunc);
        REQUIRE(ofs.is_open());
        ofs << "section,key,value\n"
            << "meta,profile_id,acme_sg_9000\n"
            << "meta,manufacturer,Acme RF\n"
            << "meta,model,SG-9000\n"
            << "meta,idn_match,SG-9000\n"
            << "cap,roles,Source\n"
            << "cap,min_freq_hz,1e8\n"
            << "cap,max_freq_hz,1.8e10\n"
            << "cap,min_power_dbm,-110\n"
            << "cap,max_power_dbm,22\n"
            << "cap,supports_pulse,true\n"
            << "cap,min_pulse_width_s,1e-7\n"
            << "cap,max_prf_hz,500000\n"
            << "quirk,dialect,scpi\n"
            << "quirk,use_opc_sync,true\n"
            << "quirk,settling_delay_ms,3\n"
            << "init,init_command,*CLS\n"
            << "command,set_freq,:SOUR:FREQ {hz}\n"
            << "command,set_power,:SOUR:POW {dbm}\n"
            << "command,set_rf_enable,:OUTP {en}\n";
    }

    auto compiled = DriverRegistry::compile_profile_from_csv(csv_path);
    REQUIRE(compiled.ok());
    const DriverProfile& p = compiled.value();
    REQUIRE(p.profile_id == "acme_sg_9000");
    REQUIRE(p.manufacturer == "Acme RF");
    REQUIRE(p.model == "SG-9000");
    REQUIRE(p.capabilities.freq_range.min_hz == Catch::Approx(1.0e8));
    REQUIRE(p.capabilities.freq_range.max_hz == Catch::Approx(18.0e9));
    REQUIRE(p.capabilities.power_range.max_dbm == Catch::Approx(22.0));
    REQUIRE(p.capabilities.supports_pulse);
    REQUIRE(p.quirks.settling_delay_ms == 3U);
    REQUIRE(p.commands.at("set_freq") == ":SOUR:FREQ {hz}");

    REQUIRE(DriverRegistry::save_profile_json(p, json_path).ok());

    DriverRegistry reg;
    auto reloaded = reg.load_profile_file(json_path);
    REQUIRE(reloaded.ok());
    REQUIRE(reloaded.value().profile_id == "acme_sg_9000");
    REQUIRE(reloaded.value().capabilities.freq_range.max_hz == Catch::Approx(18.0e9));
    REQUIRE(reloaded.value().commands.at("set_rf_enable") == ":OUTP {en}");
    REQUIRE(reg.match_idn("Acme RF,SG-9000,SN42,1.0").has_value());
}

TEST_CASE("PxiDllTransport and ni_pxie_5654 handle missing NI vendor DLLs gracefully",
          "[unit][quirks]") {
    SECTION("PxiDllTransport with absent vendor DLL returns ErrorCode::DllLoadFailed") {
        rflab::transport::PxiTransportConfig cfg{};
        cfg.family = rflab::transport::PxiDriverFamily::NiRfsg;
        cfg.dll_path = "rflab_missing_niRFSG_64_test.dll";
        cfg.timeout_ms = 500;

        rflab::transport::PxiDllTransport transport("PXI0::2::INSTR", cfg);
        auto res = transport.connect();
        REQUIRE(!res.ok());
        REQUIRE(res.error().code == ErrorCode::DllLoadFailed);
        REQUIRE(!transport.is_connected());
    }

    SECTION("ni_pxie_5654 profile instantiates via PxiAdapterDriver and fails cleanly without NI DLLs") {
        DriverRegistry registry;
        REQUIRE(registry.load_profiles_from_directory(RFLAB_PROFILES_DIR).ok());

        const auto prof = registry.find_profile("ni_pxie_5654");
        REQUIRE(prof.has_value());
        REQUIRE(prof->quirks.dialect == "pxi_ni_rfsg");

        auto inst_res = registry.instantiate("ni_pxie_5654", "PXI0::2::INSTR", 500);
        REQUIRE(inst_res.ok());
        REQUIRE(inst_res.value() != nullptr);
        REQUIRE(inst_res.value()->profile_id() == "ni_pxie_5654");

        auto conn_res = inst_res.value()->connect();
        REQUIRE(!conn_res.ok());
        // On systems without NI-RFSG installed, returns DllLoadFailed; even if NI runtime exists,
        // connecting to bogus PXI0::2::INSTR fails cleanly without crashing.
        REQUIRE((conn_res.error().code == ErrorCode::DllLoadFailed ||
                 conn_res.error().code == ErrorCode::InstrumentError ||
                 conn_res.error().code == ErrorCode::TransportIo));
        REQUIRE(!inst_res.value()->is_connected());
    }
}

TEST_CASE("Hardened IDN matching prevents short serial-number hijack and SI prefixes stay case-sensitive",
          "[unit][quirks]") {
    DriverRegistry registry;
    REQUIRE(registry.load_profiles_from_directory(RFLAB_PROFILES_DIR).ok());

    const auto fsw26 = registry.match_idn("Rohde&Schwarz,FSW-26,102400,3.10");
    REQUIRE(fsw26.has_value());
    REQUIRE(fsw26->profile_id == "rs_fsw26");

    const auto fsw43 = registry.match_idn("Rohde&Schwarz,FSW-43,102450,4.50");
    REQUIRE(fsw43.has_value());
    REQUIRE(fsw43->profile_id == "rs_fsw43");

    const auto k2450 = registry.match_idn("KEITHLEY INSTRUMENTS,MODEL 2450,04501234,1.7.10");
    REQUIRE(k2450.has_value());
    REQUIRE(k2450->profile_id == "keithley_2450");

    // Case-sensitive SI prefixes (MW vs mW, mHz vs MHz)
    auto mw_big = ScpiOutputParser::parse_scalar_double("2 MW");
    REQUIRE(mw_big.ok());
    REQUIRE(mw_big.value() == Catch::Approx(2.0e6));

    auto mw_small = ScpiOutputParser::parse_scalar_double("2 mW");
    REQUIRE(mw_small.ok());
    REQUIRE(mw_small.value() == Catch::Approx(2.0e-3));

    auto mhz_small = ScpiOutputParser::parse_scalar_double("500 mHz");
    REQUIRE(mhz_small.ok());
    REQUIRE(mhz_small.value() == Catch::Approx(0.5));

    // MSVC non-finite sentinels & overflow vs underflow
    REQUIRE(!ScpiOutputParser::parse_scalar_double("1.#INF").ok());
    REQUIRE(!ScpiOutputParser::parse_scalar_double("-1.#QNAN").ok());
    REQUIRE(!ScpiOutputParser::parse_scalar_double("nan(ind)").ok());
    REQUIRE(!ScpiOutputParser::parse_scalar_double("1e400").ok());
    auto underflow = ScpiOutputParser::parse_scalar_double("1e-400");
    REQUIRE(underflow.ok());
    REQUIRE(underflow.value() == Catch::Approx(0.0));
}
