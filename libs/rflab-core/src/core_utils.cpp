#include <rflab/core/json_serialization.hpp>
#include <rflab/core/units.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace rflab {

namespace {

constexpr bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

[[nodiscard]] std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(detail::ascii_tolower(c));
    }
    return out;
}

[[nodiscard]] std::string format_fixed_with_unit(double value, int precision, std::string_view unit) {
    const int clamped_precision = std::clamp(precision, 0, 12);

    if (std::isnan(value)) {
        std::string out = "NaN ";
        out.append(unit);
        return out;
    }
    if (std::isinf(value)) {
        std::string out = (value < 0.0) ? "-Inf " : "Inf ";
        out.append(unit);
        return out;
    }
    if (value == 0.0) {
        value = 0.0; // Canonicalize -0.0 to +0.0
    }

    char buf[64]{};
    const auto [ptr, ec] = std::to_chars(
        buf, buf + sizeof(buf), value, std::chars_format::fixed, clamped_precision);
    if (ec == std::errc{}) {
        std::string out(buf, static_cast<size_t>(ptr - buf));
        out.push_back(' ');
        out.append(unit);
        return out;
    }

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::scientific << std::setprecision(clamped_precision) << value << ' ' << unit;
    return oss.str();
}

struct ParsedPrefix {
    double value{0.0};
    std::string_view remainder;
};

[[nodiscard]] Result<ParsedPrefix> parse_number_prefix(std::string_view text) {
    std::string_view s = trim_ascii(text);
    if (s.empty()) {
        return Error::make(ErrorCode::ParseError, "Empty numeric string");
    }

    if (s.front() == '+') {
        s.remove_prefix(1);
        if (s.empty() || s.front() == '+' || s.front() == '-' || is_ascii_space(s.front())) {
            return Error::make(ErrorCode::ParseError,
                               "Invalid leading sign in numeric string: '" + std::string(text) + "'");
        }
    }

    const size_t first_digit_idx = (s.front() == '-') ? 1u : 0u;
    if (first_digit_idx >= s.size()) {
        return Error::make(ErrorCode::ParseError,
                           "Missing digits in numeric string: '" + std::string(text) + "'");
    }

    const char lead = s[first_digit_idx];
    const bool starts_numeric = (lead >= '0' && lead <= '9') || lead == '.';
    if (!starts_numeric) {
        return Error::make(ErrorCode::ParseError,
                           "Invalid numeric value: '" + std::string(text) + "'");
    }

    const char* const begin = s.data();
    const char* const end = s.data() + s.size();
    double value = 0.0;
    const auto [ptr, ec] = std::from_chars(begin, end, value, std::chars_format::general);
    if (ec != std::errc{} || !std::isfinite(value)) {
        return Error::make(ErrorCode::ParseError,
                           "Failed to parse finite floating-point number: '" + std::string(text) + "'");
    }

    const std::string_view rem(ptr, static_cast<size_t>(end - ptr));
    return ParsedPrefix{value, rem};
}

void require_object(const nlohmann::json& j, const char* type_name) {
    if (!j.is_object()) {
        throw std::invalid_argument(std::string("Expected JSON object for ") + type_name);
    }
}

template <typename T>
void get_if_present(const nlohmann::json& j, const char* key, T& out) {
    if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
        it->get_to(out);
    }
}

[[nodiscard]] nlohmann::json complex_to_json(const Complex& c) {
    return nlohmann::json{{"re", c.real()}, {"im", c.imag()}};
}

void json_to_complex(const nlohmann::json& j, Complex& out) {
    if (j.is_object()) {
        const double re = j.value("re", 0.0);
        const double im = j.value("im", 0.0);
        out = Complex{re, im};
        return;
    }
    if (j.is_array() && j.size() == 2) {
        out = Complex{j[0].get<double>(), j[1].get<double>()};
        return;
    }
    throw std::invalid_argument("Expected complex number as {\"re\": ..., \"im\": ...} or [re, im]");
}

void get_complex_if_present(const nlohmann::json& j, const char* key, Complex& out) {
    if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
        json_to_complex(*it, out);
    }
}

[[nodiscard]] nlohmann::json optional_double_to_json(const std::optional<double>& opt) {
    if (opt.has_value()) {
        return nlohmann::json(*opt);
    }
    return nlohmann::json(nullptr);
}

void get_optional_double_if_present(const nlohmann::json& j, const char* key, std::optional<double>& out) {
    if (const auto it = j.find(key); it != j.end()) {
        if (it->is_null()) {
            out = std::nullopt;
        } else {
            out = it->get<double>();
        }
    }
}

[[nodiscard]] nlohmann::json complex_vec_to_json(const std::vector<Complex>& vec) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& c : vec) {
        arr.push_back(complex_to_json(c));
    }
    return arr;
}

void get_complex_vec_if_present(const nlohmann::json& j, const char* key, std::vector<Complex>& out) {
    if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
        if (!it->is_array()) {
            throw std::invalid_argument(std::string("Expected JSON array for ") + key);
        }
        out.clear();
        out.reserve(it->size());
        for (const auto& elem : *it) {
            Complex c{0.0, 0.0};
            json_to_complex(elem, c);
            out.push_back(c);
        }
    }
}

[[nodiscard]] nlohmann::json complex_array16_to_json(const std::array<Complex, 16>& arr) {
    nlohmann::json jarr = nlohmann::json::array();
    for (const auto& c : arr) {
        jarr.push_back(complex_to_json(c));
    }
    return jarr;
}

