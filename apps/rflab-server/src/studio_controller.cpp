#include "studio_controller.hpp"

#include <rflab/cal/touchstone.hpp>
#include <rflab/core/json_serialization.hpp>
#include <rflab/engine/data_recorder.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace rflab::server {

namespace {

constexpr char ascii_tolower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string to_lower_copy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(ascii_tolower(c));
    }
    return out;
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    const std::string h = to_lower_copy(haystack);
    const std::string n = to_lower_copy(needle);
    return h.find(n) != std::string::npos;
}

std::string trim_copy(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1U);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1U);
    }
    return std::string(sv);
}

bool has_unsafe_control_or_delim(std::string_view sv) noexcept {
    for (unsigned char uc : sv) {
        if (uc < 0x20U || uc == 0x7FU || uc == ';') {
            return true;
        }
    }
    return false;
}

bool starts_with_ci(std::string_view s, std::string_view prefix) noexcept {
    if (s.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (ascii_tolower(s[i]) != ascii_tolower(prefix[i])) {
            return false;
        }
    }
    return true;
}

bool ends_with_ci(std::string_view s, std::string_view suffix) noexcept {
    if (s.size() < suffix.size()) {
        return false;
    }
    return starts_with_ci(s.substr(s.size() - suffix.size()), suffix);
}

bool is_numeric_port(std::string_view sv) noexcept {
    if (sv.empty() || sv.size() > 5U) {
        return false;
    }
    uint32_t port = 0;
    for (char c : sv) {
        if (c < '0' || c > '9') {
            return false;
        }
        port = port * 10U + static_cast<uint32_t>(c - '0');
    }
    return port >= 1U && port <= 65535U;
}

nlohmann::json driver_profile_to_json(const drivers::DriverProfile& p) {
    nlohmann::json roles_json = nlohmann::json::array();
    for (Role r : p.capabilities.supported_roles) {
        roles_json.push_back(std::string(role_to_string(r)));
    }
    return nlohmann::json{
        {"profile_id", p.profile_id},
        {"manufacturer", p.manufacturer},
        {"model", p.model},
        {"idn_match", p.idn_match},
        {"dialect", p.quirks.dialect},
        {"supported_roles", std::move(roles_json)},
        {"capabilities", p.capabilities}
    };
}

nlohmann::json resource_info_to_json(const transport::ResourceInfo& r) {
    return nlohmann::json{
        {"address", r.address},
        {"kind", std::string(transport::transport_kind_to_string(r.kind))},
        {"reachable", r.reachable},
        {"idn", r.idn},
        {"manufacturer", r.manufacturer},
        {"model", r.model},
        {"serial", r.serial},
        {"firmware", r.firmware}
    };
}

nlohmann::json wire_trace_to_json(const transport::WireTraceEntry& e) {
    return nlohmann::json{
        {"timestamp_ms", e.timestamp_ms},
        {"direction", e.is_tx ? "TX" : "RX"},
        {"is_tx", e.is_tx},
        {"resource", e.resource},
        {"payload", e.payload}
    };
}

nlohmann::json track_segment_to_json(const engine::ChronographTrackSegment& seg) {
    return nlohmann::json{
        {"name", seg.name},
        {"delay_s", seg.delay_s},
        {"width_s", seg.width_s},
        {"period_s", seg.period_s},
        {"color_hint", seg.color_hint}
    };
}

nlohmann::json run_summary_to_json(const RunRecord& r) {
    int32_t eval_pass = 0;
    int32_t eval_marginal = 0;
    int32_t eval_fail = 0;
    for (const auto& ev : r.output.evaluations) {
        if (ev.outcome == SpecOutcome::Pass) ++eval_pass;
        else if (ev.outcome == SpecOutcome::Marginal) ++eval_marginal;
        else if (ev.outcome == SpecOutcome::Fail) ++eval_fail;
    }
    return nlohmann::json{
        {"run_id", r.run_id},
        {"plan_name", r.output.plan_name},
        {"dut_serial", r.dut_serial},
        {"timestamp_ms", r.timestamp_ms},
        {"overall_pass", r.overall_pass},
        {"total_duration_ms", r.total_duration_ms},
        {"aborted", r.aborted},
        {"abort_reason", r.abort_reason},
        {"eval_pass_count", eval_pass},
        {"eval_marginal_count", eval_marginal},
        {"eval_fail_count", eval_fail},
        {"power_count", r.output.power_results.size()},
        {"vna_count", r.output.vna_results.size()},
        {"spectrum_count", r.output.spectrum_results.size()},
        {"nf_count", r.output.noise_figure_results.size()},
        {"imd3_count", r.output.imd3_results.size()},
        {"phase_noise_count", r.output.phase_noise_results.size()},
        {"vna4port_count", r.output.vna4port_results.size()},
        {"iq_evm_count", r.output.iq_evm_results.size()},
        {"load_pull_count", r.output.load_pull_results.size()},
        {"wafer_map_count", r.output.wafer_map_results.size()}
    };
}

nlohmann::json run_record_to_json(const RunRecord& r) {
    nlohmann::json j = run_summary_to_json(r);
    j["output"] = engine::execution_output_to_json(r.output);
    return j;
}

nlohmann::json scalar_cal_to_json(const cal::ScalarBenchCalibration& cal) {
    nlohmann::json pin_pts = nlohmann::json::array();
    for (const auto& pt : cal.pin_path_loss.points()) {
        pin_pts.push_back({{"freq_hz", pt.freq_hz}, {"loss_db", pt.loss_db}});
    }
    nlohmann::json pout_pts = nlohmann::json::array();
    for (const auto& pt : cal.pout_path_loss.points()) {
        pout_pts.push_back({{"freq_hz", pt.freq_hz}, {"loss_db", pt.loss_db}});
    }
    return nlohmann::json{
        {"pin_loaded", !cal.pin_path_loss.empty()},
        {"pout_loaded", !cal.pout_path_loss.empty()},
        {"pin_points", pin_pts.size()},
        {"pout_points", pout_pts.size()},
        {"pin_min_hz", cal.pin_path_loss.empty() ? 0.0 : cal.pin_path_loss.min_freq_hz()},
        {"pin_max_hz", cal.pin_path_loss.empty() ? 0.0 : cal.pin_path_loss.max_freq_hz()},
        {"pout_min_hz", cal.pout_path_loss.empty() ? 0.0 : cal.pout_path_loss.min_freq_hz()},
        {"pout_max_hz", cal.pout_path_loss.empty() ? 0.0 : cal.pout_path_loss.max_freq_hz()},
        {"calibrated_timestamp_ms", cal.calibrated_timestamp_ms},
        {"max_age_hours", cal.max_age_hours},
        {"valid_1_to_6ghz", cal.is_valid_for(1.0e9, 6.0e9, current_timestamp_ms())},
        {"pin_table", std::move(pin_pts)},
        {"pout_table", std::move(pout_pts)}
    };
}

std::string error_to_text(const Error& err) {
    if (err.context.empty()) {
        return err.message;
    }
    return err.message + " (" + err.context + ")";
}

PulseTimingPlan default_pulse_plan() {
    PulseTimingPlan p{};
    p.enabled = true;
    p.period_s = 100.0e-6;
    p.drain_delay_s = 0.0;
    p.drain_width_s = 25.0e-6;
    p.rf_delay_s = 5.0e-6;
    p.rf_width_s = 15.0e-6;
    p.sensor_gate_delay_s = 8.0e-6;
    p.sensor_gate_width_s = 8.0e-6;
    p.ref_clock_hz = 10.0e6;
    p.use_external_trigger = true;
    p.pulsed_drain = false;
    return p;
}

std::string safe_default_profile_for_role(Role r) {
    switch (r) {
        case Role::Source:           return "keysight_n5182b_mxg";
        case Role::PinSensor:        return "keysight_u2044xa";
        case Role::PoutSensor:       return "rs_nrp8s";
        case Role::BiasSupply:       return "keithley_2450";
        case Role::PulseTiming:      return "keysight_81150a";
        case Role::Vna:              return "keysight_n5242b_pnax";
        case Role::SpectrumAnalyzer: return "rs_fsw26";
        case Role::SwitchMatrix:     return "keysight_34980a";
        case Role::NoiseSource:      return "keysight_n4002a";
        case Role::Oscilloscope:     return "keysight_mxr608a";
        case Role::Awg:              return "keysight_m8195a";
        case Role::LoadPullTuner:    return "maury_mt982eu";
        case Role::WaferProber:      return "formfactor_summit200";
        case Role::AuxSource:        return "rs_smb100a";
    }
    return {};
}

class SwitchRouteRestoreGuard {
public:
    explicit SwitchRouteRestoreGuard(std::shared_ptr<drivers::ISwitchMatrix> sw)
        : sw_(std::move(sw)) {}
    ~SwitchRouteRestoreGuard() noexcept {
        if (sw_) {
            try {
                (void)sw_->set_route(1, 1);
            } catch (...) {
            }
        }
    }
    SwitchRouteRestoreGuard(const SwitchRouteRestoreGuard&) = delete;
    SwitchRouteRestoreGuard& operator=(const SwitchRouteRestoreGuard&) = delete;
private:
    std::shared_ptr<drivers::ISwitchMatrix> sw_;
};

class ActiveSweepGuard {
public:
    explicit ActiveSweepGuard(std::atomic<bool>& flag) noexcept : flag_(flag) {}
    ~ActiveSweepGuard() noexcept { flag_.store(false, std::memory_order_release); }
    ActiveSweepGuard(const ActiveSweepGuard&) = delete;
    ActiveSweepGuard& operator=(const ActiveSweepGuard&) = delete;
private:
    std::atomic<bool>& flag_;
};

bool path_starts_with_component_wise(const std::filesystem::path& candidate,
                                     const std::filesystem::path& root) {
    auto cand_it = candidate.begin();
    auto root_it = root.begin();
    for (; root_it != root.end(); ++root_it, ++cand_it) {
        if (cand_it == candidate.end()) {
            return false;
        }
#ifdef _WIN32
        std::wstring cw = cand_it->wstring();
        std::wstring rw = root_it->wstring();
        std::transform(cw.begin(), cw.end(), cw.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });
        std::transform(rw.begin(), rw.end(), rw.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });
        if (cw != rw) {
            return false;
        }
#else
        if (*cand_it != *root_it) {
            return false;
        }
#endif
    }
    return true;
}

bool has_control_chars(std::string_view sv) noexcept {
    for (unsigned char uc : sv) {
        if (uc < 0x20U || uc == 0x7FU) {
            return true;
        }
    }
    return false;
}

bool has_dotdot_segment(std::string_view sv) noexcept {
    std::size_t pos = 0U;
    while (pos <= sv.size()) {
        const std::size_t next = sv.find_first_of("/\\", pos);
        const std::size_t len = (next == std::string_view::npos) ? (sv.size() - pos) : (next - pos);
        const std::string_view seg = sv.substr(pos, len);
        if (seg == "..") {
            return true;
        }
        if (next == std::string_view::npos) {
            break;
        }
        pos = next + 1U;
    }
    return false;
}

