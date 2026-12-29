#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rflab {

using Complex = std::complex<double>;

enum class Role : int32_t {
    Source = 0,
    PinSensor = 1,
    PoutSensor = 2,
    BiasSupply = 3,
    PulseTiming = 4,
    Vna = 5,
    SpectrumAnalyzer = 6,
    SwitchMatrix = 7,
    NoiseSource = 8,
    Oscilloscope = 9,
    Awg = 10,
    LoadPullTuner = 11,
    WaferProber = 12,
    AuxSource = 13
};

constexpr std::string_view role_to_string(Role r) noexcept {
    switch (r) {
        case Role::Source:           return "Source";
        case Role::PinSensor:        return "Pin";
        case Role::PoutSensor:       return "Pout";
        case Role::BiasSupply:       return "Bias";
        case Role::PulseTiming:      return "Chronograph";
        case Role::Vna:              return "VNA";
        case Role::SpectrumAnalyzer: return "SpectrumAnalyzer";
        case Role::SwitchMatrix:     return "SwitchMatrix";
        case Role::NoiseSource:      return "NoiseSource";
        case Role::Oscilloscope:     return "Oscilloscope";
        case Role::Awg:              return "AWG";
        case Role::LoadPullTuner:    return "LoadPullTuner";
        case Role::WaferProber:      return "WaferProber";
        case Role::AuxSource:        return "AuxSource";
    }
    return "Unknown";
}

namespace detail {

constexpr char ascii_tolower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr bool iequals_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_tolower(a[i]) != ascii_tolower(b[i])) {
            return false;
        }
    }
    return true;
}

} // namespace detail

[[nodiscard]] constexpr std::array<Role, 14> all_roles() noexcept {
    return {
        Role::Source,
        Role::PinSensor,
        Role::PoutSensor,
        Role::BiasSupply,
        Role::PulseTiming,
        Role::Vna,
        Role::SpectrumAnalyzer,
        Role::SwitchMatrix,
        Role::NoiseSource,
        Role::Oscilloscope,
        Role::Awg,
        Role::LoadPullTuner,
        Role::WaferProber,
        Role::AuxSource
    };
}

[[nodiscard]] constexpr std::optional<Role> role_from_string(std::string_view s) noexcept {
    using detail::iequals_ascii;
    if (iequals_ascii(s, "Source") || iequals_ascii(s, "rf_source") || iequals_ascii(s, "SignalGenerator")) {
        return Role::Source;
    }
    if (iequals_ascii(s, "AuxSource") || iequals_ascii(s, "aux_source") || iequals_ascii(s, "Source2")) {
        return Role::AuxSource;
    }
    if (iequals_ascii(s, "Pin") || iequals_ascii(s, "PinSensor") || iequals_ascii(s, "pin_sensor")) {
        return Role::PinSensor;
    }
    if (iequals_ascii(s, "Pout") || iequals_ascii(s, "PoutSensor") || iequals_ascii(s, "pout_sensor")) {
        return Role::PoutSensor;
    }
    if (iequals_ascii(s, "Bias") || iequals_ascii(s, "BiasSupply") || iequals_ascii(s, "bias_supply") || iequals_ascii(s, "PSU") || iequals_ascii(s, "SMU")) {
        return Role::BiasSupply;
    }
    if (iequals_ascii(s, "Chronograph") || iequals_ascii(s, "PulseTiming") || iequals_ascii(s, "pulse_timing") || iequals_ascii(s, "Pulse")) {
        return Role::PulseTiming;
    }
    if (iequals_ascii(s, "VNA")) {
        return Role::Vna;
    }
    if (iequals_ascii(s, "SpectrumAnalyzer") || iequals_ascii(s, "spectrum_analyzer") || iequals_ascii(s, "SA") || iequals_ascii(s, "Spectrum")) {
        return Role::SpectrumAnalyzer;
    }
    if (iequals_ascii(s, "SwitchMatrix") || iequals_ascii(s, "switch_matrix") || iequals_ascii(s, "Switch")) {
        return Role::SwitchMatrix;
    }
    if (iequals_ascii(s, "NoiseSource") || iequals_ascii(s, "noise_source") || iequals_ascii(s, "ENR")) {
        return Role::NoiseSource;
    }
    if (iequals_ascii(s, "Oscilloscope") || iequals_ascii(s, "Scope") || iequals_ascii(s, "DSO") || iequals_ascii(s, "MSO")) {
        return Role::Oscilloscope;
    }
    if (iequals_ascii(s, "AWG") || iequals_ascii(s, "ArbitraryWaveformGenerator")) {
        return Role::Awg;
    }
    if (iequals_ascii(s, "LoadPullTuner") || iequals_ascii(s, "load_pull_tuner") || iequals_ascii(s, "Tuner")) {
        return Role::LoadPullTuner;
    }
    if (iequals_ascii(s, "WaferProber") || iequals_ascii(s, "wafer_prober") || iequals_ascii(s, "Prober")) {
        return Role::WaferProber;
    }
    return std::nullopt;
}

