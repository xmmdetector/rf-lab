#include <rflab/engine/lab_session.hpp>

#include <rflab/cal/touchstone.hpp>
#include <rflab/core/units.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace rflab::engine {

namespace {

bool is_valid_safety_limits(const SafetyLimits& lim) noexcept {
    return std::isfinite(lim.max_source_dbm) &&
           std::isfinite(lim.max_drain_voltage_v) && lim.max_drain_voltage_v >= 0.0 &&
           std::isfinite(lim.max_drain_current_a) && lim.max_drain_current_a > 0.0 &&
           std::isfinite(lim.max_gate_current_a) && lim.max_gate_current_a > 0.0;
}

void deenergize_instrument_before_disconnect(
    const std::shared_ptr<drivers::IInstrument>& inst) noexcept {
    if (!inst || !inst->is_connected()) {
        return;
    }
    try {
        if (auto src = std::dynamic_pointer_cast<drivers::IRfSource>(inst); src) {
            if (auto r = src->set_rf_enable(false); !r) {
                (void)src->emergency_off();
            }
        }
        if (auto awg = std::dynamic_pointer_cast<drivers::IAwg>(inst); awg) {
            if (auto r = awg->set_awg_enable(false); !r) {
                (void)awg->emergency_off();
            }
        }
        if (auto ns = std::dynamic_pointer_cast<drivers::INoiseSource>(inst); ns) {
            if (auto r = ns->set_enr_enable(false); !r) {
                (void)ns->emergency_off();
            }
        }
        if (auto timing = std::dynamic_pointer_cast<drivers::IPulseTiming>(inst); timing) {
            if (auto r = timing->set_trigger_enable(false); !r) {
                (void)timing->emergency_off();
            }
        }
        if (auto vna = std::dynamic_pointer_cast<drivers::IVna>(inst); vna) {
            (void)vna->emergency_off();
        }
        if (auto prober = std::dynamic_pointer_cast<drivers::IWaferProber>(inst); prober) {
            (void)prober->set_chuck_contact(false);
        }
        if (auto bias = std::dynamic_pointer_cast<drivers::IBiasSupply>(inst); bias) {
            (void)bias->emergency_off();
        }
    } catch (...) {
    }
}

} // namespace

void LabSession::WireTraceBuffer::push(const transport::WireTraceEntry& entry) {
    std::lock_guard<std::mutex> lock(mutex);
    if (capacity == 0U) {
        return;
    }
    entries.push_back(entry);
    while (entries.size() > capacity) {
        entries.pop_front();
    }
}

std::vector<transport::WireTraceEntry> LabSession::WireTraceBuffer::recent(size_t max_count) const {
    std::lock_guard<std::mutex> lock(mutex);
    if (max_count == 0U || max_count >= entries.size()) {
        return {entries.begin(), entries.end()};
    }
    const auto start = entries.end() - static_cast<std::ptrdiff_t>(max_count);
    return {start, entries.end()};
}

void LabSession::WireTraceBuffer::clear() {
    std::lock_guard<std::mutex> lock(mutex);
    entries.clear();
}

LabSession::LabSession(size_t max_wire_traces, size_t max_log_history)
    : event_bus_(max_log_history),
      wire_traces_(std::make_shared<WireTraceBuffer>()) {
    wire_traces_->capacity = max_wire_traces;
}

LabSession::~LabSession() {
    try {
        safe_power_down_bias();

        std::unordered_map<Role, std::shared_ptr<drivers::IInstrument>> to_disconnect;
        {
            std::lock_guard<std::mutex> lock(session_mutex_);
            to_disconnect = std::move(instruments_);
            instruments_.clear();
            assignments_.clear();
        }

        for (auto& [role, inst] : to_disconnect) {
            (void)role;
            if (!inst) {
                continue;
            }
            inst->set_wire_trace_callback(nullptr);
            deenergize_instrument_before_disconnect(inst);
            inst->disconnect();
        }
    } catch (...) {
    }
}

Result<size_t> LabSession::load_profiles_dir(const std::string& dir_path) {
    auto res = registry_.load_profiles_from_directory(dir_path);
    if (res) {
        event_bus_.log(LogLevel::Info, "LabSession",
                       "Loaded " + std::to_string(res.value()) + " driver profile(s) from '" +
                           dir_path + "'.");
    } else {
        event_bus_.log(LogLevel::Error, "LabSession",
                       "Failed to load driver profiles from '" + dir_path + "': " +
                           res.error().message);
    }
    return res;
}

Result<std::string> LabSession::load_plugin_dll(const std::string& dll_path) {
    auto res = registry_.load_plugin_dll(dll_path);
    if (res) {
        event_bus_.log(LogLevel::Info, "LabSession",
                       "Loaded external plugin DLL '" + dll_path + "' (profile_id: " +
                           res.value() + ").");
    } else {
        event_bus_.log(LogLevel::Error, "LabSession",
                       "Failed to load plugin DLL '" + dll_path + "': " + res.error().message);
    }
    return res;
}

