#include "drivers_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <regex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rflab::drivers {

namespace fs = std::filesystem;

namespace {

[[nodiscard]] std::vector<std::string> parse_csv_line(std::string_view line) {
    std::vector<std::string> fields;
    std::string cur;
    bool in_quotes = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    cur.push_back('"');
                    ++i;
                } else {
                    in_quotes = false;
                }
            } else {
                cur.push_back(c);
            }
        } else {
            if (c == '"') {
                in_quotes = true;
            } else if (c == ',') {
                fields.push_back(std::move(cur));
                cur.clear();
            } else if (c != '\r' && c != '\n') {
                cur.push_back(c);
            }
        }
    }
    fields.push_back(std::move(cur));
    return fields;
}

[[nodiscard]] Result<bool> parse_bool_str(std::string_view sv) {
    const std::string lower = internal::to_lower_ascii(internal::trim_ascii(sv));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
        return false;
    }
    return Error::make(ErrorCode::ParseError, "Invalid boolean value: '" + std::string(sv) + "'");
}

[[nodiscard]] Result<double> parse_double_val(std::string_view sv) {
    return ScpiOutputParser::parse_scalar_double(sv);
}

[[nodiscard]] Result<int32_t> parse_int_val(std::string_view sv) {
    auto d = parse_double_val(sv);
    if (!d) {
        return d.error();
    }
    const double val = d.value();
    if (!std::isfinite(val)) {
        return Error::make(ErrorCode::ParseError, "Integer value must be finite: '" + std::string(sv) + "'");
    }
    const double rounded = std::round(val);
    if (rounded < static_cast<double>(std::numeric_limits<int32_t>::min()) ||
        rounded > static_cast<double>(std::numeric_limits<int32_t>::max())) {
        return Error::make(ErrorCode::ParseError, "Integer value out of int32 range: '" + std::string(sv) + "'");
    }
    const long long ll = std::llround(val);
    if (ll < static_cast<long long>(std::numeric_limits<int32_t>::min()) ||
        ll > static_cast<long long>(std::numeric_limits<int32_t>::max())) {
        return Error::make(ErrorCode::ParseError, "Integer value out of int32 range: '" + std::string(sv) + "'");
    }
    return static_cast<int32_t>(ll);
}

[[nodiscard]] std::string sanitize_id(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    bool prev_us = false;
    for (char c : raw) {
        const char lc = internal::ascii_tolower(c);
        const bool ok = (lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9');
        if (ok) {
            out.push_back(lc);
            prev_us = false;
        } else if (!prev_us && !out.empty()) {
            out.push_back('_');
            prev_us = true;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    return out;
}

[[nodiscard]] bool is_pxi_dialect(std::string_view dialect) noexcept {
    return internal::iequals_ascii(dialect, "pxi_ni_rfsg") ||
           internal::iequals_ascii(dialect, "pxi_ni_rfsa") ||
           internal::iequals_ascii(dialect, "pxi_ni_dcpower") ||
           internal::iequals_ascii(dialect, "ivi_c");
}

} // namespace

struct DriverRegistry::Impl {
    mutable std::mutex mutex;
    std::unordered_map<std::string, DriverProfile> profiles;
    std::unordered_map<std::string, std::shared_ptr<internal::LoadedPlugin>> plugins;
};

DriverRegistry::DriverRegistry() : impl_(std::make_unique<Impl>()) {}

DriverRegistry::~DriverRegistry() = default;

Result<size_t> DriverRegistry::load_profiles_from_directory(const std::string& dir_path) {
    std::error_code ec;
    const fs::path root(dir_path);
    if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) {
        return Error::make(ErrorCode::NotFound,
                           "Profile directory does not exist: " + dir_path,
                           dir_path);
    }

    std::vector<fs::path> json_files;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec;
         it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            const std::string ext = internal::to_lower_ascii(it->path().extension().string());
            if (ext == ".json") {
                json_files.push_back(it->path());
            }
        }
    }
    std::sort(json_files.begin(), json_files.end());

    size_t loaded_count = 0;
    for (const auto& path : json_files) {
        auto res = load_profile_file(path.string());
        if (!res) {
            return res.error();
        }
        ++loaded_count;
    }
    return loaded_count;
}

