#pragma once

#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/transport/transport.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace rflab::drivers {

class IInstrument {
public:
    virtual ~IInstrument() = default;

    [[nodiscard]] virtual std::string profile_id() const = 0;
    [[nodiscard]] virtual std::string resource_address() const = 0;
    [[nodiscard]] virtual InstrumentCapabilities capabilities() const = 0;

    virtual Result<void> connect() = 0;
    virtual void disconnect() = 0;
    [[nodiscard]] virtual bool is_connected() const noexcept = 0;

    virtual Result<std::string> identify() = 0;
    virtual Result<void> reset() = 0;
    virtual Result<void> emergency_off() = 0;

    // Live hardware interrogation (*OPT?, :FREQ? MIN/MAX, :POW? MIN/MAX)
    virtual Result<std::vector<std::string>> installed_options() = 0;
    virtual Result<void> probe_live_capabilities() = 0;

    virtual void set_wire_trace_callback(transport::WireTraceCallback cb) = 0;
};

class IRfSource : public virtual IInstrument {
public:
    virtual Result<void> set_frequency_hz(double hz) = 0;
    virtual Result<void> set_power_dbm(double dbm) = 0;
    virtual Result<void> set_rf_enable(bool enabled) = 0;
    virtual Result<void> configure_pulse(double period_s, double width_s, double delay_s,
                                         bool enabled, bool ext_trigger) = 0;
    virtual Result<double> get_frequency_hz() = 0;
    virtual Result<double> get_power_dbm() = 0;
};

class IPowerSensor : public virtual IInstrument {
public:
    virtual Result<void> set_frequency_hz(double hz) = 0;
    virtual Result<void> configure_pulsed_gate(double delay_s, double width_s,
                                               bool enabled, bool ext_trigger) = 0;
    virtual Result<void> zero_and_calibrate() = 0;
    virtual Result<double> measure_power_dbm() = 0;
};

class IBiasSupply : public virtual IInstrument {
public:
    virtual Result<void> set_channel(int32_t channel, double voltage_v, double current_limit_a) = 0;
    virtual Result<void> set_output_enable(int32_t channel, bool enabled) = 0;
    virtual Result<BiasReading> read_channel(int32_t channel) = 0;
    virtual Result<void> configure_pulsed_bias(int32_t channel, double base_v, double pulse_v,
                                               double period_s, double width_s, double delay_s,
                                               bool enabled) = 0;
};

class IPulseTiming : public virtual IInstrument {
public:
    virtual Result<void> configure_timing(const PulseTimingPlan& plan) = 0;
    virtual Result<void> set_trigger_enable(bool enabled) = 0;
    virtual Result<void> software_trigger() = 0;
};

class IVna : public virtual IInstrument {
public:
    virtual Result<void> configure_sweep(double start_hz, double stop_hz, int32_t num_points,
                                         double if_bw_hz, double power_dbm) = 0;
    virtual Result<std::vector<VnaPoint>> measure_s_parameters() = 0;
    virtual Result<std::vector<Complex>> measure_single_port_s11() = 0;
    virtual Result<std::vector<std::array<Complex, 16>>> measure_4port_s_parameters() {
        return Error::make(ErrorCode::CapabilityBlocked, "4-port S-parameters not supported by this VNA driver");
    }
};

class ISpectrumAnalyzer : public virtual IInstrument {
public:
    virtual Result<void> configure_span(double start_hz, double stop_hz, double rbw_hz,
                                        int32_t num_points) = 0;
    virtual Result<std::pair<std::vector<double>, std::vector<double>>> capture_trace() = 0;
    virtual Result<std::pair<std::vector<double>, std::vector<double>>> capture_phase_noise(
        double /*carrier_hz*/, double /*start_offset_hz*/, double /*stop_offset_hz*/) {
        return Error::make(ErrorCode::CapabilityBlocked, "Phase noise capture not supported by this analyzer");
    }
    virtual Result<std::vector<Complex>> capture_iq(
        double /*center_hz*/, double /*sample_rate_hz*/, int32_t /*num_samples*/) {
        return Error::make(ErrorCode::CapabilityBlocked, "IQ capture not supported by this analyzer");
    }
};

class ISwitchMatrix : public virtual IInstrument {
public:
    virtual Result<void> set_route(int32_t bank, int32_t port) = 0;
    virtual Result<int32_t> get_route(int32_t bank) = 0;
    virtual Result<void> open_all() = 0;
};

class INoiseSource : public virtual IInstrument {
public:
    virtual Result<void> set_enr_enable(bool enabled) = 0;
    virtual Result<double> get_enr_db(double freq_hz) = 0;
};

class IOscilloscope : public virtual IInstrument {
public:
    virtual Result<void> configure_capture(double sample_rate_hz, int32_t num_samples, double v_range) = 0;
    virtual Result<std::pair<std::vector<double>, std::vector<double>>> capture_waveform(int32_t channel) = 0;
};

class IAwg : public virtual IInstrument {
public:
    virtual Result<void> upload_iq_waveform(const std::vector<Complex>& iq, double sample_rate_hz) = 0;
    virtual Result<void> set_awg_enable(bool enabled) = 0;
};

class ILoadPullTuner : public virtual IInstrument {
public:
    virtual Result<void> set_gamma(Complex gamma_load, double freq_hz) = 0;
    virtual Result<Complex> get_gamma() = 0;
};

class IWaferProber : public virtual IInstrument {
public:
    virtual Result<void> move_to_die(int32_t col, int32_t row) = 0;
    virtual Result<void> set_chuck_contact(bool contact) = 0;
    virtual Result<std::pair<int32_t, int32_t>> current_die() = 0;
};

} // namespace rflab::drivers
