#include "drivers_internal.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace rflab::drivers {

namespace {

// Standard NI-DCPower C API constants (nidcpower.h)
constexpr int32_t kNiDcPowerCurrentLimitRegulate = 0;
constexpr int32_t kNiDcPowerMeasureCurrent = 0;
constexpr int32_t kNiDcPowerMeasureVoltage = 1;

// Standard NI-RFSA C API constants (niRFSA.h)
constexpr int32_t kNiRfsaAcqTypeSpectrum = 101;

[[nodiscard]] transport::PxiDriverFamily family_from_dialect(std::string_view dialect) noexcept {
    if (internal::iequals_ascii(dialect, "pxi_ni_rfsg")) {
        return transport::PxiDriverFamily::NiRfsg;
    }
    if (internal::iequals_ascii(dialect, "pxi_ni_rfsa")) {
        return transport::PxiDriverFamily::NiRfsa;
    }
    if (internal::iequals_ascii(dialect, "pxi_ni_dcpower")) {
        return transport::PxiDriverFamily::NiDcPower;
    }
    if (internal::iequals_ascii(dialect, "ivi_c")) {
        return transport::PxiDriverFamily::IviRfSigGen;
    }
    return transport::PxiDriverFamily::Auto;
}

[[nodiscard]] std::string build_dcpower_channel_list(int32_t num_channels) {
    const int32_t count = std::max<int32_t>(1, num_channels);
    std::string out;
    for (int32_t i = 0; i < count; ++i) {
        if (!out.empty()) {
            out.push_back(',');
        }
        out.append(std::to_string(i));
    }
    return out;
}

[[nodiscard]] std::string channel_index_str(int32_t channel) {
    // RF Lab IBiasSupply channels are 1-based; NI-DCPower channel names are 0-based.
    return std::to_string(channel > 0 ? (channel - 1) : 0);
}

class PxiAdapterDriver final : public IRfSource,
                               public IPowerSensor,
                               public IBiasSupply,
                               public IPulseTiming,
                               public ISpectrumAnalyzer {
public:
    PxiAdapterDriver(
        DriverProfile profile,
        std::string resource_address,
        uint32_t timeout_ms)
        : profile_(std::move(profile)),
          resource_address_(std::move(resource_address)),
          timeout_ms_(timeout_ms),
          capabilities_(profile_.capabilities),
          pxi_(resource_address_, make_config(profile_, timeout_ms)) {}

    ~PxiAdapterDriver() override {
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
        auto res = pxi_.connect();
        if (!res) {
            return res;
        }
        return Result<void>::success();
    }

    void disconnect() override {
        std::lock_guard<std::mutex> lock(mutex_);
        pxi_.disconnect();
        capabilities_ = profile_.capabilities;
        freq_hz_ = 1.0e9;
        power_dbm_ = -20.0;
        rf_enabled_ = false;
        sa_start_hz_ = 1.0e9;
        sa_stop_hz_ = 2.0e9;
        sa_rbw_hz_ = 10.0e3;
        sa_points_ = 401;
        bias_outputs_.clear();
        bias_current_limits_.clear();
    }

    [[nodiscard]] bool is_connected() const noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        return pxi_.is_connected();
    }

