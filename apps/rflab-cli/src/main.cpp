#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <csignal>
#include <poll.h>
#include <unistd.h>
#endif

#include <rflab/cal/touchstone.hpp>
#include <rflab/core/json_serialization.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/core/units.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/drivers/roles.hpp>
#include <rflab/engine/data_recorder.hpp>
#include <rflab/engine/lab_session.hpp>
#include <rflab/engine/sweep_plan.hpp>
#include <rflab/sim/virtual_bench.hpp>
#include <rflab/transport/transport.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

[[nodiscard]] std::optional<fs::path> cli_exe_directory() {
#ifdef _WIN32
    std::wstring buf(32768U, L'\0');
    const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0U || len >= buf.size()) {
        return std::nullopt;
    }
    buf.resize(len);
    return fs::path(buf).parent_path();
#else
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/exe", ec);
    if (ec) return std::nullopt;
    return p.parent_path();
#endif
}

std::atomic<bool> g_sim_stop{false};

#ifdef _WIN32
BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) noexcept {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT ||
        ctrl_type == CTRL_CLOSE_EVENT || ctrl_type == CTRL_SHUTDOWN_EVENT) {
        g_sim_stop.store(true, std::memory_order_release);
        return TRUE;
    }
    return FALSE;
}

bool stdin_enter_pressed_poll() noexcept {
    if (!_isatty(_fileno(stdin))) {
        return false;
    }
    HANDLE h_in = GetStdHandle(STD_INPUT_HANDLE);
    if (h_in == INVALID_HANDLE_VALUE || h_in == nullptr) {
        return false;
    }
    const DWORD wait_rc = WaitForSingleObject(h_in, 50);
    if (wait_rc != WAIT_OBJECT_0) {
        return false;
    }
    INPUT_RECORD records[16]{};
    DWORD num_read = 0;
    if (!ReadConsoleInputA(h_in, records, 16, &num_read)) {
        return false;
    }
    for (DWORD i = 0; i < num_read; ++i) {
        if (records[i].EventType == KEY_EVENT &&
            records[i].Event.KeyEvent.bKeyDown &&
            records[i].Event.KeyEvent.wVirtualKeyCode == VK_RETURN) {
            return true;
        }
    }
    return false;
}
#else
void posix_sig_handler(int) noexcept {
    g_sim_stop.store(true, std::memory_order_release);
}

bool stdin_enter_pressed_poll() noexcept {
    if (!isatty(STDIN_FILENO)) {
        return false;
    }
    struct pollfd pfd{};
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    const int rc = poll(&pfd, 1, 50);
    if (rc > 0 && (pfd.revents & POLLIN) != 0) {
        char buf[64]{};
        const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
        return n > 0;
    }
    return false;
}
#endif

[[nodiscard]] std::string default_profiles_dir() {
    std::error_code ec;
    const std::array<fs::path, 4> rels = {
        fs::path("profiles"),
        fs::path("../profiles"),
        fs::path("../../profiles"),
        fs::path("../../../profiles")
    };
    if (const auto exe_dir = cli_exe_directory()) {
        for (const auto& rel : rels) {
            const fs::path cand = (*exe_dir / rel).lexically_normal();
            if (fs::exists(cand, ec) && fs::is_directory(cand, ec)) {
                const fs::path canon = fs::weakly_canonical(cand, ec);
                return (!ec && !canon.empty()) ? canon.string() : cand.string();
            }
        }
    }
    for (const auto& rel : rels) {
        if (fs::exists(rel, ec) && fs::is_directory(rel, ec)) {
            const fs::path canon = fs::weakly_canonical(rel, ec);
            return (!ec && !canon.empty()) ? canon.string() : rel.string();
        }
    }
    return "profiles";
}

[[nodiscard]] std::string join_roles(const std::vector<rflab::Role>& roles) {
    if (roles.empty()) {
        return "-";
    }
    std::string out;
    for (size_t i = 0; i < roles.size(); ++i) {
        if (i > 0U) {
            out += ',';
        }
        out += rflab::role_to_string(roles[i]);
    }
    return out;
}

[[nodiscard]] std::string format_freq_range(const rflab::FrequencyRange& range) {
    if (range.min_hz <= 0.0 && range.max_hz <= 0.0) {
        return "DC / N/A";
    }
    return rflab::format_freq_hz(range.min_hz, 2) + " - " + rflab::format_freq_hz(range.max_hz, 2);
}

[[nodiscard]] std::vector<std::string> endpoints_to_vector(const rflab::sim::VirtualBenchEndpoints& ep) {
    return {
        ep.source_addr,
        ep.pin_addr,
        ep.pout_addr,
        ep.bias_addr,
        ep.timing_addr,
        ep.vna_addr,
        ep.spectrum_addr,
        ep.switch_addr
    };
}

[[nodiscard]] std::array<std::pair<rflab::Role, std::string>, 8> role_endpoint_pairs(
    const rflab::sim::VirtualBenchEndpoints& ep) {
    return {{
        {rflab::Role::Source,           ep.source_addr},
        {rflab::Role::PinSensor,        ep.pin_addr},
        {rflab::Role::PoutSensor,       ep.pout_addr},
        {rflab::Role::BiasSupply,       ep.bias_addr},
        {rflab::Role::PulseTiming,      ep.timing_addr},
        {rflab::Role::Vna,              ep.vna_addr},
        {rflab::Role::SpectrumAnalyzer, ep.spectrum_addr},
        {rflab::Role::SwitchMatrix,     ep.switch_addr}
    }};
}