engine::SafetyLimits intersect_safety_limits(const engine::SafetyLimits& a,
                                             const engine::SafetyLimits& b) noexcept {
    engine::SafetyLimits out{};
    out.max_source_dbm = std::min(a.max_source_dbm, b.max_source_dbm);
    out.max_drain_current_a = std::min(a.max_drain_current_a, b.max_drain_current_a);
    out.max_gate_current_a = std::min(a.max_gate_current_a, b.max_gate_current_a);
    out.max_drain_voltage_v = std::min(a.max_drain_voltage_v, b.max_drain_voltage_v);
    out.enforce_pinch_off_sequence = a.enforce_pinch_off_sequence || b.enforce_pinch_off_sequence;
    out.watchdog_poll_ms = std::min(a.watchdog_poll_ms, b.watchdog_poll_ms);
    return out;
}

bool validate_bias_channel_list(const std::vector<BiasChannelConfig>& channels,
                                std::string& err_out) {
    if (channels.size() > 8U) {
        err_out = "Maximum of 8 bias channels allowed per request or step.";
        return false;
    }
    std::unordered_set<int32_t> seen;
    for (const auto& ch : channels) {
        if (!seen.insert(ch.channel).second) {
            err_out = "Duplicate bias channel index: " + std::to_string(ch.channel);
            return false;
        }
        if (!std::isfinite(ch.current_limit_a) ||
            !std::isfinite(ch.target_voltage_v) ||
            !std::isfinite(ch.pinch_off_v) ||
            !std::isfinite(ch.ramp_step_v) ||
            !std::isfinite(ch.ramp_delay_s)) {
            err_out = "Bias channel " + std::to_string(ch.channel) +
                      " contains non-finite numeric parameter.";
            return false;
        }
        if (ch.pinch_off_v > ch.target_voltage_v) {
            err_out = "Bias channel " + std::to_string(ch.channel) +
                      ": pinch_off_v must be <= target_voltage_v.";
            return false;
        }
    }
    return true;
}

} // namespace

StudioController::StudioController()
    : session_(2000, 1000) {
    default_scan_reqs_.min_freq_hz = 1.0e9;
    default_scan_reqs_.max_freq_hz = 4.0e9;
    default_scan_reqs_.max_pin_dbm = 10.0;
    default_scan_reqs_.require_pulsed = true;
    default_scan_reqs_.pulse_plan = default_pulse_plan();

    // Forward EventBus telemetry/progress/log events to SSE subscribers.
    log_sub_ = session_.event_bus().subscribe_log_scoped([this](const LogEvent& ev) {
        publish_event(StudioEvent{
            "log",
            nlohmann::json{
                {"timestamp_ms", ev.timestamp_ms},
                {"level", std::string(log_level_to_string(ev.level))},
                {"source", ev.source},
                {"message", ev.message}
            },
            ev.timestamp_ms
        });
    });

    progress_sub_ = session_.event_bus().subscribe_progress_scoped([this](const ProgressEvent& ev) {
        publish_event(StudioEvent{
            "progress",
            nlohmann::json{
                {"step_name", ev.step_name},
                {"current", ev.current},
                {"total", ev.total},
                {"percent", ev.percent},
                {"detail", ev.detail}
            },
            current_timestamp_ms()
        });
    });

    telemetry_sub_ = session_.event_bus().subscribe_telemetry_scoped([this](const TelemetryEvent& ev) {
        publish_event(StudioEvent{
            "telemetry",
            nlohmann::json{
                {"freq_hz", ev.freq_hz},
                {"pin_dbm", ev.pin_dbm},
                {"pout_dbm", ev.pout_dbm},
                {"gain_db", ev.gain_db},
                {"pae_pct", ev.pae_pct},
                {"vds_v", ev.vds_v},
                {"ids_a", ev.ids_a},
                {"vgs_v", ev.vgs_v},
                {"igs_a", ev.igs_a}
            },
            current_timestamp_ms()
        });
    });

    session_.set_safety_limits(policy_.clamp_safety_limits(session_.safety_limits()));
}

StudioController::~StudioController() {
    // 1. Stop forwarding EventBus notifications to SSE listeners first.
    log_sub_.reset();
    progress_sub_.reset();
    telemetry_sub_.reset();

    // 2. Abort any running sweep and join background thread cleanly.
    session_.emergency_abort("Server shutdown");
    {
        std::lock_guard<std::mutex> lock(sweep_mutex_);
        if (sweep_thread_.joinable()) {
            sweep_thread_.join();
        }
    }

    // 3. Clear SSE listeners and stop virtual bench.
    {
        std::lock_guard<std::mutex> lock(events_mutex_);
        event_listeners_.clear();
    }
    stop_sandbox("system");
}

Result<std::size_t> StudioController::load_profiles_dir(const std::string& dir_path) {
    auto res = session_.load_profiles_dir(dir_path);
    if (res) {
        audit_.record("system", "load_profiles_dir", true,
                      "Loaded " + std::to_string(res.value()) + " profiles from " + dir_path);
    } else {
        audit_.record("system", "load_profiles_dir", false, error_to_text(res.error()));
    }
    return res;
}

std::size_t StudioController::profiles_count() const {
    return session_.registry().list_profiles().size();
}

StudioController::EventSubId StudioController::subscribe_events(EventCallback cb) {
    if (!cb) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(events_mutex_);
    const EventSubId id = next_event_sub_id_++;
    event_listeners_.push_back(EventListener{id, std::move(cb)});
    return id;
}

