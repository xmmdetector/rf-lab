#include "drivers_internal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rflab::drivers {

namespace {

using Vars = std::unordered_map<std::string, std::string>;

[[nodiscard]] std::string format_en(bool enabled) {
    return enabled ? "ON" : "OFF";
}

[[nodiscard]] std::string format_en_num(bool enabled) {
    return enabled ? "1" : "0";
}

[[nodiscard]] std::string format_tsp_channel(int32_t ch) {
    return (ch <= 1) ? "a" : "b";
}

[[nodiscard]] Result<void> add_double_var(Vars& vars, const std::string& key, double val) {
    auto s = internal::format_scpi_double(val);
    if (!s) {
        return s.error();
    }
    vars[key] = std::move(s.value());
    return Result<void>::success();
}

[[nodiscard]] bool is_scpi_no_error(std::string_view resp) noexcept {
    std::string_view t = internal::trim_ascii(resp);
    if (t.empty()) {
        return true;
    }
    bool quoted = false;
    if (t.front() == '"' || t.front() == '\'') {
        quoted = true;
        t.remove_prefix(1);
        t = internal::trim_ascii(t);
    }
    if (!t.empty() && (t.front() == '+' || t.front() == '-')) {
        t.remove_prefix(1);
    }
    size_t digits = 0;
    bool all_zero = true;
    while (digits < t.size() && t[digits] >= '0' && t[digits] <= '9') {
        if (t[digits] != '0') {
            all_zero = false;
        }
        ++digits;
    }
    if (digits == 0) {
        return false;
    }
    t.remove_prefix(digits);
    if (quoted && !t.empty() && (t.front() == '"' || t.front() == '\'')) {
        t.remove_prefix(1);
    }
    t = internal::trim_ascii(t);
    if (!t.empty() && t.front() != ',' && t.front() != ';') {
        return false;
    }
    return all_zero;
}

class ScpiProfileDriver final : public IRfSource,
                                public IPowerSensor,
                                public IBiasSupply,
                                public IPulseTiming,
                                public IVna,
                                public ISpectrumAnalyzer,
                                public ISwitchMatrix,
                                public INoiseSource,
                                public IOscilloscope,
                                public IAwg,
                                public ILoadPullTuner,
                                public IWaferProber {
public:
    ScpiProfileDriver(
        DriverProfile profile,
        std::string resource_address,
        uint32_t timeout_ms,
        std::unique_ptr<transport::ITransport> transport)
        : profile_(std::move(profile)),
          resource_address_(std::move(resource_address)),
          timeout_ms_(timeout_ms),
          capabilities_(profile_.capabilities),
          transport_(std::move(transport)) {}

    ~ScpiProfileDriver() override {
        disconnect();
    }

    // -------------------------------------------------------------------------
    // IInstrument
    // -------------------------------------------------------------------------

    [[nodiscard]] std::string profile_id() const override {
        return profile_.profile_id;
    }

    [[nodiscard]] std::string resource_address() const override {
        return resource_address_;
    }

    [[nodiscard]] InstrumentCapabilities capabilities() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return capabilities_;
    }

    Result<void> connect() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (transport_ == nullptr) {
            return Error::make(ErrorCode::InternalError, "Transport is null", resource_address_);
        }
        if (transport_->is_connected()) {
            return Result<void>::success();
        }
        if (trace_cb_) {
            transport_->set_trace_callback(trace_cb_);
        }
        auto cres = transport_->connect();
        if (!cres) {
            return cres;
        }

        for (const auto& cmd : profile_.init_commands) {
            const std::string_view trimmed = internal::trim_ascii(cmd);
            if (trimmed.empty()) {
                continue;
            }
            auto wres = transport_->write(internal::apply_eol(std::string(trimmed), profile_.quirks));
            if (!wres) {
                transport_->disconnect();
                return wres;
            }
        }
        if (profile_.quirks.use_opc_sync && is_scpi_dialect()) {
            (void)transport_->wait_opc(timeout_ms_);
        }
        if (profile_.quirks.drain_error_queue && is_scpi_dialect()) {
            (void)drain_error_queue_locked();
        }