void print_usage() {
    std::cout
        << "RF Lab CLI (rflab-cli) v1.0.0\n\n"
        << "Usage:\n"
        << "  rflab-cli --help\n"
        << "  rflab-cli profiles [--dir <profiles_dir>]\n"
        << "  rflab-cli sim [--base-port 5025]\n"
        << "  rflab-cli demo [--profiles <dir>] [--out <out_dir>]\n"
        << "  rflab-cli scan [--profiles <dir>] [--sim] [--bench <bench.json>] [--json]\n"
        << "  rflab-cli run --plan <plan.json> [--profiles <dir>] [--sim] [--bench <bench.json>] [--out <out_dir>]\n"
        << "  rflab-cli compile-profile --input <spec.csv> --out <out.json>\n";
}

void print_profiles_table(const std::vector<rflab::drivers::DriverProfile>& profiles) {
    size_t w_id = 10;
    size_t w_vendor = 6;
    size_t w_model = 5;
    size_t w_roles = 5;
    size_t w_dialect = 7;
    size_t w_freq = 10;

    for (const auto& p : profiles) {
        w_id = std::max(w_id, p.profile_id.size());
        w_vendor = std::max(w_vendor, p.manufacturer.size());
        w_model = std::max(w_model, p.model.size());
        w_roles = std::max(w_roles, join_roles(p.capabilities.supported_roles).size());
        w_dialect = std::max(w_dialect, p.quirks.dialect.size());
        w_freq = std::max(w_freq, format_freq_range(p.capabilities.freq_range).size());
    }

    auto print_sep = [&]() {
        std::cout << std::string(w_id + w_vendor + w_model + w_roles + w_dialect + w_freq + 15U, '-') << '\n';
    };

    std::cout << std::left
              << std::setw(static_cast<int>(w_id)) << "PROFILE ID" << " | "
              << std::setw(static_cast<int>(w_vendor)) << "VENDOR" << " | "
              << std::setw(static_cast<int>(w_model)) << "MODEL" << " | "
              << std::setw(static_cast<int>(w_roles)) << "ROLES" << " | "
              << std::setw(static_cast<int>(w_dialect)) << "DIALECT" << " | "
              << std::setw(static_cast<int>(w_freq)) << "FREQ RANGE" << '\n';
    print_sep();

    for (const auto& p : profiles) {
        std::cout << std::left
                  << std::setw(static_cast<int>(w_id)) << p.profile_id << " | "
                  << std::setw(static_cast<int>(w_vendor)) << p.manufacturer << " | "
                  << std::setw(static_cast<int>(w_model)) << p.model << " | "
                  << std::setw(static_cast<int>(w_roles)) << join_roles(p.capabilities.supported_roles) << " | "
                  << std::setw(static_cast<int>(w_dialect)) << p.quirks.dialect << " | "
                  << std::setw(static_cast<int>(w_freq)) << format_freq_range(p.capabilities.freq_range) << '\n';
    }
    std::cout << "\nTotal loaded profiles: " << profiles.size() << '\n';
}

void print_scan_table(const rflab::ScanReport& report) {
    size_t w_meas = 11;
    size_t w_status = 6;
    for (const auto& m : report.measurements) {
        w_meas = std::max(w_meas, m.name.size());
        w_status = std::max(w_status, rflab::readiness_to_string(m.status).size());
    }

    std::cout << "\n=== Capability Scan ===\n"
              << std::left
              << std::setw(static_cast<int>(w_meas)) << "MEASUREMENT" << " | "
              << std::setw(static_cast<int>(w_status)) << "STATUS" << " | "
              << "REASONS\n";
    std::cout << std::string(w_meas + w_status + 42U, '-') << '\n';

    for (const auto& m : report.measurements) {
        std::string reason_str;
        if (!m.reasons.empty()) {
            for (size_t i = 0; i < m.reasons.size(); ++i) {
                if (i > 0U) {
                    reason_str += "; ";
                }
                reason_str += m.reasons[i];
            }
        } else {
            reason_str = "Ready";
        }
        std::cout << std::left
                  << std::setw(static_cast<int>(w_meas)) << m.name << " | "
                  << std::setw(static_cast<int>(w_status)) << rflab::readiness_to_string(m.status) << " | "
                  << reason_str << '\n';
    }
}