    Result<std::string> identify() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        return pxi_.query("*IDN?");
    }

    Result<void> reset() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        auto r = pxi_.write("*RST");
        if (r) {
            bias_outputs_.clear();
            bias_current_limits_.clear();
            rf_enabled_ = false;
        }
        return r;
    }

    Result<void> emergency_off() override {
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!pxi_.is_connected()) {
                return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
            }
            const transport::PxiSession sesn = pxi_.native_session();
            Result<void> first_err = Result<void>::success();
            auto record_err = [&first_err, this](transport::PxiStatus st, const std::string& msg) {
                if (st < transport::kPxiSuccess && first_err.ok()) {
                    first_err = Error::make(ErrorCode::InstrumentError, msg, resource_address_);
                }
            };
            if (const auto* rfsg = pxi_.ni_rfsg(); rfsg != nullptr) {
                if (rfsg->configure_output_enabled != nullptr) {
                    const auto st = rfsg->configure_output_enabled(sesn, transport::kPxiFalse);
                    if (st < transport::kPxiSuccess) {
                        record_err(st, rfsg->format_error(sesn, st));
                    } else {
                        rf_enabled_ = false;
                    }
                }
                if (rfsg->abort != nullptr) {
                    const auto st = rfsg->abort(sesn);
                    if (st < transport::kPxiSuccess) {
                        record_err(st, rfsg->format_error(sesn, st));
                    }
                }
                return first_err;
            }
            if (const auto* ivi = pxi_.ivi_rfsiggen(); ivi != nullptr) {
                if (ivi->configure_output_enabled != nullptr) {
                    const auto st = ivi->configure_output_enabled(sesn, transport::kPxiFalse);
                    if (st < transport::kPxiSuccess) {
                        record_err(st, ivi->format_error(sesn, st));
                    } else {
                        rf_enabled_ = false;
                    }
                }
                return first_err;
            }
            if (const auto* dcp = pxi_.ni_dcpower(); dcp != nullptr) {
                int32_t ch_count = std::max<int32_t>(1, capabilities_.num_channels);
                for (const auto& [ch_idx, _] : bias_outputs_) {
                    if (ch_idx > ch_count) {
                        ch_count = ch_idx;
                    }
                }
                // Disable highest channel first (Drain before Gate) for safe GaN/GaAs pinch-off.
                for (int32_t ch = ch_count - 1; ch >= 0; --ch) {
                    const std::string ch_str = std::to_string(ch);
                    if (dcp->configure_output_enabled != nullptr) {
                        const auto st = dcp->configure_output_enabled(sesn, ch_str.c_str(), transport::kPxiFalse);
                        if (st < transport::kPxiSuccess) {
                            record_err(st, dcp->format_error(sesn, st));
                        } else {
                            bias_outputs_[ch + 1] = false;
                        }
                    }
                }
                if (dcp->abort != nullptr) {
                    const auto st = dcp->abort(sesn);
                    if (st < transport::kPxiSuccess) {
                        record_err(st, dcp->format_error(sesn, st));
                    }
                }
                return first_err;
            }
            if (const auto* rfsa = pxi_.ni_rfsa(); rfsa != nullptr) {
                if (rfsa->abort != nullptr) {
                    const auto st = rfsa->abort(sesn);
                    if (st < transport::kPxiSuccess) {
                        record_err(st, rfsa->format_error(sesn, st));
                    }
                }
                return first_err;
            }
            return Result<void>::success();
        } catch (const std::exception& ex) {
            return Error::make(ErrorCode::InternalError,
                               std::string("PXI emergency_off exception: ") + ex.what(),
                               resource_address_);
        } catch (...) {
            return Error::make(ErrorCode::InternalError,
                               "PXI emergency_off unknown exception",
                               resource_address_);
        }
    }

    Result<std::vector<std::string>> installed_options() override {
        return std::vector<std::string>{};
    }

    Result<void> probe_live_capabilities() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        return Result<void>::success();
    }

    void set_wire_trace_callback(transport::WireTraceCallback cb) override {
        pxi_.set_trace_callback(std::move(cb));
    }

    // -------------------------------------------------------------------------
    // IRfSource
    // -------------------------------------------------------------------------

    Result<void> set_frequency_hz(double hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        if (!std::isfinite(hz)) {
            return Error::make(ErrorCode::InvalidArgument, "Frequency must be finite", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        if (const auto* rfsg = pxi_.ni_rfsg(); rfsg != nullptr) {
            if (rfsg->configure_rf == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "niRFSG_ConfigureRF symbol unavailable", resource_address_);
            }
            const auto st = rfsg->configure_rf(sesn, hz, power_dbm_);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsg->format_error(sesn, st), resource_address_);
            }
            freq_hz_ = hz;
            return Result<void>::success();
        }
        if (const auto* ivi = pxi_.ivi_rfsiggen(); ivi != nullptr) {
            if (ivi->configure_rf == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "IVI ConfigureRF symbol unavailable", resource_address_);
            }
            const auto st = ivi->configure_rf(sesn, hz, power_dbm_);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, ivi->format_error(sesn, st), resource_address_);
            }
            freq_hz_ = hz;
            return Result<void>::success();
        }
        if (const auto* rfsa = pxi_.ni_rfsa(); rfsa != nullptr) {
            if (rfsa->configure_iq_carrier_frequency == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "niRFSA_ConfigureIQCarrierFrequency unavailable", resource_address_);
            }
            const auto st = rfsa->configure_iq_carrier_frequency(sesn, "", hz);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsa->format_error(sesn, st), resource_address_);
            }
            freq_hz_ = hz;
            return Result<void>::success();
        }
        return Error::make(ErrorCode::CapabilityBlocked, "set_frequency_hz unsupported by this PXI driver family", resource_address_);
    }

    Result<void> set_power_dbm(double dbm) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        if (!std::isfinite(dbm)) {
            return Error::make(ErrorCode::InvalidArgument, "Power must be finite", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        if (const auto* rfsg = pxi_.ni_rfsg(); rfsg != nullptr) {
            if (rfsg->configure_rf == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "niRFSG_ConfigureRF symbol unavailable", resource_address_);
            }
            const auto st = rfsg->configure_rf(sesn, freq_hz_, dbm);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsg->format_error(sesn, st), resource_address_);
            }
            power_dbm_ = dbm;
            return Result<void>::success();
        }
        if (const auto* ivi = pxi_.ivi_rfsiggen(); ivi != nullptr) {
            if (ivi->configure_rf == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "IVI ConfigureRF symbol unavailable", resource_address_);
            }
            const auto st = ivi->configure_rf(sesn, freq_hz_, dbm);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, ivi->format_error(sesn, st), resource_address_);
            }
            power_dbm_ = dbm;
            return Result<void>::success();
        }
        return Error::make(ErrorCode::CapabilityBlocked, "set_power_dbm unsupported by this PXI driver family", resource_address_);
    }

    Result<void> set_rf_enable(bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        if (const auto* rfsg = pxi_.ni_rfsg(); rfsg != nullptr) {
            if (rfsg->configure_output_enabled == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "niRFSG_ConfigureOutputEnabled unavailable", resource_address_);
            }
            auto st = rfsg->configure_output_enabled(sesn, enabled ? transport::kPxiTrue : transport::kPxiFalse);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsg->format_error(sesn, st), resource_address_);
            }
            if (enabled && rfsg->initiate != nullptr) {
                st = rfsg->initiate(sesn);
                if (st < transport::kPxiSuccess) {
                    return Error::make(ErrorCode::InstrumentError, rfsg->format_error(sesn, st), resource_address_);
                }
            } else if (!enabled && rfsg->abort != nullptr) {
                (void)rfsg->abort(sesn);
            }
            rf_enabled_ = enabled;
            return Result<void>::success();
        }
        if (const auto* ivi = pxi_.ivi_rfsiggen(); ivi != nullptr) {
            if (ivi->configure_output_enabled == nullptr) {
                return Error::make(ErrorCode::DllLoadFailed, "IVI ConfigureOutputEnabled unavailable", resource_address_);
            }
            const auto st = ivi->configure_output_enabled(sesn, enabled ? transport::kPxiTrue : transport::kPxiFalse);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, ivi->format_error(sesn, st), resource_address_);
            }
            rf_enabled_ = enabled;
            return Result<void>::success();
        }
        return Error::make(ErrorCode::CapabilityBlocked, "set_rf_enable unsupported by this PXI driver family", resource_address_);
    }

    Result<void> configure_pulse(double period_s, double width_s, double delay_s,
                                 bool enabled, bool ext_trigger) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        if (const auto* ivi = pxi_.ivi_rfsiggen(); ivi != nullptr && ivi->has_scpi_bridge()) {
            auto send = [&](const std::string& cmd) { return pxi_.write(cmd); };
            auto p_str = internal::format_scpi_double(period_s);
            auto w_str = internal::format_scpi_double(width_s);
            auto d_str = internal::format_scpi_double(delay_s);
            if (!p_str) return p_str.error();
            if (!w_str) return w_str.error();
            if (!d_str) return d_str.error();
            if (auto r = send(std::string(":SOUR:PULM:SOUR ") + (ext_trigger ? "EXT" : "INT")); !r) return r;
            if (!ext_trigger) {
                if (auto r = send(":SOUR:PULM:INT:PER " + p_str.value()); !r) return r;
                if (auto r = send(":SOUR:PULM:INT:PWID " + w_str.value()); !r) return r;
                if (auto r = send(":SOUR:PULM:INT:DEL " + d_str.value()); !r) return r;
            }
            return send(std::string(":SOUR:PULM:STAT ") + (enabled ? "ON" : "OFF"));
        }
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Hardware pulse modulation on native PXI DLL drivers requires soft-SCPI bridge or vendor attribute extensions",
                           resource_address_);
    }

    Result<double> get_frequency_hz() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        return freq_hz_;
    }

    Result<double> get_power_dbm() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        return power_dbm_;
    }

    // -------------------------------------------------------------------------
    // IPowerSensor (channel power integration via NI-RFSA spectrum readout)
    // -------------------------------------------------------------------------

    Result<void> configure_pulsed_gate(double, double, bool, bool) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Gated power-sensor mode is not supported directly via this PXI DLL adapter",
                           resource_address_);
    }

    Result<void> zero_and_calibrate() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        return Result<void>::success();
    }

    Result<double> measure_power_dbm() override {
        auto tr = capture_trace();
        if (!tr) {
            return tr.error();
        }
        double total_w = 0.0;
        for (double bin_dbm : tr.value().second) {
            total_w += dbm_to_watts(bin_dbm);
        }
        return watts_to_dbm(total_w);
    }

    // -------------------------------------------------------------------------
    // IBiasSupply (NI-DCPower)
    // -------------------------------------------------------------------------

    Result<void> set_channel(int32_t channel, double voltage_v, double current_limit_a) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        if (!std::isfinite(voltage_v) || !std::isfinite(current_limit_a)) {
            return Error::make(ErrorCode::InvalidArgument,
                               "Voltage and current limit must be finite",
                               resource_address_);
        }
        const auto* dcp = pxi_.ni_dcpower();
        if (dcp == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "set_channel requires NI-DCPower driver family", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        const std::string ch_str = channel_index_str(channel);
        if (dcp->configure_current_limit != nullptr) {
            const auto st = dcp->configure_current_limit(sesn, ch_str.c_str(), kNiDcPowerCurrentLimitRegulate, current_limit_a);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, st), resource_address_);
            }
        }
        if (dcp->configure_voltage_level == nullptr) {
            return Error::make(ErrorCode::DllLoadFailed, "niDCPower_ConfigureVoltageLevel unavailable", resource_address_);
        }
        const auto st = dcp->configure_voltage_level(sesn, ch_str.c_str(), voltage_v);
        if (st < transport::kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, st), resource_address_);
        }
        bias_current_limits_[channel] = current_limit_a;
        return Result<void>::success();
    }

    Result<void> set_output_enable(int32_t channel, bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        const auto* dcp = pxi_.ni_dcpower();
        if (dcp == nullptr || dcp->configure_output_enabled == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "set_output_enable requires NI-DCPower driver family", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        const std::string ch_str = channel_index_str(channel);
        auto st = dcp->configure_output_enabled(sesn, ch_str.c_str(), enabled ? transport::kPxiTrue : transport::kPxiFalse);
        if (st < transport::kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, st), resource_address_);
        }
        if (enabled && dcp->initiate != nullptr) {
            st = dcp->initiate(sesn);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, st), resource_address_);
            }
        } else if (!enabled && dcp->abort != nullptr) {
            (void)dcp->abort(sesn);
        }
        bias_outputs_[channel] = enabled;
        return Result<void>::success();
    }

    Result<BiasReading> read_channel(int32_t channel) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        const auto* dcp = pxi_.ni_dcpower();
        if (dcp == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "read_channel requires NI-DCPower driver family", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        const std::string ch_str = channel_index_str(channel);
        double v = 0.0;
        double i = 0.0;
        if (dcp->measure_multiple != nullptr) {
            const auto st = dcp->measure_multiple(sesn, ch_str.c_str(), &v, &i);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, st), resource_address_);
            }
        } else if (dcp->measure != nullptr) {
            auto sv = dcp->measure(sesn, ch_str.c_str(), kNiDcPowerMeasureVoltage, &v);
            if (sv < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, sv), resource_address_);
            }
            auto si = dcp->measure(sesn, ch_str.c_str(), kNiDcPowerMeasureCurrent, &i);
            if (si < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, dcp->format_error(sesn, si), resource_address_);
            }
        } else {
            return Error::make(ErrorCode::DllLoadFailed, "NI-DCPower measure symbols unavailable", resource_address_);
        }

        BiasReading reading;
        reading.channel = channel;
        reading.voltage_v = v;
        reading.current_a = i;
        if (const auto it = bias_outputs_.find(channel); it != bias_outputs_.end()) {
            reading.output_enabled = it->second;
        }
        if (const auto it = bias_current_limits_.find(channel);
            it != bias_current_limits_.end() && it->second > 0.0) {
            reading.in_compliance = std::abs(i) >= (0.99 * it->second);
        }
        return reading;
    }

    Result<void> configure_pulsed_bias(int32_t, double, double, double, double, double, bool) override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Pulsed SMU sequence mode is not exposed through this NI-DCPower wrapper",
                           resource_address_);
    }

    // -------------------------------------------------------------------------
    // IPulseTiming (placeholder bridge returning CapabilityBlocked if no NI-Sync DLL)
    // -------------------------------------------------------------------------

    Result<void> configure_timing(const PulseTimingPlan&) override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Pulse timing configuration requires an NI-Sync/SCPI bridge driver",
                           resource_address_);
    }

    Result<void> set_trigger_enable(bool) override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Trigger enable requires an NI-Sync/SCPI bridge driver",
                           resource_address_);
    }

    Result<void> software_trigger() override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Software trigger requires an NI-Sync/SCPI bridge driver",
                           resource_address_);
    }

    // -------------------------------------------------------------------------
    // ISpectrumAnalyzer (NI-RFSA)
    // -------------------------------------------------------------------------

    Result<void> configure_span(double start_hz, double stop_hz, double rbw_hz,
                                int32_t num_points) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        if (num_points < 2 || !std::isfinite(start_hz) || !std::isfinite(stop_hz) ||
            !std::isfinite(rbw_hz) || stop_hz <= start_hz) {
            return Error::make(ErrorCode::InvalidArgument, "Invalid NI-RFSA span parameters", resource_address_);
        }
        const auto* rfsa = pxi_.ni_rfsa();
        if (rfsa == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "configure_span requires NI-RFSA driver family", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        const double center_hz = 0.5 * (start_hz + stop_hz);
        const double span_hz = stop_hz - start_hz;

        if (rfsa->configure_acquisition_type != nullptr) {
            const auto st = rfsa->configure_acquisition_type(sesn, kNiRfsaAcqTypeSpectrum);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsa->format_error(sesn, st), resource_address_);
            }
        }
        if (rfsa->configure_iq_carrier_frequency != nullptr) {
            const auto st = rfsa->configure_iq_carrier_frequency(sesn, "", center_hz);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsa->format_error(sesn, st), resource_address_);
            }
        }
        if (rfsa->configure_iq_rate != nullptr) {
            const auto st = rfsa->configure_iq_rate(sesn, "", span_hz);
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsa->format_error(sesn, st), resource_address_);
            }
        }
        if (rfsa->configure_number_of_samples != nullptr) {
            const auto st = rfsa->configure_number_of_samples(
                sesn, "", transport::kPxiTrue, static_cast<int64_t>(num_points));
            if (st < transport::kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError, rfsa->format_error(sesn, st), resource_address_);
            }
        }

        sa_start_hz_ = start_hz;
        sa_stop_hz_ = stop_hz;
        sa_rbw_hz_ = rbw_hz;
        sa_points_ = num_points;
        return Result<void>::success();
    }

    Result<std::pair<std::vector<double>, std::vector<double>>> capture_trace() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pxi_.is_connected()) {
            return Error::make(ErrorCode::NotConnected, "PXI adapter not connected", resource_address_);
        }
        const auto* rfsa = pxi_.ni_rfsa();
        if (rfsa == nullptr || rfsa->read_power_spectrum_f64 == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "capture_trace requires NI-RFSA ReadPowerSpectrumF64", resource_address_);
        }
        const transport::PxiSession sesn = pxi_.native_session();
        std::vector<double> spectrum(static_cast<size_t>(sa_points_), -150.0);
        const double timeout_s = std::max(0.5, static_cast<double>(timeout_ms_) / 1000.0);
        const auto st = rfsa->read_power_spectrum_f64(
            sesn, "", timeout_s, spectrum.data(), sa_points_, nullptr);
        if (st < transport::kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError, rfsa->format_error(sesn, st), resource_address_);
        }

        std::vector<double> freqs;
        freqs.reserve(spectrum.size());
        if (spectrum.size() == 1) {
            freqs.push_back(sa_start_hz_);
        } else {
            const double step = (sa_stop_hz_ - sa_start_hz_) / static_cast<double>(spectrum.size() - 1);
            for (size_t i = 0; i < spectrum.size(); ++i) {
                freqs.push_back(sa_start_hz_ + step * static_cast<double>(i));
            }
        }
        return std::pair<std::vector<double>, std::vector<double>>{std::move(freqs), std::move(spectrum)};
    }