void StudioController::unsubscribe_events(EventSubId id) noexcept {
    if (id == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(events_mutex_);
    event_listeners_.erase(
        std::remove_if(event_listeners_.begin(), event_listeners_.end(),
                       [id](const EventListener& item) noexcept { return item.id == id; }),
        event_listeners_.end());
}

void StudioController::publish_event(StudioEvent evt) {
    std::vector<EventCallback> snapshot;
    {
        std::lock_guard<std::mutex> lock(events_mutex_);
        snapshot.reserve(event_listeners_.size());
        for (const auto& l : event_listeners_) {
            snapshot.push_back(l.callback);
        }
    }
    for (const auto& cb : snapshot) {
        try {
            cb(evt);
        } catch (...) {
        }
    }
}

void StudioController::emit_state_event(const std::string& reason) {
    nlohmann::json payload = build_state_json();
    payload["event_reason"] = reason;
    publish_event(StudioEvent{"state", std::move(payload), current_timestamp_ms()});
}

nlohmann::json StudioController::fault_state_json_unlocked() const {
    if (!virtual_bench_ || !sandbox_running_) {
        return nlohmann::json{
            {"available", false},
            {"inject_drain_overcurrent", false},
            {"inject_overrange_sentinel", false},
            {"inject_pin_disconnect", false},
            {"inject_vna_systematic_errors", false}
        };
    }
    std::lock_guard<std::mutex> lock(virtual_bench_->state().mutex);
    const auto& f = virtual_bench_->state().faults;
    return nlohmann::json{
        {"available", true},
        {"inject_drain_overcurrent", f.inject_drain_overcurrent},
        {"inject_overrange_sentinel", f.inject_overrange_sentinel},
        {"inject_pin_disconnect", f.inject_pin_disconnect},
        {"inject_vna_systematic_errors", f.inject_vna_systematic_errors}
    };
}

nlohmann::json StudioController::build_health_json() const {
    return nlohmann::json{
        {"ok", true},
        {"status", "healthy"},
        {"version", "2.0.0"},
        {"auth_enabled", policy_.auth_enabled},
        {"sandbox_running", is_sandbox_running()},
        {"mcp_armed_for_rf", policy_.mcp_armed_for_rf.load(std::memory_order_acquire)},
        {"sweep_running", sweep_active_.load(std::memory_order_acquire) || session_.is_sweep_running()},
        {"aborted", session_.is_aborted()},
        {"profiles_loaded", profiles_count()}
    };
}

nlohmann::json StudioController::build_security_status_json() const {
    return nlohmann::json{
        {"auth_enabled", policy_.auth_enabled},
        {"allow_remote_plugins", policy_.allow_remote_plugins},
        {"mcp_armed_for_rf", policy_.mcp_armed_for_rf.load(std::memory_order_acquire)},
        {"max_body_bytes", policy_.max_body_bytes},
        {"hard_ceilings", policy_.hard_ceilings},
        {"raw_scpi_mcp_tool_exposed", false}
    };
}

nlohmann::json StudioController::build_state_json() const {
    const auto assignments = session_.get_assignments();
    const auto scalar_cal = session_.get_scalar_cal();
    const auto vna_cal = session_.get_vna_solt_cal();
    const auto scan_opt = session_.latest_scan();
    const auto progress_opt = session_.event_bus().latest_progress();
    const auto telemetry_opt = session_.event_bus().latest_telemetry();

    nlohmann::json endpoints_json = nlohmann::json::object();
    nlohmann::json faults_json;
    bool sb_running = false;
    {
        std::lock_guard<std::mutex> lock(bench_mutex_);
        sb_running = sandbox_running_;
        if (sb_running) {
            endpoints_json = {
                {"Source", sandbox_endpoints_.source_addr},
                {"Pin", sandbox_endpoints_.pin_addr},
                {"Pout", sandbox_endpoints_.pout_addr},
                {"Bias", sandbox_endpoints_.bias_addr},
                {"Chronograph", sandbox_endpoints_.timing_addr},
                {"VNA", sandbox_endpoints_.vna_addr},
                {"SpectrumAnalyzer", sandbox_endpoints_.spectrum_addr},
                {"SwitchMatrix", sandbox_endpoints_.switch_addr},
                {"NoiseSource", sandbox_endpoints_.noise_source_addr},
                {"Oscilloscope", sandbox_endpoints_.scope_addr},
                {"AWG", sandbox_endpoints_.awg_addr},
                {"LoadPullTuner", sandbox_endpoints_.tuner_addr},
                {"WaferProber", sandbox_endpoints_.prober_addr},
                {"AuxSource", sandbox_endpoints_.aux_source_addr}
            };
        }
        faults_json = fault_state_json_unlocked();
    }

    std::size_t run_count = 0;
    int64_t latest_run_id = 0;
    {
        std::lock_guard<std::mutex> lock(runs_mutex_);
        run_count = runs_.size();
        if (!runs_.empty()) {
            latest_run_id = runs_.back().run_id;
        }
    }

    std::string active_plan;
    std::string active_serial;
    std::string last_err;
    {
        std::lock_guard<std::mutex> lock(sweep_mutex_);
        active_plan = active_plan_name_;
        active_serial = active_dut_serial_;
        last_err = last_sweep_error_;
    }

    nlohmann::json bias_readings = nlohmann::json::array();
    if (session_.get_assignment(Role::BiasSupply).has_value() && !sweep_active_.load(std::memory_order_acquire)) {
        auto live_res = session_.read_live_bias();
        if (live_res) {
            bias_readings = live_res.value();
        }
    }

    nlohmann::json progress_json = nullptr;
    if (progress_opt.has_value()) {
        progress_json = {
            {"step_name", progress_opt->step_name},
            {"current", progress_opt->current},
            {"total", progress_opt->total},
            {"percent", progress_opt->percent},
            {"detail", progress_opt->detail}
        };
    }

    nlohmann::json telemetry_json = nullptr;
    if (telemetry_opt.has_value()) {
        telemetry_json = {
            {"freq_hz", telemetry_opt->freq_hz},
            {"pin_dbm", telemetry_opt->pin_dbm},
            {"pout_dbm", telemetry_opt->pout_dbm},
            {"gain_db", telemetry_opt->gain_db},
            {"pae_pct", telemetry_opt->pae_pct},
            {"vds_v", telemetry_opt->vds_v},
            {"ids_a", telemetry_opt->ids_a},
            {"vgs_v", telemetry_opt->vgs_v},
            {"igs_a", telemetry_opt->igs_a}
        };
    }

    return nlohmann::json{
        {"timestamp_ms", current_timestamp_ms()},
        {"sandbox_running", sb_running},
        {"sandbox_endpoints", std::move(endpoints_json)},
        {"roles_total", all_roles().size()},
        {"roles_connected", assignments.size()},
        {"assignments", assignments},
        {"profiles_loaded", profiles_count()},
        {"scalar_cal", scalar_cal_to_json(scalar_cal)},
        {"vna_cal", {
            {"calibrated", vna_cal.has_value() && !vna_cal->empty()},
            {"points", vna_cal.has_value() ? vna_cal->size() : 0U},
            {"min_hz", (vna_cal.has_value() && !vna_cal->empty()) ? vna_cal->front().freq_hz : 0.0},
            {"max_hz", (vna_cal.has_value() && !vna_cal->empty()) ? vna_cal->back().freq_hz : 0.0}
        }},
        {"safety_limits", session_.safety_limits()},
        {"hard_ceilings", policy_.hard_ceilings},
        {"faults", std::move(faults_json)},
        {"aborted", session_.is_aborted()},
        {"abort_reason", session_.abort_token().reason()},
        {"sweep_running", sweep_active_.load(std::memory_order_acquire) || session_.is_sweep_running()},
        {"active_plan_name", active_plan},
        {"active_dut_serial", active_serial},
        {"last_sweep_error", last_err},
        {"latest_progress", std::move(progress_json)},
        {"latest_telemetry", std::move(telemetry_json)},
        {"latest_scan", scan_opt.has_value() ? nlohmann::json(*scan_opt) : nlohmann::json(nullptr)},
        {"live_bias", std::move(bias_readings)},
        {"run_count", run_count},
        {"latest_run_id", latest_run_id},
        {"security", build_security_status_json()}
    };
}

nlohmann::json StudioController::list_profiles_json(const std::string& query,
                                                    const std::string& role_filter) const {
    const auto all_profiles = session_.registry().list_profiles();
    std::optional<Role> filter_role;
    if (!role_filter.empty() && !contains_ci(role_filter, "all")) {
        filter_role = role_from_string(role_filter);
    }

    nlohmann::json items = nlohmann::json::array();
    for (const auto& p : all_profiles) {
        if (filter_role.has_value()) {
            const auto& roles = p.capabilities.supported_roles;
            if (std::find(roles.begin(), roles.end(), *filter_role) == roles.end()) {
                continue;
            }
        }
        if (!query.empty()) {
            const bool matched = contains_ci(p.profile_id, query) ||
                                 contains_ci(p.manufacturer, query) ||
                                 contains_ci(p.model, query) ||
                                 contains_ci(p.idn_match, query);
            if (!matched) {
                continue;
            }
        }
        items.push_back(driver_profile_to_json(p));
    }

    return nlohmann::json{
        {"total", all_profiles.size()},
        {"count", items.size()},
        {"profiles", std::move(items)}
    };
}

std::vector<BiasChannelConfig> StudioController::default_gan_pa_bias_channels() {
    BiasChannelConfig gate{};
    gate.channel = 1;
    gate.label = "Gate (Vgs)";
    gate.is_gate = true;
    gate.pinch_off_v = -4.0;
    gate.target_voltage_v = -2.2;
    gate.current_limit_a = 0.05;
    gate.ramp_step_v = 0.9;
    gate.ramp_delay_s = 0.001;

    BiasChannelConfig drain{};
    drain.channel = 2;
    drain.label = "Drain (Vds)";
    drain.is_gate = false;
    drain.pinch_off_v = 0.0;
    drain.target_voltage_v = 28.0;
    drain.current_limit_a = 1.5;
    drain.ramp_step_v = 5.0;
    drain.ramp_delay_s = 0.001;

    return {gate, drain};
}

std::vector<PresetPlanInfo> StudioController::get_preset_plans() const {
    const auto session_lim = policy_.clamp_safety_limits(session_.safety_limits());
    const auto safe_limits = intersect_safety_limits(
        policy_.clamp_safety_limits(engine::SafetyLimits{20.0, 2.0, 0.05, 32.0, true, 25U}),
        session_lim);
    const auto bias_chs = default_gan_pa_bias_channels();

    // 1. Full GaN PA Pro Suite (All Measurements)
    engine::SweepPlan full_plan{};
    full_plan.name = "Full GaN PA Pro Suite (All Measurements)";
    full_plan.dut_serial = "GAN-W04-D12-08";
    full_plan.safety = safe_limits;
    full_plan.spec_limits = {
        SpecLimit{"small_signal_gain_db", "dB", 16.0, 20.5},
        SpecLimit{"p1db_out_dbm", "dBm", 27.0, 34.0},
        SpecLimit{"max_pae_pct", "%", 20.0, 80.0},
        SpecLimit{"avg_nf_db", "dB", 0.5, 6.0},
        SpecLimit{"avg_oip3_dbm", "dBm", 30.0, 55.0},
        SpecLimit{"rms_jitter_fs", "fs", 1.0, 1000.0},
        SpecLimit{"evm_dpd_pct", "%", 0.05, 3.5},
        SpecLimit{"yield_pct", "%", 70.0, 100.0}
    };

    engine::SweepStep bias_step{};
    bias_step.kind = engine::StepKind::SetBias;
    bias_step.name = "Safe GaN Bias Power-Up";
    bias_step.bias_channels = bias_chs;

    engine::SweepStep cw_step{};
    cw_step.kind = engine::StepKind::CwPowerSweep;
    cw_step.name = "CW Power Sweep 2.4 GHz";
    cw_step.start_freq_hz = 2.4e9;
    cw_step.stop_freq_hz = 2.4e9;
    cw_step.freq_points = 1;
    cw_step.start_pin_dbm = -15.0;
    cw_step.stop_pin_dbm = 16.0;
    cw_step.power_points = 11;
    cw_step.enable_power_leveling = true;
    cw_step.level_tol_db = 0.05;

    engine::SweepStep pulsed_step{};
    pulsed_step.kind = engine::StepKind::PulsedPowerSweep;
    pulsed_step.name = "Pulsed PA Sweep (15% Duty)";
    pulsed_step.start_freq_hz = 2.4e9;
    pulsed_step.stop_freq_hz = 2.4e9;
    pulsed_step.freq_points = 1;
    pulsed_step.start_pin_dbm = -10.0;
    pulsed_step.stop_pin_dbm = 16.0;
    pulsed_step.power_points = 8;
    pulsed_step.enable_power_leveling = true;
    pulsed_step.level_tol_db = 0.05;
    pulsed_step.pulse_plan = default_pulse_plan();

    engine::SweepStep sw_dut{};
    sw_dut.kind = engine::StepKind::SwitchRoute;
    sw_dut.name = "Route Switch Matrix to DUT";
    sw_dut.switch_route = SwitchRoute{1, 1, "DUT"};

    engine::SweepStep vna_step{};
    vna_step.kind = engine::StepKind::VnaSweep;
    vna_step.name = "2-Port SOLT S-Parameters";
    vna_step.start_freq_hz = 1.0e9;
    vna_step.stop_freq_hz = 4.0e9;
    vna_step.trace_points = 21;
    vna_step.if_bw_hz = 10.0e3;
    vna_step.vna_power_dbm = -10.0;

    engine::SweepStep vna4p_step{};
    vna4p_step.kind = engine::StepKind::Vna4PortTdrSweep;
    vna4p_step.name = "4-Port Mixed-Mode & TDR";
    vna4p_step.start_freq_hz = 1.0e9;
    vna4p_step.stop_freq_hz = 6.0e9;
    vna4p_step.trace_points = 21;
    vna4p_step.if_bw_hz = 10.0e3;
    vna4p_step.vna_power_dbm = -10.0;
    vna4p_step.velocity_factor = 0.695;

    engine::SweepStep spec_step{};
    spec_step.kind = engine::StepKind::SpectrumCapture;
    spec_step.name = "Spectrum Harmonics & ACPR";
    spec_step.start_freq_hz = 1.0e9;
    spec_step.stop_freq_hz = 10.0e9;
    spec_step.rbw_hz = 100.0e3;
    spec_step.trace_points = 401;
    spec_step.fundamental_hz = 2.4e9;
    spec_step.main_bw_hz = 20.0e6;
    spec_step.adj_offset_hz = 25.0e6;
    spec_step.adj_bw_hz = 20.0e6;

    engine::SweepStep nf_step{};
    nf_step.kind = engine::StepKind::NoiseFigureSweep;
    nf_step.name = "Noise Figure Y-Factor";
    nf_step.start_freq_hz = 1.0e9;
    nf_step.stop_freq_hz = 4.0e9;
    nf_step.freq_points = 7;

    engine::SweepStep imd3_step{};
    imd3_step.kind = engine::StepKind::TwoToneImd3Sweep;
    imd3_step.name = "Two-Tone IMD3 / OIP3";
    imd3_step.start_freq_hz = 2.4e9;
    imd3_step.stop_freq_hz = 2.4e9;
    imd3_step.freq_points = 1;
    imd3_step.start_pin_dbm = -5.0;
    imd3_step.stop_pin_dbm = 5.0;
    imd3_step.power_points = 3;
    imd3_step.tone_spacing_hz = 1.0e6;

    engine::SweepStep pn_step{};
    pn_step.kind = engine::StepKind::PhaseNoiseSweep;
    pn_step.name = "Phase Noise & RMS Jitter";
    pn_step.fundamental_hz = 2.4e9;
    pn_step.pn_start_offset_hz = 1.0e3;
    pn_step.pn_stop_offset_hz = 10.0e6;

    engine::SweepStep iq_step{};
    iq_step.kind = engine::StepKind::IqEvmDpdCapture;
    iq_step.name = "64-QAM IQ EVM & Memory-Poly DPD";
    iq_step.fundamental_hz = 2.4e9;
    iq_step.qam_order = 64;
    iq_step.iq_sample_rate_hz = 100.0e6;
    iq_step.iq_num_symbols = 256;
    iq_step.enable_dpd = true;

    engine::SweepStep lp_step{};
    lp_step.kind = engine::StepKind::LoadPullSweep;
    lp_step.name = "Load-Pull Smith Contours";
    lp_step.fundamental_hz = 2.4e9;
    lp_step.start_pin_dbm = 12.0;
    lp_step.load_pull_max_gamma = 0.72;
    lp_step.load_pull_rings = 3;
    lp_step.load_pull_angles = 12;

    engine::SweepStep wafer_step{};
    wafer_step.kind = engine::StepKind::WaferMapSweep;
    wafer_step.name = "Wafer Die Map Screening";
    wafer_step.wafer_id = "GAN-W04";
    wafer_step.wafer_radius_dies = 3;

    full_plan.steps = {
        bias_step, cw_step, pulsed_step, sw_dut, vna_step, vna4p_step,
        spec_step, nf_step, imd3_step, pn_step, iq_step, lp_step, wafer_step
    };

    // 2. Fast PA Characterization (Power + VNA + Spectrum)
    engine::SweepPlan fast_plan{};
    fast_plan.name = "Fast PA Characterization (Power + VNA + Spectrum)";
    fast_plan.dut_serial = "GAN-W04-D12-FAST";
    fast_plan.safety = safe_limits;
    fast_plan.spec_limits = {
        SpecLimit{"small_signal_gain_db", "dB", 16.0, 20.5},
        SpecLimit{"p1db_out_dbm", "dBm", 27.0, 34.0},
        SpecLimit{"max_pae_pct", "%", 20.0, 80.0}
    };
    fast_plan.steps = {bias_step, cw_step, sw_dut, vna_step, spec_step};

    // 3. Wafer Production Screening
    engine::SweepPlan wafer_plan{};
    wafer_plan.name = "Wafer Production Screening";
    wafer_plan.dut_serial = "GAN-W04-PROD";
    wafer_plan.safety = safe_limits;
    wafer_plan.spec_limits = {
        SpecLimit{"yield_pct", "%", 70.0, 100.0},
        SpecLimit{"max_pae_pct", "%", 20.0, 85.0}
    };
    engine::SweepStep wafer_prod = wafer_step;
    wafer_prod.wafer_radius_dies = 4;
    engine::SweepStep lp_prod = lp_step;
    lp_prod.load_pull_rings = 3;
    lp_prod.load_pull_angles = 10;
    wafer_plan.steps = {bias_step, wafer_prod, lp_prod};

    policy_.clamp_sweep_plan(full_plan);
    policy_.clamp_sweep_plan(fast_plan);
    policy_.clamp_sweep_plan(wafer_plan);

    return {
        PresetPlanInfo{
            "full_gan_pa_pro",
            full_plan.name,
            "Complete 14-instrument characterization covering CW/Pulsed PA, 2P/4P VNA & TDR, "
            "Spectrum/ACPR, Noise Figure, IMD3/OIP3, Phase Noise, 64-QAM DPD, Load-Pull, and Wafer Map.",
            std::move(full_plan)
        },
        PresetPlanInfo{
            "fast_pa_core",
            fast_plan.name,
            "Sub-second core bench suite: safe bias power-up, CW Pin/Pout leveling, SOLT S-parameters, "
            "and spectrum harmonics/ACPR.",
            std::move(fast_plan)
        },
        PresetPlanInfo{
            "wafer_screening",
            wafer_plan.name,
            "Automated wafer prober die map yield screening coupled with load-pull optimum gamma contours.",
            std::move(wafer_plan)
        }
    };
}

nlohmann::json StudioController::get_presets_json() const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& preset : get_preset_plans()) {
        arr.push_back({
            {"id", preset.id},
            {"name", preset.name},
            {"description", preset.description},
            {"step_count", preset.plan.steps.size()},
            {"plan", engine::sweep_plan_to_json(preset.plan)}
        });
    }
    return nlohmann::json{{"presets", std::move(arr)}};
}

