#include <rflab_capi.h>

#include <rflab/core/json_serialization.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/engine/lab_session.hpp>
#include <rflab/engine/sweep_plan.hpp>
#include <rflab/sim/virtual_bench.hpp>
#include <rflab/transport/transport.hpp>

#include <nlohmann/json.hpp>

#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct rflab_session {
    mutable std::mutex error_mutex;
    std::string last_error;

    mutable std::mutex vbench_mutex;
    std::unique_ptr<rflab::sim::VirtualBenchServer> vbench;
    std::vector<std::string> vbench_endpoints;

    rflab::engine::LabSession lab;

    void set_error(std::string msg) noexcept {
        try {
            std::lock_guard<std::mutex> lock(error_mutex);
            last_error = std::move(msg);
        } catch (...) {
        }
    }

    void clear_error() noexcept {
        try {
            std::lock_guard<std::mutex> lock(error_mutex);
            last_error.clear();
        } catch (...) {
        }
    }

    [[nodiscard]] std::string get_error() const {
        std::lock_guard<std::mutex> lock(error_mutex);
        return last_error;
    }

    [[nodiscard]] std::vector<std::string> active_vbench_endpoints() const {
        std::lock_guard<std::mutex> lock(vbench_mutex);
        if (vbench && vbench->is_running()) {
            return vbench_endpoints;
        }
        return {};
    }

    void stop_vbench_locked() noexcept {
        try {
            if (vbench) {
                vbench->stop();
                vbench.reset();
            }
            vbench_endpoints.clear();
        } catch (...) {
            vbench.reset();
            vbench_endpoints.clear();
        }
    }
};

namespace {

constexpr const char* kRfLabVersion = "1.0.0";

[[nodiscard]] int32_t error_code_to_status(rflab::ErrorCode code) noexcept {
    const int32_t raw = static_cast<int32_t>(code);
    if (raw >= static_cast<int32_t>(RFLAB_OK) &&
        raw <= static_cast<int32_t>(RFLAB_ERR_INTERNAL)) {
        return raw;
    }
    return RFLAB_ERR_INTERNAL;
}

[[nodiscard]] std::optional<rflab::Role> parse_c_role(int32_t role) noexcept {
    if (role < static_cast<int32_t>(RFLAB_ROLE_SOURCE) ||
        role > static_cast<int32_t>(RFLAB_ROLE_SWITCH_MATRIX)) {
        return std::nullopt;
    }
    return static_cast<rflab::Role>(role);
}

[[nodiscard]] int32_t copy_json_output(rflab_session_t* session,
                                       const std::string& src,
                                       char* out_buf,
                                       size_t cap) noexcept {
    if (out_buf == nullptr || cap == 0U) {
        if (session != nullptr) {
            session->set_error("Output buffer pointer is NULL or capacity is 0.");
        }
        return RFLAB_ERR_INVALID_ARGUMENT;
    }

    if (src.size() >= cap) {
        out_buf[0] = '\0';
        if (session != nullptr) {
            session->set_error("Output buffer too small: need " +
                               std::to_string(src.size() + 1U) +
                               " bytes, got " + std::to_string(cap) + " bytes.");
        }
        return RFLAB_ERR_INVALID_ARGUMENT;
    }

    if (!src.empty()) {
        std::memcpy(out_buf, src.data(), src.size());
    }
    out_buf[src.size()] = '\0';
    return RFLAB_OK;
}

[[nodiscard]] nlohmann::json resource_to_json(const rflab::transport::ResourceInfo& r) {
    return nlohmann::json{
        {"address", r.address},
        {"kind", std::string(rflab::transport::transport_kind_to_string(r.kind))},
        {"reachable", r.reachable},
        {"idn", r.idn},
        {"manufacturer", r.manufacturer},
        {"model", r.model},
        {"serial", r.serial},
        {"firmware", r.firmware}
    };
}

[[nodiscard]] nlohmann::json profile_to_json(const rflab::drivers::DriverProfile& p) {
    nlohmann::json caps_j;
    rflab::to_json(caps_j, p.capabilities);

    return nlohmann::json{
        {"profile_id", p.profile_id},
        {"manufacturer", p.manufacturer},
        {"model", p.model},
        {"idn_match", p.idn_match},
        {"dialect", p.quirks.dialect},
        {"capabilities", std::move(caps_j)},
        {"quirks", {
            {"dialect", p.quirks.dialect},
            {"eol", p.quirks.eol},
            {"nan_overrange_threshold", p.quirks.nan_overrange_threshold},
            {"csv_value_column", p.quirks.csv_value_column},
            {"force_ascii_data", p.quirks.force_ascii_data},
            {"force_byte_order_swap", p.quirks.force_byte_order_swap},
            {"init_cont_off_before_fetch", p.quirks.init_cont_off_before_fetch},
            {"use_opc_sync", p.quirks.use_opc_sync},
            {"drain_error_queue", p.quirks.drain_error_queue},
            {"settling_delay_ms", p.quirks.settling_delay_ms},
            {"probe_min_max_on_connect", p.quirks.probe_min_max_on_connect},
            {"probe_opt_on_connect", p.quirks.probe_opt_on_connect},
            {"response_regex", p.quirks.response_regex}
        }}
    };
}

[[nodiscard]] int32_t handle_exception(rflab_session_t* session,
                                       const char* context,
                                       const std::exception* ex) noexcept {
    try {
        if (session != nullptr) {
            if (ex != nullptr) {
                session->set_error(std::string(context) + ": " + ex->what());
            } else {
                session->set_error(std::string(context) + ": unknown exception");
            }
        }
    } catch (...) {
    }
    return RFLAB_ERR_INTERNAL;
}

} // namespace