void get_complex_array16_if_present(const nlohmann::json& j, const char* key, std::array<Complex, 16>& out) {
    if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
        if (!it->is_array() || it->size() != 16U) {
            throw std::invalid_argument(std::string("Expected JSON array of length 16 for ") + key);
        }
        for (std::size_t i = 0; i < 16U; ++i) {
            json_to_complex((*it)[i], out[i]);
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Timestamp utility
// ---------------------------------------------------------------------------

int64_t current_timestamp_ms() noexcept {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// RF engineering units formatting & strict parsing
// ---------------------------------------------------------------------------

std::string format_freq_hz(double hz, int precision) {
    if (!std::isfinite(hz)) {
        return format_fixed_with_unit(hz, precision, "Hz");
    }
    const double abs_hz = std::abs(hz);
    if (abs_hz >= 1e12) {
        return format_fixed_with_unit(hz / 1e12, precision, "THz");
    }
    if (abs_hz >= 1e9) {
        return format_fixed_with_unit(hz / 1e9, precision, "GHz");
    }
    if (abs_hz >= 1e6) {
        return format_fixed_with_unit(hz / 1e6, precision, "MHz");
    }
    if (abs_hz >= 1e3) {
        return format_fixed_with_unit(hz / 1e3, precision, "kHz");
    }
    return format_fixed_with_unit(hz, precision, "Hz");
}

Result<double> parse_freq_hz(std::string_view text) {
    auto parsed = parse_number_prefix(text);
    if (!parsed) {
        return parsed.error();
    }

    const std::string_view raw_unit = trim_ascii(parsed.value().remainder);
    const std::string unit = to_lower_ascii(raw_unit);

    double scale = 1.0;
    if (unit.empty() || unit == "hz") {
        scale = 1.0;
    } else if (unit == "k" || unit == "khz") {
        scale = 1e3;
    } else if (unit == "m" || unit == "mhz") {
        scale = 1e6;
    } else if (unit == "g" || unit == "ghz") {
        scale = 1e9;
    } else if (unit == "t" || unit == "thz") {
        scale = 1e12;
    } else {
        return Error::make(ErrorCode::ParseError,
                           "Unrecognized frequency unit '" + std::string(raw_unit) +
                               "' in '" + std::string(text) + "'");
    }

    const double result = parsed.value().value * scale;
    if (!std::isfinite(result)) {
        return Error::make(ErrorCode::ParseError,
                           "Frequency value overflows double range: '" + std::string(text) + "'");
    }
    return result;
}

std::string format_power_dbm(double dbm, int precision) {
    return format_fixed_with_unit(dbm, precision, "dBm");
}

std::string format_time_s(double seconds, int precision) {
    if (!std::isfinite(seconds)) {
        return format_fixed_with_unit(seconds, precision, "s");
    }
    const double abs_s = std::abs(seconds);
    if (abs_s == 0.0 || abs_s >= 1.0) {
        return format_fixed_with_unit(seconds, precision, "s");
    }
    if (abs_s >= 1e-3) {
        return format_fixed_with_unit(seconds * 1e3, precision, "ms");
    }
    if (abs_s >= 1e-6) {
        return format_fixed_with_unit(seconds * 1e6, precision, "us");
    }
    if (abs_s >= 1e-9) {
        return format_fixed_with_unit(seconds * 1e9, precision, "ns");
    }
    return format_fixed_with_unit(seconds * 1e12, precision, "ps");
}

Result<double> parse_time_s(std::string_view text) {
    auto parsed = parse_number_prefix(text);
    if (!parsed) {
        return parsed.error();
    }

    const std::string_view raw_unit = trim_ascii(parsed.value().remainder);
    const std::string unit = to_lower_ascii(raw_unit);

    double scale = 1.0;
    if (unit.empty() || unit == "s" || unit == "sec") {
        scale = 1.0;
    } else if (unit == "ms") {
        scale = 1e-3;
    } else if (unit == "us" || raw_unit == "\xC2\xB5" "s" || raw_unit == "\xCE\xBC" "s") {
        scale = 1e-6;
    } else if (unit == "ns") {
        scale = 1e-9;
    } else if (unit == "ps") {
        scale = 1e-12;
    } else {
        return Error::make(ErrorCode::ParseError,
                           "Unrecognized time unit '" + std::string(raw_unit) +
                               "' in '" + std::string(text) + "'");
    }

    const double result = parsed.value().value * scale;
    if (!std::isfinite(result)) {
        return Error::make(ErrorCode::ParseError,
                           "Time value overflows double range: '" + std::string(text) + "'");
    }
    return result;
}

std::string format_voltage_v(double volts, int precision) {
    if (!std::isfinite(volts)) {
        return format_fixed_with_unit(volts, precision, "V");
    }
    const double abs_v = std::abs(volts);
    if (abs_v == 0.0 || abs_v >= 1.0) {
        return format_fixed_with_unit(volts, precision, "V");
    }
    if (abs_v >= 1e-3) {
        return format_fixed_with_unit(volts * 1e3, precision, "mV");
    }
    return format_fixed_with_unit(volts * 1e6, precision, "uV");
}

std::string format_current_a(double amps, int precision) {
    if (!std::isfinite(amps)) {
        return format_fixed_with_unit(amps, precision, "A");
    }
    const double abs_a = std::abs(amps);
    if (abs_a == 0.0 || abs_a >= 1.0) {
        return format_fixed_with_unit(amps, precision, "A");
    }
    if (abs_a >= 1e-3) {
        return format_fixed_with_unit(amps * 1e3, precision, "mA");
    }
    if (abs_a >= 1e-6) {
        return format_fixed_with_unit(amps * 1e6, precision, "uA");
    }
    return format_fixed_with_unit(amps * 1e9, precision, "nA");
}

Result<double> parse_double_strict(std::string_view text) {
    auto parsed = parse_number_prefix(text);
    if (!parsed) {
        return parsed.error();
    }
    if (!parsed.value().remainder.empty()) {
        return Error::make(ErrorCode::ParseError,
                           "Unexpected trailing characters '" + std::string(parsed.value().remainder) +
                               "' in '" + std::string(text) + "'");
    }
    return parsed.value().value;
}

// ---------------------------------------------------------------------------
// nlohmann::json serialization / deserialization
// ---------------------------------------------------------------------------

void to_json(nlohmann::json& j, Role v) {
    j = std::string(role_to_string(v));
}

void from_json(const nlohmann::json& j, Role& v) {
    if (j.is_string()) {
        const auto s = j.get<std::string>();
        const auto parsed = role_from_string(s);
        if (!parsed.has_value()) {
            throw std::invalid_argument("Invalid Role value: '" + s + "'");
        }
        v = *parsed;
        return;
    }
    if (j.is_number_integer()) {
        const auto raw = j.get<int32_t>();
        if (raw < static_cast<int32_t>(Role::Source) ||
            raw > static_cast<int32_t>(Role::AuxSource)) {
            throw std::invalid_argument("Role integer out of range: " + std::to_string(raw));
        }
        v = static_cast<Role>(raw);
        return;
    }
    throw std::invalid_argument("Expected string or integer for Role");
}

void to_json(nlohmann::json& j, ReadinessStatus v) {
    j = std::string(readiness_to_string(v));
}

void from_json(const nlohmann::json& j, ReadinessStatus& v) {
    if (j.is_string()) {
        const auto s = j.get<std::string>();
        const auto parsed = readiness_from_string(s);
        if (!parsed.has_value()) {
            throw std::invalid_argument("Invalid ReadinessStatus value: '" + s + "'");
        }
        v = *parsed;
        return;
    }
    if (j.is_number_integer()) {
        const auto raw = j.get<int32_t>();
        if (raw < static_cast<int32_t>(ReadinessStatus::Available) ||
            raw > static_cast<int32_t>(ReadinessStatus::Blocked)) {
            throw std::invalid_argument("ReadinessStatus integer out of range: " + std::to_string(raw));
        }
        v = static_cast<ReadinessStatus>(raw);
        return;
    }
    throw std::invalid_argument("Expected string or integer for ReadinessStatus");
}

void to_json(nlohmann::json& j, MeasurementKind v) {
    j = std::string(measurement_kind_to_string(v));
}

void from_json(const nlohmann::json& j, MeasurementKind& v) {
    if (j.is_string()) {
        const auto s = j.get<std::string>();
        const auto parsed = measurement_kind_from_string(s);
        if (!parsed.has_value()) {
            throw std::invalid_argument("Invalid MeasurementKind value: '" + s + "'");
        }
        v = *parsed;
        return;
    }
    if (j.is_number_integer()) {
        const auto raw = j.get<int32_t>();
        if (raw < static_cast<int32_t>(MeasurementKind::CwPowerSweep) ||
            raw > static_cast<int32_t>(MeasurementKind::WaferMapSweep)) {
            throw std::invalid_argument("MeasurementKind integer out of range: " + std::to_string(raw));
        }
        v = static_cast<MeasurementKind>(raw);
        return;
    }
    throw std::invalid_argument("Expected string or integer for MeasurementKind");
}

void to_json(nlohmann::json& j, const FrequencyRange& v) {
    j = nlohmann::json{
        {"min_hz", v.min_hz},
        {"max_hz", v.max_hz}
    };
}

void from_json(const nlohmann::json& j, FrequencyRange& v) {
    require_object(j, "FrequencyRange");
    v = FrequencyRange{};
    get_if_present(j, "min_hz", v.min_hz);
    get_if_present(j, "max_hz", v.max_hz);
}

void to_json(nlohmann::json& j, const PowerRange& v) {
    j = nlohmann::json{
        {"min_dbm", v.min_dbm},
        {"max_dbm", v.max_dbm}
    };
}

void from_json(const nlohmann::json& j, PowerRange& v) {
    require_object(j, "PowerRange");
    v = PowerRange{};
    get_if_present(j, "min_dbm", v.min_dbm);
    get_if_present(j, "max_dbm", v.max_dbm);
}

void to_json(nlohmann::json& j, const InstrumentCapabilities& v) {
    j = nlohmann::json{
        {"manufacturer", v.manufacturer},
        {"model", v.model},
        {"profile_id", v.profile_id},
        {"supported_roles", v.supported_roles},
        {"freq_range", v.freq_range},
        {"power_range", v.power_range},
        {"supports_pulse", v.supports_pulse},
        {"min_pulse_width_s", v.min_pulse_width_s},
        {"max_prf_hz", v.max_prf_hz},
        {"supports_ext_trigger", v.supports_ext_trigger},
        {"supports_10mhz_ref", v.supports_10mhz_ref},
        {"num_channels", v.num_channels},
        {"num_ports", v.num_ports},
        {"max_voltage_v", v.max_voltage_v},
        {"max_current_a", v.max_current_a},
        {"min_rbw_hz", v.min_rbw_hz},
        {"settling_time_s", v.settling_time_s}
    };
}

void from_json(const nlohmann::json& j, InstrumentCapabilities& v) {
    require_object(j, "InstrumentCapabilities");
    v = InstrumentCapabilities{};
    get_if_present(j, "manufacturer", v.manufacturer);
    get_if_present(j, "model", v.model);
    get_if_present(j, "profile_id", v.profile_id);
    get_if_present(j, "supported_roles", v.supported_roles);
    get_if_present(j, "freq_range", v.freq_range);
    get_if_present(j, "power_range", v.power_range);
    get_if_present(j, "supports_pulse", v.supports_pulse);
    get_if_present(j, "min_pulse_width_s", v.min_pulse_width_s);
    get_if_present(j, "max_prf_hz", v.max_prf_hz);
    get_if_present(j, "supports_ext_trigger", v.supports_ext_trigger);
    get_if_present(j, "supports_10mhz_ref", v.supports_10mhz_ref);
    get_if_present(j, "num_channels", v.num_channels);
    get_if_present(j, "num_ports", v.num_ports);
    get_if_present(j, "max_voltage_v", v.max_voltage_v);
    get_if_present(j, "max_current_a", v.max_current_a);
    get_if_present(j, "min_rbw_hz", v.min_rbw_hz);
    get_if_present(j, "settling_time_s", v.settling_time_s);
}

void to_json(nlohmann::json& j, const RoleAssignment& v) {
    j = nlohmann::json{
        {"role", v.role},
        {"resource_address", v.resource_address},
        {"profile_id", v.profile_id},
        {"connected", v.connected},
        {"idn", v.idn},
        {"capabilities", v.capabilities}
    };
}

void from_json(const nlohmann::json& j, RoleAssignment& v) {
    require_object(j, "RoleAssignment");
    v = RoleAssignment{};
    get_if_present(j, "role", v.role);
    get_if_present(j, "resource_address", v.resource_address);
    get_if_present(j, "profile_id", v.profile_id);
    get_if_present(j, "connected", v.connected);
    get_if_present(j, "idn", v.idn);
    get_if_present(j, "capabilities", v.capabilities);
}

void to_json(nlohmann::json& j, const ScanEntry& v) {
    j = nlohmann::json{
        {"kind", v.kind},
        {"name", v.name},
        {"status", v.status},
        {"reasons", v.reasons},
        {"required_roles", v.required_roles},
        {"missing_roles", v.missing_roles}
    };
}

void from_json(const nlohmann::json& j, ScanEntry& v) {
    require_object(j, "ScanEntry");
    v = ScanEntry{};
    get_if_present(j, "kind", v.kind);
    get_if_present(j, "name", v.name);
    get_if_present(j, "status", v.status);
    get_if_present(j, "reasons", v.reasons);
    get_if_present(j, "required_roles", v.required_roles);
    get_if_present(j, "missing_roles", v.missing_roles);
}

void to_json(nlohmann::json& j, const ScanReport& v) {
    j = nlohmann::json{
        {"timestamp_ms", v.timestamp_ms},
        {"bench", v.bench},
        {"measurements", v.measurements}
    };
}

void from_json(const nlohmann::json& j, ScanReport& v) {
    require_object(j, "ScanReport");
    v = ScanReport{};
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "bench", v.bench);
    get_if_present(j, "measurements", v.measurements);
}

void to_json(nlohmann::json& j, const BiasChannelConfig& v) {
    j = nlohmann::json{
        {"channel", v.channel},
        {"label", v.label},
        {"target_voltage_v", v.target_voltage_v},
        {"current_limit_a", v.current_limit_a},
        {"pinch_off_v", v.pinch_off_v},
        {"ramp_step_v", v.ramp_step_v},
        {"ramp_delay_s", v.ramp_delay_s},
        {"is_gate", v.is_gate}
    };
}

void from_json(const nlohmann::json& j, BiasChannelConfig& v) {
    require_object(j, "BiasChannelConfig");
    v = BiasChannelConfig{};
    get_if_present(j, "channel", v.channel);
    get_if_present(j, "label", v.label);
    get_if_present(j, "target_voltage_v", v.target_voltage_v);
    get_if_present(j, "current_limit_a", v.current_limit_a);
    get_if_present(j, "pinch_off_v", v.pinch_off_v);
    get_if_present(j, "ramp_step_v", v.ramp_step_v);
    get_if_present(j, "ramp_delay_s", v.ramp_delay_s);
    get_if_present(j, "is_gate", v.is_gate);
}

void to_json(nlohmann::json& j, const BiasReading& v) {
    j = nlohmann::json{
        {"channel", v.channel},
        {"voltage_v", v.voltage_v},
        {"current_a", v.current_a},
        {"output_enabled", v.output_enabled},
        {"in_compliance", v.in_compliance}
    };
}

void from_json(const nlohmann::json& j, BiasReading& v) {
    require_object(j, "BiasReading");
    v = BiasReading{};
    get_if_present(j, "channel", v.channel);
    get_if_present(j, "voltage_v", v.voltage_v);
    get_if_present(j, "current_a", v.current_a);
    get_if_present(j, "output_enabled", v.output_enabled);
    get_if_present(j, "in_compliance", v.in_compliance);
}

void to_json(nlohmann::json& j, const PulseTimingPlan& v) {
    j = nlohmann::json{
        {"enabled", v.enabled},
        {"period_s", v.period_s},
        {"drain_delay_s", v.drain_delay_s},
        {"drain_width_s", v.drain_width_s},
        {"rf_delay_s", v.rf_delay_s},
        {"rf_width_s", v.rf_width_s},
        {"sensor_gate_delay_s", v.sensor_gate_delay_s},
        {"sensor_gate_width_s", v.sensor_gate_width_s},
        {"ref_clock_hz", v.ref_clock_hz},
        {"use_external_trigger", v.use_external_trigger},
        {"pulsed_drain", v.pulsed_drain}
    };
}

void from_json(const nlohmann::json& j, PulseTimingPlan& v) {
    require_object(j, "PulseTimingPlan");
    v = PulseTimingPlan{};
    get_if_present(j, "enabled", v.enabled);
    get_if_present(j, "period_s", v.period_s);
    get_if_present(j, "drain_delay_s", v.drain_delay_s);
    get_if_present(j, "drain_width_s", v.drain_width_s);
    get_if_present(j, "rf_delay_s", v.rf_delay_s);
    get_if_present(j, "rf_width_s", v.rf_width_s);
    get_if_present(j, "sensor_gate_delay_s", v.sensor_gate_delay_s);
    get_if_present(j, "sensor_gate_width_s", v.sensor_gate_width_s);
    get_if_present(j, "ref_clock_hz", v.ref_clock_hz);
    get_if_present(j, "use_external_trigger", v.use_external_trigger);
    get_if_present(j, "pulsed_drain", v.pulsed_drain);
}

void to_json(nlohmann::json& j, const TimingViolation& v) {
    j = nlohmann::json{
        {"code", v.code},
        {"severity", v.severity},
        {"message", v.message}
    };
}

void from_json(const nlohmann::json& j, TimingViolation& v) {
    require_object(j, "TimingViolation");
    v = TimingViolation{};
    get_if_present(j, "code", v.code);
    get_if_present(j, "severity", v.severity);
    get_if_present(j, "message", v.message);
}

void to_json(nlohmann::json& j, const TimingValidationResult& v) {
    j = nlohmann::json{
        {"valid", v.valid},
        {"duty_cycle_pct", v.duty_cycle_pct},
        {"prf_hz", v.prf_hz},
        {"violations", v.violations}
    };
}

void from_json(const nlohmann::json& j, TimingValidationResult& v) {
    require_object(j, "TimingValidationResult");
    v = TimingValidationResult{};
    get_if_present(j, "valid", v.valid);
    get_if_present(j, "duty_cycle_pct", v.duty_cycle_pct);
    get_if_present(j, "prf_hz", v.prf_hz);
    get_if_present(j, "violations", v.violations);
}

void to_json(nlohmann::json& j, const PowerSweepPoint& v) {
    j = nlohmann::json{
        {"freq_hz", v.freq_hz},
        {"target_pin_dbm", v.target_pin_dbm},
        {"source_set_dbm", v.source_set_dbm},
        {"pin_meas_dbm", v.pin_meas_dbm},
        {"pout_meas_dbm", v.pout_meas_dbm},
        {"pin_dut_dbm", v.pin_dut_dbm},
        {"pout_dut_dbm", v.pout_dut_dbm},
        {"gain_db", v.gain_db},
        {"vds_v", v.vds_v},
        {"ids_a", v.ids_a},
        {"vgs_v", v.vgs_v},
        {"igs_a", v.igs_a},
        {"dc_power_w", v.dc_power_w},
        {"pae_pct", v.pae_pct},
        {"drain_eff_pct", v.drain_eff_pct},
        {"pulsed", v.pulsed},
        {"duty_cycle", v.duty_cycle}
    };
}

void from_json(const nlohmann::json& j, PowerSweepPoint& v) {
    require_object(j, "PowerSweepPoint");
    v = PowerSweepPoint{};
    get_if_present(j, "freq_hz", v.freq_hz);
    get_if_present(j, "target_pin_dbm", v.target_pin_dbm);
    get_if_present(j, "source_set_dbm", v.source_set_dbm);
    get_if_present(j, "pin_meas_dbm", v.pin_meas_dbm);
    get_if_present(j, "pout_meas_dbm", v.pout_meas_dbm);
    get_if_present(j, "pin_dut_dbm", v.pin_dut_dbm);
    get_if_present(j, "pout_dut_dbm", v.pout_dut_dbm);
    get_if_present(j, "gain_db", v.gain_db);
    get_if_present(j, "vds_v", v.vds_v);
    get_if_present(j, "ids_a", v.ids_a);
    get_if_present(j, "vgs_v", v.vgs_v);
    get_if_present(j, "igs_a", v.igs_a);
    get_if_present(j, "dc_power_w", v.dc_power_w);
    get_if_present(j, "pae_pct", v.pae_pct);
    get_if_present(j, "drain_eff_pct", v.drain_eff_pct);
    get_if_present(j, "pulsed", v.pulsed);
    get_if_present(j, "duty_cycle", v.duty_cycle);
}

void to_json(nlohmann::json& j, const PowerSweepResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"points", v.points},
        {"small_signal_gain_db", v.small_signal_gain_db},
        {"p1db_in_dbm", v.p1db_in_dbm},
        {"p1db_out_dbm", v.p1db_out_dbm},
        {"psat_dbm", v.psat_dbm},
        {"max_pae_pct", v.max_pae_pct},
        {"aborted", v.aborted},
        {"abort_reason", v.abort_reason}
    };
}