Result<nlohmann::json> StudioController::start_full_sandbox(bool run_initial_sweep,
                                                            const std::string& actor) {
    if (sweep_active_.load(std::memory_order_acquire) || session_.is_sweep_running()) {
        audit_.record(actor, "start_full_sandbox", false,
                      "Refused: sweep currently running");
        return Error::make(ErrorCode::InternalError,
                           "Cannot start or restart sandbox while a sweep is currently running.");
    }
    if (session_.is_aborted() && actor == "mcp") {
        audit_.record(actor, "start_full_sandbox", false,
                      "Denied: abort latch active; operator HTTP /api/abort/reset required");
        return Error::make(ErrorCode::Aborted,
                           "Abort latch is active; operator HTTP POST /api/abort/reset is required "
                           "before MCP can start the sandbox.");
    }

    bool already_running = false;
    sim::VirtualBenchEndpoints ep{};
    {
        std::lock_guard<std::mutex> lock(bench_mutex_);
        if (sandbox_running_ && virtual_bench_ && virtual_bench_->is_running()) {
            already_running = true;
            ep = sandbox_endpoints_;
        } else {
            sim::VirtualBenchConfig cfg{};
            cfg.base_port = 0; // Ephemeral WinSock2 loopback ports
            cfg.bind_host = "127.0.0.1";
            cfg.physics.noise_sigma_db = 0.05;

            virtual_bench_ = std::make_unique<sim::VirtualBenchServer>(cfg);
            auto start_res = virtual_bench_->start();
            if (!start_res) {
                virtual_bench_.reset();
                audit_.record(actor, "start_full_sandbox", false, error_to_text(start_res.error()));
                return start_res.error();
            }
            sandbox_endpoints_ = start_res.value();
            sandbox_running_ = true;
            ep = sandbox_endpoints_;
        }
    }

    if (actor != "mcp") {
        session_.reset_abort();
    }

    const std::array<std::pair<Role, std::string>, 14> role_addrs = {{
        {Role::Source,           ep.source_addr},
        {Role::PinSensor,        ep.pin_addr},
        {Role::PoutSensor,       ep.pout_addr},
        {Role::BiasSupply,       ep.bias_addr},
        {Role::PulseTiming,      ep.timing_addr},
        {Role::Vna,              ep.vna_addr},
        {Role::SpectrumAnalyzer, ep.spectrum_addr},
        {Role::SwitchMatrix,     ep.switch_addr},
        {Role::NoiseSource,      ep.noise_source_addr},
        {Role::Oscilloscope,     ep.scope_addr},
        {Role::Awg,              ep.awg_addr},
        {Role::LoadPullTuner,    ep.tuner_addr},
        {Role::WaferProber,      ep.prober_addr},
        {Role::AuxSource,        ep.aux_source_addr}
    }};

    nlohmann::json assigned = nlohmann::json::array();
    nlohmann::json warnings = nlohmann::json::array();

    for (const auto& [role, addr] : role_addrs) {
        if (addr.empty()) {
            warnings.push_back(std::string(role_to_string(role)) +
                               ": sandbox server did not expose an endpoint.");
            continue;
        }
        auto res = session_.assign_role(role, addr, "", 1500U);
        if (!res && res.error().code == ErrorCode::NotFound) {
            const std::string fallback_id = safe_default_profile_for_role(role);
            if (!fallback_id.empty()) {
                res = session_.assign_role(role, addr, fallback_id, 1500U);
            }
        }
        if (res) {
            assigned.push_back(res.value());
        } else {
            warnings.push_back(std::string(role_to_string(role)) + " @ " + addr +
                               ": " + res.error().message);
        }
    }

    auto scalar_res = apply_sandbox_scalar_cal(actor);
    if (!scalar_res) {
        warnings.push_back("Scalar cal: " + scalar_res.error().message);
    }

    auto solt_res = run_vna_solt_auto(1.0e9, 6.0e9, 21, 10.0e3, -10.0, actor);
    if (!solt_res) {
        warnings.push_back("VNA SOLT auto-cal: " + solt_res.error().message);
    }

    nlohmann::json scan_json = run_scan(default_scan_reqs_, actor);

    nlohmann::json initial_run = nullptr;
    if (run_initial_sweep) {
        const auto presets = get_preset_plans();
        if (!presets.empty()) {
            auto sw_res = run_sweep_plan(presets.front().plan, true, actor);
            if (sw_res) {
                initial_run = sw_res.value();
            } else {
                warnings.push_back("Initial sweep: " + sw_res.error().message);
            }
        }
    }

    audit_.record(actor, "start_full_sandbox", true,
                  "Assigned " + std::to_string(assigned.size()) + "/14 roles, warnings=" +
                      std::to_string(warnings.size()));
    emit_state_event("sandbox_started");

    return nlohmann::json{
        {"ok", true},
        {"already_running", already_running},
        {"assigned_count", assigned.size()},
        {"assigned_roles", std::move(assigned)},
        {"warnings", std::move(warnings)},
        {"scan", std::move(scan_json)},
        {"initial_run", std::move(initial_run)}
    };
}

void StudioController::stop_sandbox(const std::string& actor) {
    session_.emergency_abort("Sandbox stopping");
    {
        std::lock_guard<std::mutex> lock(sweep_mutex_);
        if (sweep_thread_.joinable()) {
            sweep_thread_.join();
        }
    }
    for (Role r : all_roles()) {
        session_.clear_role(r);
    }
    session_.clear_vna_solt_cal();

    bool was_running = false;
    {
        std::lock_guard<std::mutex> lock(bench_mutex_);
        if (virtual_bench_) {
            was_running = sandbox_running_;
            virtual_bench_->stop();
            virtual_bench_.reset();
        }
        sandbox_running_ = false;
        sandbox_endpoints_ = sim::VirtualBenchEndpoints{};
    }
    session_.reset_abort();

    if (was_running) {
        audit_.record(actor, "stop_sandbox", true, "Stopped virtual bench and cleared roles");
        emit_state_event("sandbox_stopped");
    }
}

bool StudioController::is_sandbox_running() const noexcept {
    std::lock_guard<std::mutex> lock(bench_mutex_);
    return sandbox_running_ && virtual_bench_ && virtual_bench_->is_running();
}

