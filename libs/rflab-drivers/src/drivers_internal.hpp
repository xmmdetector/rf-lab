#pragma once

#include <rflab/core/json_serialization.hpp>
#include <rflab/drivers/driver_registry.hpp>
#include <rflab/transport/pxi_dll_host.hpp>
#include <rflab_plugin.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace rflab::drivers::internal {

constexpr bool is_ascii_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

constexpr char ascii_tolower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr char ascii_toupper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

[[nodiscard]] inline std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] inline std::string_view strip_trailing_crlf(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] inline std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(ascii_tolower(c));
    }
    return out;
}

[[nodiscard]] inline std::string to_upper_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(ascii_toupper(c));
    }
    return out;
}

[[nodiscard]] inline bool iequals_ascii(std::string_view a, std::string_view b) noexcept {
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

[[nodiscard]] inline bool icontains_ascii(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (ascii_tolower(haystack[i + j]) != ascii_tolower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline bool starts_with_ci(std::string_view text, std::string_view prefix) noexcept {
    if (prefix.size() > text.size()) {
        return false;
    }
    return iequals_ascii(text.substr(0, prefix.size()), prefix);
}

[[nodiscard]] inline std::vector<std::string_view> split_sv(std::string_view sv, char delim) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start <= sv.size()) {
        const size_t pos = sv.find(delim, start);
        if (pos == std::string_view::npos) {
            parts.push_back(sv.substr(start));
            break;
        }
        parts.push_back(sv.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

// Locale-independent numeric formatting for SCPI wire commands.
[[nodiscard]] inline Result<std::string> format_scpi_double(double value, int precision = 12) {
    if (!std::isfinite(value)) {
        return Error::make(ErrorCode::InvalidArgument, "Non-finite value cannot be sent over SCPI");
    }
    if (value == 0.0) {
        value = 0.0; // Canonicalize -0.0
    }
    const int clamped = std::clamp(precision, 1, 15);
    char buf[64]{};
    const auto [ptr, ec] = std::to_chars(
        buf, buf + sizeof(buf), value, std::chars_format::general, clamped);
    if (ec == std::errc{}) {
        return std::string(buf, static_cast<size_t>(ptr - buf));
    }
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::setprecision(clamped) << value;
    return oss.str();
}

// Single-pass template substitution of {key} placeholders; unknown keys stay untouched
// so literal braces (e.g. Lua/TSP tables) are never corrupted.
[[nodiscard]] inline std::string render_command(
    std::string_view tmpl,
    const std::unordered_map<std::string, std::string>& vars) {
    std::string out;
    out.reserve(tmpl.size() + 32);

    size_t i = 0;
    while (i < tmpl.size()) {
        if (tmpl[i] == '{') {
            const size_t close = tmpl.find('}', i + 1);
            if (close != std::string_view::npos) {
                const std::string key(tmpl.substr(i + 1, close - i - 1));
                if (const auto it = vars.find(key); it != vars.end()) {
                    out.append(it->second);
                    i = close + 1;
                    continue;
                }
            }
        }
        out.push_back(tmpl[i]);
        ++i;
    }
    return out;
}

[[nodiscard]] inline std::string apply_eol(std::string cmd, const QuirkConfig& quirks) {
    cmd = std::string(strip_trailing_crlf(cmd));
    if (quirks.eol == "\r\n") {
        cmd.append("\r\n");
    } else if (quirks.eol == "\r") {
        cmd.push_back('\r');
    }
    // For "\n" (default), underlying transports append LF automatically if missing.
    return cmd;
}

[[nodiscard]] inline bool has_role(const InstrumentCapabilities& caps, Role role) noexcept {
    return std::find(caps.supported_roles.begin(), caps.supported_roles.end(), role) !=
           caps.supported_roles.end();
}

inline void apply_option_override(
    InstrumentCapabilities& caps,
    const OptionOverride& ov,
    bool monotonic_expand = true) {
    if (ov.min_freq_hz.has_value()) {
        if (!monotonic_expand || caps.freq_range.min_hz <= 0.0 ||
            *ov.min_freq_hz < caps.freq_range.min_hz) {
            caps.freq_range.min_hz = *ov.min_freq_hz;
        }
    }
    if (ov.max_freq_hz.has_value()) {
        if (!monotonic_expand || *ov.max_freq_hz > caps.freq_range.max_hz) {
            caps.freq_range.max_hz = *ov.max_freq_hz;
        }
    }
    if (ov.max_power_dbm.has_value()) {
        if (!monotonic_expand || *ov.max_power_dbm > caps.power_range.max_dbm) {
            caps.power_range.max_dbm = *ov.max_power_dbm;
        }
    }
    if (ov.supports_pulse.has_value()) {
        caps.supports_pulse = monotonic_expand ? (caps.supports_pulse || *ov.supports_pulse)
                                               : *ov.supports_pulse;
    }
    if (ov.min_pulse_width_s.has_value()) {
        if (!monotonic_expand || caps.min_pulse_width_s <= 0.0 ||
            (*ov.min_pulse_width_s > 0.0 && *ov.min_pulse_width_s < caps.min_pulse_width_s)) {
            caps.min_pulse_width_s = *ov.min_pulse_width_s;
        }
    }
}

[[nodiscard]] inline nlohmann::json quirks_to_json(const QuirkConfig& q) {
    return nlohmann::json{
        {"dialect", q.dialect},
        {"eol", q.eol},
        {"nan_overrange_threshold", q.nan_overrange_threshold},
        {"csv_value_column", q.csv_value_column},
        {"force_ascii_data", q.force_ascii_data},
        {"force_byte_order_swap", q.force_byte_order_swap},
        {"init_cont_off_before_fetch", q.init_cont_off_before_fetch},
        {"use_opc_sync", q.use_opc_sync},
        {"drain_error_queue", q.drain_error_queue},
        {"settling_delay_ms", q.settling_delay_ms},
        {"probe_min_max_on_connect", q.probe_min_max_on_connect},
        {"probe_opt_on_connect", q.probe_opt_on_connect},
        {"response_regex", q.response_regex}
    };
}

inline void quirks_from_json(const nlohmann::json& j, QuirkConfig& q) {
    if (!j.is_object()) {
        return;
    }
    auto set_if = [&j](const char* key, auto& out) {
        if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
            it->get_to(out);
        }
    };
    set_if("dialect", q.dialect);
    set_if("eol", q.eol);
    set_if("nan_overrange_threshold", q.nan_overrange_threshold);
    set_if("csv_value_column", q.csv_value_column);
    set_if("force_ascii_data", q.force_ascii_data);
    set_if("force_byte_order_swap", q.force_byte_order_swap);
    set_if("init_cont_off_before_fetch", q.init_cont_off_before_fetch);
    set_if("use_opc_sync", q.use_opc_sync);
    set_if("drain_error_queue", q.drain_error_queue);
    set_if("settling_delay_ms", q.settling_delay_ms);
    set_if("probe_min_max_on_connect", q.probe_min_max_on_connect);
    set_if("probe_opt_on_connect", q.probe_opt_on_connect);
    set_if("response_regex", q.response_regex);
}

[[nodiscard]] inline nlohmann::json option_override_to_json(const OptionOverride& ov) {
    nlohmann::json j = nlohmann::json{{"option_token", ov.option_token}};
    if (ov.max_freq_hz.has_value()) {
        j["max_freq_hz"] = *ov.max_freq_hz;
    }
    if (ov.min_freq_hz.has_value()) {
        j["min_freq_hz"] = *ov.min_freq_hz;
    }
    if (ov.max_power_dbm.has_value()) {
        j["max_power_dbm"] = *ov.max_power_dbm;
    }
    if (ov.supports_pulse.has_value()) {
        j["supports_pulse"] = *ov.supports_pulse;
    }
    if (ov.min_pulse_width_s.has_value()) {
        j["min_pulse_width_s"] = *ov.min_pulse_width_s;
    }
    return j;
}

inline void option_override_from_json(const nlohmann::json& j, OptionOverride& ov) {
    if (!j.is_object()) {
        return;
    }
    if (const auto it = j.find("option_token"); it != j.end() && !it->is_null()) {
        it->get_to(ov.option_token);
    }
    auto set_opt = [&j](const char* key, auto& opt_out) {
        if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
            using ValueT = typename std::decay_t<decltype(opt_out)>::value_type;
            opt_out = it->get<ValueT>();
        }
    };
    set_opt("max_freq_hz", ov.max_freq_hz);
    set_opt("min_freq_hz", ov.min_freq_hz);
    set_opt("max_power_dbm", ov.max_power_dbm);
    set_opt("supports_pulse", ov.supports_pulse);
    set_opt("min_pulse_width_s", ov.min_pulse_width_s);
}

[[nodiscard]] inline nlohmann::json profile_to_json(const DriverProfile& p) {
    nlohmann::json caps_j = p.capabilities;
    nlohmann::json overrides_j = nlohmann::json::array();
    for (const auto& ov : p.option_overrides) {
        overrides_j.push_back(option_override_to_json(ov));
    }
    nlohmann::json cmds_j = nlohmann::json::object();
    std::vector<std::string> sorted_keys;
    sorted_keys.reserve(p.commands.size());
    for (const auto& [k, v] : p.commands) {
        sorted_keys.push_back(k);
    }
    std::sort(sorted_keys.begin(), sorted_keys.end());
    for (const auto& k : sorted_keys) {
        cmds_j[k] = p.commands.at(k);
    }

    return nlohmann::json{
        {"profile_id", p.profile_id},
        {"manufacturer", p.manufacturer},
        {"model", p.model},
        {"idn_match", p.idn_match},
        {"capabilities", std::move(caps_j)},
        {"quirks", quirks_to_json(p.quirks)},
        {"init_commands", p.init_commands},
        {"commands", std::move(cmds_j)},
        {"option_overrides", std::move(overrides_j)}
    };
}

[[nodiscard]] inline Result<DriverProfile> profile_from_json(const nlohmann::json& j) {
    if (!j.is_object()) {
        return Error::make(ErrorCode::ParseError, "Driver profile JSON must be an object");
    }

    try {
        DriverProfile p;
        auto get_str = [&j](const char* key, std::string& out) {
            if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
                it->get_to(out);
            }
        };
        get_str("profile_id", p.profile_id);
        get_str("manufacturer", p.manufacturer);
        get_str("model", p.model);
        get_str("idn_match", p.idn_match);

        if (const auto it = j.find("capabilities"); it != j.end() && !it->is_null()) {
            it->get_to(p.capabilities);
        }
        if (const auto it = j.find("quirks"); it != j.end() && !it->is_null()) {
            quirks_from_json(*it, p.quirks);
        }
        if (const auto it = j.find("init_commands"); it != j.end() && !it->is_null()) {
            if (!it->is_array()) {
                return Error::make(ErrorCode::ParseError, "'init_commands' must be an array");
            }
            for (const auto& elem : *it) {
                if (elem.is_string()) {
                    p.init_commands.push_back(elem.get<std::string>());
                }
            }
        }
        if (const auto it = j.find("commands"); it != j.end() && !it->is_null()) {
            if (!it->is_object()) {
                return Error::make(ErrorCode::ParseError, "'commands' must be an object");
            }
            for (const auto& [k, v] : it->items()) {
                if (v.is_string()) {
                    p.commands[k] = v.get<std::string>();
                }
            }
        }
        if (const auto it = j.find("option_overrides"); it != j.end() && !it->is_null()) {
            if (!it->is_array()) {
                return Error::make(ErrorCode::ParseError, "'option_overrides' must be an array");
            }
            for (const auto& elem : *it) {
                OptionOverride ov;
                option_override_from_json(elem, ov);
                if (!ov.option_token.empty()) {
                    p.option_overrides.push_back(std::move(ov));
                }
            }
        }

        // Backfill metadata consistency between top-level and capabilities.
        if (p.capabilities.profile_id.empty()) {
            p.capabilities.profile_id = p.profile_id;
        }
        if (p.profile_id.empty()) {
            p.profile_id = p.capabilities.profile_id;
        }
        if (p.capabilities.manufacturer.empty()) {
            p.capabilities.manufacturer = p.manufacturer;
        }
        if (p.manufacturer.empty()) {
            p.manufacturer = p.capabilities.manufacturer;
        }
        if (p.capabilities.model.empty()) {
            p.capabilities.model = p.model;
        }
        if (p.model.empty()) {
            p.model = p.capabilities.model;
        }
        if (p.profile_id.empty()) {
            return Error::make(ErrorCode::ParseError, "Driver profile missing required 'profile_id'");
        }
        return p;
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::ParseError,
                           std::string("Failed to parse driver profile JSON: ") + ex.what());
    }
}

struct LoadedPlugin {
    transport::DynamicLibrary dll;
    rflab_plugin_info_t info{};
    rflab_driver_vtable_t vtable{};
    std::string dll_path;
    std::string name;
    std::string version;
    std::string vendor;
    std::string profile_id;
    std::string capabilities_json;
};

[[nodiscard]] Result<std::shared_ptr<IInstrument>> make_scpi_profile_driver(
    DriverProfile profile,
    std::string resource_address,
    uint32_t timeout_ms);

[[nodiscard]] Result<std::shared_ptr<IInstrument>> make_pxi_adapter_driver(
    DriverProfile profile,
    std::string resource_address,
    uint32_t timeout_ms);

[[nodiscard]] Result<std::pair<std::shared_ptr<LoadedPlugin>, DriverProfile>> load_plugin_library(
    const std::string& dll_path);

[[nodiscard]] Result<std::shared_ptr<IInstrument>> make_plugin_driver(
    std::shared_ptr<LoadedPlugin> plugin,
    DriverProfile profile,
    std::string resource_address,
    uint32_t timeout_ms);

} // namespace rflab::drivers::internal