void from_json(const nlohmann::json& j, PowerSweepResult& v) {
    require_object(j, "PowerSweepResult");
    v = PowerSweepResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "points", v.points);
    get_if_present(j, "small_signal_gain_db", v.small_signal_gain_db);
    get_if_present(j, "p1db_in_dbm", v.p1db_in_dbm);
    get_if_present(j, "p1db_out_dbm", v.p1db_out_dbm);
    get_if_present(j, "psat_dbm", v.psat_dbm);
    get_if_present(j, "max_pae_pct", v.max_pae_pct);
    get_if_present(j, "aborted", v.aborted);
    get_if_present(j, "abort_reason", v.abort_reason);
}

void to_json(nlohmann::json& j, const VnaPoint& v) {
    j = nlohmann::json{
        {"freq_hz", v.freq_hz},
        {"s11", complex_to_json(v.s11)},
        {"s21", complex_to_json(v.s21)},
        {"s12", complex_to_json(v.s12)},
        {"s22", complex_to_json(v.s22)}
    };
}

void from_json(const nlohmann::json& j, VnaPoint& v) {
    require_object(j, "VnaPoint");
    v = VnaPoint{};
    get_if_present(j, "freq_hz", v.freq_hz);
    get_complex_if_present(j, "s11", v.s11);
    get_complex_if_present(j, "s21", v.s21);
    get_complex_if_present(j, "s12", v.s12);
    get_complex_if_present(j, "s22", v.s22);
}