Result<DriverProfile> DriverRegistry::load_profile_file(const std::string& json_path) {
    std::ifstream ifs(json_path);
    if (!ifs.is_open()) {
        return Error::make(ErrorCode::NotFound, "Cannot open profile file: " + json_path, json_path);
    }

    nlohmann::json j;
    try {
        ifs >> j;
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::ParseError,
                           std::string("Invalid JSON in profile '") + json_path + "': " + ex.what(),
                           json_path);
    }

    auto prof_res = internal::profile_from_json(j);
    if (!prof_res) {
        return prof_res.error();
    }

    DriverProfile profile = prof_res.value();
    auto reg_res = register_profile(profile);
    if (!reg_res) {
        return reg_res.error();
    }
    return profile;
}

Result<void> DriverRegistry::register_profile(DriverProfile profile) {
    if (profile.profile_id.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Driver profile_id cannot be empty");
    }
    if (profile.capabilities.profile_id.empty()) {
        profile.capabilities.profile_id = profile.profile_id;
    }
    if (profile.capabilities.manufacturer.empty()) {
        profile.capabilities.manufacturer = profile.manufacturer;
    }
    if (profile.capabilities.model.empty()) {
        profile.capabilities.model = profile.model;
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->plugins.erase(profile.profile_id);
    impl_->profiles[profile.profile_id] = std::move(profile);
    return Result<void>::success();
}

Result<std::string> DriverRegistry::load_plugin_dll(const std::string& dll_path) {
    auto loaded = internal::load_plugin_library(dll_path);
    if (!loaded) {
        return loaded.error();
    }
    auto [plugin_ptr, profile] = std::move(loaded.value());
    const std::string pid = profile.profile_id;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->plugins[pid] = std::move(plugin_ptr);
        impl_->profiles[pid] = std::move(profile);
    }
    return pid;
}

std::vector<DriverProfile> DriverRegistry::list_profiles() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::vector<DriverProfile> out;
    out.reserve(impl_->profiles.size());
    for (const auto& [id, prof] : impl_->profiles) {
        (void)id;
        out.push_back(prof);
    }
    std::sort(out.begin(), out.end(), [](const DriverProfile& a, const DriverProfile& b) {
        return a.profile_id < b.profile_id;
    });
    return out;
}

std::optional<DriverProfile> DriverRegistry::find_profile(std::string_view profile_id) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (const auto it = impl_->profiles.find(std::string(profile_id)); it != impl_->profiles.end()) {
        return it->second;
    }
    return std::nullopt;
}