nlohmann::json StudioController::discover_bench(const std::vector<std::string>& extra_endpoints,
                                                uint32_t timeout_ms,
                                                const std::string& actor) {
    const uint32_t clamped_timeout = std::clamp<uint32_t>(timeout_ms, 50U, 5000U);
    const bool unarmed_mcp = (actor == "mcp") &&
                             !policy_.mcp_armed_for_rf.load(std::memory_order_acquire);

    std::vector<std::string> endpoints;
    endpoints.reserve(64U);
    if (!unarmed_mcp) {
        for (const auto& ep : extra_endpoints) {
            if (endpoints.size() >= 64U) {
                break;
            }
            const std::string cleaned = trim_copy(ep);
            if (cleaned.empty() || has_unsafe_control_or_delim(cleaned)) {
                audit_.record(actor, "discover_bench", false,
                              "Rejected unsafe endpoint string in discovery request");
                continue;
            }
            if (std::find(endpoints.begin(), endpoints.end(), cleaned) == endpoints.end()) {
                endpoints.push_back(cleaned);
            }
        }
    }

    std::vector<std::string> sandbox_only;
    {
        std::lock_guard<std::mutex> lock(bench_mutex_);
        if (sandbox_running_) {
            const std::array<const std::string*, 14> sb = {
                &sandbox_endpoints_.source_addr,
                &sandbox_endpoints_.pin_addr,
                &sandbox_endpoints_.pout_addr,
                &sandbox_endpoints_.bias_addr,
                &sandbox_endpoints_.timing_addr,
                &sandbox_endpoints_.vna_addr,
                &sandbox_endpoints_.spectrum_addr,
                &sandbox_endpoints_.switch_addr,
                &sandbox_endpoints_.noise_source_addr,
                &sandbox_endpoints_.scope_addr,
                &sandbox_endpoints_.awg_addr,
                &sandbox_endpoints_.tuner_addr,
                &sandbox_endpoints_.prober_addr,
                &sandbox_endpoints_.aux_source_addr
            };
            for (const std::string* s : sb) {
                if (!s->empty() && !has_unsafe_control_or_delim(*s)) {
                    sandbox_only.push_back(*s);
                    if (endpoints.size() < 64U &&
                        std::find(endpoints.begin(), endpoints.end(), *s) == endpoints.end()) {
                        endpoints.push_back(*s);
                    }
                }
            }
        }
    }

    nlohmann::json resources = nlohmann::json::array();
    if (unarmed_mcp) {
        // Restrict unarmed MCP discovery strictly to active local sandbox endpoints
        // (prevents external SSRF / PXI probing while MCP is disarmed).
        for (const auto& addr : sandbox_only) {
            transport::ResourceInfo info{};
            info.address = addr;
            info.kind = transport::TransportKind::TcpSocket;
            auto tr_res = transport::TransportFactory::open(addr, std::min<uint32_t>(clamped_timeout, 500U));
            if (tr_res) {
                auto& tr = tr_res.value();
                if (tr->connect()) {
                    auto idn_res = tr->query("*IDN?");
                    tr->disconnect();
                    if (idn_res) {
                        info.reachable = true;
                        info.idn = trim_copy(idn_res.value());
                    }
                }
            }
            resources.push_back(resource_info_to_json(info));
        }
        audit_.record(actor, "discover_bench", true,
                      "Restricted (unarmed MCP) sandbox discovery: " +
                          std::to_string(resources.size()) + " endpoint(s)");
        return nlohmann::json{
            {"count", resources.size()},
            {"restricted_to_sandbox", true},
            {"visa_available", transport::TransportFactory::is_visa_available()},
            {"visa_dll", transport::TransportFactory::loaded_visa_dll_name()},
            {"resources", std::move(resources)}
        };
    }

    const auto found = session_.discover_resources(endpoints, clamped_timeout);
    for (const auto& r : found) {
        resources.push_back(resource_info_to_json(r));
    }

    audit_.record(actor, "discover_bench", true,
                  "Discovered " + std::to_string(found.size()) + " resource(s)");
    return nlohmann::json{
        {"count", resources.size()},
        {"visa_available", transport::TransportFactory::is_visa_available()},
        {"visa_dll", transport::TransportFactory::loaded_visa_dll_name()},
        {"resources", std::move(resources)}
    };
}

std::vector<std::string> StudioController::build_smart_connect_candidates(
    const std::string& address) const {
    const std::string trimmed = trim_copy(address);
    if (trimmed.empty()) {
        return {};
    }

    if (starts_with_ci(trimmed, "TCPIP") || starts_with_ci(trimmed, "GPIB") ||
        starts_with_ci(trimmed, "USB") || starts_with_ci(trimmed, "ASRL") ||
        starts_with_ci(trimmed, "PXI") || starts_with_ci(trimmed, "tcp://")) {
        return {trimmed};
    }

    // Check host:port syntax (single colon with valid numeric port)
    const std::size_t colon = trimmed.find(':');
    if (colon != std::string::npos && trimmed.find(':', colon + 1U) == std::string::npos) {
        const std::string host = trimmed.substr(0, colon);
        const std::string port = trimmed.substr(colon + 1U);
        if (!host.empty() && is_numeric_port(port)) {
            return {"TCPIP0::" + host + "::" + port + "::SOCKET"};
        }
    }

    // Bare IP or hostname: probe HiSLIP -> Raw Socket 5025 -> VXI-11 VISA INSTR
    return {
        "TCPIP0::" + trimmed + "::hislip0::INSTR",
        "TCPIP0::" + trimmed + "::5025::SOCKET",
        "TCPIP0::" + trimmed + "::INSTR"
    };
}

Result<nlohmann::json> StudioController::smart_connect(const std::string& address,
                                                       const std::string& requested_role,
                                                       const std::string& requested_profile,
                                                       uint32_t timeout_ms,
                                                       const std::string& actor) {
    const std::string cleaned = trim_copy(address);
    if (cleaned.empty() || has_unsafe_control_or_delim(cleaned)) {
        audit_.record(actor, "smart_connect", false, "Invalid/unsafe address rejected");
        return Error::make(ErrorCode::InvalidArgument,
                           "Instrument address must be non-empty and free of control characters or semicolons.");
    }

    const uint32_t full_timeout = std::clamp<uint32_t>(timeout_ms, 200U, 15000U);
    const uint32_t probe_timeout = std::min<uint32_t>(full_timeout, 800U);
    const auto candidates = build_smart_connect_candidates(cleaned);
    if (candidates.empty()) {
        audit_.record(actor, "smart_connect", false, "No transport candidates resolved for " + cleaned);
        return Error::make(ErrorCode::InvalidArgument, "Could not resolve any transport endpoint.");
    }

    std::string chosen_addr;
    std::string idn;
    std::string last_err;
    nlohmann::json tried = nlohmann::json::array();

    for (const auto& cand : candidates) {
        tried.push_back(cand);
        auto tr_res = transport::TransportFactory::open(cand, probe_timeout);
        if (!tr_res) {
            last_err = tr_res.error().message;
            continue;
        }
        auto& tr = tr_res.value();
        auto conn_res = tr->connect();
        if (!conn_res) {
            last_err = conn_res.error().message;
            continue;
        }
        auto idn_res = tr->query("*IDN?");
        tr->disconnect();
        if (!idn_res || trim_copy(idn_res.value()).empty()) {
            last_err = idn_res ? "Empty *IDN? response" : idn_res.error().message;
            continue;
        }
        chosen_addr = cand;
        idn = trim_copy(idn_res.value());
        break;
    }

    if (chosen_addr.empty()) {
        audit_.record(actor, "smart_connect", false,
                      "Failed to reach " + cleaned + ": " + last_err);
        return Error::make(ErrorCode::NotConnected,
                           "Unable to connect to '" + cleaned + "'. Last error: " + last_err);
    }

    std::optional<drivers::DriverProfile> profile;
    std::string match_source = "idn_auto";
    if (!requested_profile.empty()) {
        profile = session_.registry().find_profile(requested_profile);
        if (!profile.has_value()) {
            audit_.record(actor, "smart_connect", false,
                          "Requested profile not found: " + requested_profile);
            return Error::make(ErrorCode::NotFound,
                               "Driver profile not found: '" + requested_profile + "'.");
        }
        match_source = "explicit";
    } else {
        profile = session_.registry().match_idn(idn);
        if (!profile.has_value()) {
            audit_.record(actor, "smart_connect", false,
                          "No profile matched *IDN?: " + idn);
            return Error::make(ErrorCode::NotFound,
                               "No loaded driver profile matches *IDN?: '" + idn + "'.");
        }
    }

    Role role = Role::Source;
    const std::string role_trimmed = trim_copy(requested_role);
    if (role_trimmed.empty() || contains_ci(role_trimmed, "auto")) {
        if (!profile->capabilities.supported_roles.empty()) {
            role = profile->capabilities.supported_roles.front();
        }
    } else {
        const auto parsed = role_from_string(role_trimmed);
        if (!parsed.has_value()) {
            audit_.record(actor, "smart_connect", false, "Unknown role: " + role_trimmed);
            return Error::make(ErrorCode::InvalidArgument,
                               "Unknown instrument role: '" + role_trimmed + "'.");
        }
        role = *parsed;
        const auto& sup = profile->capabilities.supported_roles;
        if (std::find(sup.begin(), sup.end(), role) == sup.end()) {
            audit_.record(actor, "smart_connect", false,
                          "Profile '" + profile->profile_id + "' does not support role '" +
                              std::string(role_to_string(role)) + "'");
            return Error::make(ErrorCode::CapabilityBlocked,
                               "Driver profile '" + profile->profile_id +
                                   "' does not support role '" +
                                   std::string(role_to_string(role)) + "'.");
        }
    }

    auto assign_res = session_.assign_role(role, chosen_addr, profile->profile_id, full_timeout);
    if (!assign_res) {
        audit_.record(actor, "smart_connect", false, error_to_text(assign_res.error()));
        return assign_res.error();
    }

    audit_.record(actor, "smart_connect", true,
                  std::string(role_to_string(role)) + " <- " + profile->profile_id +
                      " @ " + chosen_addr);
    emit_state_event("role_assigned");

    return nlohmann::json{
        {"ok", true},
        {"role", std::string(role_to_string(role))},
        {"profile_id", profile->profile_id},
        {"resolved_address", chosen_addr},
        {"idn", idn},
        {"match_source", match_source},
        {"candidates_tried", std::move(tried)},
        {"assigned", assign_res.value()}
    };
}