void print_execution_summary(const rflab::engine::SweepExecutionOutput& output) {
    std::cout << "\n=== Execution Summary: " << output.plan_name << " ===\n";
    if (output.aborted) {
        std::cout << "Status: ABORTED (" << output.abort_reason << ")\n";
    } else {
        std::cout << "Status: OK\n";
    }

    std::cout << std::fixed;
    for (const auto& pwr : output.power_results) {
        std::cout << "\n[Power Sweep] " << pwr.plan_name
                  << " (" << pwr.points.size() << " pts)\n"
                  << "  Small-Signal Gain : " << std::setprecision(2) << pwr.small_signal_gain_db << " dB\n"
                  << "  P1dB (in / out)   : " << pwr.p1db_in_dbm << " dBm / " << pwr.p1db_out_dbm << " dBm\n"
                  << "  Psat              : " << pwr.psat_dbm << " dBm\n"
                  << "  Max PAE           : " << pwr.max_pae_pct << " %\n";
    }

    for (const auto& vna : output.vna_results) {
        std::cout << "\n[VNA S2P Sweep] " << vna.plan_name
                  << " (" << vna.points.size() << " pts, calibrated="
                  << (vna.calibrated ? "yes" : "no") << ")\n";
        if (!vna.points.empty()) {
            const auto& mid = vna.points[vna.points.size() / 2U];
            std::cout << "  Midpoint (" << rflab::format_freq_hz(mid.freq_hz, 3) << "): "
                      << "S21=" << std::setprecision(2) << rflab::complex_to_db(mid.s21) << " dB "
                      << "(" << std::setprecision(1) << rflab::complex_to_deg(mid.s21) << " deg), "
                      << "S11=" << std::setprecision(2) << rflab::complex_to_db(mid.s11) << " dB, "
                      << "S22=" << std::setprecision(2) << rflab::complex_to_db(mid.s22) << " dB\n";
        }
    }

    for (const auto& spec : output.spectrum_results) {
        std::cout << "\n[Spectrum Capture] " << spec.plan_name
                  << " (" << rflab::format_freq_hz(spec.start_hz, 2) << " - "
                  << rflab::format_freq_hz(spec.stop_hz, 2) << ", RBW="
                  << rflab::format_freq_hz(spec.rbw_hz, 1) << ")\n"
                  << "  Channel Power     : " << std::setprecision(2) << spec.channel_power_dbm << " dBm\n"
                  << "  ACPR (low / up)   : " << spec.acpr_lower_dbc << " dBc / "
                  << spec.acpr_upper_dbc << " dBc\n";
        for (const auto& h : spec.harmonics) {
            std::cout << "  H" << h.order << " @ " << rflab::format_freq_hz(h.freq_hz, 3)
                      << " : " << std::setprecision(2) << h.power_dbm << " dBm"
                      << " (" << h.dbc << " dBc)\n";
        }
    }
}

[[nodiscard]] rflab::Result<void> connect_virtual_bench_roles(
    rflab::engine::LabSession& session,
    const rflab::sim::VirtualBenchEndpoints& ep,
    bool verbose) {
    for (const auto& [role, addr] : role_endpoint_pairs(ep)) {
        auto res = session.assign_role(role, addr, "");
        if (!res) {
            return res.error();
        }
        if (verbose) {
            std::cout << "  [" << std::left << std::setw(16) << rflab::role_to_string(role) << "] "
                      << std::setw(22) << res.value().profile_id
                      << " @ " << addr << '\n';
        }
    }
    return rflab::Result<void>::success();
}

[[nodiscard]] rflab::Result<void> load_virtual_bench_scalar_cal(
    rflab::engine::LabSession& session,
    const rflab::sim::VirtualBenchServer& vbench,
    const fs::path& out_dir) {
    std::error_code ec;
    fs::create_directories(out_dir, ec);
    if (ec) {
        return rflab::Error::make(rflab::ErrorCode::TransportIo,
                                  "Failed to create directory '" + out_dir.string() + "': " + ec.message());
    }

    const fs::path pin_s2p = out_dir / "cal_pin.s2p";
    const fs::path pout_s2p = out_dir / "cal_pout.s2p";

    if (auto r = rflab::cal::save_touchstone_file(
            pin_s2p.string(), vbench.state().generate_pin_cal_s2p(), rflab::cal::TouchstoneFormat::RI);
        !r) {
        return r.error();
    }
    if (auto r = rflab::cal::save_touchstone_file(
            pout_s2p.string(), vbench.state().generate_pout_cal_s2p(), rflab::cal::TouchstoneFormat::RI);
        !r) {
        return r.error();
    }
    if (auto r = session.load_pin_cal_s2p(pin_s2p.string()); !r) {
        return r.error();
    }
    if (auto r = session.load_pout_cal_s2p(pout_s2p.string()); !r) {
        return r.error();
    }
    return rflab::Result<void>::success();
}

[[nodiscard]] int32_t switch_port_for_cal_prompt(std::string_view prompt) noexcept {
    if (prompt.find("Thru") != std::string_view::npos) {
        return 2;
    }
    if (prompt.find("Open") != std::string_view::npos) {
        return 3;
    }
    if (prompt.find("Short") != std::string_view::npos) {
        return 4;
    }
    if (prompt.find("Load") != std::string_view::npos) {
        return 5;
    }
    if (prompt.find("Isol") != std::string_view::npos) {
        return 6;
    }
    return 1;
}

[[nodiscard]] rflab::Result<void> run_automated_switch_solt_cal(
    rflab::engine::LabSession& session,
    double start_hz,
    double stop_hz,
    int32_t num_points,
    double if_bw_hz,
    double power_dbm) {
    auto sw = std::dynamic_pointer_cast<rflab::drivers::ISwitchMatrix>(
        session.get_instrument(rflab::Role::SwitchMatrix));
    if (!sw) {
        return rflab::Error::make(rflab::ErrorCode::NotConnected,
                                  "SwitchMatrix role is required for automated SOLT calibration.");
    }

    auto cal_res = session.run_vna_solt_calibration(
        start_hz, stop_hz, num_points, if_bw_hz, power_dbm,
        [&sw](std::string_view prompt) -> rflab::Result<void> {
            const int32_t port = switch_port_for_cal_prompt(prompt);
            return sw->set_route(1, port);
        });

    // Always restore switch route to DUT (bank 1, port 1).
    (void)sw->set_route(1, 1);

    if (!cal_res) {
        return cal_res.error();
    }
    return rflab::Result<void>::success();
}