std::vector<transport::ResourceInfo> LabSession::discover_resources(
    const std::vector<std::string>& probe_tcp_endpoints,
    uint32_t probe_timeout_ms) {
    auto found = transport::TransportFactory::discover_resources(
        probe_tcp_endpoints, probe_timeout_ms);
    event_bus_.log(LogLevel::Info, "LabSession",
                   "Hardware resource discovery found " + std::to_string(found.size()) +
                       " instrument(s).");
    return found;
}

Result<RoleAssignment> LabSession::assign_role(
    Role role,
    const std::string& resource_address,
    const std::string& profile_id,
    uint32_t timeout_ms) {
    if (resource_address.empty()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Resource address must not be empty.",
                           "LabSession::assign_role");
    }

    std::string resolved_profile_id = profile_id;
    if (resolved_profile_id.empty()) {
        auto tr_res = transport::TransportFactory::open(resource_address, timeout_ms);
        if (!tr_res) {
            return tr_res.error();
        }
        auto& tr = tr_res.value();
        if (auto c = tr->connect(); !c) {
            return c.error();
        }
        auto idn_res = tr->query("*IDN?");
        tr->disconnect();
        if (!idn_res) {
            return idn_res.error();
        }
        const auto matched = registry_.match_idn(idn_res.value());
        if (!matched.has_value()) {
            return Error::make(ErrorCode::NotFound,
                               "No loaded driver profile matches *IDN?: '" + idn_res.value() + "'.",
                               "LabSession::assign_role");
        }
        resolved_profile_id = matched->profile_id;
    }

    auto inst_res = registry_.instantiate(resolved_profile_id, resource_address, timeout_ms);
    if (!inst_res) {
        event_bus_.log(LogLevel::Error, "LabSession",
                       "Failed to instantiate profile '" + resolved_profile_id + "' at '" +
                           resource_address + "': " + inst_res.error().message);
        return inst_res.error();
    }

    std::shared_ptr<drivers::IInstrument> inst = std::move(inst_res.value());

    // Attach lifetime-safe wire-trace callback BEFORE connecting so *IDN? and probes are captured
    std::weak_ptr<WireTraceBuffer> weak_buf = wire_traces_;
    inst->set_wire_trace_callback([weak_buf](const transport::WireTraceEntry& entry) {
        if (auto buf = weak_buf.lock()) {
            buf->push(entry);
        }
    });

    if (auto conn_res = inst->connect(); !conn_res) {
        inst->set_wire_trace_callback(nullptr);
        event_bus_.log(LogLevel::Error, "LabSession",
                       "Failed to connect " + std::string(role_to_string(role)) + " at '" +
                           resource_address + "': " + conn_res.error().message);
        return conn_res.error();
    }

    std::string idn;
    if (auto idn_res = inst->identify(); idn_res) {
        idn = idn_res.value();
    } else {
        event_bus_.log(LogLevel::Warn, "LabSession",
                       "Instrument at '" + resource_address + "' did not respond to *IDN?: " +
                           idn_res.error().message);
    }

    if (auto probe_res = inst->probe_live_capabilities(); !probe_res) {
        event_bus_.log(LogLevel::Warn, "LabSession",
                       "Live capability probe warning for '" + resource_address + "': " +
                           probe_res.error().message);
    }

    RoleAssignment assignment{};
    assignment.role = role;
    assignment.resource_address = resource_address;
    assignment.profile_id = inst->profile_id();
    assignment.connected = inst->is_connected();
    assignment.idn = idn;
    assignment.capabilities = inst->capabilities();

    bool replacing_bias = false;
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        replacing_bias = (role == Role::BiasSupply &&
                          instruments_.find(Role::BiasSupply) != instruments_.end());
    }
    if (replacing_bias) {
        safe_power_down_bias();
    }

    std::shared_ptr<drivers::IInstrument> replaced_inst;
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        if (auto it = instruments_.find(role); it != instruments_.end()) {
            replaced_inst = std::move(it->second);
        }
        instruments_[role] = inst;
        assignments_[role] = assignment;
        if (role == Role::BiasSupply) {
            live_bias_channels_.clear();
        }
    }

    if (replaced_inst) {
        replaced_inst->set_wire_trace_callback(nullptr);
        deenergize_instrument_before_disconnect(replaced_inst);
        replaced_inst->disconnect();
    }

    event_bus_.log(LogLevel::Info, "LabSession",
                   "Assigned " + std::string(role_to_string(role)) + " -> " +
                       assignment.profile_id + " @ " + resource_address +
                       (idn.empty() ? "" : (" [" + idn + "]")));
    return assignment;
}