        if (profile_.quirks.probe_opt_on_connect) {
            (void)query_and_apply_options_locked();
        }
        if (profile_.quirks.probe_min_max_on_connect) {
            (void)probe_live_capabilities_locked();
        }
        return Result<void>::success();
    }

    void disconnect() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (transport_ != nullptr) {
            transport_->disconnect();
        }
        capabilities_ = profile_.capabilities;
        probed_freq_range_.reset();
        probed_power_range_.reset();
        bias_outputs_.clear();
        bias_current_limits_.clear();
        sa_start_hz_ = 0.0;
        sa_stop_hz_ = 0.0;
        sa_span_configured_ = false;
        vna_num_points_ = 0;
        scope_sample_rate_hz_ = 1.0e9;
        scope_num_samples_ = 1024;
        scope_configured_ = false;
    }

    [[nodiscard]] bool is_connected() const noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        return transport_ != nullptr && transport_->is_connected();
    }

    Result<std::string> identify() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string cmd = lookup_cmd("identify", "*IDN?");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "Identify command disabled in profile", resource_address_);
        }
        return transport_->query(internal::apply_eol(cmd, profile_.quirks));
    }

    Result<void> reset() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string cmd = lookup_cmd("reset", "*RST");
        if (cmd.empty()) {
            return Result<void>::success();
        }
        auto res = write_and_sync_locked(cmd);
        if (res) {
            bias_outputs_.clear();
            bias_current_limits_.clear();
        }
        return res;
    }

    Result<void> emergency_off() override {
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (transport_ == nullptr || !transport_->is_connected()) {
                return Error::make(ErrorCode::NotConnected, "Instrument not connected", resource_address_);
            }

            Result<void> first_err = Result<void>::success();
            auto record_err = [&first_err](const Result<void>& r) {
                if (!r && first_err.ok()) {
                    first_err = r;
                }
            };

            bool rf_off_sent = false;
            if (internal::has_role(capabilities_, Role::Source) ||
                internal::has_role(capabilities_, Role::AuxSource)) {
                const std::string rf_off = internal::render_command(
                    lookup_cmd("set_rf_enable", ":OUTP {en}"),
                    {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                if (!rf_off.empty()) {
                    record_err(transport_->write(internal::apply_eol(rf_off, profile_.quirks)));
                    rf_off_sent = true;
                }
                if (capabilities_.supports_pulse) {
                    const std::string pm_off = internal::render_command(
                        lookup_cmd("set_pulse_enable", ":SOUR:PULM:STAT {en}"),
                        {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                    if (!pm_off.empty()) {
                        record_err(transport_->write(internal::apply_eol(pm_off, profile_.quirks)));
                    }
                }
            }

            if (internal::has_role(capabilities_, Role::Vna) && !rf_off_sent) {
                const std::string vna_off = internal::render_command(
                    lookup_cmd("vna_rf_enable", lookup_cmd("set_rf_enable", ":OUTP {en}")),
                    {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                if (!vna_off.empty()) {
                    record_err(transport_->write(internal::apply_eol(vna_off, profile_.quirks)));
                }
            }

            if (internal::has_role(capabilities_, Role::BiasSupply)) {
                int32_t max_ch = std::max(1, capabilities_.num_channels);
                for (const auto& [ch_idx, _] : bias_outputs_) {
                    if (ch_idx > max_ch) {
                        max_ch = ch_idx;
                    }
                }
                const std::string tmpl = lookup_cmd("bias_set_enable", ":OUTP{ch} {en}");
                if (!tmpl.empty()) {
                    // Disable highest channel first (Drain before Gate) for safe GaN/GaAs pinch-off
                    for (int32_t ch = max_ch; ch >= 1; --ch) {
                        const std::string cmd = internal::render_command(
                            tmpl,
                            {{"ch", std::to_string(ch)},
                             {"ch_tsp", format_tsp_channel(ch)},
                             {"en", "OFF"},
                             {"en_num", "0"},
                             {"en_bool", "false"}});
                        auto wres = transport_->write(internal::apply_eol(cmd, profile_.quirks));
                        if (wres) {
                            bias_outputs_[ch] = false;
                        } else {
                            record_err(wres);
                        }
                    }
                }
            }

            if (internal::has_role(capabilities_, Role::PulseTiming)) {
                const std::string_view fallback =
                    (capabilities_.num_channels >= 3) ? ":OUTP1 {en};:OUTP2 {en};:OUTP3 {en}"
                                                      : ":OUTP1 {en};:OUTP2 {en}";
                const std::string tmpl = lookup_cmd("timing_enable", fallback);
                if (!tmpl.empty()) {
                    const std::string cmd = internal::render_command(
                        tmpl, {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                    record_err(transport_->write(internal::apply_eol(cmd, profile_.quirks)));
                }
            }

            if (internal::has_role(capabilities_, Role::SwitchMatrix)) {
                const std::string cmd = lookup_cmd("sw_open_all", ":ROUT:OPEN:ALL");
                if (!cmd.empty()) {
                    record_err(transport_->write(internal::apply_eol(cmd, profile_.quirks)));
                }
            }

            if (internal::has_role(capabilities_, Role::NoiseSource)) {
                const std::string tmpl = lookup_cmd("ns_set_enable", ":SOUR:NOIS:STAT {en}");
                if (!tmpl.empty()) {
                    const std::string cmd = internal::render_command(
                        tmpl, {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                    record_err(transport_->write(internal::apply_eol(cmd, profile_.quirks)));
                }
            }

            if (internal::has_role(capabilities_, Role::Awg)) {
                const std::string tmpl = lookup_cmd("awg_enable", ":OUTP {en}");
                if (!tmpl.empty()) {
                    const std::string cmd = internal::render_command(
                        tmpl, {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                    record_err(transport_->write(internal::apply_eol(cmd, profile_.quirks)));
                }
            }

            if (internal::has_role(capabilities_, Role::WaferProber)) {
                const std::string tmpl = lookup_cmd("prober_contact", ":PROB:CHUC {en}");
                if (!tmpl.empty()) {
                    const std::string cmd = internal::render_command(
                        tmpl, {{"en", "OFF"}, {"en_num", "0"}, {"en_bool", "false"}});
                    record_err(transport_->write(internal::apply_eol(cmd, profile_.quirks)));
                }
            }

            return first_err;
        } catch (const std::exception& ex) {
            return Error::make(ErrorCode::InternalError,
                               std::string("emergency_off exception: ") + ex.what(),
                               resource_address_);
        } catch (...) {
            return Error::make(ErrorCode::InternalError,
                               "emergency_off unknown exception",
                               resource_address_);
        }
    }

    Result<std::vector<std::string>> installed_options() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        return query_and_apply_options_locked();
    }

    Result<void> probe_live_capabilities() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        return probe_live_capabilities_locked();
    }

    void set_wire_trace_callback(transport::WireTraceCallback cb) override {
        std::lock_guard<std::mutex> lock(mutex_);
        trace_cb_ = std::move(cb);
        if (transport_ != nullptr) {
            transport_->set_trace_callback(trace_cb_);
        }
    }

    // -------------------------------------------------------------------------
    // IRfSource
    // -------------------------------------------------------------------------

    Result<void> set_frequency_hz(double hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        Vars vars;
        if (auto r = add_double_var(vars, "hz", hz); !r) {
            return r;
        }
        // Choose source or sensor command depending on declared roles.
        if (internal::has_role(capabilities_, Role::Source) ||
            (!internal::has_role(capabilities_, Role::PinSensor) &&
             !internal::has_role(capabilities_, Role::PoutSensor))) {
            const std::string tmpl = lookup_cmd("set_freq", ":SOUR:FREQ {hz}");
            if (tmpl.empty()) {
                return Error::make(ErrorCode::CapabilityBlocked, "set_freq command not supported", resource_address_);
            }
            return write_and_sync_locked(internal::render_command(tmpl, vars));
        }

        const std::string tmpl = lookup_cmd("sensor_set_freq", ":SENS:FREQ {hz}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sensor_set_freq command not supported", resource_address_);
        }
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<void> set_power_dbm(double dbm) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        Vars vars;
        if (auto r = add_double_var(vars, "dbm", dbm); !r) {
            return r;
        }
        const std::string tmpl = lookup_cmd("set_power", ":SOUR:POW {dbm}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "set_power command not supported", resource_address_);
        }
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<void> set_rf_enable(bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const Vars vars{
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"en_bool", enabled ? "true" : "false"}
        };
        const std::string tmpl = lookup_cmd("set_rf_enable", ":OUTP {en}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "set_rf_enable command not supported", resource_address_);
        }
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<void> configure_pulse(double period_s, double width_s, double delay_s,
                                 bool enabled, bool ext_trigger) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        Vars vars{
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"en_bool", enabled ? "true" : "false"},
            {"trig_src", ext_trigger ? "EXT" : "INT"}
        };
        if (auto r = add_double_var(vars, "period", period_s); !r) return r;
        if (auto r = add_double_var(vars, "width", width_s); !r) return r;
        if (auto r = add_double_var(vars, "delay", delay_s); !r) return r;

        const std::string src_tmpl = lookup_cmd("set_pulse_source", ":SOUR:PULM:SOUR {trig_src}");
        if (!src_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(src_tmpl, vars)); !r) return r;
        }
        if (!ext_trigger) {
            const std::string per_tmpl = lookup_cmd("set_pulse_period", ":SOUR:PULM:INT:PER {period}");
            if (!per_tmpl.empty()) {
                if (auto r = write_and_sync_locked(internal::render_command(per_tmpl, vars)); !r) return r;
            }
            const std::string wid_tmpl = lookup_cmd("set_pulse_width", ":SOUR:PULM:INT:PWID {width}");
            if (!wid_tmpl.empty()) {
                if (auto r = write_and_sync_locked(internal::render_command(wid_tmpl, vars)); !r) return r;
            }
            const std::string del_tmpl = lookup_cmd("set_pulse_delay", ":SOUR:PULM:INT:DEL {delay}");
            if (!del_tmpl.empty()) {
                if (auto r = write_and_sync_locked(internal::render_command(del_tmpl, vars)); !r) return r;
            }
        }
        const std::string en_tmpl = lookup_cmd("set_pulse_enable", ":SOUR:PULM:STAT {en}");
        if (en_tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "set_pulse_enable command not supported", resource_address_);
        }
        return write_and_sync_locked(internal::render_command(en_tmpl, vars));
    }

    Result<double> get_frequency_hz() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string cmd = lookup_cmd("get_freq", ":SOUR:FREQ?");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "get_freq command not supported", resource_address_);
        }
        return query_scalar_locked(cmd);
    }

    Result<double> get_power_dbm() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string cmd = lookup_cmd("get_power", ":SOUR:POW?");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "get_power command not supported", resource_address_);
        }
        return query_scalar_locked(cmd);
    }

    // -------------------------------------------------------------------------
    // IPowerSensor
    // -------------------------------------------------------------------------

    Result<void> configure_pulsed_gate(double delay_s, double width_s,
                                       bool enabled, bool ext_trigger) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        Vars vars{
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"trig_src", ext_trigger ? "EXT" : "IMM"}
        };
        if (auto r = add_double_var(vars, "delay", delay_s); !r) return r;
        if (auto r = add_double_var(vars, "width", width_s); !r) return r;

        const std::string trig_tmpl = lookup_cmd("sensor_trig_source", ":TRIG:SOUR {trig_src}");
        if (!trig_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(trig_tmpl, vars)); !r) return r;
        }
        if (enabled) {
            const std::string del_tmpl = lookup_cmd("sensor_gate_delay", ":SENS:SWE:OFFS:TIME {delay}");
            if (!del_tmpl.empty()) {
                if (auto r = write_and_sync_locked(internal::render_command(del_tmpl, vars)); !r) return r;
            }
            const std::string wid_tmpl = lookup_cmd("sensor_gate_width", ":SENS:SWE:TIME {width}");
            if (!wid_tmpl.empty()) {
                if (auto r = write_and_sync_locked(internal::render_command(wid_tmpl, vars)); !r) return r;
            }
        }
        return Result<void>::success();
    }

    Result<void> zero_and_calibrate() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string cmd = lookup_cmd("sensor_zero_cal", ":CAL:ZERO:AUTO ONCE");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sensor_zero_cal command not supported", resource_address_);
        }
        return write_and_sync_locked(cmd);
    }

    Result<double> measure_power_dbm() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (profile_.quirks.init_cont_off_before_fetch) {
            const std::string ic_tmpl = lookup_cmd("sensor_init_cont", ":INIT:CONT {en}");
            if (!ic_tmpl.empty()) {
                if (auto r = transport_->write(internal::apply_eol(
                        internal::render_command(ic_tmpl, {{"en", "OFF"}, {"en_num", "0"}}),
                        profile_.quirks)); !r) {
                    return r.error();
                }
            }
            const std::string init_cmd = lookup_cmd("sensor_init", ":INIT:IMM");
            if (!init_cmd.empty()) {
                if (auto r = write_and_sync_locked(init_cmd); !r) {
                    return r.error();
                }
            }
        } else if (profile_.quirks.settling_delay_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(profile_.quirks.settling_delay_ms));
        }

        const std::string fetch_cmd = lookup_cmd("sensor_fetch", ":FETC?");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sensor_fetch command not supported", resource_address_);
        }
        return query_scalar_locked(fetch_cmd);
    }

    // -------------------------------------------------------------------------
    // IBiasSupply
    // -------------------------------------------------------------------------

    Result<void> set_channel(int32_t channel, double voltage_v, double current_limit_a) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        Vars vars{
            {"ch", std::to_string(channel)},
            {"ch_tsp", format_tsp_channel(channel)}
        };
        if (auto r = add_double_var(vars, "v", voltage_v); !r) return r;
        if (auto r = add_double_var(vars, "ilim", current_limit_a); !r) return r;

        const std::string ilim_tmpl = lookup_cmd("bias_set_current_limit", ":SOUR{ch}:CURR:LIM {ilim}");
        if (!ilim_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(ilim_tmpl, vars)); !r) return r;
        }
        const std::string v_tmpl = lookup_cmd("bias_set_voltage", ":SOUR{ch}:VOLT {v}");
        if (v_tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "bias_set_voltage command not supported", resource_address_);
        }
        if (auto r = write_and_sync_locked(internal::render_command(v_tmpl, vars)); !r) return r;

        bias_current_limits_[channel] = current_limit_a;
        return Result<void>::success();
    }

    Result<void> set_output_enable(int32_t channel, bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const Vars vars{
            {"ch", std::to_string(channel)},
            {"ch_tsp", format_tsp_channel(channel)},
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"en_bool", enabled ? "true" : "false"}
        };
        const std::string tmpl = lookup_cmd("bias_set_enable", ":OUTP{ch} {en}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "bias_set_enable command not supported", resource_address_);
        }
        auto r = write_and_sync_locked(internal::render_command(tmpl, vars));
        if (r) {
            bias_outputs_[channel] = enabled;
        }
        return r;
    }

    Result<BiasReading> read_channel(int32_t channel) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const Vars vars{
            {"ch", std::to_string(channel)},
            {"ch_tsp", format_tsp_channel(channel)}
        };
        const std::string v_tmpl = lookup_cmd("bias_meas_voltage", ":MEAS{ch}:VOLT?");
        const std::string i_tmpl = lookup_cmd("bias_meas_current", ":MEAS{ch}:CURR?");
        if (v_tmpl.empty() || i_tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "bias measurement commands not supported", resource_address_);
        }
        auto v_res = query_scalar_locked(internal::render_command(v_tmpl, vars));
        if (!v_res) {
            return v_res.error();
        }
        auto i_res = query_scalar_locked(internal::render_command(i_tmpl, vars));
        if (!i_res) {
            return i_res.error();
        }

        BiasReading reading;
        reading.channel = channel;
        reading.voltage_v = v_res.value();
        reading.current_a = i_res.value();
        if (const auto it = bias_outputs_.find(channel); it != bias_outputs_.end()) {
            reading.output_enabled = it->second;
        }
        if (const auto it = bias_current_limits_.find(channel);
            it != bias_current_limits_.end() && it->second > 0.0) {
            reading.in_compliance = std::abs(reading.current_a) >= (0.99 * it->second);
        }
        return reading;
    }

    Result<void> configure_pulsed_bias(int32_t channel, double base_v, double pulse_v,
                                       double period_s, double width_s, double delay_s,
                                       bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        if (!std::isfinite(period_s) || !std::isfinite(width_s) ||
            width_s <= 0.0 || period_s < width_s) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Invalid pulsed bias timing: require width_s > 0 and period_s >= width_s",
                               resource_address_);
        }
        const std::string tmpl = lookup_cmd(
            "bias_pulse_config",
            ":SOUR{ch}:PULS {base_v},{pulse_v},{period},{width},{delay},{en}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "bias_pulse_config command not supported", resource_address_);
        }
        Vars vars{
            {"ch", std::to_string(channel)},
            {"ch_tsp", format_tsp_channel(channel)},
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"en_bool", enabled ? "true" : "false"}
        };
        if (auto r = add_double_var(vars, "base_v", base_v); !r) return r;
        if (auto r = add_double_var(vars, "pulse_v", pulse_v); !r) return r;
        if (auto r = add_double_var(vars, "period", period_s); !r) return r;
        if (auto r = add_double_var(vars, "width", width_s); !r) return r;
        if (auto r = add_double_var(vars, "toff", period_s - width_s); !r) return r;
        if (auto r = add_double_var(vars, "delay", delay_s); !r) return r;

        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    // -------------------------------------------------------------------------
    // IPulseTiming
    // -------------------------------------------------------------------------

    Result<void> configure_timing(const PulseTimingPlan& plan) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        Vars pvars;
        if (auto r = add_double_var(pvars, "period", plan.period_s); !r) return r;
        const std::string per_tmpl = lookup_cmd("timing_period", ":PULS:PER {period}");
        if (!per_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(per_tmpl, pvars)); !r) return r;
        }

        auto write_ch = [&](const char* key, const char* fallback, double delay_s, double width_s) -> Result<void> {
            const std::string tmpl = lookup_cmd(key, fallback);
            if (tmpl.empty()) {
                return Result<void>::success();
            }
            Vars v;
            if (auto r = add_double_var(v, "delay", delay_s); !r) return r;
            if (auto r = add_double_var(v, "width", width_s); !r) return r;
            return write_and_sync_locked(internal::render_command(tmpl, v));
        };

        if (auto r = write_ch("timing_ch1", ":PULS:DEL1 {delay};:PULS:WIDT1 {width}",
                              plan.drain_delay_s, plan.drain_width_s); !r) {
            return r;
        }
        if (auto r = write_ch("timing_ch2", ":PULS:DEL2 {delay};:PULS:WIDT2 {width}",
                              plan.rf_delay_s, plan.rf_width_s); !r) {
            return r;
        }
        if (auto r = write_ch("timing_ch3", ":PULS:DEL3 {delay};:PULS:WIDT3 {width}",
                              plan.sensor_gate_delay_s, plan.sensor_gate_width_s); !r) {
            return r;
        }
        return Result<void>::success();
    }

    Result<void> set_trigger_enable(bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string_view fallback =
            (capabilities_.num_channels >= 3) ? ":OUTP1 {en};:OUTP2 {en};:OUTP3 {en}"
                                              : ":OUTP1 {en};:OUTP2 {en}";
        const std::string tmpl = lookup_cmd("timing_enable", fallback);
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "timing_enable command not supported", resource_address_);
        }
        const Vars vars{{"en", format_en(enabled)}, {"en_num", format_en_num(enabled)}};
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<void> software_trigger() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string cmd = lookup_cmd("timing_sw_trig", "*TRG");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "timing_sw_trig command not supported", resource_address_);
        }
        return write_and_sync_locked(cmd);
    }

    // -------------------------------------------------------------------------
    // IVna
    // -------------------------------------------------------------------------

    Result<void> configure_sweep(double start_hz, double stop_hz, int32_t num_points,
                                 double if_bw_hz, double power_dbm) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        if (num_points < 1 || stop_hz < start_hz) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid VNA sweep parameters", resource_address_);
        }
        Vars vars{{"points", std::to_string(num_points)}};
        if (auto r = add_double_var(vars, "start_hz", start_hz); !r) return r;
        if (auto r = add_double_var(vars, "stop_hz", stop_hz); !r) return r;
        if (auto r = add_double_var(vars, "ifbw", if_bw_hz); !r) return r;
        if (auto r = add_double_var(vars, "dbm", power_dbm); !r) return r;

        auto send_opt = [&](const char* key, const char* fallback) -> Result<void> {
            const std::string tmpl = lookup_cmd(key, fallback);
            if (tmpl.empty()) {
                return Result<void>::success();
            }
            return write_and_sync_locked(internal::render_command(tmpl, vars));
        };
        if (auto r = send_opt("vna_start", ":SENS:FREQ:STAR {start_hz}"); !r) return r;
        if (auto r = send_opt("vna_stop", ":SENS:FREQ:STOP {stop_hz}"); !r) return r;
        if (auto r = send_opt("vna_points", ":SENS:SWE:POIN {points}"); !r) return r;
        if (auto r = send_opt("vna_ifbw", ":SENS:BAND {ifbw}"); !r) return r;
        if (auto r = send_opt("vna_power", ":SOUR:POW {dbm}"); !r) return r;
        vna_num_points_ = num_points;
        return Result<void>::success();
    }

    Result<std::vector<VnaPoint>> measure_s_parameters() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (auto r = prepare_trace_acquisition_locked("vna_init_cont", ":INIT:CONT {en}",
                                                      "vna_init", ":INIT:IMM"); !r) {
            return r.error();
        }
        const std::string fetch_cmd = lookup_cmd("vna_fetch_s2p", ":CALC:DATA:S2P?");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "vna_fetch_s2p command not supported", resource_address_);
        }
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        const auto& v = data.value();
        if (v.size() < 9 || (v.size() % 9) != 0) {
            return Error::make(ErrorCode::ParseError,
                               "Expected S2P trace length divisible by 9 (f,re11,im11,re21,im21,re12,im12,re22,im22), got " +
                                   std::to_string(v.size()),
                               resource_address_);
        }

        const size_t n = v.size() / 9;
        std::vector<VnaPoint> points;
        points.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const size_t base = i * 9;
            points.push_back(VnaPoint{
                v[base + 0],
                Complex{v[base + 1], v[base + 2]},
                Complex{v[base + 3], v[base + 4]},
                Complex{v[base + 5], v[base + 6]},
                Complex{v[base + 7], v[base + 8]}
            });
        }
        return points;
    }

    Result<std::vector<Complex>> measure_single_port_s11() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (auto r = prepare_trace_acquisition_locked("vna_init_cont", ":INIT:CONT {en}",
                                                      "vna_init", ":INIT:IMM"); !r) {
            return r.error();
        }
        const std::string fetch_cmd = lookup_cmd("vna_fetch_s11", ":CALC:DATA? S11");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "vna_fetch_s11 command not supported", resource_address_);
        }
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        const auto& v = data.value();
        if (v.size() < 2 || (v.size() % 2) != 0) {
            return Error::make(ErrorCode::ParseError,
                               "Expected S11 complex trace with even element count, got " +
                                   std::to_string(v.size()),
                               resource_address_);
        }
        const size_t n = v.size() / 2;
        std::vector<Complex> s11;
        s11.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            s11.emplace_back(v[2 * i], v[2 * i + 1]);
        }
        return s11;
    }

    Result<std::vector<std::array<Complex, 16>>> measure_4port_s_parameters() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (auto r = prepare_trace_acquisition_locked("vna_init_cont", ":INIT:CONT {en}",
                                                      "vna_init", ":INIT:IMM"); !r) {
            return r.error();
        }
        const std::string fetch_cmd = lookup_cmd("vna_fetch_s4p", ":CALC:DATA:S4P?");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "vna_fetch_s4p command not supported", resource_address_);
        }
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        const auto& v = data.value();

        size_t stride = 0;
        size_t complex_offset = 0;
        if (vna_num_points_ > 0 && v.size() == static_cast<size_t>(vna_num_points_) * 33U) {
            stride = 33U;
            complex_offset = 1U;
        } else if (vna_num_points_ > 0 && v.size() == static_cast<size_t>(vna_num_points_) * 32U) {
            stride = 32U;
            complex_offset = 0U;
        } else if (v.size() >= 33U && (v.size() % 33U) == 0U) {
            stride = 33U;
            complex_offset = 1U;
        } else if (v.size() >= 32U && (v.size() % 32U) == 0U) {
            stride = 32U;
            complex_offset = 0U;
        } else {
            return Error::make(
                ErrorCode::ParseError,
                "Expected S4P trace length divisible by 33 (f + 16 complex) or 32 (16 complex), got " +
                    std::to_string(v.size()),
                resource_address_);
        }

        const size_t n = v.size() / stride;
        std::vector<std::array<Complex, 16>> matrices;
        matrices.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const size_t base = i * stride + complex_offset;
            std::array<Complex, 16> m{};
            for (size_t k = 0; k < 16U; ++k) {
                m[k] = Complex{v[base + 2U * k], v[base + 2U * k + 1U]};
            }
            matrices.push_back(m);
        }
        return matrices;
    }

    // -------------------------------------------------------------------------
    // ISpectrumAnalyzer
    // -------------------------------------------------------------------------

    Result<void> configure_span(double start_hz, double stop_hz, double rbw_hz,
                                int32_t num_points) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        if (num_points < 2 || stop_hz < start_hz) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid spectrum analyzer span parameters", resource_address_);
        }
        Vars vars{{"points", std::to_string(num_points)}};
        if (auto r = add_double_var(vars, "start_hz", start_hz); !r) return r;
        if (auto r = add_double_var(vars, "stop_hz", stop_hz); !r) return r;
        if (auto r = add_double_var(vars, "rbw", rbw_hz); !r) return r;

        auto send_opt = [&](const char* key, const char* fallback) -> Result<void> {
            const std::string tmpl = lookup_cmd(key, fallback);
            if (tmpl.empty()) {
                return Result<void>::success();
            }
            return write_and_sync_locked(internal::render_command(tmpl, vars));
        };
        if (auto r = send_opt("sa_start", ":SENS:FREQ:STAR {start_hz}"); !r) return r;
        if (auto r = send_opt("sa_stop", ":SENS:FREQ:STOP {stop_hz}"); !r) return r;
        if (auto r = send_opt("sa_rbw", ":SENS:BAND:RES {rbw}"); !r) return r;
        if (auto r = send_opt("sa_points", ":SENS:SWE:POIN {points}"); !r) return r;

        sa_start_hz_ = start_hz;
        sa_stop_hz_ = stop_hz;
        sa_span_configured_ = true;
        return Result<void>::success();
    }

    Result<std::pair<std::vector<double>, std::vector<double>>> capture_trace() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (auto r = prepare_trace_acquisition_locked("sa_init_cont", ":INIT:CONT {en}",
                                                      "sa_init", ":INIT:IMM"); !r) {
            return r.error();
        }
        const std::string fetch_cmd = lookup_cmd("sa_fetch_trace", ":TRAC:DATA? TRACE1");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sa_fetch_trace command not supported", resource_address_);
        }
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        std::vector<double> powers = std::move(data.value());
        if (powers.empty()) {
            return Error::make(ErrorCode::ParseError, "Spectrum analyzer returned empty trace", resource_address_);
        }

        double start_hz = sa_start_hz_;
        double stop_hz = sa_stop_hz_;
        if (!sa_span_configured_) {
            const auto qstart = query_scalar_locked(lookup_cmd("sa_start_query", ":SENS:FREQ:STAR?"));
            const auto qstop = query_scalar_locked(lookup_cmd("sa_stop_query", ":SENS:FREQ:STOP?"));
            if (qstart && qstop && qstop.value() >= qstart.value()) {
                start_hz = qstart.value();
                stop_hz = qstop.value();
            }
        }

        std::vector<double> freqs;
        freqs.reserve(powers.size());
        if (powers.size() == 1) {
            freqs.push_back(start_hz);
        } else {
            const double step = (stop_hz - start_hz) / static_cast<double>(powers.size() - 1);
            for (size_t i = 0; i < powers.size(); ++i) {
                freqs.push_back(start_hz + step * static_cast<double>(i));
            }
        }
        return std::pair<std::vector<double>, std::vector<double>>{std::move(freqs), std::move(powers)};
    }

    Result<std::pair<std::vector<double>, std::vector<double>>> capture_phase_noise(
        double carrier_hz, double start_offset_hz, double stop_offset_hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (!std::isfinite(carrier_hz) || carrier_hz <= 0.0 ||
            !std::isfinite(start_offset_hz) || start_offset_hz <= 0.0 ||
            !std::isfinite(stop_offset_hz) || stop_offset_hz < start_offset_hz) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid phase noise capture parameters", resource_address_);
        }
        Vars vars;
        if (auto r = add_double_var(vars, "hz", carrier_hz); !r) return r.error();
        if (auto r = add_double_var(vars, "start_hz", start_offset_hz); !r) return r.error();
        if (auto r = add_double_var(vars, "stop_hz", stop_offset_hz); !r) return r.error();

        const std::string cfg_tmpl = lookup_cmd(
            "sa_pn_config",
            ":SENS:LPL:FREQ:CARR {hz};:SENS:LPL:FREQ:OFFS:STAR {start_hz};:SENS:LPL:FREQ:OFFS:STOP {stop_hz}");
        if (!cfg_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(cfg_tmpl, vars)); !r) {
                return r.error();
            }
        }
        const std::string fetch_cmd = lookup_cmd("sa_pn_fetch", ":TRAC:LPL:DATA?");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sa_pn_fetch command not supported", resource_address_);
        }
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        const auto& v = data.value();
        if (v.size() < 2U || (v.size() % 2U) != 0U) {
            return Error::make(ErrorCode::ParseError,
                               "Expected phase noise trace with even (offset_hz,dbc_hz) pairs, got " +
                                   std::to_string(v.size()),
                               resource_address_);
        }
        const size_t n = v.size() / 2U;
        std::vector<double> offsets;
        std::vector<double> dbc_hz;
        offsets.reserve(n);
        dbc_hz.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            offsets.push_back(v[2U * i]);
            dbc_hz.push_back(v[2U * i + 1U]);
        }
        return std::pair<std::vector<double>, std::vector<double>>{std::move(offsets), std::move(dbc_hz)};
    }

    Result<std::vector<Complex>> capture_iq(
        double center_hz, double sample_rate_hz, int32_t num_samples) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (!std::isfinite(center_hz) || center_hz <= 0.0 ||
            !std::isfinite(sample_rate_hz) || sample_rate_hz <= 0.0 ||
            num_samples < 1) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid spectrum analyzer IQ capture parameters", resource_address_);
        }
        Vars vars{{"points", std::to_string(num_samples)}};
        if (auto r = add_double_var(vars, "hz", center_hz); !r) return r.error();
        if (auto r = add_double_var(vars, "start_hz", sample_rate_hz); !r) return r.error();

        const std::string cfg_tmpl = lookup_cmd(
            "sa_iq_config",
            ":SENS:FREQ:CENT {hz};:SENS:IQ:SRAT {start_hz};:SENS:IQ:POIN {points}");
        if (!cfg_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(cfg_tmpl, vars)); !r) {
                return r.error();
            }
        }
        const std::string fetch_cmd = lookup_cmd("sa_iq_fetch", ":FETC:IQ:DATA?");
        if (fetch_cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sa_iq_fetch command not supported", resource_address_);
        }
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        const auto& v = data.value();
        if (v.size() < 2U || (v.size() % 2U) != 0U) {
            return Error::make(ErrorCode::ParseError,
                               "Expected IQ capture with even (i,q) element count, got " +
                                   std::to_string(v.size()),
                               resource_address_);
        }
        const size_t n = v.size() / 2U;
        std::vector<Complex> iq;
        iq.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            iq.emplace_back(v[2U * i], v[2U * i + 1U]);
        }
        return iq;
    }

    // -------------------------------------------------------------------------
    // ISwitchMatrix
    // -------------------------------------------------------------------------

    Result<void> set_route(int32_t bank, int32_t port) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string tmpl = lookup_cmd("sw_route", ":ROUT:CLOS (@{chan})");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sw_route command not supported", resource_address_);
        }
        const int64_t chan = static_cast<int64_t>(bank) * 100LL + static_cast<int64_t>(port);
        const Vars vars{
            {"bank", std::to_string(bank)},
            {"port", std::to_string(port)},
            {"chan", std::to_string(chan)}
        };
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<int32_t> get_route(int32_t bank) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string tmpl = lookup_cmd("sw_query", ":ROUT:CLOS? (@{bank})");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sw_query command not supported", resource_address_);
        }
        const std::string cmd = internal::render_command(tmpl, {{"bank", std::to_string(bank)}});
        auto resp = transport_->query(internal::apply_eol(cmd, profile_.quirks));
        if (!resp) {
            return resp.error();
        }

        std::string_view sv = internal::trim_ascii(internal::strip_trailing_crlf(resp.value()));
        // Handle SCPI channel-list syntax such as "(@102)" or "102" or plain "2".
        if (sv.starts_with("(@") && sv.ends_with(')')) {
            sv = internal::trim_ascii(sv.substr(2, sv.size() - 3));
        } else if (sv.starts_with('(') && sv.ends_with(')')) {
            sv = internal::trim_ascii(sv.substr(1, sv.size() - 2));
        }
        if (sv.empty()) {
            return 0; // All open
        }
        // Take first closed channel if comma-separated.
        if (const size_t comma = sv.find(','); comma != std::string_view::npos) {
            sv = internal::trim_ascii(sv.substr(0, comma));
        }
        auto parsed = ScpiOutputParser::parse_scalar_double(sv, profile_.quirks);
        if (!parsed) {
            return parsed.error();
        }
        const int32_t code = static_cast<int32_t>(std::llround(parsed.value()));
        if (code >= 100 && (code / 100) == bank) {
            return code % 100;
        }
        return code;
    }

    Result<void> open_all() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string cmd = lookup_cmd("sw_open_all", ":ROUT:OPEN:ALL");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "sw_open_all command not supported", resource_address_);
        }
        return write_and_sync_locked(cmd);
    }

    // -------------------------------------------------------------------------
    // INoiseSource
    // -------------------------------------------------------------------------

    Result<void> set_enr_enable(bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string tmpl = lookup_cmd("ns_set_enable", ":SOUR:NOIS:STAT {en}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "ns_set_enable command not supported", resource_address_);
        }
        const Vars vars{
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"en_bool", enabled ? "true" : "false"}
        };
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<double> get_enr_db(double freq_hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string tmpl = lookup_cmd("ns_get_enr", ":SOUR:NOIS:ENR? {hz}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "ns_get_enr command not supported", resource_address_);
        }
        Vars vars;
        if (auto r = add_double_var(vars, "hz", freq_hz); !r) {
            return r.error();
        }
        return query_scalar_locked(internal::render_command(tmpl, vars));
    }

    // -------------------------------------------------------------------------
    // IOscilloscope
    // -------------------------------------------------------------------------

    Result<void> configure_capture(double sample_rate_hz, int32_t num_samples, double v_range) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        if (!std::isfinite(sample_rate_hz) || sample_rate_hz <= 0.0 ||
            num_samples < 1 ||
            !std::isfinite(v_range) || v_range <= 0.0) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid oscilloscope capture parameters", resource_address_);
        }
        Vars vars{{"points", std::to_string(num_samples)}};
        if (auto r = add_double_var(vars, "hz", sample_rate_hz); !r) return r;
        if (auto r = add_double_var(vars, "v", v_range); !r) return r;

        auto send_opt = [&](const char* key, const char* fallback) -> Result<void> {
            const std::string tmpl = lookup_cmd(key, fallback);
            if (tmpl.empty()) {
                return Result<void>::success();
            }
            return write_and_sync_locked(internal::render_command(tmpl, vars));
        };
        if (auto r = send_opt("scope_srate", ":ACQ:SRAT {hz}"); !r) return r;
        if (auto r = send_opt("scope_points", ":ACQ:POIN {points}"); !r) return r;
        if (auto r = send_opt("scope_vrange", ":CHAN1:RANG {v}"); !r) return r;

        scope_sample_rate_hz_ = sample_rate_hz;
        scope_num_samples_ = num_samples;
        scope_configured_ = true;
        return Result<void>::success();
    }

    Result<std::pair<std::vector<double>, std::vector<double>>> capture_waveform(int32_t channel) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        if (channel < 1) {
            return Error::make(ErrorCode::InvalidArgument, "Oscilloscope channel must be >= 1", resource_address_);
        }
        const std::string init_cmd = lookup_cmd("scope_init", ":SING");
        if (!init_cmd.empty()) {
            if (auto r = write_and_sync_locked(init_cmd); !r) {
                return r.error();
            }
        }
        const std::string fetch_tmpl = lookup_cmd("scope_fetch", ":WAV:DATA? CHAN{ch}");
        if (fetch_tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "scope_fetch command not supported", resource_address_);
        }
        const std::string fetch_cmd = internal::render_command(fetch_tmpl, {{"ch", std::to_string(channel)}});
        auto data = fetch_numeric_array_locked(fetch_cmd);
        if (!data) {
            return data.error();
        }
        const auto& v = data.value();
        if (v.empty()) {
            return Error::make(ErrorCode::ParseError, "Oscilloscope returned empty waveform", resource_address_);
        }

        auto looks_like_tv_pairs = [&]() -> bool {
            if ((v.size() % 2U) != 0U) {
                return false;
            }
            if (scope_configured_ && scope_num_samples_ > 0) {
                if (v.size() == static_cast<size_t>(scope_num_samples_)) {
                    return false;
                }
                if (v.size() == static_cast<size_t>(scope_num_samples_) * 2U) {
                    return true;
                }
            }
            if (v.size() < 4U) {
                return false;
            }
            const size_t n = v.size() / 2U;
            const double dt0 = v[2] - v[0];
            if (!(dt0 > 0.0) || !std::isfinite(dt0)) {
                return false;
            }
            for (size_t i = 1; i + 1 < n; ++i) {
                const double dt = v[2U * (i + 1U)] - v[2U * i];
                if (!(dt > 0.0) || std::abs(dt - dt0) > 0.05 * dt0) {
                    return false;
                }
            }
            return true;
        };

        std::vector<double> time_s;
        std::vector<double> volts;
        if (looks_like_tv_pairs()) {
            const size_t n = v.size() / 2U;
            time_s.reserve(n);
            volts.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                time_s.push_back(v[2U * i]);
                volts.push_back(v[2U * i + 1U]);
            }
        } else {
            const double dt = (scope_sample_rate_hz_ > 0.0) ? (1.0 / scope_sample_rate_hz_) : 1.0e-9;
            time_s.reserve(v.size());
            volts.reserve(v.size());
            for (size_t i = 0; i < v.size(); ++i) {
                time_s.push_back(static_cast<double>(i) * dt);
                volts.push_back(v[i]);
            }
        }
        return std::pair<std::vector<double>, std::vector<double>>{std::move(time_s), std::move(volts)};
    }

    // -------------------------------------------------------------------------
    // IAwg
    // -------------------------------------------------------------------------

    Result<void> upload_iq_waveform(const std::vector<Complex>& iq, double sample_rate_hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        if (iq.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "AWG IQ waveform cannot be empty", resource_address_);
        }
        if (!std::isfinite(sample_rate_hz) || sample_rate_hz <= 0.0) {
            return Error::make(ErrorCode::InvalidArgument, "AWG sample rate must be positive and finite", resource_address_);
        }
        double sum_sq = 0.0;
        double peak = 0.0;
        for (const auto& c : iq) {
            if (!std::isfinite(c.real()) || !std::isfinite(c.imag())) {
                return Error::make(ErrorCode::InvalidArgument, "AWG IQ waveform contains non-finite sample", resource_address_);
            }
            const double mag2 = c.real() * c.real() + c.imag() * c.imag();
            sum_sq += mag2;
            const double mag = std::sqrt(mag2);
            if (mag > peak) {
                peak = mag;
            }
        }
        const double rms = std::sqrt(sum_sq / static_cast<double>(iq.size()));

        Vars vars{{"points", std::to_string(iq.size())}};
        if (auto r = add_double_var(vars, "hz", sample_rate_hz); !r) return r;
        if (auto r = add_double_var(vars, "rms", rms); !r) return r;
        if (auto r = add_double_var(vars, "peak", peak); !r) return r;

        const std::string srate_tmpl = lookup_cmd("awg_srate", ":SOUR:ROSC:SRAT {hz}");
        if (!srate_tmpl.empty()) {
            if (auto r = write_and_sync_locked(internal::render_command(srate_tmpl, vars)); !r) {
                return r;
            }
        }
        const std::string load_tmpl = lookup_cmd("awg_load_iq", ":TRAC:IQ:DATA {points}");
        if (load_tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "awg_load_iq command not supported", resource_address_);
        }
        return write_and_sync_locked(internal::render_command(load_tmpl, vars));
    }

    Result<void> set_awg_enable(bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string tmpl = lookup_cmd("awg_enable", ":OUTP {en}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "awg_enable command not supported", resource_address_);
        }
        const Vars vars{
            {"en", format_en(enabled)},
            {"en_num", format_en_num(enabled)},
            {"en_bool", enabled ? "true" : "false"}
        };
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    // -------------------------------------------------------------------------
    // ILoadPullTuner
    // -------------------------------------------------------------------------

    Result<void> set_gamma(Complex gamma_load, double freq_hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        if (!std::isfinite(gamma_load.real()) || !std::isfinite(gamma_load.imag()) ||
            !std::isfinite(freq_hz) || freq_hz < 0.0) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid load-pull tuner gamma or frequency", resource_address_);
        }
        const std::string tmpl = lookup_cmd("tuner_set_gamma", ":TUN:GAMM {re},{im},{hz}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "tuner_set_gamma command not supported", resource_address_);
        }
        Vars vars;
        if (auto r = add_double_var(vars, "re", gamma_load.real()); !r) return r;
        if (auto r = add_double_var(vars, "im", gamma_load.imag()); !r) return r;
        if (auto r = add_double_var(vars, "hz", freq_hz); !r) return r;
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<Complex> get_gamma() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string cmd = lookup_cmd("tuner_get_gamma", ":TUN:GAMM?");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "tuner_get_gamma command not supported", resource_address_);
        }
        auto resp = transport_->query(internal::apply_eol(cmd, profile_.quirks));
        if (!resp) {
            return resp.error();
        }
        auto parsed = ScpiOutputParser::parse_csv_doubles(resp.value(), profile_.quirks);
        if (!parsed) {
            return parsed.error();
        }
        const auto& v = parsed.value();
        if (v.size() < 2U) {
            return Error::make(ErrorCode::ParseError,
                               "Expected tuner gamma reply 're,im', got " + std::to_string(v.size()) + " value(s)",
                               resource_address_);
        }
        return Complex{v[0], v[1]};
    }

    // -------------------------------------------------------------------------
    // IWaferProber
    // -------------------------------------------------------------------------

    Result<void> move_to_die(int32_t col, int32_t row) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string tmpl = lookup_cmd("prober_move_die", ":PROB:DIE {col},{row}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "prober_move_die command not supported", resource_address_);
        }
        const Vars vars{
            {"col", std::to_string(col)},
            {"row", std::to_string(row)}
        };
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<void> set_chuck_contact(bool contact) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn;
        }
        const std::string tmpl = lookup_cmd("prober_contact", ":PROB:CHUC {en}");
        if (tmpl.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "prober_contact command not supported", resource_address_);
        }
        const Vars vars{
            {"en", format_en(contact)},
            {"en_num", format_en_num(contact)},
            {"en_bool", contact ? "true" : "false"}
        };
        return write_and_sync_locked(internal::render_command(tmpl, vars));
    }

    Result<std::pair<int32_t, int32_t>> current_die() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (auto conn = require_connected_locked(); !conn) {
            return conn.error();
        }
        const std::string cmd = lookup_cmd("prober_get_die", ":PROB:DIE?");
        if (cmd.empty()) {
            return Error::make(ErrorCode::CapabilityBlocked, "prober_get_die command not supported", resource_address_);
        }
        auto resp = transport_->query(internal::apply_eol(cmd, profile_.quirks));
        if (!resp) {
            return resp.error();
        }
        auto parsed = ScpiOutputParser::parse_csv_doubles(resp.value(), profile_.quirks);
        if (!parsed) {
            return parsed.error();
        }
        const auto& v = parsed.value();
        if (v.size() < 2U) {
            return Error::make(ErrorCode::ParseError,
                               "Expected prober die reply 'col,row', got " + std::to_string(v.size()) + " value(s)",
                               resource_address_);
        }
        return std::pair<int32_t, int32_t>{
            static_cast<int32_t>(std::llround(v[0])),
            static_cast<int32_t>(std::llround(v[1]))
        };
    }