void to_json(nlohmann::json& j, const VnaSweepResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"z0_ohms", v.z0_ohms},
        {"calibrated", v.calibrated},
        {"points", v.points}
    };
}

void from_json(const nlohmann::json& j, VnaSweepResult& v) {
    require_object(j, "VnaSweepResult");
    v = VnaSweepResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "z0_ohms", v.z0_ohms);
    get_if_present(j, "calibrated", v.calibrated);
    get_if_present(j, "points", v.points);
}

void to_json(nlohmann::json& j, const HarmonicPeak& v) {
    j = nlohmann::json{
        {"order", v.order},
        {"freq_hz", v.freq_hz},
        {"power_dbm", v.power_dbm},
        {"dbc", v.dbc}
    };
}

void from_json(const nlohmann::json& j, HarmonicPeak& v) {
    require_object(j, "HarmonicPeak");
    v = HarmonicPeak{};
    get_if_present(j, "order", v.order);
    get_if_present(j, "freq_hz", v.freq_hz);
    get_if_present(j, "power_dbm", v.power_dbm);
    get_if_present(j, "dbc", v.dbc);
}

void to_json(nlohmann::json& j, const SpectrumResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"start_hz", v.start_hz},
        {"stop_hz", v.stop_hz},
        {"rbw_hz", v.rbw_hz},
        {"freqs_hz", v.freqs_hz},
        {"power_dbm", v.power_dbm},
        {"harmonics", v.harmonics},
        {"channel_power_dbm", v.channel_power_dbm},
        {"acpr_lower_dbc", v.acpr_lower_dbc},
        {"acpr_upper_dbc", v.acpr_upper_dbc}
    };
}