void LabSession::clear_role(Role role) {
    if (role == Role::BiasSupply) {
        safe_power_down_bias();
    }

    std::shared_ptr<drivers::IInstrument> old_inst;
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        if (auto it = instruments_.find(role); it != instruments_.end()) {
            old_inst = std::move(it->second);
            instruments_.erase(it);
        }
        assignments_.erase(role);
        if (role == Role::BiasSupply) {
            live_bias_channels_.clear();
        }
    }

    if (old_inst) {
        old_inst->set_wire_trace_callback(nullptr);
        deenergize_instrument_before_disconnect(old_inst);
        old_inst->disconnect();
        event_bus_.log(LogLevel::Info, "LabSession",
                       "Cleared role " + std::string(role_to_string(role)) + ".");
    }
}

std::vector<RoleAssignment> LabSession::get_assignments() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    std::vector<RoleAssignment> out;
    out.reserve(assignments_.size());
    for (const Role role : all_roles()) {
        if (const auto it = assignments_.find(role); it != assignments_.end()) {
            out.push_back(it->second);
        }
    }
    return out;
}

std::optional<RoleAssignment> LabSession::get_assignment(Role role) const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    if (const auto it = assignments_.find(role); it != assignments_.end()) {
        return it->second;
    }
    return std::nullopt;
}

std::shared_ptr<drivers::IInstrument> LabSession::get_instrument(Role role) const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    if (const auto it = instruments_.find(role); it != instruments_.end()) {
        return it->second;
    }
    return nullptr;
}

ScanReport LabSession::scan(const ScanRequirements& reqs) {
    std::unordered_map<Role, RoleAssignment> assignments_copy;
    cal::ScalarBenchCalibration scalar_copy;
    bool vna_cal = false;

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        assignments_copy = assignments_;
        scalar_copy = scalar_cal_;
        vna_cal = vna_solt_cal_.has_value() && !vna_solt_cal_->empty();
    }

    ScanReport report = CapabilityScanner::scan(assignments_copy, scalar_copy, vna_cal, reqs);

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        latest_scan_ = report;
    }
    return report;
}

std::optional<ScanReport> LabSession::latest_scan() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return latest_scan_;
}

TimingValidationResult LabSession::validate_chronograph(
    const PulseTimingPlan& plan,
    double max_duty_cycle_pct) const {
    std::optional<InstrumentCapabilities> src_caps;
    std::optional<InstrumentCapabilities> pin_caps;
    std::optional<InstrumentCapabilities> pout_caps;
    std::optional<InstrumentCapabilities> timing_caps;

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        auto fetch_caps = [this](Role r) -> std::optional<InstrumentCapabilities> {
            const auto it = assignments_.find(r);
            if (it != assignments_.end() && it->second.connected) {
                return it->second.capabilities;
            }
            return std::nullopt;
        };
        src_caps = fetch_caps(Role::Source);
        pin_caps = fetch_caps(Role::PinSensor);
        pout_caps = fetch_caps(Role::PoutSensor);
        timing_caps = fetch_caps(Role::PulseTiming);
    }

    return ChronographSolver::validate(
        plan, src_caps, pin_caps, pout_caps, timing_caps, max_duty_cycle_pct);
}

Result<void> LabSession::load_pin_cal_s2p(const std::string& path) {
    auto ts_res = cal::load_touchstone_file(path);
    if (!ts_res) {
        return ts_res.error();
    }
    auto tbl_res = cal::ScalarLossTable::from_touchstone_s21(ts_res.value());
    if (!tbl_res) {
        return tbl_res.error();
    }

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        scalar_cal_.pin_path_loss = std::move(tbl_res.value());
        scalar_cal_.calibrated_timestamp_ms = current_timestamp_ms();
    }

    event_bus_.log(LogLevel::Info, "LabSession",
                   "Loaded Pin scalar calibration from Touchstone '" + path + "'.");
    return Result<void>::success();
}

Result<void> LabSession::load_pout_cal_s2p(const std::string& path) {
    auto ts_res = cal::load_touchstone_file(path);
    if (!ts_res) {
        return ts_res.error();
    }
    auto tbl_res = cal::ScalarLossTable::from_touchstone_s21(ts_res.value());
    if (!tbl_res) {
        return tbl_res.error();
    }

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        scalar_cal_.pout_path_loss = std::move(tbl_res.value());
        scalar_cal_.calibrated_timestamp_ms = current_timestamp_ms();
    }

    event_bus_.log(LogLevel::Info, "LabSession",
                   "Loaded Pout scalar calibration from Touchstone '" + path + "'.");
    return Result<void>::success();
}

void LabSession::set_scalar_cal(cal::ScalarBenchCalibration cal) {
    std::lock_guard<std::mutex> lock(session_mutex_);
    scalar_cal_ = std::move(cal);
}

cal::ScalarBenchCalibration LabSession::get_scalar_cal() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return scalar_cal_;
}