Result<nlohmann::json> StudioController::assign_role_explicit(const std::string& role_str,
                                                              const std::string& address,
                                                              const std::string& profile_id,
                                                              uint32_t timeout_ms,
                                                              const std::string& actor) {
    const auto role_opt = role_from_string(trim_copy(role_str));
    if (!role_opt.has_value()) {
        audit_.record(actor, "assign_role", false, "Invalid role: " + role_str);
        return Error::make(ErrorCode::InvalidArgument, "Invalid role name: '" + role_str + "'.");
    }
    if (address.empty() || has_unsafe_control_or_delim(address)) {
        audit_.record(actor, "assign_role", false, "Invalid/unsafe address");
        return Error::make(ErrorCode::InvalidArgument, "Invalid instrument address.");
    }

    const std::string clean_profile = trim_copy(profile_id);
    if (!clean_profile.empty()) {
        const auto prof_opt = session_.registry().find_profile(clean_profile);
        if (!prof_opt.has_value()) {
            audit_.record(actor, "assign_role", false,
                          "Profile not found: " + clean_profile);
            return Error::make(ErrorCode::NotFound,
                               "Driver profile not found: '" + clean_profile + "'.");
        }
        const auto& sup = prof_opt->capabilities.supported_roles;
        if (std::find(sup.begin(), sup.end(), *role_opt) == sup.end()) {
            audit_.record(actor, "assign_role", false,
                          "Profile '" + clean_profile + "' does not support role '" +
                              std::string(role_to_string(*role_opt)) + "'");
            return Error::make(ErrorCode::CapabilityBlocked,
                               "Driver profile '" + clean_profile +
                                   "' does not support role '" +
                                   std::string(role_to_string(*role_opt)) + "'.");
        }
    }

    auto res = session_.assign_role(*role_opt, trim_copy(address), clean_profile,
                                    std::clamp<uint32_t>(timeout_ms, 200U, 15000U));
    if (!res) {
        audit_.record(actor, "assign_role", false, error_to_text(res.error()));
        return res.error();
    }

    audit_.record(actor, "assign_role", true,
                  std::string(role_to_string(*role_opt)) + " <- " + res.value().profile_id +
                      " @ " + res.value().resource_address);
    emit_state_event("role_assigned");
    return nlohmann::json{{"ok", true}, {"assigned", res.value()}};
}

Result<void> StudioController::clear_role_by_name(const std::string& role_str,
                                                  const std::string& actor) {
    const auto role_opt = role_from_string(trim_copy(role_str));
    if (!role_opt.has_value()) {
        audit_.record(actor, "clear_role", false, "Invalid role: " + role_str);
        return Error::make(ErrorCode::InvalidArgument, "Invalid role name: '" + role_str + "'.");
    }
    session_.clear_role(*role_opt);
    audit_.record(actor, "clear_role", true, std::string(role_to_string(*role_opt)));
    emit_state_event("role_cleared");
    return Result<void>::success();
}

nlohmann::json StudioController::run_scan(const engine::ScanRequirements& reqs,
                                          const std::string& actor) {
    const bool unarmed_mcp = (actor == "mcp") &&
                             !policy_.mcp_armed_for_rf.load(std::memory_order_acquire);
    if (!unarmed_mcp) {
        std::lock_guard<std::mutex> lock(scan_mutex_);
        default_scan_reqs_ = reqs;
    }
    const auto report = session_.scan(reqs);
    audit_.record(actor, "scan_capabilities", true,
                  "Evaluated " + std::to_string(report.measurements.size()) + " workflow(s)");
    return nlohmann::json(report);
}

nlohmann::json StudioController::validate_chronograph(const PulseTimingPlan& plan,
                                                      double max_duty_cycle_pct,
                                                      const std::string& actor) const {
    const double clamped_duty = std::clamp(std::isfinite(max_duty_cycle_pct) ? max_duty_cycle_pct : 50.0,
                                           0.1, 100.0);
    const auto validation = session_.validate_chronograph(plan, clamped_duty);
    const auto timeline = engine::ChronographSolver::build_timeline(plan);

    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& seg : timeline) {
        tracks.push_back(track_segment_to_json(seg));
    }

    nlohmann::json out = validation;
    out["timeline"] = std::move(tracks);
    (void)actor;
    return out;
}

Result<void> StudioController::load_scalar_s2p_from_content(const std::string& target,
                                                            const std::string& touchstone_text,
                                                            const std::string& actor) {
    static constexpr std::size_t kMaxS2pBytes = 4U * 1024U * 1024U;
    const std::string tgt = to_lower_copy(trim_copy(target));
    if (tgt != "pin" && tgt != "pout") {
        audit_.record(actor, "load_s2p", false, "Invalid target: " + target);
        return Error::make(ErrorCode::InvalidArgument, "Target must be 'pin' or 'pout'.");
    }
    if (touchstone_text.size() > kMaxS2pBytes) {
        audit_.record(actor, "load_s2p", false, "Inline Touchstone payload exceeded 4 MiB");
        return Error::make(ErrorCode::InvalidArgument,
                           "Touchstone content exceeds maximum allowed size (4 MiB).");
    }

    auto ts_res = cal::parse_touchstone_string(touchstone_text, 2);
    if (!ts_res) {
        audit_.record(actor, "load_s2p", false, error_to_text(ts_res.error()));
        return ts_res.error();
    }
    auto tbl_res = cal::ScalarLossTable::from_touchstone_s21(ts_res.value());
    if (!tbl_res) {
        audit_.record(actor, "load_s2p", false, error_to_text(tbl_res.error()));
        return tbl_res.error();
    }

    auto cal = session_.get_scalar_cal();
    if (tgt == "pin") {
        cal.pin_path_loss = std::move(tbl_res.value());
    } else {
        cal.pout_path_loss = std::move(tbl_res.value());
    }
    cal.calibrated_timestamp_ms = current_timestamp_ms();
    session_.set_scalar_cal(std::move(cal));

    audit_.record(actor, "load_s2p", true, "Loaded inline Touchstone S21 for " + tgt);
    emit_state_event("cal_updated");
    return Result<void>::success();
}

Result<void> StudioController::load_scalar_s2p_from_path(const std::string& target,
                                                         const std::string& path,
                                                         const std::string& actor) {
    static constexpr uint64_t kMaxS2pBytes = 4U * 1024U * 1024U;
    const std::string tgt = to_lower_copy(trim_copy(target));
    if (tgt != "pin" && tgt != "pout") {
        audit_.record(actor, "load_s2p", false, "Invalid target: " + target);
        return Error::make(ErrorCode::InvalidArgument, "Target must be 'pin' or 'pout'.");
    }
    if (path.empty() || path.find('\0') != std::string::npos || has_control_chars(path) ||
        starts_with_ci(path, "\\\\") || starts_with_ci(path, "//") ||
        path.find("\\\\.\\") != std::string::npos || path.find("\\\\?\\") != std::string::npos ||
        path.find("//./") != std::string::npos || path.find("//?/") != std::string::npos ||
        has_dotdot_segment(path) || !ends_with_ci(path, ".s2p")) {
        audit_.record(actor, "load_s2p", false, "Rejected unsafe or non-.s2p calibration path");
        return Error::make(ErrorCode::InvalidArgument,
                           "Calibration path must be a safe regular .s2p file (no UNC/device/'..').");
    }

    std::error_code ec;
    const std::filesystem::path resolved = std::filesystem::weakly_canonical(std::filesystem::path(path), ec);
    if (ec || resolved.empty() || !ends_with_ci(resolved.extension().string(), ".s2p")) {
        audit_.record(actor, "load_s2p", false, "Calibration path failed canonical .s2p check");
        return Error::make(ErrorCode::InvalidArgument,
                           "Calibration path must resolve to a .s2p file.");
    }
    ec.clear();
    if (!std::filesystem::exists(resolved, ec) ||
        !std::filesystem::is_regular_file(resolved, ec)) {
        audit_.record(actor, "load_s2p", false, "Calibration path is not a regular file");
        return Error::make(ErrorCode::NotFound,
                           "Calibration .s2p file not found or not a regular file.");
    }
    ec.clear();
    const uint64_t fsize = std::filesystem::file_size(resolved, ec);
    if (ec || fsize > kMaxS2pBytes) {
        audit_.record(actor, "load_s2p", false, "Calibration .s2p file exceeded 4 MiB limit");
        return Error::make(ErrorCode::InvalidArgument,
                           "Calibration .s2p file exceeds maximum allowed size (4 MiB).");
    }

    const std::string canonical_str = resolved.string();
    const Result<void> res = (tgt == "pin")
        ? session_.load_pin_cal_s2p(canonical_str)
        : session_.load_pout_cal_s2p(canonical_str);
    if (!res) {
        audit_.record(actor, "load_s2p", false, error_to_text(res.error()));
        return res;
    }

    audit_.record(actor, "load_s2p", true, "Loaded " + tgt + " cal from " + canonical_str);
    emit_state_event("cal_updated");
    return Result<void>::success();
}

Result<nlohmann::json> StudioController::apply_sandbox_scalar_cal(const std::string& actor) {
    cal::TouchstoneData pin_s2p{};
    cal::TouchstoneData pout_s2p{};
    {
        std::lock_guard<std::mutex> lock(bench_mutex_);
        if (!sandbox_running_ || !virtual_bench_) {
            return Error::make(ErrorCode::NotConnected, "Virtual sandbox is not running.");
        }
        pin_s2p = virtual_bench_->state().generate_pin_cal_s2p(100.0e6, 20.0e9, 101);
        pout_s2p = virtual_bench_->state().generate_pout_cal_s2p(100.0e6, 20.0e9, 101);
    }

    auto pin_tbl = cal::ScalarLossTable::from_touchstone_s21(pin_s2p);
    if (!pin_tbl) {
        return pin_tbl.error();
    }
    auto pout_tbl = cal::ScalarLossTable::from_touchstone_s21(pout_s2p);
    if (!pout_tbl) {
        return pout_tbl.error();
    }

    cal::ScalarBenchCalibration cal{};
    cal.pin_path_loss = std::move(pin_tbl.value());
    cal.pout_path_loss = std::move(pout_tbl.value());
    cal.calibrated_timestamp_ms = current_timestamp_ms();
    cal.max_age_hours = 24.0;
    session_.set_scalar_cal(cal);

    audit_.record(actor, "apply_sandbox_scalar_cal", true,
                  "Applied ground-truth Pin/Pout .s2p calibration (100 MHz - 20 GHz)");
    emit_state_event("cal_updated");
    return scalar_cal_to_json(cal);
}