[[nodiscard]] rflab::Result<void> load_bench_json(
    rflab::engine::LabSession& session,
    const std::string& bench_path) {
    std::ifstream ifs(bench_path);
    if (!ifs.is_open()) {
        return rflab::Error::make(rflab::ErrorCode::NotFound,
                                  "Cannot open bench config: " + bench_path);
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& ex) {
        return rflab::Error::make(rflab::ErrorCode::ParseError,
                                  std::string("Invalid bench JSON: ") + ex.what());
    }

    if (!j.is_object()) {
        return rflab::Error::make(rflab::ErrorCode::ParseError,
                                  "Bench JSON root must be an object.");
    }

    auto assign_entry = [&](std::string_view role_str, const nlohmann::json& entry) -> rflab::Result<void> {
        const auto role_opt = rflab::role_from_string(role_str);
        if (!role_opt.has_value()) {
            return rflab::Error::make(rflab::ErrorCode::ParseError,
                                      "Unknown role in bench JSON: " + std::string(role_str));
        }
        std::string addr;
        std::string profile_id;
        if (entry.is_string()) {
            addr = entry.get<std::string>();
        } else if (entry.is_object()) {
            if (entry.contains("address") && entry["address"].is_string()) {
                addr = entry["address"].get<std::string>();
            } else if (entry.contains("resource_address") && entry["resource_address"].is_string()) {
                addr = entry["resource_address"].get<std::string>();
            }
            if (entry.contains("profile_id") && entry["profile_id"].is_string()) {
                profile_id = entry["profile_id"].get<std::string>();
            }
        } else {
            return rflab::Error::make(rflab::ErrorCode::ParseError,
                                      "Role entry must be string address or object.");
        }
        if (addr.empty()) {
            return rflab::Error::make(rflab::ErrorCode::ParseError,
                                      "Missing resource address for role: " + std::string(role_str));
        }
        auto res = session.assign_role(role_opt.value(), addr, profile_id);
        if (!res) {
            return res.error();
        }
        return rflab::Result<void>::success();
    };

    if (const auto it = j.find("assignments"); it != j.end() && it->is_array()) {
        for (const auto& item : *it) {
            if (!item.is_object() || !item.contains("role") || !item["role"].is_string()) {
                return rflab::Error::make(rflab::ErrorCode::ParseError,
                                          "Each entry in 'assignments' must contain string field 'role'.");
            }
            if (auto r = assign_entry(item["role"].get<std::string>(), item); !r) {
                return r.error();
            }
        }
    } else if (const auto rit = j.find("roles"); rit != j.end() && rit->is_object()) {
        for (auto it2 = rit->begin(); it2 != rit->end(); ++it2) {
            if (auto r = assign_entry(it2.key(), it2.value()); !r) {
                return r.error();
            }
        }
    }

    if (const auto it = j.find("pin_cal_s2p"); it != j.end() && it->is_string()) {
        if (auto r = session.load_pin_cal_s2p(it->get<std::string>()); !r) {
            return r.error();
        }
    }
    if (const auto it = j.find("pout_cal_s2p"); it != j.end() && it->is_string()) {
        if (auto r = session.load_pout_cal_s2p(it->get<std::string>()); !r) {
            return r.error();
        }
    }
    if (const auto it = j.find("safety"); it != j.end() && it->is_object()) {
        rflab::engine::SafetyLimits limits = session.safety_limits();
        rflab::engine::from_json(*it, limits);
        session.set_safety_limits(limits);
    }

    return rflab::Result<void>::success();
}

int cmd_profiles(const std::vector<std::string>& args) {
    std::string profiles_dir = default_profiles_dir();
    for (size_t i = 0; i < args.size(); ++i) {
        if ((args[i] == "--dir" || args[i] == "--profiles") && i + 1U < args.size()) {
            profiles_dir = args[++i];
        } else if (args[i] == "--help" || args[i] == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option for 'profiles': " << args[i] << '\n';
            return 1;
        }
    }

    rflab::drivers::DriverRegistry registry;
    auto loaded = registry.load_profiles_from_directory(profiles_dir);
    if (!loaded) {
        std::cerr << "Error loading profiles from '" << profiles_dir << "': "
                  << loaded.error().message << '\n';
        return 1;
    }

    print_profiles_table(registry.list_profiles());
    return 0;
}