void from_json(const nlohmann::json& j, SpectrumResult& v) {
    require_object(j, "SpectrumResult");
    v = SpectrumResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "start_hz", v.start_hz);
    get_if_present(j, "stop_hz", v.stop_hz);
    get_if_present(j, "rbw_hz", v.rbw_hz);
    get_if_present(j, "freqs_hz", v.freqs_hz);
    get_if_present(j, "power_dbm", v.power_dbm);
    get_if_present(j, "harmonics", v.harmonics);
    get_if_present(j, "channel_power_dbm", v.channel_power_dbm);
    get_if_present(j, "acpr_lower_dbc", v.acpr_lower_dbc);
    get_if_present(j, "acpr_upper_dbc", v.acpr_upper_dbc);
}

void to_json(nlohmann::json& j, const SwitchRoute& v) {
    j = nlohmann::json{
        {"bank", v.bank},
        {"port", v.port},
        {"label", v.label}
    };
}

void from_json(const nlohmann::json& j, SwitchRoute& v) {
    require_object(j, "SwitchRoute");
    v = SwitchRoute{};
    get_if_present(j, "bank", v.bank);
    get_if_present(j, "port", v.port);
    get_if_present(j, "label", v.label);
}

void to_json(nlohmann::json& j, SpecOutcome v) {
    j = std::string(spec_outcome_to_string(v));
}