Result<nlohmann::json> StudioController::run_vna_solt_auto(double start_hz,
                                                           double stop_hz,
                                                           int32_t num_points,
                                                           double if_bw_hz,
                                                           double power_dbm,
                                                           const std::string& actor) {
    if (session_.is_aborted()) {
        audit_.record(actor, "run_vna_solt_auto", false, "Aborted latch active");
        return Error::make(ErrorCode::Aborted, "Cannot run VNA SOLT calibration while aborted.");
    }
    if (sweep_active_.load(std::memory_order_acquire) || session_.is_sweep_running()) {
        audit_.record(actor, "run_vna_solt_auto", false, "Sweep currently running");
        return Error::make(ErrorCode::InternalError,
                           "Cannot run VNA SOLT calibration while a sweep is running.");
    }

    auto vna = std::dynamic_pointer_cast<drivers::IVna>(session_.get_instrument(Role::Vna));
    auto sw = std::dynamic_pointer_cast<drivers::ISwitchMatrix>(
        session_.get_instrument(Role::SwitchMatrix));
    if (!vna || !vna->is_connected()) {
        audit_.record(actor, "run_vna_solt_auto", false, "VNA not connected");
        return Error::make(ErrorCode::NotConnected, "VNA is not assigned or not connected.");
    }
    if (!sw || !sw->is_connected()) {
        audit_.record(actor, "run_vna_solt_auto", false, "SwitchMatrix not connected");
        return Error::make(ErrorCode::NotConnected,
                           "SwitchMatrix is required for automated SOLT calibration.");
    }

    if (!std::isfinite(start_hz) || !std::isfinite(stop_hz) || start_hz <= 0.0 ||
        stop_hz <= start_hz) {
        return Error::make(ErrorCode::InvalidArgument, "Invalid VNA calibration frequency range.");
    }
    const int32_t pts = std::clamp(num_points, 2, 1001);
    const double clamped_ifbw = std::clamp(std::isfinite(if_bw_hz) ? if_bw_hz : 10.0e3, 1.0, 1.0e6);
    const double lim_pwr = session_.safety_limits().max_source_dbm;
    const double max_pwr = std::min(lim_pwr, policy_.hard_ceilings.max_source_dbm);
    const double min_pwr = std::min(-80.0, max_pwr);
    const double clamped_pwr = std::clamp(std::isfinite(power_dbm) ? power_dbm : min_pwr,
                                          min_pwr, max_pwr);

    SwitchRouteRestoreGuard restore_dut(sw);

    if (auto cfg = vna->configure_sweep(start_hz, stop_hz, pts, clamped_ifbw, clamped_pwr); !cfg) {
        audit_.record(actor, "run_vna_solt_auto", false, error_to_text(cfg.error()));
        return cfg.error();
    }

    auto measure_std = [&](int32_t port, const char* label) -> Result<std::vector<VnaPoint>> {
        if (session_.is_aborted()) {
            return Error::make(ErrorCode::Aborted,
                               std::string("SOLT ") + label + " interrupted by emergency abort.");
        }
        if (sweep_active_.load(std::memory_order_acquire) || session_.is_sweep_running()) {
            return Error::make(ErrorCode::InternalError,
                               std::string("SOLT ") + label + " interrupted by active sweep.");
        }
        if (auto r = sw->set_route(1, port); !r) {
            return r.error();
        }
        auto m = vna->measure_s_parameters();
        if (!m) {
            return Error::make(m.error().code,
                               std::string("SOLT ") + label + " failed: " + m.error().message);
        }
        if (m.value().size() != static_cast<std::size_t>(pts)) {
            return Error::make(ErrorCode::CalibrationError,
                               std::string("SOLT ") + label + " returned mismatched point count.");
        }
        return m;
    };

    // Bank 1 routing convention: 1=DUT, 2=THRU, 3=OPEN, 4=SHORT, 5=LOAD, 6=ISOL
    auto m_open = measure_std(3, "OPEN");
    if (!m_open) return m_open.error();
    auto m_short = measure_std(4, "SHORT");
    if (!m_short) return m_short.error();
    auto m_load = measure_std(5, "LOAD");
    if (!m_load) return m_load.error();
    auto m_thru = measure_std(2, "THRU");
    if (!m_thru) return m_thru.error();
    auto m_isol = measure_std(6, "ISOL");
    if (!m_isol) return m_isol.error();

    std::vector<cal::SoltMeasurements> meas;
    meas.reserve(static_cast<std::size_t>(pts));
    for (std::size_t i = 0; i < static_cast<std::size_t>(pts); ++i) {
        cal::SoltMeasurements sm{};
        sm.freq_hz = m_thru.value()[i].freq_hz;
        sm.p1_open = m_open.value()[i].s11;
        sm.p1_short = m_short.value()[i].s11;
        sm.p1_load = m_load.value()[i].s11;
        sm.p2_open = m_open.value()[i].s22;
        sm.p2_short = m_short.value()[i].s22;
        sm.p2_load = m_load.value()[i].s22;
        sm.thru = cal::S2Matrix{
            m_thru.value()[i].s11,
            m_thru.value()[i].s21,
            m_thru.value()[i].s12,
            m_thru.value()[i].s22
        };
        sm.isol_s21 = m_isol.value()[i].s21;
        sm.isol_s12 = m_isol.value()[i].s12;
        meas.push_back(sm);
    }

    auto solved = session_.run_vna_solt_calibration(meas);
    if (!solved) {
        audit_.record(actor, "run_vna_solt_auto", false, error_to_text(solved.error()));
        return solved.error();
    }

    audit_.record(actor, "run_vna_solt_auto", true,
                  "Completed 12-term SOLT cal (" + std::to_string(pts) + " pts)");
    emit_state_event("cal_updated");

    return nlohmann::json{
        {"ok", true},
        {"calibrated", true},
        {"points", solved.value().size()},
        {"start_hz", start_hz},
        {"stop_hz", stop_hz},
        {"if_bw_hz", clamped_ifbw},
        {"power_dbm", clamped_pwr}
    };
}

Result<nlohmann::json> StudioController::power_up_bias(
    const std::vector<BiasChannelConfig>& channels,
    const std::string& actor) {
    std::vector<BiasChannelConfig> clamped =
        channels.empty() ? default_gan_pa_bias_channels() : channels;

    std::string val_err;
    if (!validate_bias_channel_list(clamped, val_err)) {
        audit_.record(actor, "bias_power_up", false, val_err);
        return Error::make(ErrorCode::InvalidArgument, val_err);
    }

    const auto lim = policy_.clamp_safety_limits(session_.safety_limits());
    for (auto& ch : clamped) {
        if (ch.is_gate) {
            ch.current_limit_a = std::clamp(ch.current_limit_a, 0.0001, lim.max_gate_current_a);
            ch.target_voltage_v = std::clamp(ch.target_voltage_v, -15.0, 2.0);
            ch.pinch_off_v = std::clamp(ch.pinch_off_v, -15.0, 0.0);
        } else {
            ch.current_limit_a = std::clamp(ch.current_limit_a, 0.001, lim.max_drain_current_a);
            ch.target_voltage_v = std::clamp(ch.target_voltage_v, 0.0, lim.max_drain_voltage_v);
            ch.pinch_off_v = std::clamp(ch.pinch_off_v, 0.0, lim.max_drain_voltage_v);
        }
        if (ch.pinch_off_v > ch.target_voltage_v) {
            audit_.record(actor, "bias_power_up", false,
                          "Clamped pinch_off_v exceeded target_voltage_v");
            return Error::make(ErrorCode::InvalidArgument,
                               "Bias channel " + std::to_string(ch.channel) +
                                   ": pinch_off_v must be <= target_voltage_v.");
        }
        ch.ramp_step_v = std::clamp(ch.ramp_step_v, 0.05, 5.0);
        ch.ramp_delay_s = std::clamp(ch.ramp_delay_s, 0.0, 0.5);
    }

    auto res = session_.set_live_bias(clamped);
    if (!res) {
        audit_.record(actor, "bias_power_up", false, error_to_text(res.error()));
        return res.error();
    }

    audit_.record(actor, "bias_power_up", true,
                  "Powered up " + std::to_string(clamped.size()) + " bias channel(s)");
    emit_state_event("bias_changed");

    auto readings = session_.read_live_bias();
    return nlohmann::json{
        {"ok", true},
        {"channels", clamped},
        {"readings", readings ? nlohmann::json(readings.value()) : nlohmann::json::array()}
    };
}

void StudioController::power_down_bias(const std::string& actor) {
    session_.safe_power_down_bias();
    audit_.record(actor, "bias_power_down", true, "Safe sequenced bias power-down executed");
    emit_state_event("bias_changed");
}

Result<nlohmann::json> StudioController::read_live_bias_json(const std::string& actor) const {
    auto res = session_.read_live_bias();
    if (!res) {
        return res.error();
    }
    (void)actor;
    return nlohmann::json{
        {"ok", true},
        {"timestamp_ms", current_timestamp_ms()},
        {"readings", res.value()}
    };
}

nlohmann::json StudioController::set_safety_limits(const engine::SafetyLimits& requested,
                                                   const std::string& actor) {
    const auto clamped = policy_.clamp_safety_limits(requested);
    session_.set_safety_limits(clamped);
    audit_.record(actor, "set_safety_limits", true,
                  "max_source_dbm=" + std::to_string(clamped.max_source_dbm) +
                      " max_vds=" + std::to_string(clamped.max_drain_voltage_v) +
                      " max_ids=" + std::to_string(clamped.max_drain_current_a));
    emit_state_event("safety_updated");
    return nlohmann::json{
        {"ok", true},
        {"safety_limits", clamped},
        {"hard_ceilings", policy_.hard_ceilings}
    };
}