int cmd_sim(const std::vector<std::string>& args) {
    uint16_t base_port = 5025;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--base-port" && i + 1U < args.size()) {
            const std::string& val = args[++i];
            try {
                if (val.empty() || val.front() == '-') {
                    std::cerr << "Invalid --base-port (must be 0..65535): " << val << '\n';
                    return 1;
                }
                size_t pos = 0;
                const unsigned long parsed = std::stoul(val, &pos);
                if (pos != val.size() || parsed > 65535UL) {
                    std::cerr << "Invalid --base-port (must be 0..65535): " << val << '\n';
                    return 1;
                }
                base_port = static_cast<uint16_t>(parsed);
            } catch (const std::exception&) {
                std::cerr << "Invalid --base-port value: " << val << '\n';
                return 1;
            }
        } else if (args[i] == "--help" || args[i] == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option for 'sim': " << args[i] << '\n';
            return 1;
        }
    }

    rflab::sim::VirtualBenchConfig cfg{};
    cfg.base_port = base_port;
    rflab::sim::VirtualBenchServer server(cfg);
    auto start_res = server.start();
    if (!start_res) {
        std::cerr << "Failed to start Virtual RF Bench: " << start_res.error().message << '\n';
        return 1;
    }

    g_sim_stop.store(false, std::memory_order_release);
#ifdef _WIN32
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#else
    std::signal(SIGINT, posix_sig_handler);
    std::signal(SIGTERM, posix_sig_handler);