extern "C" {

const char* rflab_version_string(void) {
    return kRfLabVersion;
}

rflab_session_t* rflab_session_create(const char* profiles_dir) {
    try {
        auto session = std::unique_ptr<rflab_session>(new (std::nothrow) rflab_session());
        if (!session) {
            return nullptr;
        }
        if (profiles_dir != nullptr && profiles_dir[0] != '\0') {
            auto res = session->lab.load_profiles_dir(profiles_dir);
            if (!res) {
                return nullptr;
            }
        }
        return session.release();
    } catch (...) {
        return nullptr;
    }
}

void rflab_session_destroy(rflab_session_t* session) {
    if (session == nullptr) {
        return;
    }
    try {
        std::lock_guard<std::mutex> lock(session->vbench_mutex);
        session->stop_vbench_locked();
    } catch (...) {
    }
    try {
        delete session;
    } catch (...) {
    }
}

int32_t rflab_last_error(rflab_session_t* session, char* buf, size_t cap) {
    if (session == nullptr || buf == nullptr || cap == 0U) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        const std::string err = session->get_error();
        const size_t copy_len = (err.size() < cap - 1U) ? err.size() : (cap - 1U);
        if (copy_len > 0U) {
            std::memcpy(buf, err.data(), copy_len);
        }
        buf[copy_len] = '\0';
        return RFLAB_OK;
    } catch (const std::exception&) {
        buf[0] = '\0';
        return RFLAB_ERR_INTERNAL;
    } catch (...) {
        buf[0] = '\0';
        return RFLAB_ERR_INTERNAL;
    }
}

int32_t rflab_start_virtual_bench(rflab_session_t* session, uint16_t base_port) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        std::lock_guard<std::mutex> lock(session->vbench_mutex);
        session->stop_vbench_locked();

        rflab::sim::VirtualBenchConfig cfg{};
        cfg.base_port = base_port;
        auto server = std::make_unique<rflab::sim::VirtualBenchServer>(cfg);
        auto start_res = server->start();
        if (!start_res) {
            session->set_error(start_res.error().message);
            return error_code_to_status(start_res.error().code);
        }

        const auto& ep = start_res.value();
        session->vbench_endpoints = {
            ep.source_addr,
            ep.pin_addr,
            ep.pout_addr,
            ep.bias_addr,
            ep.timing_addr,
            ep.vna_addr,
            ep.spectrum_addr,
            ep.switch_addr
        };
        session->vbench = std::move(server);
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_start_virtual_bench", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_start_virtual_bench", nullptr);
    }
}