Result<std::vector<cal::SoltErrorTerms>> LabSession::run_vna_solt_calibration(
    const std::vector<cal::SoltMeasurements>& measurements,
    Complex std_open,
    Complex std_short,
    Complex std_load) {
    if (measurements.empty()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Cannot solve VNA SOLT calibration from empty measurement set.",
                           "LabSession::run_vna_solt_calibration");
    }

    std::vector<cal::SoltErrorTerms> solved;
    solved.reserve(measurements.size());

    for (const auto& m : measurements) {
        if (!std::isfinite(m.freq_hz) || m.freq_hz <= 0.0) {
            return Error::make(ErrorCode::InvalidArgument,
                               "VNA SOLT calibration measurement contains non-finite or non-positive frequency.",
                               "LabSession::run_vna_solt_calibration");
        }
        auto res = cal::solve_solt_2port(m, std_open, std_short, std_load);
        if (!res) {
            return res.error();
        }
        if (!std::isfinite(res.value().freq_hz)) {
            return Error::make(ErrorCode::CalibrationError,
                               "Solved VNA SOLT error term has non-finite frequency.",
                               "LabSession::run_vna_solt_calibration");
        }
        solved.push_back(res.value());
    }

    std::sort(solved.begin(), solved.end(),
              [](const cal::SoltErrorTerms& a, const cal::SoltErrorTerms& b) {
                  return a.freq_hz < b.freq_hz;
              });

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        vna_solt_cal_ = solved;
    }

    event_bus_.log(LogLevel::Info, "LabSession",
                   "Solved and stored 2-port 12-term VNA SOLT calibration (" +
                       std::to_string(solved.size()) + " frequency points, " +
                       format_freq_hz(solved.front().freq_hz) + " - " +
                       format_freq_hz(solved.back().freq_hz) + ").");
    return solved;
}

Result<std::vector<cal::SoltErrorTerms>> LabSession::run_vna_solt_calibration(
    double start_hz,
    double stop_hz,
    int32_t num_points,
    double if_bw_hz,
    double power_dbm,
    const std::function<Result<void>(std::string_view standard_prompt)>& prompt_connect_standard,
    Complex std_open,
    Complex std_short,
    Complex std_load) {
    if (!prompt_connect_standard) {
        return Error::make(ErrorCode::InvalidArgument,
                           "VNA SOLT wizard requires a non-null standard prompt callback.",
                           "LabSession::run_vna_solt_calibration");
    }
    if (!std::isfinite(start_hz) || !std::isfinite(stop_hz) ||
        start_hz <= 0.0 || stop_hz < start_hz || num_points <= 0 ||
        !std::isfinite(if_bw_hz) || if_bw_hz <= 0.0 || !std::isfinite(power_dbm)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "VNA SOLT wizard received invalid or non-finite sweep parameters.",
                           "LabSession::run_vna_solt_calibration");
    }

    std::shared_ptr<drivers::IVna> vna;
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        if (const auto it = instruments_.find(Role::Vna); it != instruments_.end()) {
            vna = std::dynamic_pointer_cast<drivers::IVna>(it->second);
        }
    }

    if (!vna || !vna->is_connected()) {
        return Error::make(ErrorCode::NotConnected,
                           "VNA instrument is not assigned or not connected.",
                           "LabSession::run_vna_solt_calibration");
    }

    if (auto cfg = vna->configure_sweep(start_hz, stop_hz, num_points, if_bw_hz, power_dbm); !cfg) {
        return cfg.error();
    }

    auto measure_p1_standard = [&](std::string_view label) -> Result<std::vector<Complex>> {
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort_token_.reason(),
                               "LabSession::run_vna_solt_calibration");
        }
        if (auto p = prompt_connect_standard(label); !p) {
            return p.error();
        }
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort_token_.reason(),
                               "LabSession::run_vna_solt_calibration");
        }
        return vna->measure_single_port_s11();
    };

    auto measure_2port_standard = [&](std::string_view label) -> Result<std::vector<VnaPoint>> {
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort_token_.reason(),
                               "LabSession::run_vna_solt_calibration");
        }
        if (auto p = prompt_connect_standard(label); !p) {
            return p.error();
        }
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort_token_.reason(),
                               "LabSession::run_vna_solt_calibration");
        }
        return vna->measure_s_parameters();
    };

    auto p1_open = measure_p1_standard("Port 1 Open");
    if (!p1_open) return p1_open.error();

    auto p1_short = measure_p1_standard("Port 1 Short");
    if (!p1_short) return p1_short.error();

    auto p1_load = measure_p1_standard("Port 1 Load");
    if (!p1_load) return p1_load.error();

    auto p2_open = measure_2port_standard("Port 2 Open");
    if (!p2_open) return p2_open.error();

    auto p2_short = measure_2port_standard("Port 2 Short");
    if (!p2_short) return p2_short.error();

    auto p2_load = measure_2port_standard("Port 2 Load");
    if (!p2_load) return p2_load.error();

    auto thru = measure_2port_standard("Port 1-2 Flush Thru");
    if (!thru) return thru.error();

    const size_t n = thru.value().size();
    if (n == 0U ||
        p1_open.value().size() != n || p1_short.value().size() != n || p1_load.value().size() != n ||
        p2_open.value().size() != n || p2_short.value().size() != n || p2_load.value().size() != n) {
        return Error::make(ErrorCode::CalibrationError,
                           "VNA SOLT calibration standard point counts do not match across sweeps.",
                           "LabSession::run_vna_solt_calibration");
    }

    std::vector<cal::SoltMeasurements> meas;
    meas.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const auto& t = thru.value()[i];
        cal::SoltMeasurements m{};
        m.freq_hz = t.freq_hz;
        m.p1_open = p1_open.value()[i];
        m.p1_short = p1_short.value()[i];
        m.p1_load = p1_load.value()[i];
        m.p2_open = p2_open.value()[i].s22;
        m.p2_short = p2_short.value()[i].s22;
        m.p2_load = p2_load.value()[i].s22;
        m.thru = cal::S2Matrix{t.s11, t.s21, t.s12, t.s22};
        meas.push_back(m);
    }

    return run_vna_solt_calibration(meas, std_open, std_short, std_load);
}