void from_json(const nlohmann::json& j, SpecOutcome& v) {
    if (j.is_string()) {
        const auto s = j.get<std::string>();
        const auto parsed = spec_outcome_from_string(s);
        if (!parsed.has_value()) {
            throw std::invalid_argument("Invalid SpecOutcome value: '" + s + "'");
        }
        v = *parsed;
        return;
    }
    if (j.is_number_integer()) {
        const auto raw = j.get<int32_t>();
        if (raw < static_cast<int32_t>(SpecOutcome::Pass) ||
            raw > static_cast<int32_t>(SpecOutcome::NotEvaluated)) {
            throw std::invalid_argument("SpecOutcome integer out of range: " + std::to_string(raw));
        }
        v = static_cast<SpecOutcome>(raw);
        return;
    }
    throw std::invalid_argument("Expected string or integer for SpecOutcome");
}

void to_json(nlohmann::json& j, const SpecLimit& v) {
    j = nlohmann::json{
        {"metric_name", v.metric_name},
        {"unit", v.unit},
        {"min_val", optional_double_to_json(v.min_val)},
        {"max_val", optional_double_to_json(v.max_val)}
    };
}

void from_json(const nlohmann::json& j, SpecLimit& v) {
    require_object(j, "SpecLimit");
    v = SpecLimit{};
    get_if_present(j, "metric_name", v.metric_name);
    get_if_present(j, "unit", v.unit);
    get_optional_double_if_present(j, "min_val", v.min_val);
    get_optional_double_if_present(j, "max_val", v.max_val);
}

void to_json(nlohmann::json& j, const MeasurementEvaluation& v) {
    j = nlohmann::json{
        {"phase_name", v.phase_name},
        {"metric_name", v.metric_name},
        {"unit", v.unit},
        {"measured_value", v.measured_value},
        {"min_limit", optional_double_to_json(v.min_limit)},
        {"max_limit", optional_double_to_json(v.max_limit)},
        {"normalized_pos", v.normalized_pos},
        {"duration_ms", v.duration_ms},
        {"outcome", v.outcome},
        {"plot_ref", v.plot_ref}
    };
}

void from_json(const nlohmann::json& j, MeasurementEvaluation& v) {
    require_object(j, "MeasurementEvaluation");
    v = MeasurementEvaluation{};
    get_if_present(j, "phase_name", v.phase_name);
    get_if_present(j, "metric_name", v.metric_name);
    get_if_present(j, "unit", v.unit);
    get_if_present(j, "measured_value", v.measured_value);
    get_optional_double_if_present(j, "min_limit", v.min_limit);
    get_optional_double_if_present(j, "max_limit", v.max_limit);
    get_if_present(j, "normalized_pos", v.normalized_pos);
    get_if_present(j, "duration_ms", v.duration_ms);
    get_if_present(j, "outcome", v.outcome);
    get_if_present(j, "plot_ref", v.plot_ref);
}

void to_json(nlohmann::json& j, const NoiseFigurePoint& v) {
    j = nlohmann::json{
        {"freq_hz", v.freq_hz},
        {"enr_db", v.enr_db},
        {"y_factor_db", v.y_factor_db},
        {"nf_total_db", v.nf_total_db},
        {"rx_nf_db", v.rx_nf_db},
        {"dut_gain_db", v.dut_gain_db},
        {"nf_dut_db", v.nf_dut_db}
    };
}

void from_json(const nlohmann::json& j, NoiseFigurePoint& v) {
    require_object(j, "NoiseFigurePoint");
    v = NoiseFigurePoint{};
    get_if_present(j, "freq_hz", v.freq_hz);
    get_if_present(j, "enr_db", v.enr_db);
    get_if_present(j, "y_factor_db", v.y_factor_db);
    get_if_present(j, "nf_total_db", v.nf_total_db);
    get_if_present(j, "rx_nf_db", v.rx_nf_db);
    get_if_present(j, "dut_gain_db", v.dut_gain_db);
    get_if_present(j, "nf_dut_db", v.nf_dut_db);
}

void to_json(nlohmann::json& j, const NoiseFigureResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"points", v.points},
        {"avg_nf_db", v.avg_nf_db},
        {"min_nf_db", v.min_nf_db},
        {"max_nf_db", v.max_nf_db}
    };
}

void from_json(const nlohmann::json& j, NoiseFigureResult& v) {
    require_object(j, "NoiseFigureResult");
    v = NoiseFigureResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "points", v.points);
    get_if_present(j, "avg_nf_db", v.avg_nf_db);
    get_if_present(j, "min_nf_db", v.min_nf_db);
    get_if_present(j, "max_nf_db", v.max_nf_db);
}

void to_json(nlohmann::json& j, const Imd3Point& v) {
    j = nlohmann::json{
        {"center_freq_hz", v.center_freq_hz},
        {"tone_spacing_hz", v.tone_spacing_hz},
        {"pin_per_tone_dbm", v.pin_per_tone_dbm},
        {"p_fund_low_dbm", v.p_fund_low_dbm},
        {"p_fund_high_dbm", v.p_fund_high_dbm},
        {"p_im3_low_dbm", v.p_im3_low_dbm},
        {"p_im3_high_dbm", v.p_im3_high_dbm},
        {"imd3_dbc", v.imd3_dbc},
        {"oip3_dbm", v.oip3_dbm},
        {"iip3_dbm", v.iip3_dbm},
        {"sfdr_db", v.sfdr_db}
    };
}

void from_json(const nlohmann::json& j, Imd3Point& v) {
    require_object(j, "Imd3Point");
    v = Imd3Point{};
    get_if_present(j, "center_freq_hz", v.center_freq_hz);
    get_if_present(j, "tone_spacing_hz", v.tone_spacing_hz);
    get_if_present(j, "pin_per_tone_dbm", v.pin_per_tone_dbm);
    get_if_present(j, "p_fund_low_dbm", v.p_fund_low_dbm);
    get_if_present(j, "p_fund_high_dbm", v.p_fund_high_dbm);
    get_if_present(j, "p_im3_low_dbm", v.p_im3_low_dbm);
    get_if_present(j, "p_im3_high_dbm", v.p_im3_high_dbm);
    get_if_present(j, "imd3_dbc", v.imd3_dbc);
    get_if_present(j, "oip3_dbm", v.oip3_dbm);
    get_if_present(j, "iip3_dbm", v.iip3_dbm);
    get_if_present(j, "sfdr_db", v.sfdr_db);
}