int32_t rflab_stop_virtual_bench(rflab_session_t* session) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        std::lock_guard<std::mutex> lock(session->vbench_mutex);
        session->stop_vbench_locked();
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_stop_virtual_bench", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_stop_virtual_bench", nullptr);
    }
}

int32_t rflab_discover_resources(rflab_session_t* session,
                                 const char* extra_endpoints_json,
                                 char* out_json,
                                 size_t cap) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (out_json == nullptr || cap == 0U) {
            session->set_error("Output buffer pointer is NULL or capacity is 0.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }

        std::vector<std::string> endpoints;
        if (extra_endpoints_json == nullptr || extra_endpoints_json[0] == '\0') {
            endpoints = session->active_vbench_endpoints();
        } else {
            nlohmann::json parsed;
            try {
                parsed = nlohmann::json::parse(extra_endpoints_json);
            } catch (const std::exception& ex) {
                session->set_error(std::string("Failed to parse extra_endpoints_json: ") + ex.what());
                return RFLAB_ERR_PARSE;
            }
            if (!parsed.is_array()) {
                session->set_error("extra_endpoints_json must be a JSON array of endpoint strings.");
                return RFLAB_ERR_PARSE;
            }
            endpoints.reserve(parsed.size());
            for (const auto& item : parsed) {
                if (!item.is_string()) {
                    session->set_error("All entries in extra_endpoints_json must be strings.");
                    return RFLAB_ERR_PARSE;
                }
                endpoints.push_back(item.get<std::string>());
            }
        }

        const auto resources = session->lab.discover_resources(endpoints);
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& r : resources) {
            arr.push_back(resource_to_json(r));
        }
        return copy_json_output(
            session,
            arr.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
            out_json,
            cap);
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_discover_resources", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_discover_resources", nullptr);
    }
}

int32_t rflab_list_profiles(rflab_session_t* session, char* out_json, size_t cap) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (out_json == nullptr || cap == 0U) {
            session->set_error("Output buffer pointer is NULL or capacity is 0.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }

        const auto profiles = session->lab.registry().list_profiles();
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& p : profiles) {
            arr.push_back(profile_to_json(p));
        }
        return copy_json_output(
            session,
            arr.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
            out_json,
            cap);
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_list_profiles", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_list_profiles", nullptr);
    }
}

int32_t rflab_load_plugin(rflab_session_t* session, const char* dll_path) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (dll_path == nullptr || dll_path[0] == '\0') {
            session->set_error("dll_path must not be NULL or empty.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        auto res = session->lab.load_plugin_dll(dll_path);
        if (!res) {
            session->set_error(res.error().message);
            return error_code_to_status(res.error().code);
        }
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_load_plugin", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_load_plugin", nullptr);
    }
}

int32_t rflab_assign_role(rflab_session_t* session,
                          int32_t role,
                          const char* resource_addr,
                          const char* profile_id) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        const auto parsed_role = parse_c_role(role);
        if (!parsed_role.has_value()) {
            session->set_error("Invalid role ordinal: " + std::to_string(role));
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        if (resource_addr == nullptr || resource_addr[0] == '\0') {
            session->set_error("resource_addr must not be NULL or empty.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        const std::string pid = (profile_id != nullptr) ? std::string(profile_id) : std::string{};
        auto res = session->lab.assign_role(parsed_role.value(), resource_addr, pid);
        if (!res) {
            session->set_error(res.error().message);
            return error_code_to_status(res.error().code);
        }
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_assign_role", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_assign_role", nullptr);
    }
}

int32_t rflab_clear_role(rflab_session_t* session, int32_t role) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        const auto parsed_role = parse_c_role(role);
        if (!parsed_role.has_value()) {
            session->set_error("Invalid role ordinal: " + std::to_string(role));
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        session->lab.clear_role(parsed_role.value());
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_clear_role", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_clear_role", nullptr);
    }
}