void LabSession::set_vna_solt_cal(std::vector<cal::SoltErrorTerms> terms) {
    for (const auto& t : terms) {
        if (!std::isfinite(t.freq_hz) || t.freq_hz <= 0.0) {
            event_bus_.log(LogLevel::Warn, "LabSession",
                           "Rejected VNA SOLT calibration table containing non-finite or non-positive frequency.");
            return;
        }
    }
    std::sort(terms.begin(), terms.end(),
              [](const cal::SoltErrorTerms& a, const cal::SoltErrorTerms& b) {
                  return a.freq_hz < b.freq_hz;
              });
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        vna_solt_cal_ = std::move(terms);
    }
    event_bus_.log(LogLevel::Info, "LabSession", "VNA 2-port SOLT calibration table updated.");
}

void LabSession::clear_vna_solt_cal() {
    std::lock_guard<std::mutex> lock(session_mutex_);
    vna_solt_cal_.reset();
}

bool LabSession::has_vna_solt_cal() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return vna_solt_cal_.has_value() && !vna_solt_cal_->empty();
}

std::optional<std::vector<cal::SoltErrorTerms>> LabSession::get_vna_solt_cal() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return vna_solt_cal_;
}

SafetyLimits LabSession::safety_limits() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return safety_limits_;
}

void LabSession::set_safety_limits(const SafetyLimits& limits) {
    std::lock_guard<std::mutex> lock(session_mutex_);
    safety_limits_ = limits;
}

Result<SweepExecutionOutput> LabSession::run_plan(const SweepPlan& plan) {
    bool expected = false;
    if (!sweep_running_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "A sweep plan is already executing on this LabSession.",
                           "LabSession::run_plan");
    }

    struct RunningFlagGuard {
        std::atomic<bool>& flag;
        ~RunningFlagGuard() noexcept { flag.store(false, std::memory_order_release); }
    } running_guard{sweep_running_};

    BenchHandles bench{};
    cal::ScalarBenchCalibration scalar_copy;
    std::optional<std::vector<cal::SoltErrorTerms>> vna_cal_copy;
    SafetyLimits session_limits{};

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        bench = BenchHandles::from_instrument_map(instruments_);
        scalar_copy = scalar_cal_;
        vna_cal_copy = vna_solt_cal_;
        session_limits = safety_limits_;
    }

    if (!is_valid_safety_limits(plan.safety) || !is_valid_safety_limits(session_limits)) {
        const std::string msg =
            "Cannot execute sweep plan: plan or session SafetyLimits contain non-finite or invalid ceilings.";
        event_bus_.log(LogLevel::Safety, "LabSession", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg, "LabSession::run_plan");
    }

    // Strictly intersect plan safety envelope with session-wide safety ceilings
    SweepPlan effective_plan = plan;
    effective_plan.safety.max_source_dbm =
        std::min(plan.safety.max_source_dbm, session_limits.max_source_dbm);
    effective_plan.safety.max_drain_current_a =
        std::min(plan.safety.max_drain_current_a, session_limits.max_drain_current_a);
    effective_plan.safety.max_gate_current_a =
        std::min(plan.safety.max_gate_current_a, session_limits.max_gate_current_a);
    effective_plan.safety.max_drain_voltage_v =
        std::min(plan.safety.max_drain_voltage_v, session_limits.max_drain_voltage_v);
    effective_plan.safety.enforce_pinch_off_sequence =
        plan.safety.enforce_pinch_off_sequence || session_limits.enforce_pinch_off_sequence;
    const uint32_t plan_poll = (plan.safety.watchdog_poll_ms > 0U) ? plan.safety.watchdog_poll_ms : 25U;
    const uint32_t sess_poll = (session_limits.watchdog_poll_ms > 0U) ? session_limits.watchdog_poll_ms : 25U;
    effective_plan.safety.watchdog_poll_ms = std::min(plan_poll, sess_poll);

    SweepExecutor executor(std::move(bench), scalar_copy, std::move(vna_cal_copy),
                           abort_token_, event_bus_);
    auto res = executor.execute(effective_plan);
    if (res) {
        std::lock_guard<std::mutex> lock(session_mutex_);
        latest_output_ = res.value();
    }
    return res;
}