#endif

    const auto& ep = start_res.value();
    std::cout << "RF Lab Virtual Bench SCPI Server running (8 instruments):\n";
    constexpr std::array<const char*, 8> kModels = {
        "Keysight N5182B (RF Source)",
        "Keysight U2044XA (Pin Sensor)",
        "Rohde&Schwarz NRP8S (Pout Sensor)",
        "Keithley 2450 (Dual-Ch Bias SMU)",
        "Keysight 81150A (Pulse Chronograph)",
        "Keysight N5242B (2-Port VNA)",
        "Rohde&Schwarz FSW-26 (Spectrum Analyzer)",
        "Keysight 34980A (Switch Matrix)"
    };
    const auto eps = endpoints_to_vector(ep);
    for (size_t i = 0; i < eps.size(); ++i) {
        std::cout << "  " << eps[i] << "  -> " << kModels[i] << '\n';
    }
    std::cout << "\nPress Enter or Ctrl+C to stop...\n" << std::flush;

    while (!g_sim_stop.load(std::memory_order_acquire)) {
        if (stdin_enter_pressed_poll()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    server.stop();
#ifdef _WIN32
    SetConsoleCtrlHandler(console_ctrl_handler, FALSE);
#endif
    std::cout << "Virtual RF Bench stopped.\n";
    return 0;
}

int cmd_demo(const std::vector<std::string>& args) {
    std::string profiles_dir = default_profiles_dir();
    std::string out_dir = "rflab_demo_out";

    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--profiles" && i + 1U < args.size()) {
            profiles_dir = args[++i];
        } else if (args[i] == "--out" && i + 1U < args.size()) {
            out_dir = args[++i];
        } else if (args[i] == "--help" || args[i] == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option for 'demo': " << args[i] << '\n';
            return 1;
        }
    }

    std::cout << "=== RF Lab End-to-End Virtual Bench Demo ===\n";

    rflab::engine::LabSession session;
    auto prof_res = session.load_profiles_dir(profiles_dir);
    if (!prof_res) {
        std::cerr << "Failed to load profiles from '" << profiles_dir << "': "
                  << prof_res.error().message << '\n';
        return 1;
    }
    std::cout << "Loaded " << prof_res.value() << " driver profile(s).\n";

    rflab::sim::VirtualBenchConfig cfg{};
    cfg.base_port = 0; // Ephemeral collision-free ports.
    rflab::sim::VirtualBenchServer vbench(cfg);
    auto start_res = vbench.start();
    if (!start_res) {
        std::cerr << "Failed to start VirtualBenchServer: " << start_res.error().message << '\n';
        return 1;
    }

    std::cout << "\nConnecting 8 mixed-brand virtual instruments (auto *IDN? matching):\n";
    if (auto r = connect_virtual_bench_roles(session, start_res.value(), true); !r) {
        std::cerr << "Role assignment failed: " << r.error().message << '\n';
        return 1;
    }

    const fs::path out_path(out_dir);
    if (auto r = load_virtual_bench_scalar_cal(session, vbench, out_path); !r) {
        std::cerr << "Failed to generate/load Pin/Pout .s2p calibration: " << r.error().message << '\n';
        return 1;
    }
    std::cout << "\nLoaded ground-truth Pin/Pout Touchstone .s2p calibrations from '" << out_dir << "'.\n";

    std::cout << "Running SwitchMatrix-driven 2-port 12-term SOLT VNA calibration (1-4 GHz, 51 pts)...\n";
    if (auto r = run_automated_switch_solt_cal(session, 1.0e9, 4.0e9, 51, 1.0e3, -10.0); !r) {
        std::cerr << "VNA SOLT calibration failed: " << r.error().message << '\n';
        return 1;
    }
    std::cout << "VNA 2-port SOLT calibration complete.\n";

    const rflab::ScanReport scan = session.scan();
    print_scan_table(scan);

    rflab::PulseTimingPlan pulse_plan{};
    pulse_plan.enabled = true;
    pulse_plan.period_s = 100.0e-6;
    pulse_plan.drain_delay_s = 0.0;
    pulse_plan.drain_width_s = 25.0e-6;
    pulse_plan.rf_delay_s = 5.0e-6;
    pulse_plan.rf_width_s = 15.0e-6;
    pulse_plan.sensor_gate_delay_s = 8.0e-6;
    pulse_plan.sensor_gate_width_s = 8.0e-6;
    pulse_plan.ref_clock_hz = 10.0e6;
    pulse_plan.use_external_trigger = true;
    pulse_plan.pulsed_drain = true;

    const rflab::TimingValidationResult timing_res = session.validate_chronograph(pulse_plan);
    std::cout << "\n=== Chronograph Validation ===\n"
              << "  Valid      : " << (timing_res.valid ? "YES" : "NO") << '\n'
              << "  PRF        : " << rflab::format_freq_hz(timing_res.prf_hz, 2) << '\n'
              << "  Duty Cycle : " << std::fixed << std::setprecision(2)
              << timing_res.duty_cycle_pct << " %\n";
    for (const auto& v : timing_res.violations) {
        std::cout << "  [" << v.severity << "] " << v.code << ": " << v.message << '\n';
    }
    if (!timing_res.valid) {
        std::cerr << "Demo pulse plan failed Chronograph validation.\n";
        return 1;
    }

    rflab::engine::SweepPlan plan{};
    plan.name = "RF Lab Full Demo Suite";
    plan.safety.max_source_dbm = 19.0;
    plan.safety.max_drain_current_a = 1.5;
    plan.safety.max_gate_current_a = 0.05;
    plan.safety.max_drain_voltage_v = 32.0;
    plan.safety.enforce_pinch_off_sequence = true;

    // 1. Safe GaN/GaAs sequenced DC bias
    rflab::engine::SweepStep bias_step{};
    bias_step.kind = rflab::engine::StepKind::SetBias;
    bias_step.name = "Safe GaN Bias Power-Up";
    bias_step.bias_channels = {
        rflab::BiasChannelConfig{1, "Gate (Vgs)", -2.2, 0.05, -4.0, 0.45, 0.002, true},
        rflab::BiasChannelConfig{2, "Drain (Vds)", 28.0, 1.0, 0.0, 7.0, 0.002, false}
    };
    plan.steps.push_back(bias_step);

    // 2. CW Power Sweep (2.4 GHz, -10 dBm to +15 dBm)
    rflab::engine::SweepStep cw_step{};
    cw_step.kind = rflab::engine::StepKind::CwPowerSweep;
    cw_step.name = "CW Power Sweep 2.4 GHz";
    cw_step.start_freq_hz = 2.4e9;
    cw_step.stop_freq_hz = 2.4e9;
    cw_step.freq_points = 1;
    cw_step.start_pin_dbm = -10.0;
    cw_step.stop_pin_dbm = 15.0;
    cw_step.power_points = 26;
    cw_step.enable_power_leveling = true;
    cw_step.level_tol_db = 0.1;
    plan.steps.push_back(cw_step);

    // 3. Pulsed PA Power Sweep
    rflab::engine::SweepStep pulsed_step{};
    pulsed_step.kind = rflab::engine::StepKind::PulsedPowerSweep;
    pulsed_step.name = "Pulsed PA Sweep 2.4 GHz";
    pulsed_step.start_freq_hz = 2.4e9;
    pulsed_step.stop_freq_hz = 2.4e9;
    pulsed_step.freq_points = 1;
    pulsed_step.start_pin_dbm = -10.0;
    pulsed_step.stop_pin_dbm = 15.0;
    pulsed_step.power_points = 11;
    pulsed_step.enable_power_leveling = true;
    pulsed_step.level_tol_db = 0.15;
    pulsed_step.pulse_plan = pulse_plan;
    plan.steps.push_back(pulsed_step);

    // 4. Ensure SwitchMatrix routes DUT to VNA
    rflab::engine::SweepStep route_step{};
    route_step.kind = rflab::engine::StepKind::SwitchRoute;
    route_step.name = "Route SwitchMatrix to DUT";
    route_step.switch_route = rflab::SwitchRoute{1, 1, "DUT"};
    plan.steps.push_back(route_step);

    // 5. SOLT-corrected VNA S2P Sweep
    rflab::engine::SweepStep vna_step{};
    vna_step.kind = rflab::engine::StepKind::VnaSweep;
    vna_step.name = "VNA SOLT S2P Sweep 1-4 GHz";
    vna_step.start_freq_hz = 1.0e9;
    vna_step.stop_freq_hz = 4.0e9;
    vna_step.trace_points = 51;
    vna_step.if_bw_hz = 1.0e3;
    vna_step.vna_power_dbm = -10.0;
    plan.steps.push_back(vna_step);

    // 6. Spectrum Harmonics + ACPR Capture (5 MHz grid hits 2.4, 4.8, 7.2 GHz exactly)
    rflab::engine::SweepStep spec_step{};
    spec_step.kind = rflab::engine::StepKind::SpectrumCapture;
    spec_step.name = "Spectrum Harmonics & ACPR";
    spec_step.start_freq_hz = 2.0e9;
    spec_step.stop_freq_hz = 8.0e9;
    spec_step.rbw_hz = 100.0e3;
    spec_step.trace_points = 1201;
    spec_step.start_pin_dbm = 10.0;
    spec_step.fundamental_hz = 2.4e9;
    spec_step.main_bw_hz = 20.0e6;
    spec_step.adj_offset_hz = 25.0e6;
    spec_step.adj_bw_hz = 20.0e6;
    plan.steps.push_back(spec_step);

    std::cout << "\nExecuting Sweep Plan (CW + Pulsed + VNA + Spectrum)...\n";
    auto run_res = session.run_plan(plan);
    if (!run_res) {
        std::cerr << "Sweep plan execution failed: " << run_res.error().message << '\n';
        return 1;
    }

    print_execution_summary(run_res.value());

    auto bundle_res = rflab::engine::DataRecorder::export_bundle(out_dir, run_res.value());
    if (!bundle_res) {
        std::cerr << "Bundle export failed: " << bundle_res.error().message << '\n';
        return 1;
    }

    std::cout << "\nExported " << bundle_res.value().size() << " artifact(s) to '" << out_dir << "':\n";
    for (const auto& f : bundle_res.value()) {
        std::cout << "  - " << f << '\n';
    }

    return run_res.value().aborted ? 2 : 0;
}