private:
    static transport::PxiTransportConfig make_config(const DriverProfile& profile, uint32_t timeout_ms) {
        transport::PxiTransportConfig cfg;
        cfg.family = family_from_dialect(profile.quirks.dialect);
        cfg.timeout_ms = timeout_ms;
        if (const auto it = profile.commands.find("pxi_dll_path"); it != profile.commands.end()) {
            cfg.dll_path = it->second;
        }
        if (const auto it = profile.commands.find("ivi_prefix"); it != profile.commands.end()) {
            cfg.symbol_prefix = it->second;
        }
        if (cfg.family == transport::PxiDriverFamily::NiDcPower) {
            cfg.channels = build_dcpower_channel_list(profile.capabilities.num_channels);
        }
        return cfg;
    }

    DriverProfile profile_;
    std::string resource_address_;
    uint32_t timeout_ms_{3000};

    mutable std::mutex mutex_;
    InstrumentCapabilities capabilities_;
    transport::PxiDllTransport pxi_;

    double freq_hz_{1.0e9};
    double power_dbm_{-20.0};
    bool rf_enabled_{false};

    double sa_start_hz_{1.0e9};
    double sa_stop_hz_{2.0e9};
    double sa_rbw_hz_{10.0e3};
    int32_t sa_points_{401};

    std::unordered_map<int32_t, bool> bias_outputs_;
    std::unordered_map<int32_t, double> bias_current_limits_;
};

} // namespace

namespace internal {

Result<std::shared_ptr<IInstrument>> make_pxi_adapter_driver(
    DriverProfile profile,
    std::string resource_address,
    uint32_t timeout_ms) {
    std::shared_ptr<IInstrument> drv = std::make_shared<PxiAdapterDriver>(
        std::move(profile),
        std::move(resource_address),
        timeout_ms);
    return drv;
}

} // namespace internal

} // namespace rflab::drivers