std::optional<SweepExecutionOutput> LabSession::latest_output() const {
    std::lock_guard<std::mutex> lock(session_mutex_);
    return latest_output_;
}

bool LabSession::is_sweep_running() const noexcept {
    return sweep_running_.load(std::memory_order_acquire);
}

void LabSession::emergency_abort(std::string reason) noexcept {
    try {
        const std::string final_reason = reason.empty() ? "User emergency abort" : std::move(reason);
        {
            std::lock_guard<std::mutex> lock(abort_mutex_);
            abort_token_.request_abort(final_reason);
        }

        BenchHandles bench{};
        {
            std::lock_guard<std::mutex> lock(session_mutex_);
            bench = BenchHandles::from_instrument_map(instruments_);
        }

        if (bench.source) {
            (void)bench.source->emergency_off();
        }
        if (bench.aux_source) {
            (void)bench.aux_source->emergency_off();
        }
        if (bench.awg) {
            (void)bench.awg->emergency_off();
        }
        if (bench.noise_source) {
            (void)bench.noise_source->emergency_off();
        }
        if (bench.pulse_timing) {
            (void)bench.pulse_timing->emergency_off();
        }
        if (bench.vna) {
            (void)bench.vna->emergency_off();
        }
        bool bias_killed = true;
        if (bench.bias_supply) {
            if (auto r = bench.bias_supply->emergency_off(); !r) {
                bias_killed = false;
            }
        }
        if (bias_killed) {
            std::lock_guard<std::mutex> lock(session_mutex_);
            live_bias_channels_.clear();
        }
        if (bench.wafer_prober) {
            (void)bench.wafer_prober->emergency_off();
        }

        event_bus_.log(LogLevel::Safety, "LabSession", "EMERGENCY ABORT: " + final_reason);
    } catch (...) {
    }
}

void LabSession::reset_abort() {
    {
        std::lock_guard<std::mutex> lock(abort_mutex_);
        abort_token_.reset();
    }
    event_bus_.log(LogLevel::Info, "LabSession", "Abort token reset; bench ready.");
}

bool LabSession::is_aborted() const noexcept {
    return abort_token_.is_aborted();
}

Result<std::vector<BiasReading>> LabSession::read_live_bias(
    const std::vector<int32_t>& channels) const {
    std::shared_ptr<drivers::IBiasSupply> bias;
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        if (const auto it = instruments_.find(Role::BiasSupply); it != instruments_.end()) {
            bias = std::dynamic_pointer_cast<drivers::IBiasSupply>(it->second);
        }
    }

    if (!bias || !bias->is_connected()) {
        return Error::make(ErrorCode::NotConnected,
                           "BiasSupply is not assigned or not connected.",
                           "LabSession::read_live_bias");
    }

    std::vector<int32_t> target_channels = channels;
    if (target_channels.empty()) {
        const int32_t count = std::max<int32_t>(1, bias->capabilities().num_channels);
        target_channels.reserve(static_cast<size_t>(count));
        for (int32_t ch = 1; ch <= count; ++ch) {
            target_channels.push_back(ch);
        }
    }

    std::vector<BiasReading> readings;
    readings.reserve(target_channels.size());
    for (const int32_t ch : target_channels) {
        auto rd = bias->read_channel(ch);
        if (!rd) {
            return rd.error();
        }
        readings.push_back(rd.value());
    }
    return readings;
}

Result<void> LabSession::set_live_bias(const std::vector<BiasChannelConfig>& channels) {
    if (channels.empty()) {
        safe_power_down_bias();
        return Result<void>::success();
    }

    if (sweep_running_.load(std::memory_order_acquire)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Cannot modify live bias while a sweep plan is executing.",
                           "LabSession::set_live_bias");
    }

    BenchHandles bench{};
    SafetyLimits limits{};
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        bench = BenchHandles::from_instrument_map(instruments_);
        limits = safety_limits_;
    }

    SafetyController safety(
        bench.source, bench.bias_supply, bench.pulse_timing,
        limits, abort_token_, event_bus_,
        bench.aux_source, bench.awg, bench.noise_source, bench.vna);

    auto res = safety.power_up_bias(channels);
    if (!res) {
        return res.error();
    }

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        live_bias_channels_ = channels;
    }
    return Result<void>::success();
}