void to_json(nlohmann::json& j, const Imd3Result& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"points", v.points},
        {"avg_oip3_dbm", v.avg_oip3_dbm},
        {"avg_iip3_dbm", v.avg_iip3_dbm}
    };
}

void from_json(const nlohmann::json& j, Imd3Result& v) {
    require_object(j, "Imd3Result");
    v = Imd3Result{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "points", v.points);
    get_if_present(j, "avg_oip3_dbm", v.avg_oip3_dbm);
    get_if_present(j, "avg_iip3_dbm", v.avg_iip3_dbm);
}

void to_json(nlohmann::json& j, const PhaseNoisePoint& v) {
    j = nlohmann::json{
        {"offset_hz", v.offset_hz},
        {"dbc_per_hz", v.dbc_per_hz}
    };
}

void from_json(const nlohmann::json& j, PhaseNoisePoint& v) {
    require_object(j, "PhaseNoisePoint");
    v = PhaseNoisePoint{};
    get_if_present(j, "offset_hz", v.offset_hz);
    get_if_present(j, "dbc_per_hz", v.dbc_per_hz);
}

void to_json(nlohmann::json& j, const PhaseNoiseResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"carrier_hz", v.carrier_hz},
        {"integrate_start_hz", v.integrate_start_hz},
        {"integrate_stop_hz", v.integrate_stop_hz},
        {"points", v.points},
        {"rms_jitter_fs", v.rms_jitter_fs},
        {"integrated_phase_deg", v.integrated_phase_deg},
        {"spot_10khz_dbc", v.spot_10khz_dbc},
        {"spot_1mhz_dbc", v.spot_1mhz_dbc}
    };
}

void from_json(const nlohmann::json& j, PhaseNoiseResult& v) {
    require_object(j, "PhaseNoiseResult");
    v = PhaseNoiseResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "carrier_hz", v.carrier_hz);
    get_if_present(j, "integrate_start_hz", v.integrate_start_hz);
    get_if_present(j, "integrate_stop_hz", v.integrate_stop_hz);
    get_if_present(j, "points", v.points);
    get_if_present(j, "rms_jitter_fs", v.rms_jitter_fs);
    get_if_present(j, "integrated_phase_deg", v.integrated_phase_deg);
    get_if_present(j, "spot_10khz_dbc", v.spot_10khz_dbc);
    get_if_present(j, "spot_1mhz_dbc", v.spot_1mhz_dbc);
}

void to_json(nlohmann::json& j, const Vna4PortPoint& v) {
    j = nlohmann::json{
        {"freq_hz", v.freq_hz},
        {"se", complex_array16_to_json(v.se)},
        {"sdd11", complex_to_json(v.sdd11)},
        {"sdd21", complex_to_json(v.sdd21)},
        {"sdd12", complex_to_json(v.sdd12)},
        {"sdd22", complex_to_json(v.sdd22)},
        {"scd21", complex_to_json(v.scd21)},
        {"sdc21", complex_to_json(v.sdc21)},
        {"scc21", complex_to_json(v.scc21)}
    };
}

void from_json(const nlohmann::json& j, Vna4PortPoint& v) {
    require_object(j, "Vna4PortPoint");
    v = Vna4PortPoint{};
    get_if_present(j, "freq_hz", v.freq_hz);
    get_complex_array16_if_present(j, "se", v.se);
    get_complex_if_present(j, "sdd11", v.sdd11);
    get_complex_if_present(j, "sdd21", v.sdd21);
    get_complex_if_present(j, "sdd12", v.sdd12);
    get_complex_if_present(j, "sdd22", v.sdd22);
    get_complex_if_present(j, "scd21", v.scd21);
    get_complex_if_present(j, "sdc21", v.sdc21);
    get_complex_if_present(j, "scc21", v.scc21);
}

void to_json(nlohmann::json& j, const TdrPoint& v) {
    j = nlohmann::json{
        {"time_ns", v.time_ns},
        {"distance_mm", v.distance_mm},
        {"rho", v.rho},
        {"impedance_ohm", v.impedance_ohm}
    };
}

void from_json(const nlohmann::json& j, TdrPoint& v) {
    require_object(j, "TdrPoint");
    v = TdrPoint{};
    get_if_present(j, "time_ns", v.time_ns);
    get_if_present(j, "distance_mm", v.distance_mm);
    get_if_present(j, "rho", v.rho);
    get_if_present(j, "impedance_ohm", v.impedance_ohm);
}

void to_json(nlohmann::json& j, const Vna4PortResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"z0_ohms", v.z0_ohms},
        {"trl_calibrated", v.trl_calibrated},
        {"points", v.points},
        {"tdr_trace", v.tdr_trace},
        {"min_sdd21_db", v.min_sdd21_db},
        {"max_scd21_db", v.max_scd21_db},
        {"peak_tdr_ohm", v.peak_tdr_ohm}
    };
}

void from_json(const nlohmann::json& j, Vna4PortResult& v) {
    require_object(j, "Vna4PortResult");
    v = Vna4PortResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "z0_ohms", v.z0_ohms);
    get_if_present(j, "trl_calibrated", v.trl_calibrated);
    get_if_present(j, "points", v.points);
    get_if_present(j, "tdr_trace", v.tdr_trace);
    get_if_present(j, "min_sdd21_db", v.min_sdd21_db);
    get_if_present(j, "max_scd21_db", v.max_scd21_db);
    get_if_present(j, "peak_tdr_ohm", v.peak_tdr_ohm);
}