std::optional<DriverProfile> DriverRegistry::match_idn(std::string_view idn) const {
    const std::string_view cleaned = internal::trim_ascii(idn);
    if (cleaned.empty()) {
        return std::nullopt;
    }

    // Split *IDN? CSV fields so matches inside model (column 1) outrank manufacturer+model
    // matches (columns 0+1), which in turn outrank full-string matches that could spill into serial.
    const auto fields = internal::split_sv(cleaned, ',');
    const std::string model_field =
        (fields.size() >= 2) ? std::string(internal::trim_ascii(fields[1])) : std::string{};
    const std::string mfr_model_field =
        (fields.size() >= 2)
            ? (std::string(internal::trim_ascii(fields[0])) + "," + model_field)
            : std::string{};
    const std::string full_idn(cleaned);

    auto is_regex_pattern = [](std::string_view pat) noexcept {
        return pat.find_first_of(".\\*+?^$[](){}|") != std::string_view::npos;
    };

    struct MatchScore {
        int tier{-1}; // 2 = model field, 1 = mfr+model, 0 = full *IDN?
        size_t length{0};
        bool is_literal{false};
        std::string profile_id;
    };

    auto better_than = [](const MatchScore& cand, const MatchScore& best) noexcept {
        if (cand.tier != best.tier) return cand.tier > best.tier;
        if (cand.length != best.length) return cand.length > best.length;
        if (cand.is_literal != best.is_literal) return cand.is_literal;
        return cand.profile_id < best.profile_id;
    };

    auto evaluate_target = [&](const std::string& pattern,
                               bool maybe_regex,
                               const std::string& target,
                               int tier,
                               std::optional<MatchScore>& best_for_prof,
                               const std::string& profile_id) {
        if (target.empty()) {
            return;
        }
        if (internal::icontains_ascii(target, pattern)) {
            const MatchScore s{tier, pattern.size(), true, profile_id};
            if (!best_for_prof.has_value() || better_than(s, *best_for_prof)) {
                best_for_prof = s;
            }
            return;
        }
        if (!maybe_regex) {
            return;
        }
        try {
            const std::regex re(pattern, std::regex::ECMAScript | std::regex::icase);
            std::smatch m;
            if (std::regex_search(target, m, re)) {
                const MatchScore s{tier, static_cast<size_t>(m[0].length()), false, profile_id};
                if (!best_for_prof.has_value() || better_than(s, *best_for_prof)) {
                    best_for_prof = s;
                }
            }
        } catch (const std::regex_error&) {
            // Skip invalid regex pattern silently during matching.
        }
    };

    std::lock_guard<std::mutex> lock(impl_->mutex);

    const DriverProfile* best_prof = nullptr;
    MatchScore best_score{};
    for (const auto& [id, prof] : impl_->profiles) {
        (void)id;
        if (prof.idn_match.empty()) {
            continue;
        }
        const bool maybe_regex = is_regex_pattern(prof.idn_match);
        std::optional<MatchScore> prof_score;
        evaluate_target(prof.idn_match, maybe_regex, model_field, 2, prof_score, prof.profile_id);
        if (!prof_score.has_value()) {
            evaluate_target(prof.idn_match, maybe_regex, mfr_model_field, 1, prof_score, prof.profile_id);
        }
        if (!prof_score.has_value()) {
            evaluate_target(prof.idn_match, maybe_regex, full_idn, 0, prof_score, prof.profile_id);
        }
        if (prof_score.has_value() && (best_prof == nullptr || better_than(*prof_score, best_score))) {
            best_prof = &prof;
            best_score = std::move(*prof_score);
        }
    }

    if (best_prof != nullptr) {
        return *best_prof;
    }
    return std::nullopt;
}

Result<std::shared_ptr<IInstrument>> DriverRegistry::instantiate(
    std::string_view profile_id,
    std::string_view resource_address,
    uint32_t timeout_ms) const {
    DriverProfile profile;
    std::shared_ptr<internal::LoadedPlugin> plugin;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto pit = impl_->profiles.find(std::string(profile_id));
        if (pit == impl_->profiles.end()) {
            return Error::make(ErrorCode::NotFound,
                               "Unknown driver profile: '" + std::string(profile_id) + "'",
                               std::string(profile_id));
        }
        profile = pit->second;
        if (const auto lit = impl_->plugins.find(profile.profile_id); lit != impl_->plugins.end()) {
            plugin = lit->second;
        }
    }

    if (internal::iequals_ascii(profile.quirks.dialect, "plugin") || plugin != nullptr) {
        if (plugin == nullptr) {
            return Error::make(ErrorCode::DllLoadFailed,
                               "Plugin DLL not loaded for profile '" + profile.profile_id + "'",
                               profile.profile_id);
        }
        return internal::make_plugin_driver(std::move(plugin), std::move(profile), std::string(resource_address), timeout_ms);
    }

    if (is_pxi_dialect(profile.quirks.dialect)) {
        return internal::make_pxi_adapter_driver(std::move(profile), std::string(resource_address), timeout_ms);
    }

    return internal::make_scpi_profile_driver(std::move(profile), std::string(resource_address), timeout_ms);
}