Result<void> LabSession::set_live_bias(int32_t channel,
                                       double voltage_v,
                                       double current_limit_a,
                                       bool enable_output) {
    if (sweep_running_.load(std::memory_order_acquire)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Cannot modify live bias while a sweep plan is executing.",
                           "LabSession::set_live_bias");
    }

    if (channel <= 0 || !std::isfinite(voltage_v) || !std::isfinite(current_limit_a) ||
        !(current_limit_a > 0.0)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid bias channel parameters.",
                           "LabSession::set_live_bias");
    }

    std::shared_ptr<drivers::IBiasSupply> bias;
    SafetyLimits limits{};
    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        if (const auto it = instruments_.find(Role::BiasSupply); it != instruments_.end()) {
            bias = std::dynamic_pointer_cast<drivers::IBiasSupply>(it->second);
        }
        limits = safety_limits_;
    }

    if (!bias || !bias->is_connected()) {
        return Error::make(ErrorCode::NotConnected,
                           "BiasSupply is not assigned or not connected.",
                           "LabSession::set_live_bias");
    }

    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, abort_token_.reason(),
                           "LabSession::set_live_bias");
    }

    if (!(std::isfinite(limits.max_drain_voltage_v) && limits.max_drain_voltage_v >= 0.0) ||
        !(std::isfinite(limits.max_drain_current_a) && limits.max_drain_current_a > 0.0)) {
        const std::string msg =
            "Session SafetyLimits contain non-finite or invalid voltage/current ceilings; failing closed.";
        event_bus_.log(LogLevel::Safety, "LabSession", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg, "LabSession::set_live_bias");
    }

    if (!(std::isfinite(voltage_v) &&
          std::isfinite(limits.max_drain_voltage_v) &&
          std::abs(voltage_v) <= limits.max_drain_voltage_v + 1.0e-6)) {
        const std::string msg =
            "Requested voltage magnitude (" + format_voltage_v(voltage_v) +
            ") exceeds SafetyLimits::max_drain_voltage_v (" +
            format_voltage_v(limits.max_drain_voltage_v) + ").";
        event_bus_.log(LogLevel::Safety, "LabSession", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg, "LabSession::set_live_bias");
    }

    if (!(std::isfinite(current_limit_a) &&
          std::isfinite(limits.max_drain_current_a) &&
          current_limit_a <= limits.max_drain_current_a + 1.0e-6)) {
        const std::string msg =
            "Requested current limit (" + format_current_a(current_limit_a) +
            ") exceeds SafetyLimits::max_drain_current_a (" +
            format_current_a(limits.max_drain_current_a) + ").";
        event_bus_.log(LogLevel::Safety, "LabSession", msg);
        return Error::make(ErrorCode::SafetyInterlock, msg, "LabSession::set_live_bias");
    }

    if (auto r = bias->set_channel(channel, voltage_v, current_limit_a); !r) {
        return r.error();
    }

    // Track enabled channels in live_bias_channels_ BEFORE enabling so teardown tracks mid-call timeouts
    if (enable_output) {
        std::lock_guard<std::mutex> lock(session_mutex_);
        const auto it = std::find_if(
            live_bias_channels_.begin(), live_bias_channels_.end(),
            [channel](const BiasChannelConfig& c) { return c.channel == channel; });
        if (it != live_bias_channels_.end()) {
            it->target_voltage_v = voltage_v;
            it->current_limit_a = current_limit_a;
        } else {
            BiasChannelConfig cfg{};
            cfg.channel = channel;
            cfg.target_voltage_v = voltage_v;
            cfg.current_limit_a = current_limit_a;
            cfg.is_gate = (voltage_v < 0.0);
            cfg.pinch_off_v = cfg.is_gate ? std::min(voltage_v, -4.0) : 0.0;
            live_bias_channels_.push_back(cfg);
        }
    }

    if (auto r = bias->set_output_enable(channel, enable_output); !r) {
        return r.error();
    }

    if (enable_output && abort_token_.is_aborted()) {
        event_bus_.log(LogLevel::Safety, "LabSession",
                       "Abort asserted while enabling live bias CH" + std::to_string(channel) +
                           "; invoking bias emergency_off().");
        if (auto er = bias->emergency_off(); er) {
            std::lock_guard<std::mutex> lock(session_mutex_);
            live_bias_channels_.clear();
        }
        return Error::make(ErrorCode::Aborted, abort_token_.reason(),
                           "LabSession::set_live_bias");
    }

    if (!enable_output) {
        std::lock_guard<std::mutex> lock(session_mutex_);
        live_bias_channels_.erase(
            std::remove_if(live_bias_channels_.begin(), live_bias_channels_.end(),
                           [channel](const BiasChannelConfig& c) { return c.channel == channel; }),
            live_bias_channels_.end());
    }

    event_bus_.log(LogLevel::Info, "LabSession",
                   "Live bias CH" + std::to_string(channel) + " set to " +
                       format_voltage_v(voltage_v) + " / " + format_current_a(current_limit_a) +
                       (enable_output ? " [ENABLED]" : " [DISABLED]"));
    return Result<void>::success();
}