void to_json(nlohmann::json& j, const IqEvmResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"qam_order", v.qam_order},
        {"sample_rate_hz", v.sample_rate_hz},
        {"evm_no_dpd_pct", v.evm_no_dpd_pct},
        {"evm_dpd_pct", v.evm_dpd_pct},
        {"mer_db", v.mer_db},
        {"eye_height_norm", v.eye_height_norm},
        {"eye_width_ui", v.eye_width_ui},
        {"rx_symbols_raw", complex_vec_to_json(v.rx_symbols_raw)},
        {"rx_symbols_dpd", complex_vec_to_json(v.rx_symbols_dpd)},
        {"dpd_coeffs", complex_vec_to_json(v.dpd_coeffs)},
        {"eye_time_ui", v.eye_time_ui},
        {"eye_trace_v", v.eye_trace_v}
    };
}

void from_json(const nlohmann::json& j, IqEvmResult& v) {
    require_object(j, "IqEvmResult");
    v = IqEvmResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "qam_order", v.qam_order);
    get_if_present(j, "sample_rate_hz", v.sample_rate_hz);
    get_if_present(j, "evm_no_dpd_pct", v.evm_no_dpd_pct);
    get_if_present(j, "evm_dpd_pct", v.evm_dpd_pct);
    get_if_present(j, "mer_db", v.mer_db);
    get_if_present(j, "eye_height_norm", v.eye_height_norm);
    get_if_present(j, "eye_width_ui", v.eye_width_ui);
    get_complex_vec_if_present(j, "rx_symbols_raw", v.rx_symbols_raw);
    get_complex_vec_if_present(j, "rx_symbols_dpd", v.rx_symbols_dpd);
    get_complex_vec_if_present(j, "dpd_coeffs", v.dpd_coeffs);
    get_if_present(j, "eye_time_ui", v.eye_time_ui);
    get_if_present(j, "eye_trace_v", v.eye_trace_v);
}

void to_json(nlohmann::json& j, const LoadPullPoint& v) {
    j = nlohmann::json{
        {"gamma_load", complex_to_json(v.gamma_load)},
        {"z_load_ohm", complex_to_json(v.z_load_ohm)},
        {"pout_dbm", v.pout_dbm},
        {"gain_db", v.gain_db},
        {"pae_pct", v.pae_pct}
    };
}

void from_json(const nlohmann::json& j, LoadPullPoint& v) {
    require_object(j, "LoadPullPoint");
    v = LoadPullPoint{};
    get_complex_if_present(j, "gamma_load", v.gamma_load);
    get_complex_if_present(j, "z_load_ohm", v.z_load_ohm);
    get_if_present(j, "pout_dbm", v.pout_dbm);
    get_if_present(j, "gain_db", v.gain_db);
    get_if_present(j, "pae_pct", v.pae_pct);
}

void to_json(nlohmann::json& j, const LoadPullContour& v) {
    j = nlohmann::json{
        {"level_value", v.level_value},
        {"metric", v.metric},
        {"gamma_ring", complex_vec_to_json(v.gamma_ring)}
    };
}

void from_json(const nlohmann::json& j, LoadPullContour& v) {
    require_object(j, "LoadPullContour");
    v = LoadPullContour{};
    get_if_present(j, "level_value", v.level_value);
    get_if_present(j, "metric", v.metric);
    get_complex_vec_if_present(j, "gamma_ring", v.gamma_ring);
}

void to_json(nlohmann::json& j, const LoadPullResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"timestamp_ms", v.timestamp_ms},
        {"freq_hz", v.freq_hz},
        {"pin_dbm", v.pin_dbm},
        {"points", v.points},
        {"opt_gamma_pae", complex_to_json(v.opt_gamma_pae)},
        {"max_pae_pct", v.max_pae_pct},
        {"opt_gamma_pout", complex_to_json(v.opt_gamma_pout)},
        {"max_pout_dbm", v.max_pout_dbm},
        {"pae_contours", v.pae_contours},
        {"pout_contours", v.pout_contours}
    };
}

void from_json(const nlohmann::json& j, LoadPullResult& v) {
    require_object(j, "LoadPullResult");
    v = LoadPullResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "freq_hz", v.freq_hz);
    get_if_present(j, "pin_dbm", v.pin_dbm);
    get_if_present(j, "points", v.points);
    get_complex_if_present(j, "opt_gamma_pae", v.opt_gamma_pae);
    get_if_present(j, "max_pae_pct", v.max_pae_pct);
    get_complex_if_present(j, "opt_gamma_pout", v.opt_gamma_pout);
    get_if_present(j, "max_pout_dbm", v.max_pout_dbm);
    get_if_present(j, "pae_contours", v.pae_contours);
    get_if_present(j, "pout_contours", v.pout_contours);
}

void to_json(nlohmann::json& j, const WaferDieResult& v) {
    j = nlohmann::json{
        {"col", v.col},
        {"row", v.row},
        {"gain_db", v.gain_db},
        {"p1db_dbm", v.p1db_dbm},
        {"pae_pct", v.pae_pct},
        {"nf_db", v.nf_db},
        {"outcome", v.outcome}
    };
}

void from_json(const nlohmann::json& j, WaferDieResult& v) {
    require_object(j, "WaferDieResult");
    v = WaferDieResult{};
    get_if_present(j, "col", v.col);
    get_if_present(j, "row", v.row);
    get_if_present(j, "gain_db", v.gain_db);
    get_if_present(j, "p1db_dbm", v.p1db_dbm);
    get_if_present(j, "pae_pct", v.pae_pct);
    get_if_present(j, "nf_db", v.nf_db);
    get_if_present(j, "outcome", v.outcome);
}

void to_json(nlohmann::json& j, const WaferMapResult& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"wafer_id", v.wafer_id},
        {"timestamp_ms", v.timestamp_ms},
        {"wafer_radius_dies", v.wafer_radius_dies},
        {"dies", v.dies},
        {"pass_count", v.pass_count},
        {"marginal_count", v.marginal_count},
        {"fail_count", v.fail_count},
        {"yield_pct", v.yield_pct}
    };
}

void from_json(const nlohmann::json& j, WaferMapResult& v) {
    require_object(j, "WaferMapResult");
    v = WaferMapResult{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "wafer_id", v.wafer_id);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "wafer_radius_dies", v.wafer_radius_dies);
    get_if_present(j, "dies", v.dies);
    get_if_present(j, "pass_count", v.pass_count);
    get_if_present(j, "marginal_count", v.marginal_count);
    get_if_present(j, "fail_count", v.fail_count);
    get_if_present(j, "yield_pct", v.yield_pct);
}

} // namespace rflab