Result<DriverProfile> DriverRegistry::compile_profile_from_csv(const std::string& csv_path) {
    std::ifstream ifs(csv_path);
    if (!ifs.is_open()) {
        return Error::make(ErrorCode::NotFound, "Cannot open CSV file: " + csv_path, csv_path);
    }

    DriverProfile profile;
    std::string line;
    bool first_line = true;
    bool first_non_empty = true;
    while (std::getline(ifs, line)) {
        if (first_line) {
            first_line = false;
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEFU &&
                static_cast<unsigned char>(line[1]) == 0xBBU &&
                static_cast<unsigned char>(line[2]) == 0xBFU) {
                line.erase(0, 3);
            }
        }
        const std::string_view trimmed = internal::trim_ascii(line);
        if (trimmed.empty() || trimmed.front() == '#') {
            continue;
        }
        const auto fields = parse_csv_line(trimmed);
        if (fields.size() < 2) {
            continue;
        }

        // Detect and skip typical header rows.
        if (first_non_empty) {
            first_non_empty = false;
            const std::string h0 = internal::to_lower_ascii(internal::trim_ascii(fields[0]));
            const std::string h1 = internal::to_lower_ascii(internal::trim_ascii(fields[1]));
            if ((h0 == "key" || h0 == "section" || h0 == "category" || h0 == "field") &&
                (h1 == "value" || h1 == "key" || h1 == "command" || h1 == "name")) {
                continue;
            }
        }

        std::string section;
        std::string key;
        std::string val;
        if (fields.size() >= 3) {
            section = internal::to_lower_ascii(internal::trim_ascii(fields[0]));
            key = std::string(internal::trim_ascii(fields[1]));
            val = std::string(internal::trim_ascii(fields[2]));
        } else {
            key = std::string(internal::trim_ascii(fields[0]));
            val = std::string(internal::trim_ascii(fields[1]));
        }

        if (section == "command" || section == "commands" || section == "cmd") {
            profile.commands[key] = val;
            continue;
        }
        if (section == "init" || section == "init_command") {
            if (!val.empty()) {
                profile.init_commands.push_back(val);
            }
            continue;
        }

        const std::string lkey = internal::to_lower_ascii(key);
        if (lkey.starts_with("cmd.")) {
            profile.commands[key.substr(4)] = val;
        } else if (lkey == "profile_id") {
            profile.profile_id = val;
        } else if (lkey == "manufacturer") {
            profile.manufacturer = val;
        } else if (lkey == "model") {
            profile.model = val;
        } else if (lkey == "idn_match") {
            profile.idn_match = val;
        } else if (lkey == "roles" || lkey == "supported_roles") {
            for (const std::string_view part : internal::split_sv(val, '|')) {
                for (const std::string_view sub : internal::split_sv(part, ';')) {
                    const std::string_view rsv = internal::trim_ascii(sub);
                    if (rsv.empty()) continue;
                    const auto r = role_from_string(rsv);
                    if (!r.has_value()) {
                        return Error::make(ErrorCode::ParseError,
                                           "Unknown role in CSV: '" + std::string(rsv) + "'",
                                           csv_path);
                    }
                    if (!internal::has_role(profile.capabilities, *r)) {
                        profile.capabilities.supported_roles.push_back(*r);
                    }
                }
            }
        } else if (lkey == "min_freq_hz") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.freq_range.min_hz = r.value();
        } else if (lkey == "max_freq_hz") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.freq_range.max_hz = r.value();
        } else if (lkey == "min_power_dbm") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.power_range.min_dbm = r.value();
        } else if (lkey == "max_power_dbm") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.power_range.max_dbm = r.value();
        } else if (lkey == "supports_pulse") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.capabilities.supports_pulse = r.value();
        } else if (lkey == "min_pulse_width_s") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.min_pulse_width_s = r.value();
        } else if (lkey == "max_prf_hz") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.max_prf_hz = r.value();
        } else if (lkey == "supports_ext_trigger") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.capabilities.supports_ext_trigger = r.value();
        } else if (lkey == "supports_10mhz_ref") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.capabilities.supports_10mhz_ref = r.value();
        } else if (lkey == "num_channels") {
            auto r = parse_int_val(val);
            if (!r) return r.error();
            profile.capabilities.num_channels = r.value();
        } else if (lkey == "num_ports") {
            auto r = parse_int_val(val);
            if (!r) return r.error();
            profile.capabilities.num_ports = r.value();
        } else if (lkey == "max_voltage_v") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.max_voltage_v = r.value();
        } else if (lkey == "max_current_a") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.max_current_a = r.value();
        } else if (lkey == "min_rbw_hz") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.min_rbw_hz = r.value();
        } else if (lkey == "settling_time_s") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            profile.capabilities.settling_time_s = r.value();
        } else if (lkey == "dialect") {
            profile.quirks.dialect = val;
        } else if (lkey == "eol") {
            profile.quirks.eol = (val == "\\r\\n") ? "\r\n"
                               : ((val == "\\n") ? "\n"
                               : ((val == "\\r") ? "\r" : val));
        } else if (lkey == "nan_overrange_threshold") {
            auto r = parse_double_val(val);
            if (!r) return r.error();
            if (!std::isfinite(r.value()) || r.value() <= 0.0) {
                return Error::make(ErrorCode::ParseError,
                                   "nan_overrange_threshold must be finite and > 0",
                                   csv_path);
            }
            profile.quirks.nan_overrange_threshold = r.value();
        } else if (lkey == "csv_value_column") {
            auto r = parse_int_val(val);
            if (!r) return r.error();
            profile.quirks.csv_value_column = r.value();
        } else if (lkey == "force_ascii_data") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.force_ascii_data = r.value();
        } else if (lkey == "force_byte_order_swap") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.force_byte_order_swap = r.value();
        } else if (lkey == "init_cont_off_before_fetch") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.init_cont_off_before_fetch = r.value();
        } else if (lkey == "use_opc_sync") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.use_opc_sync = r.value();
        } else if (lkey == "drain_error_queue") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.drain_error_queue = r.value();
        } else if (lkey == "settling_delay_ms") {
            auto r = parse_int_val(val);
            if (!r) return r.error();
            profile.quirks.settling_delay_ms = static_cast<uint32_t>(std::max<int32_t>(0, r.value()));
        } else if (lkey == "probe_min_max_on_connect") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.probe_min_max_on_connect = r.value();
        } else if (lkey == "probe_opt_on_connect") {
            auto r = parse_bool_str(val);
            if (!r) return r.error();
            profile.quirks.probe_opt_on_connect = r.value();
        } else if (lkey == "response_regex") {
            profile.quirks.response_regex = val;
        } else if (lkey == "init_command") {
            if (!val.empty()) {
                profile.init_commands.push_back(val);
            }
        } else {
            profile.commands[key] = val;
        }
    }

    if (profile.profile_id.empty()) {
        profile.profile_id = sanitize_id(fs::path(csv_path).stem().string());
    }
    if (profile.profile_id.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Could not determine profile_id from CSV", csv_path);
    }
    if (profile.idn_match.empty() && !profile.model.empty()) {
        profile.idn_match = profile.model;
    }
    profile.capabilities.profile_id = profile.profile_id;
    profile.capabilities.manufacturer = profile.manufacturer;
    profile.capabilities.model = profile.model;

    return profile;
}

Result<void> DriverRegistry::save_profile_json(
    const DriverProfile& profile,
    const std::string& out_json_path) {
    if (profile.profile_id.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Cannot save profile with empty profile_id", out_json_path);
    }

    std::error_code ec;
    const fs::path out_path(out_json_path);
    if (out_path.has_parent_path()) {
        fs::create_directories(out_path.parent_path(), ec);
        if (ec) {
            return Error::make(ErrorCode::TransportIo,
                               "Failed to create directory for profile: " + ec.message(),
                               out_json_path);
        }
    }

    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return Error::make(ErrorCode::TransportIo,
                           "Failed to open output JSON file: " + out_json_path,
                           out_json_path);
    }

    try {
        const nlohmann::json j = internal::profile_to_json(profile);
        ofs << j.dump(2) << '\n';
        ofs.flush();
        const bool flush_ok = ofs.good();
        ofs.close();
        if (!flush_ok || ofs.fail()) {
            return Error::make(ErrorCode::TransportIo,
                               "Write error saving profile JSON: " + out_json_path,
                               out_json_path);
        }
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::InternalError,
                           std::string("Failed to serialize profile JSON: ") + ex.what(),
                           out_json_path);
    }

    return Result<void>::success();
}

} // namespace rflab::drivers