void LabSession::safe_power_down_bias() noexcept {
    try {
        BenchHandles bench{};
        SafetyLimits limits{};
        std::vector<BiasChannelConfig> channels;
        {
            std::lock_guard<std::mutex> lock(session_mutex_);
            bench = BenchHandles::from_instrument_map(instruments_);
            limits = safety_limits_;
            channels = live_bias_channels_;
        }

        // Disable ALL RF emitters and timing triggers first before touching DC bias rails
        if (bench.source) {
            if (auto r = bench.source->set_rf_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "LabSession",
                               "safe_power_down_bias: Source disable failed; invoking emergency_off().");
                (void)bench.source->emergency_off();
            }
        }
        if (bench.aux_source) {
            if (auto r = bench.aux_source->set_rf_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "LabSession",
                               "safe_power_down_bias: AuxSource disable failed; invoking emergency_off().");
                (void)bench.aux_source->emergency_off();
            }
        }
        if (bench.awg) {
            if (auto r = bench.awg->set_awg_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "LabSession",
                               "safe_power_down_bias: AWG disable failed; invoking emergency_off().");
                (void)bench.awg->emergency_off();
            }
        }
        if (bench.noise_source) {
            if (auto r = bench.noise_source->set_enr_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "LabSession",
                               "safe_power_down_bias: NoiseSource disable failed; invoking emergency_off().");
                (void)bench.noise_source->emergency_off();
            }
        }
        if (bench.pulse_timing) {
            if (auto r = bench.pulse_timing->set_trigger_enable(false); !r) {
                event_bus_.log(LogLevel::Safety, "LabSession",
                               "safe_power_down_bias: PulseTiming disable failed; invoking emergency_off().");
                (void)bench.pulse_timing->emergency_off();
            }
        }

        if (!bench.bias_supply) {
            std::lock_guard<std::mutex> lock(session_mutex_);
            live_bias_channels_.clear();
            return;
        }

        bool shutdown_ok = true;

        if (channels.empty()) {
            const int32_t count = std::max<int32_t>(1, bench.bias_supply->capabilities().num_channels);
            // Iterate descending so Drain (CH2) ALWAYS turns off BEFORE Gate (CH1)
            for (int32_t ch = std::max<int32_t>(2, count); ch >= 1; --ch) {
                if (auto r = bench.bias_supply->set_output_enable(ch, false); !r) {
                    shutdown_ok = false;
                }
            }
            if (!shutdown_ok) {
                (void)bench.bias_supply->emergency_off();
            }
            return;
        }

        const bool supports_pulsed_bias = bench.bias_supply->capabilities().supports_pulse;

        // Exact GaN/GaAs reverse sequence: Gate to pinch-off -> Drain to 0 V & OFF -> Gate OFF
        if (limits.enforce_pinch_off_sequence) {
            for (const auto& ch : channels) {
                if (ch.is_gate) {
                    const double pinch_v = std::isfinite(ch.pinch_off_v) ? ch.pinch_off_v : -4.0;
                    if (auto r = bench.bias_supply->set_channel(ch.channel, pinch_v, ch.current_limit_a); !r) {
                        shutdown_ok = false;
                    }
                }
            }
        }
        for (const auto& ch : channels) {
            if (!ch.is_gate) {
                if (supports_pulsed_bias) {
                    (void)bench.bias_supply->configure_pulsed_bias(
                        ch.channel, 0.0, 0.0, 100.0e-6, 25.0e-6, 0.0, false);
                }
                if (auto r = bench.bias_supply->set_channel(ch.channel, 0.0, ch.current_limit_a); !r) {
                    shutdown_ok = false;
                }
                if (auto r = bench.bias_supply->set_output_enable(ch.channel, false); !r) {
                    shutdown_ok = false;
                }
            }
        }
        for (const auto& ch : channels) {
            if (ch.is_gate) {
                if (auto r = bench.bias_supply->set_output_enable(ch.channel, false); !r) {
                    shutdown_ok = false;
                }
                if (auto r = bench.bias_supply->set_channel(ch.channel, 0.0, ch.current_limit_a); !r) {
                    shutdown_ok = false;
                }
            }
        }

        if (!shutdown_ok) {
            event_bus_.log(LogLevel::Safety, "LabSession",
                           "safe_power_down_bias encountered bias command error(s); invoking emergency_off().");
            if (auto r = bench.bias_supply->emergency_off(); r) {
                shutdown_ok = true;
            }
        }

        if (shutdown_ok) {
            std::lock_guard<std::mutex> lock(session_mutex_);
            live_bias_channels_.clear();
        }
    } catch (...) {
    }
}

std::vector<transport::WireTraceEntry> LabSession::recent_wire_traces(size_t max_count) const {
    return wire_traces_->recent(max_count);
}

void LabSession::clear_wire_traces() {
    wire_traces_->clear();
}

} // namespace rflab::engine