Result<nlohmann::json> StudioController::set_faults(const nlohmann::json& patch,
                                                    const std::string& actor) {
    std::lock_guard<std::mutex> lock(bench_mutex_);
    if (!sandbox_running_ || !virtual_bench_) {
        audit_.record(actor, "set_faults", false, "Virtual sandbox not running");
        return Error::make(ErrorCode::NotConnected, "Virtual sandbox is not running.");
    }
    {
        std::lock_guard<std::mutex> state_lock(virtual_bench_->state().mutex);
        auto& f = virtual_bench_->state().faults;
        if (patch.contains("inject_drain_overcurrent") && patch["inject_drain_overcurrent"].is_boolean()) {
            f.inject_drain_overcurrent = patch["inject_drain_overcurrent"].get<bool>();
        }
        if (patch.contains("inject_overrange_sentinel") && patch["inject_overrange_sentinel"].is_boolean()) {
            f.inject_overrange_sentinel = patch["inject_overrange_sentinel"].get<bool>();
        }
        if (patch.contains("inject_pin_disconnect") && patch["inject_pin_disconnect"].is_boolean()) {
            f.inject_pin_disconnect = patch["inject_pin_disconnect"].get<bool>();
        }
        if (patch.contains("inject_vna_systematic_errors") && patch["inject_vna_systematic_errors"].is_boolean()) {
            f.inject_vna_systematic_errors = patch["inject_vna_systematic_errors"].get<bool>();
        }
    }
    const auto faults = fault_state_json_unlocked();
    audit_.record(actor, "set_faults", true,
                  faults.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    return nlohmann::json{{"ok", true}, {"faults", faults}};
}

nlohmann::json StudioController::trigger_abort(const std::string& reason,
                                               const std::string& actor) {
    const std::string final_reason = reason.empty() ? "Emergency abort triggered" : reason;
    session_.emergency_abort(final_reason);
    audit_.record(actor, "emergency_abort", true, final_reason);
    emit_state_event("aborted");
    return nlohmann::json{
        {"ok", true},
        {"aborted", true},
        {"reason", final_reason}
    };
}

nlohmann::json StudioController::reset_abort(const std::string& actor) {
    session_.reset_abort();
    audit_.record(actor, "reset_abort", true, "Abort latch cleared");
    emit_state_event("abort_reset");
    return nlohmann::json{
        {"ok", true},
        {"aborted", false}
    };
}

void StudioController::set_mcp_armed(bool armed, const std::string& actor) {
    policy_.mcp_armed_for_rf.store(armed, std::memory_order_release);
    audit_.record(actor, "set_mcp_arm", true,
                  armed ? "MCP armed for RF/hardware actuation" : "MCP disarmed");
    emit_state_event("security_updated");
}

RunRecord StudioController::record_run(const engine::SweepExecutionOutput& output) {
    std::lock_guard<std::mutex> lock(runs_mutex_);
    RunRecord rec{};
    rec.run_id = next_run_id_++;
    rec.dut_serial = output.dut_serial.empty() ? "UNKNOWN-DUT" : output.dut_serial;
    rec.timestamp_ms = output.timestamp_ms > 0 ? output.timestamp_ms : current_timestamp_ms();
    rec.overall_pass = output.overall_pass && !output.aborted;
    rec.total_duration_ms = output.total_duration_ms;
    rec.aborted = output.aborted;
    rec.abort_reason = output.abort_reason;
    rec.output = output;

    runs_.push_back(rec);
    while (runs_.size() > max_runs_) {
        runs_.pop_front();
    }
    return rec;
}

void StudioController::join_completed_sweep_thread() {
    std::lock_guard<std::mutex> lock(sweep_mutex_);
    if (!sweep_active_.load(std::memory_order_acquire) && sweep_thread_.joinable()) {
        sweep_thread_.join();
    }
}

Result<RunRecord> StudioController::execute_plan_internal(const engine::SweepPlan& clamped_plan,
                                                          const std::string& actor) {
    ActiveSweepGuard guard(sweep_active_);
    {
        std::lock_guard<std::mutex> lock(sweep_mutex_);
        active_plan_name_ = clamped_plan.name;
        active_dut_serial_ = clamped_plan.dut_serial;
        last_sweep_error_.clear();
    }
    emit_state_event("sweep_started");

    auto res = session_.run_plan(clamped_plan);
    if (!res) {
        {
            std::lock_guard<std::mutex> lock(sweep_mutex_);
            last_sweep_error_ = res.error().message;
        }
        audit_.record(actor, "run_sweep_plan", false, error_to_text(res.error()));
        emit_state_event("sweep_failed");
        return res.error();
    }

    RunRecord rec = record_run(res.value());
    audit_.record(actor, "run_sweep_plan", true,
                  "run_id=" + std::to_string(rec.run_id) + " plan=" + clamped_plan.name +
                      " pass=" + (rec.overall_pass ? "true" : "false") +
                      " aborted=" + (rec.aborted ? "true" : "false"));
    emit_state_event("sweep_completed");
    return rec;
}

Result<nlohmann::json> StudioController::run_sweep_plan(engine::SweepPlan plan,
                                                        bool sync,
                                                        const std::string& actor) {
    if (plan.steps.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Sweep plan must contain at least one step.");
    }
    if (plan.steps.size() > 64U) {
        audit_.record(actor, "run_sweep_plan", false, "Rejected plan with > 64 steps");
        return Error::make(ErrorCode::InvalidArgument, "Sweep plan exceeds maximum of 64 steps.");
    }
    for (const auto& step : plan.steps) {
        std::string bias_err;
        if (!validate_bias_channel_list(step.bias_channels, bias_err)) {
            audit_.record(actor, "run_sweep_plan", false, bias_err);
            return Error::make(ErrorCode::InvalidArgument, bias_err);
        }
    }

    // Hard hardware ceiling clamp intersected with active session safety limits (tightest wins!).
    const auto session_lim = policy_.clamp_safety_limits(session_.safety_limits());
    policy_.clamp_sweep_plan(plan);
    plan.safety = intersect_safety_limits(plan.safety, session_lim);
    policy_.clamp_sweep_plan(plan);

    join_completed_sweep_thread();

    bool expected = false;
    if (!sweep_active_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Error::make(ErrorCode::InternalError, "Another sweep plan is currently running.");
    }

    // RAII guard ensures sweep_active_ is never wedged true if launching the worker throws.
    struct LaunchGuard {
        std::atomic<bool>& flag;
        bool committed{false};
        ~LaunchGuard() noexcept {
            if (!committed) {
                flag.store(false, std::memory_order_release);
            }
        }
    } launch_guard{sweep_active_, false};

    if (sync) {
        launch_guard.committed = true; // execute_plan_internal owns ActiveSweepGuard.
        auto rec_res = execute_plan_internal(plan, actor);
        if (!rec_res) {
            return rec_res.error();
        }
        return nlohmann::json{
            {"ok", true},
            {"sync", true},
            {"run", run_record_to_json(rec_res.value())}
        };
    }

    // Async background execution
    const std::string started_plan = plan.name;
    const std::string started_serial = plan.dut_serial;
    try {
        std::lock_guard<std::mutex> lock(sweep_mutex_);
        if (sweep_thread_.joinable()) {
            sweep_thread_.join();
        }
        active_plan_name_ = started_plan;
        active_dut_serial_ = started_serial;
        last_sweep_error_.clear();

        sweep_thread_ = std::thread([this, plan = std::move(plan), actor]() mutable {
            (void)execute_plan_internal(plan, actor);
        });
        launch_guard.committed = true;
    } catch (const std::exception& ex) {
        audit_.record(actor, "run_sweep_plan", false,
                      std::string("Failed to spawn sweep thread: ") + ex.what());
        return Error::make(ErrorCode::InternalError,
                           std::string("Failed to start background sweep thread: ") + ex.what());
    }

    return nlohmann::json{
        {"ok", true},
        {"sync", false},
        {"started", true},
        {"plan_name", started_plan},
        {"dut_serial", started_serial}
    };
}

nlohmann::json StudioController::list_runs_json() const {
    std::lock_guard<std::mutex> lock(runs_mutex_);
    nlohmann::json items = nlohmann::json::array();
    for (auto it = runs_.rbegin(); it != runs_.rend(); ++it) {
        items.push_back(run_summary_to_json(*it));
    }
    return nlohmann::json{
        {"count", items.size()},
        {"runs", std::move(items)}
    };
}

std::optional<nlohmann::json> StudioController::get_run_json(int64_t run_id) const {
    std::lock_guard<std::mutex> lock(runs_mutex_);
    for (const auto& r : runs_) {
        if (r.run_id == run_id) {
            return run_record_to_json(r);
        }
    }
    return std::nullopt;
}

Result<nlohmann::json> StudioController::export_run(int64_t run_id,
                                                    const std::string& requested_dir,
                                                    const std::string& actor) {
    engine::SweepExecutionOutput snapshot{};
    {
        std::lock_guard<std::mutex> lock(runs_mutex_);
        auto it = std::find_if(runs_.begin(), runs_.end(),
                               [run_id](const RunRecord& r) { return r.run_id == run_id; });
        if (it == runs_.end()) {
            return Error::make(ErrorCode::NotFound, "Run ID not found: " + std::to_string(run_id));
        }
        snapshot = it->output;
    }

    if (requested_dir.find('\0') != std::string::npos || has_control_chars(requested_dir)) {
        audit_.record(actor, "export_run", false, "Rejected control char in export path");
        return Error::make(ErrorCode::InvalidArgument, "Invalid export directory path.");
    }

    std::error_code ec;
    const std::filesystem::path export_root =
        std::filesystem::weakly_canonical(std::filesystem::current_path(ec) / "rflab-exports", ec);
    if (ec || export_root.empty()) {
        return Error::make(ErrorCode::InternalError, "Unable to resolve export jail root directory.");
    }

    std::filesystem::path candidate;
    if (requested_dir.empty()) {
        candidate = export_root / ("run_" + std::to_string(run_id));
    } else {
        if (requested_dir.find('\\') != std::string::npos ||
            requested_dir.find("//") != std::string::npos ||
            requested_dir.find(':') != std::string::npos ||
            has_dotdot_segment(requested_dir)) {
            audit_.record(actor, "export_run", false, "Blocked traversal/UNC/drive in export path");
            return Error::make(ErrorCode::InvalidArgument,
                               "Export path must be a relative subpath under rflab-exports "
                               "(no absolute paths, backslashes, '..', or ':').");
        }
        const std::filesystem::path req_path(requested_dir);
        if (req_path.is_absolute() || req_path.has_root_name() || req_path.has_root_directory()) {
            audit_.record(actor, "export_run", false, "Blocked absolute export path");
            return Error::make(ErrorCode::InvalidArgument,
                               "Absolute export paths are forbidden; use a relative subdirectory.");
        }
        for (const auto& part : req_path) {
            const std::string pstr = part.string();
            if (pstr == ".." || pstr == "." || (!pstr.empty() && pstr.front() == '.')) {
                audit_.record(actor, "export_run", false, "Blocked unsafe segment in export path");
                return Error::make(ErrorCode::InvalidArgument,
                                   "Export path must not contain '.', '..', or hidden segments.");
            }
        }
        candidate = export_root / req_path / ("run_" + std::to_string(run_id));
    }

    ec.clear();
    const std::filesystem::path target_dir = std::filesystem::weakly_canonical(candidate, ec);
    if (ec || target_dir.empty() || !path_starts_with_component_wise(target_dir, export_root) ||
        target_dir == export_root) {
        audit_.record(actor, "export_run", false, "Export target escaped rflab-exports jail");
        return Error::make(ErrorCode::InvalidArgument,
                           "Export directory escaped rflab-exports jail.");
    }

    auto res = engine::DataRecorder::export_bundle(target_dir.string(), snapshot);
    if (!res) {
        audit_.record(actor, "export_run", false, error_to_text(res.error()));
        return res.error();
    }

    audit_.record(actor, "export_run", true,
                  "Exported run_" + std::to_string(run_id) + " to " + target_dir.string());
    return nlohmann::json{
        {"ok", true},
        {"run_id", run_id},
        {"output_dir", target_dir.string()},
        {"files", res.value()}
    };
}

nlohmann::json StudioController::get_wire_trace_json(std::size_t max_count) const {
    const std::size_t limit = std::clamp<std::size_t>(max_count == 0U ? 200U : max_count, 1U, 2000U);
    const auto traces = session_.recent_wire_traces(limit);
    nlohmann::json items = nlohmann::json::array();
    for (const auto& entry : traces) {
        items.push_back(wire_trace_to_json(entry));
    }
    return nlohmann::json{
        {"count", items.size()},
        {"entries", std::move(items)}
    };
}

nlohmann::json StudioController::get_audit_json(std::size_t max_count) const {
    const std::size_t limit = std::clamp<std::size_t>(max_count == 0U ? 200U : max_count, 1U, 1000U);
    const auto entries = audit_.recent(limit);
    nlohmann::json items = nlohmann::json::array();
    for (const auto& e : entries) {
        items.push_back(audit_entry_to_json(e));
    }
    return nlohmann::json{
        {"count", items.size()},
        {"entries", std::move(items)}
    };
}

} // namespace rflab::server