int cmd_scan(const std::vector<std::string>& args) {
    std::string profiles_dir = default_profiles_dir();
    std::string bench_path;
    bool use_sim = false;
    bool as_json = false;

    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--profiles" && i + 1U < args.size()) {
            profiles_dir = args[++i];
        } else if (args[i] == "--bench" && i + 1U < args.size()) {
            bench_path = args[++i];
        } else if (args[i] == "--sim") {
            use_sim = true;
        } else if (args[i] == "--json") {
            as_json = true;
        } else if (args[i] == "--help" || args[i] == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option for 'scan': " << args[i] << '\n';
            return 1;
        }
    }

    rflab::engine::LabSession session;
    if (auto r = session.load_profiles_dir(profiles_dir); !r) {
        std::cerr << "Failed to load profiles from '" << profiles_dir << "': "
                  << r.error().message << '\n';
        return 1;
    }

    std::unique_ptr<rflab::sim::VirtualBenchServer> vbench;
    std::vector<std::string> probe_endpoints;

    if (use_sim) {
        rflab::sim::VirtualBenchConfig cfg{};
        cfg.base_port = 0;
        vbench = std::make_unique<rflab::sim::VirtualBenchServer>(cfg);
        auto start_res = vbench->start();
        if (!start_res) {
            std::cerr << "Failed to start VirtualBenchServer: " << start_res.error().message << '\n';
            return 1;
        }
        probe_endpoints = endpoints_to_vector(start_res.value());
        if (auto r = connect_virtual_bench_roles(session, start_res.value(), !as_json); !r) {
            std::cerr << "Failed to connect simulated bench roles: " << r.error().message << '\n';
            return 1;
        }
    }

    if (!bench_path.empty()) {
        if (auto r = load_bench_json(session, bench_path); !r) {
            std::cerr << "Failed to load bench config: " << r.error().message << '\n';
            return 1;
        }
    }

    const auto discovered = session.discover_resources(probe_endpoints);
    const rflab::ScanReport report = session.scan();

    if (as_json) {
        nlohmann::json out_j;
        nlohmann::json disc_j = nlohmann::json::array();
        for (const auto& d : discovered) {
            disc_j.push_back({
                {"address", d.address},
                {"kind", std::string(rflab::transport::transport_kind_to_string(d.kind))},
                {"reachable", d.reachable},
                {"idn", d.idn},
                {"manufacturer", d.manufacturer},
                {"model", d.model},
                {"serial", d.serial},
                {"firmware", d.firmware}
            });
        }
        nlohmann::json scan_j;
        rflab::to_json(scan_j, report);
        out_j["discovered"] = std::move(disc_j);
        out_j["scan"] = std::move(scan_j);
        std::cout << out_j.dump(2) << '\n';
    } else {
        std::cout << "Discovered " << discovered.size() << " resource(s):\n";
        for (const auto& d : discovered) {
            std::cout << "  " << d.address
                      << " [" << rflab::transport::transport_kind_to_string(d.kind) << "]"
                      << (d.idn.empty() ? "" : (" -> " + d.idn)) << '\n';
        }
        print_scan_table(report);
    }

    return 0;
}