private:
    [[nodiscard]] bool is_scpi_dialect() const noexcept {
        return internal::iequals_ascii(profile_.quirks.dialect, "scpi");
    }

    [[nodiscard]] std::string lookup_cmd(std::string_view key, std::string_view fallback) const {
        if (const auto it = profile_.commands.find(std::string(key)); it != profile_.commands.end()) {
            return it->second;
        }
        return std::string(fallback);
    }

    [[nodiscard]] Result<void> require_connected_locked() const {
        if (transport_ == nullptr || !transport_->is_connected()) {
            return Error::make(ErrorCode::NotConnected, "Instrument not connected", resource_address_);
        }
        return Result<void>::success();
    }

    [[nodiscard]] Result<void> drain_error_queue_locked() {
        const std::string err_cmd = lookup_cmd("error_query", ":SYST:ERR?");
        if (err_cmd.empty()) {
            return Result<void>::success();
        }
        std::string first_error;
        for (int i = 0; i < 16; ++i) {
            auto r = transport_->query(internal::apply_eol(err_cmd, profile_.quirks));
            if (!r) {
                if (!first_error.empty()) {
                    return Error::make(ErrorCode::InstrumentError,
                                       "SCPI error queue: " + first_error,
                                       resource_address_);
                }
                return r.error();
            }
            if (is_scpi_no_error(r.value())) {
                break;
            }
            if (first_error.empty()) {
                first_error = std::string(internal::trim_ascii(r.value()));
            }
        }
        if (!first_error.empty()) {
            return Error::make(ErrorCode::InstrumentError,
                               "SCPI error queue: " + first_error,
                               resource_address_);
        }
        return Result<void>::success();
    }

    [[nodiscard]] Result<void> write_and_sync_locked(const std::string& cmd) {
        auto wres = transport_->write(internal::apply_eol(cmd, profile_.quirks));
        if (!wres) {
            return wres;
        }
        if (profile_.quirks.use_opc_sync && is_scpi_dialect()) {
            auto ores = transport_->wait_opc(timeout_ms_);
            if (!ores) {
                return ores;
            }
        }
        if (profile_.quirks.settling_delay_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(profile_.quirks.settling_delay_ms));
        }
        if (profile_.quirks.drain_error_queue && is_scpi_dialect()) {
            auto eres = drain_error_queue_locked();
            if (!eres) {
                return eres;
            }
        }
        return Result<void>::success();
    }

    [[nodiscard]] Result<double> query_scalar_locked(const std::string& cmd) {
        auto resp = transport_->query(internal::apply_eol(cmd, profile_.quirks));
        if (!resp) {
            return resp.error();
        }
        return ScpiOutputParser::parse_scalar_double(resp.value(), profile_.quirks);
    }

    [[nodiscard]] Result<void> prepare_trace_acquisition_locked(
        const char* init_cont_key,
        const char* init_cont_fallback,
        const char* init_key,
        const char* init_fallback) {
        if (profile_.quirks.init_cont_off_before_fetch) {
            const std::string ic_tmpl = lookup_cmd(init_cont_key, init_cont_fallback);
            if (!ic_tmpl.empty()) {
                const std::string ic_cmd = internal::render_command(
                    ic_tmpl, {{"en", "OFF"}, {"en_num", "0"}});
                if (auto r = transport_->write(internal::apply_eol(ic_cmd, profile_.quirks)); !r) {
                    return r;
                }
            }
            const std::string init_cmd = lookup_cmd(init_key, init_fallback);
            if (!init_cmd.empty()) {
                if (auto r = write_and_sync_locked(init_cmd); !r) {
                    return r;
                }
            }
        }

        if (is_scpi_dialect()) {
            if (profile_.quirks.force_ascii_data) {
                const std::string fmt_cmd = lookup_cmd("form_data_ascii", ":FORM:DATA ASC");
                if (!fmt_cmd.empty()) {
                    (void)transport_->write(internal::apply_eol(fmt_cmd, profile_.quirks));
                }
            } else {
                const std::string fmt_cmd = lookup_cmd("form_data_bin", ":FORM:DATA REAL,64");
                if (!fmt_cmd.empty()) {
                    if (auto r = transport_->write(internal::apply_eol(fmt_cmd, profile_.quirks)); !r) {
                        return r;
                    }
                }
                const std::string bord_cmd = profile_.quirks.force_byte_order_swap
                    ? lookup_cmd("form_bord_swap", ":FORM:BORD SWAP")
                    : lookup_cmd("form_bord_norm", ":FORM:BORD NORM");
                if (!bord_cmd.empty()) {
                    if (auto r = transport_->write(internal::apply_eol(bord_cmd, profile_.quirks)); !r) {
                        return r;
                    }
                }
            }
        }

        if (!profile_.quirks.init_cont_off_before_fetch && profile_.quirks.settling_delay_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(profile_.quirks.settling_delay_ms));
        }
        return Result<void>::success();
    }

    [[nodiscard]] Result<std::vector<double>> fetch_numeric_array_locked(const std::string& fetch_cmd) {
        if (profile_.quirks.force_ascii_data) {
            auto resp = transport_->query(internal::apply_eol(fetch_cmd, profile_.quirks));
            if (!resp) {
                return resp.error();
            }
            return ScpiOutputParser::parse_csv_doubles(resp.value(), profile_.quirks);
        }

        auto block = transport_->query_binary_block(internal::apply_eol(fetch_cmd, profile_.quirks));
        if (!block) {
            return block.error();
        }
        // In IEEE 488.2 binary blocks: :FORM:BORD SWAP -> little-endian, NORM -> big-endian.
        const bool big_endian = !profile_.quirks.force_byte_order_swap;
        return ScpiOutputParser::parse_binary_floats(
            block.value(),
            /*is_float64=*/true,
            big_endian,
            profile_.quirks.nan_overrange_threshold);
    }

    [[nodiscard]] Result<std::vector<std::string>> query_and_apply_options_locked() {
        const std::string opt_cmd = lookup_cmd("get_options", is_scpi_dialect() ? "*OPT?" : "");
        if (opt_cmd.empty()) {
            return std::vector<std::string>{};
        }
        auto resp = transport_->query(internal::apply_eol(opt_cmd, profile_.quirks));
        if (!resp) {
            return resp.error();
        }

        std::vector<std::string> tokens;
        for (const std::string_view part : internal::split_sv(internal::strip_trailing_crlf(resp.value()), ',')) {
            std::string_view tok = internal::trim_ascii(part);
            if (tok.size() >= 2 && tok.front() == '"' && tok.back() == '"') {
                tok = internal::trim_ascii(tok.substr(1, tok.size() - 2));
            }
            if (tok.empty() || tok == "0" || internal::iequals_ascii(tok, "NONE")) {
                continue;
            }
            tokens.emplace_back(tok);
        }

        // Apply matching profile option overrides onto live capabilities.
        bool matched_freq_override = false;
        InstrumentCapabilities updated = profile_.capabilities;
        for (const auto& tok : tokens) {
            for (const auto& ov : profile_.option_overrides) {
                if (ov.option_token.empty()) {
                    continue;
                }
                if (internal::iequals_ascii(tok, ov.option_token)) {
                    const bool expand = matched_freq_override;
                    internal::apply_option_override(updated, ov, /*monotonic_expand=*/expand);
                    if (ov.max_freq_hz.has_value() || ov.min_freq_hz.has_value()) {
                        matched_freq_override = true;
                    }
                }
            }
        }
        if (probed_freq_range_.has_value()) {
            updated.freq_range = *probed_freq_range_;
        }
        if (probed_power_range_.has_value()) {
            updated.power_range = *probed_power_range_;
        }
        capabilities_ = std::move(updated);
        return tokens;
    }

    [[nodiscard]] Result<void> probe_live_capabilities_locked() {
        const bool is_source = internal::has_role(capabilities_, Role::Source);
        const bool is_sensor = internal::has_role(capabilities_, Role::PinSensor) ||
                               internal::has_role(capabilities_, Role::PoutSensor);

        auto try_query = [&](const char* key, const char* fallback) -> std::optional<double> {
            const std::string cmd = lookup_cmd(key, fallback);
            if (cmd.empty()) {
                return std::nullopt;
            }
            auto r = query_scalar_locked(cmd);
            if (!r || !std::isfinite(r.value())) {
                return std::nullopt;
            }
            return r.value();
        };

        if (is_source) {
            const auto fmin = try_query("freq_min_query", ":SOUR:FREQ? MIN");
            const auto fmax = try_query("freq_max_query", ":SOUR:FREQ? MAX");
            if (fmin.has_value() && fmax.has_value() && *fmax > *fmin) {
                probed_freq_range_ = FrequencyRange{*fmin, *fmax};
                capabilities_.freq_range = *probed_freq_range_;
            }
            const auto pmin = try_query("pow_min_query", ":SOUR:POW? MIN");
            const auto pmax = try_query("pow_max_query", ":SOUR:POW? MAX");
            if (pmin.has_value() && pmax.has_value() && *pmax > *pmin) {
                probed_power_range_ = PowerRange{*pmin, *pmax};
                capabilities_.power_range = *probed_power_range_;
            }
        } else if (is_sensor) {
            const auto fmin = try_query("sensor_freq_min_query", ":SENS:FREQ? MIN");
            const auto fmax = try_query("sensor_freq_max_query", ":SENS:FREQ? MAX");
            if (fmin.has_value() && fmax.has_value() && *fmax > *fmin) {
                probed_freq_range_ = FrequencyRange{*fmin, *fmax};
                capabilities_.freq_range = *probed_freq_range_;
            }
        }

        return Result<void>::success();
    }

    DriverProfile profile_;
    std::string resource_address_;
    uint32_t timeout_ms_{3000};

    mutable std::mutex mutex_;
    InstrumentCapabilities capabilities_;
    std::optional<FrequencyRange> probed_freq_range_;
    std::optional<PowerRange> probed_power_range_;
    std::unique_ptr<transport::ITransport> transport_;
    transport::WireTraceCallback trace_cb_;

    std::unordered_map<int32_t, bool> bias_outputs_;
    std::unordered_map<int32_t, double> bias_current_limits_;
    double sa_start_hz_{0.0};
    double sa_stop_hz_{0.0};
    bool sa_span_configured_{false};
    int32_t vna_num_points_{0};
    double scope_sample_rate_hz_{1.0e9};
    int32_t scope_num_samples_{1024};
    bool scope_configured_{false};
};

} // namespace

namespace internal {

Result<std::shared_ptr<IInstrument>> make_scpi_profile_driver(
    DriverProfile profile,
    std::string resource_address,
    uint32_t timeout_ms) {
    auto transport_res = transport::TransportFactory::open(resource_address, timeout_ms);
    if (!transport_res) {
        return transport_res.error();
    }
    std::shared_ptr<IInstrument> drv = std::make_shared<ScpiProfileDriver>(
        std::move(profile),
        std::move(resource_address),
        timeout_ms,
        std::move(transport_res.value()));
    return drv;
}

} // namespace internal

} // namespace rflab::drivers