int32_t rflab_scan_capabilities(rflab_session_t* session, char* out_json, size_t cap) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (out_json == nullptr || cap == 0U) {
            session->set_error("Output buffer pointer is NULL or capacity is 0.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        const rflab::ScanReport report = session->lab.scan();
        nlohmann::json j;
        rflab::to_json(j, report);
        return copy_json_output(
            session,
            j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
            out_json,
            cap);
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_scan_capabilities", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_scan_capabilities", nullptr);
    }
}

int32_t rflab_validate_chronograph(rflab_session_t* session,
                                   const char* timing_json,
                                   char* out_json,
                                   size_t cap) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (timing_json == nullptr || timing_json[0] == '\0') {
            session->set_error("timing_json must not be NULL or empty.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        if (out_json == nullptr || cap == 0U) {
            session->set_error("Output buffer pointer is NULL or capacity is 0.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }

        nlohmann::json parsed;
        rflab::PulseTimingPlan plan{};
        double max_duty_cycle_pct = 50.0;
        try {
            parsed = nlohmann::json::parse(timing_json);
            rflab::from_json(parsed, plan);
            if (const auto it = parsed.find("max_duty_cycle_pct");
                it != parsed.end() && it->is_number()) {
                max_duty_cycle_pct = it->get<double>();
            }
        } catch (const std::exception& ex) {
            session->set_error(std::string("Failed to parse timing_json: ") + ex.what());
            return RFLAB_ERR_PARSE;
        }

        const rflab::TimingValidationResult result =
            session->lab.validate_chronograph(plan, max_duty_cycle_pct);
        nlohmann::json out_j;
        rflab::to_json(out_j, result);
        return copy_json_output(
            session,
            out_j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
            out_json,
            cap);
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_validate_chronograph", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_validate_chronograph", nullptr);
    }
}

int32_t rflab_load_calibration_s2p(rflab_session_t* session,
                                   int32_t is_output_path,
                                   const char* s2p_path) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (s2p_path == nullptr || s2p_path[0] == '\0') {
            session->set_error("s2p_path must not be NULL or empty.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        auto res = (is_output_path == 0)
                       ? session->lab.load_pin_cal_s2p(s2p_path)
                       : session->lab.load_pout_cal_s2p(s2p_path);
        if (!res) {
            session->set_error(res.error().message);
            return error_code_to_status(res.error().code);
        }
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_load_calibration_s2p", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_load_calibration_s2p", nullptr);
    }
}

int32_t rflab_run_sweep_json(rflab_session_t* session,
                             const char* plan_json,
                             char* out_json,
                             size_t cap) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        if (plan_json == nullptr || plan_json[0] == '\0') {
            session->set_error("plan_json must not be NULL or empty.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }
        if (out_json == nullptr || cap == 0U) {
            session->set_error("Output buffer pointer is NULL or capacity is 0.");
            return RFLAB_ERR_INVALID_ARGUMENT;
        }

        auto plan_res = rflab::engine::sweep_plan_from_json_string(plan_json);
        if (!plan_res) {
            session->set_error(plan_res.error().message);
            return error_code_to_status(plan_res.error().code);
        }

        auto run_res = session->lab.run_plan(plan_res.value());
        if (!run_res) {
            session->set_error(run_res.error().message);
            return error_code_to_status(run_res.error().code);
        }

        const nlohmann::json out_j = rflab::engine::execution_output_to_json(run_res.value());
        return copy_json_output(
            session,
            out_j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
            out_json,
            cap);
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_run_sweep_json", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_run_sweep_json", nullptr);
    }
}

int32_t rflab_emergency_abort(rflab_session_t* session) {
    if (session == nullptr) {
        return RFLAB_ERR_INVALID_ARGUMENT;
    }
    try {
        session->clear_error();
        session->lab.emergency_abort("Emergency abort requested via C API");
        return RFLAB_OK;
    } catch (const std::exception& ex) {
        return handle_exception(session, "rflab_emergency_abort", &ex);
    } catch (...) {
        return handle_exception(session, "rflab_emergency_abort", nullptr);
    }
}

} /* extern "C" */