int cmd_run(const std::vector<std::string>& args) {
    std::string plan_path;
    std::string profiles_dir = default_profiles_dir();
    std::string bench_path;
    std::string out_dir;
    bool use_sim = false;

    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--plan" && i + 1U < args.size()) {
            plan_path = args[++i];
        } else if (args[i] == "--profiles" && i + 1U < args.size()) {
            profiles_dir = args[++i];
        } else if (args[i] == "--bench" && i + 1U < args.size()) {
            bench_path = args[++i];
        } else if (args[i] == "--out" && i + 1U < args.size()) {
            out_dir = args[++i];
        } else if (args[i] == "--sim") {
            use_sim = true;
        } else if (args[i] == "--help" || args[i] == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option for 'run': " << args[i] << '\n';
            return 1;
        }
    }

    if (plan_path.empty()) {
        std::cerr << "Missing required argument: --plan <plan.json>\n";
        return 1;
    }

    std::ifstream ifs(plan_path);
    if (!ifs.is_open()) {
        std::cerr << "Cannot open sweep plan file: " << plan_path << '\n';
        return 1;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();

    auto plan_res = rflab::engine::sweep_plan_from_json_string(oss.str());
    if (!plan_res) {
        std::cerr << "Invalid sweep plan JSON: " << plan_res.error().message << '\n';
        return 1;
    }
    const rflab::engine::SweepPlan& plan = plan_res.value();

    rflab::engine::LabSession session;
    if (auto r = session.load_profiles_dir(profiles_dir); !r) {
        std::cerr << "Failed to load profiles from '" << profiles_dir << "': "
                  << r.error().message << '\n';
        return 1;
    }

    std::unique_ptr<rflab::sim::VirtualBenchServer> vbench;
    if (use_sim) {
        rflab::sim::VirtualBenchConfig cfg{};
        cfg.base_port = 0;
        vbench = std::make_unique<rflab::sim::VirtualBenchServer>(cfg);
        auto start_res = vbench->start();
        if (!start_res) {
            std::cerr << "Failed to start VirtualBenchServer: " << start_res.error().message << '\n';
            return 1;
        }
        if (auto r = connect_virtual_bench_roles(session, start_res.value(), true); !r) {
            std::cerr << "Failed to connect simulated bench roles: " << r.error().message << '\n';
            return 1;
        }
        const fs::path cal_dir = out_dir.empty() ? fs::temp_directory_path() / "rflab_cli_sim_cal" : fs::path(out_dir);
        if (auto r = load_virtual_bench_scalar_cal(session, *vbench, cal_dir); !r) {
            std::cerr << "Failed to load simulated scalar calibration: " << r.error().message << '\n';
            return 1;
        }
        for (const auto& step : plan.steps) {
            if (step.kind == rflab::engine::StepKind::VnaSweep) {
                if (auto r = run_automated_switch_solt_cal(
                        session, step.start_freq_hz, step.stop_freq_hz,
                        std::max(step.trace_points, 2), step.if_bw_hz, step.vna_power_dbm);
                    !r) {
                    std::cerr << "Simulated VNA SOLT calibration failed: " << r.error().message << '\n';
                    return 1;
                }
                break;
            }
        }
    }

    if (!bench_path.empty()) {
        if (auto r = load_bench_json(session, bench_path); !r) {
            std::cerr << "Failed to load bench config: " << r.error().message << '\n';
            return 1;
        }
    }

    auto run_res = session.run_plan(plan);
    if (!run_res) {
        std::cerr << "Sweep plan failed: " << run_res.error().message << '\n';
        return 1;
    }

    print_execution_summary(run_res.value());

    if (!out_dir.empty()) {
        auto bundle_res = rflab::engine::DataRecorder::export_bundle(out_dir, run_res.value());
        if (!bundle_res) {
            std::cerr << "Export bundle failed: " << bundle_res.error().message << '\n';
            return 1;
        }
        std::cout << "\nExported " << bundle_res.value().size() << " file(s) to '" << out_dir << "'.\n";
    }

    return run_res.value().aborted ? 2 : 0;
}

int cmd_compile_profile(const std::vector<std::string>& args) {
    std::string input_csv;
    std::string out_json;

    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--input" && i + 1U < args.size()) {
            input_csv = args[++i];
        } else if (args[i] == "--out" && i + 1U < args.size()) {
            out_json = args[++i];
        } else if (args[i] == "--help" || args[i] == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown option for 'compile-profile': " << args[i] << '\n';
            return 1;
        }
    }

    if (input_csv.empty() || out_json.empty()) {
        std::cerr << "Usage: rflab-cli compile-profile --input <spec.csv> --out <out.json>\n";
        return 1;
    }

    auto prof_res = rflab::drivers::DriverRegistry::compile_profile_from_csv(input_csv);
    if (!prof_res) {
        std::cerr << "Failed to compile profile from CSV '" << input_csv << "': "
                  << prof_res.error().message << '\n';
        return 1;
    }

    auto save_res = rflab::drivers::DriverRegistry::save_profile_json(prof_res.value(), out_json);
    if (!save_res) {
        std::cerr << "Failed to save compiled profile JSON '" << out_json << "': "
                  << save_res.error().message << '\n';
        return 1;
    }

    std::cout << "Compiled profile '" << prof_res.value().profile_id
              << "' -> '" << out_json << "'.\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            print_usage();
            return 0;
        }

        const std::string cmd = argv[1];
        std::vector<std::string> args;
        args.reserve(static_cast<size_t>(argc > 2 ? argc - 2 : 0));
        for (int i = 2; i < argc; ++i) {
            args.emplace_back(argv[i]);
        }

        if (cmd == "--help" || cmd == "-h" || cmd == "help") {
            print_usage();
            return 0;
        }
        if (cmd == "profiles") {
            return cmd_profiles(args);
        }
        if (cmd == "sim") {
            return cmd_sim(args);
        }
        if (cmd == "demo") {
            return cmd_demo(args);
        }
        if (cmd == "scan") {
            return cmd_scan(args);
        }
        if (cmd == "run") {
            return cmd_run(args);
        }
        if (cmd == "compile-profile") {
            return cmd_compile_profile(args);
        }

        std::cerr << "Unknown command: " << cmd << "\n\n";
        print_usage();
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "Fatal error: " << ex.what() << '\n';
        return 1;
    } catch (...) {
        std::cerr << "Fatal unknown error.\n";
        return 1;
    }
}