enum class ReadinessStatus : int32_t {
    Available = 0,
    NeedsCalibration = 1,
    Blocked = 2
};

constexpr std::string_view readiness_to_string(ReadinessStatus s) noexcept {
    switch (s) {
        case ReadinessStatus::Available:        return "Available";
        case ReadinessStatus::NeedsCalibration: return "NeedsCalibration";
        case ReadinessStatus::Blocked:          return "Blocked";
    }
    return "Blocked";
}

[[nodiscard]] constexpr std::optional<ReadinessStatus> readiness_from_string(std::string_view s) noexcept {
    using detail::iequals_ascii;
    if (iequals_ascii(s, "Available")) {
        return ReadinessStatus::Available;
    }
    if (iequals_ascii(s, "NeedsCalibration") || iequals_ascii(s, "needs_calibration")) {
        return ReadinessStatus::NeedsCalibration;
    }
    if (iequals_ascii(s, "Blocked")) {
        return ReadinessStatus::Blocked;
    }
    return std::nullopt;
}

[[nodiscard]] int64_t current_timestamp_ms() noexcept;

// RF unit conversion helpers
inline double dbm_to_watts(double dbm) noexcept {
    return std::pow(10.0, (dbm - 30.0) / 10.0);
}

inline double watts_to_dbm(double watts) noexcept {
    if (watts <= 1e-18) return -150.0;
    return 10.0 * std::log10(watts) + 30.0;
}

inline double db_to_lin_mag(double db) noexcept {
    return std::pow(10.0, db / 20.0);
}

inline double lin_mag_to_db(double mag) noexcept {
    if (mag <= 1e-15) return -300.0;
    return 20.0 * std::log10(mag);
}

inline double complex_to_db(const Complex& c) noexcept {
    return lin_mag_to_db(std::abs(c));
}

inline double complex_to_deg(const Complex& c) noexcept {
    constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
    return std::arg(c) * kRadToDeg;
}

struct FrequencyRange {
    double min_hz{0.0};
    double max_hz{0.0};

    [[nodiscard]] bool contains(double hz) const noexcept {
        return hz >= min_hz && hz <= max_hz;
    }
};

struct PowerRange {
    double min_dbm{-140.0};
    double max_dbm{30.0};

    [[nodiscard]] bool contains(double dbm) const noexcept {
        return dbm >= min_dbm && dbm <= max_dbm;
    }
};

struct InstrumentCapabilities {
    std::string manufacturer;
    std::string model;
    std::string profile_id;
    std::vector<Role> supported_roles;
    FrequencyRange freq_range{};
    PowerRange power_range{};
    bool supports_pulse{false};
    double min_pulse_width_s{0.0};
    double max_prf_hz{0.0};
    bool supports_ext_trigger{false};
    bool supports_10mhz_ref{false};
    int32_t num_channels{1};
    int32_t num_ports{1};
    double max_voltage_v{0.0};
    double max_current_a{0.0};
    double min_rbw_hz{0.0};
    double settling_time_s{0.005};
};

// Lock-free emergency abort token shared across sweep threads and safety watchdogs
class AbortToken {
public:
    void request_abort(std::string reason = "User emergency abort") {
        std::lock_guard<std::mutex> lock(mutex_);
        if (reason_.empty()) {
            reason_ = std::move(reason);
        }
        aborted_.store(true, std::memory_order_release);
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        reason_.clear();
        aborted_.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool is_aborted() const noexcept {
        return aborted_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::string reason() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return reason_;
    }

private:
    std::atomic<bool> aborted_{false};
    mutable std::mutex mutex_;
    std::string reason_;
};

} // namespace rflab
