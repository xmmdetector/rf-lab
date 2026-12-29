#include "drivers_internal.hpp"

#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

namespace rflab::drivers {

namespace {

constexpr uint32_t bswap32(uint32_t v) noexcept {
    return ((v & 0x000000FFU) << 24) |
           ((v & 0x0000FF00U) << 8) |
           ((v & 0x00FF0000U) >> 8) |
           ((v & 0xFF000000U) >> 24);
}

constexpr uint64_t bswap64(uint64_t v) noexcept {
    return ((v & 0x00000000000000FFULL) << 56) |
           ((v & 0x000000000000FF00ULL) << 40) |
           ((v & 0x0000000000FF0000ULL) << 24) |
           ((v & 0x00000000FF000000ULL) << 8) |
           ((v & 0x000000FF00000000ULL) >> 8) |
           ((v & 0x0000FF0000000000ULL) >> 24) |
           ((v & 0x00FF000000000000ULL) >> 40) |
           ((v & 0xFF00000000000000ULL) >> 56);
}

constexpr const char* kOverrangeMessage = "IEEE 488.2 overrange/NaN sentinel";

[[nodiscard]] bool is_named_nonfinite_token(std::string_view sv) noexcept {
    using internal::iequals_ascii;
    if (iequals_ascii(sv, "nan") ||
        iequals_ascii(sv, "+nan") ||
        iequals_ascii(sv, "-nan") ||
        iequals_ascii(sv, "inf") ||
        iequals_ascii(sv, "+inf") ||
        iequals_ascii(sv, "-inf") ||
        iequals_ascii(sv, "infinity") ||
        iequals_ascii(sv, "+infinity") ||
        iequals_ascii(sv, "-infinity") ||
        iequals_ascii(sv, "ovr") ||
        iequals_ascii(sv, "ovld") ||
        iequals_ascii(sv, "1.#inf") ||
        iequals_ascii(sv, "+1.#inf") ||
        iequals_ascii(sv, "-1.#inf") ||
        iequals_ascii(sv, "1.#ind") ||
        iequals_ascii(sv, "+1.#ind") ||
        iequals_ascii(sv, "-1.#ind") ||
        iequals_ascii(sv, "1.#qnan") ||
        iequals_ascii(sv, "+1.#qnan") ||
        iequals_ascii(sv, "-1.#qnan") ||
        iequals_ascii(sv, "1.#snan") ||
        iequals_ascii(sv, "+1.#snan") ||
        iequals_ascii(sv, "-1.#snan")) {
        return true;
    }
    std::string_view core = sv;
    if (!core.empty() && (core.front() == '+' || core.front() == '-')) {
        core.remove_prefix(1);
    }
    if (internal::starts_with_ci(core, "nan(") && core.back() == ')') {
        return true;
    }
    return false;
}

[[nodiscard]] std::optional<double> match_trailing_unit_scale(std::string_view unit_sv) noexcept;

[[nodiscard]] bool is_named_nonfinite(std::string_view sv) noexcept {
    if (is_named_nonfinite_token(sv)) {
        return true;
    }
    // Accept trailing engineering units on named non-finites (e.g. "NaN dBm", "INF Hz").
    size_t ws = 0;
    while (ws < sv.size() && !internal::is_ascii_space(sv[ws])) {
        ++ws;
    }
    if (ws < sv.size()) {
        const std::string_view head = sv.substr(0, ws);
        const std::string_view tail = internal::trim_ascii(sv.substr(ws));
        if (is_named_nonfinite_token(head) && match_trailing_unit_scale(tail).has_value()) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool is_decimal_underflow(std::string_view num_sv) noexcept {
    if (num_sv.empty()) {
        return false;
    }
    if (num_sv.front() == '-' || num_sv.front() == '+') {
        num_sv.remove_prefix(1);
    }
    bool seen_dot = false;
    bool seen_nonzero = false;
    int64_t int_digits = 0;
    int64_t leading_frac_zeros = 0;
    size_t i = 0;
    for (; i < num_sv.size(); ++i) {
        const char c = num_sv[i];
        if (c == '.') {
            if (seen_dot) break;
            seen_dot = true;
        } else if (c >= '0' && c <= '9') {
            if (!seen_dot) {
                if (c != '0') seen_nonzero = true;
                if (seen_nonzero) ++int_digits;
            } else if (!seen_nonzero) {
                if (c == '0') {
                    ++leading_frac_zeros;
                } else {
                    seen_nonzero = true;
                }
            }
        } else {
            break;
        }
    }
    if (!seen_nonzero) {
        return true;
    }
    int64_t exp_val = 0;
    if (i < num_sv.size() && (num_sv[i] == 'e' || num_sv[i] == 'E')) {
        ++i;
        bool neg = false;
        if (i < num_sv.size() && (num_sv[i] == '+' || num_sv[i] == '-')) {
            neg = (num_sv[i] == '-');
            ++i;
        }
        int64_t mag = 0;
        for (; i < num_sv.size() && num_sv[i] >= '0' && num_sv[i] <= '9'; ++i) {
            if (mag < 1000000LL) {
                mag = mag * 10LL + static_cast<int64_t>(num_sv[i] - '0');
            }
        }
        exp_val = neg ? -mag : mag;
    }
    const int64_t leading_order = (int_digits > 0) ? (int_digits - 1) : (-leading_frac_zeros - 1);
    return (leading_order + exp_val) < -300LL;
}

[[nodiscard]] std::optional<double> match_trailing_unit_scale(std::string_view unit_sv) noexcept {
    const std::string_view trimmed = internal::trim_ascii(unit_sv);
    if (trimmed.empty()) {
        return 1.0;
    }

    // Check case-sensitive SI prefixes (mega vs milli) before uppercasing.
    if (trimmed == "MW") return 1e6;
    if (trimmed == "MV") return 1e6;
    if (trimmed == "MA") return 1e6;
    if (trimmed == "mHz") return 1e-3;
    if (trimmed == "mW") return 1e-3;
    if (trimmed == "mV") return 1e-3;
    if (trimmed == "mA") return 1e-3;

    const std::string upper = internal::to_upper_ascii(trimmed);
    // Base / dimensionless units (scale = 1.0). Check DBM before any prefix logic.
    if (upper == "DBM" || upper == "DB" || upper == "DBC" || upper == "DBV" ||
        upper == "HZ" || upper == "V" || upper == "VOLT" || upper == "VOLTS" ||
        upper == "A" || upper == "AMP" || upper == "AMPS" ||
        upper == "S" || upper == "SEC" || upper == "W" || upper == "WATT" || upper == "WATTS" ||
        upper == "OHM" || upper == "OHMS" || upper == "DEG" || upper == "%") {
        return 1.0;
    }

    // SI-prefixed engineering units
    if (upper == "THZ") return 1e12;
    if (upper == "GHZ") return 1e9;
    if (upper == "MHZ") return 1e6;
    if (upper == "KHZ") return 1e3;

    if (upper == "KV") return 1e3;
    if (upper == "MV") return 1e-3;
    if (upper == "UV") return 1e-6;
    if (upper == "NV") return 1e-9;

    if (upper == "KA") return 1e3;
    if (upper == "MA") return 1e-3;
    if (upper == "UA") return 1e-6;
    if (upper == "NA") return 1e-9;

    if (upper == "KW") return 1e3;
    if (upper == "MW") return 1e-3;
    if (upper == "UW") return 1e-6;
    if (upper == "NW") return 1e-9;

    if (upper == "MS") return 1e-3;
    if (upper == "US") return 1e-6;
    if (upper == "NS") return 1e-9;
    if (upper == "PS") return 1e-12;

    return std::nullopt;
}

[[nodiscard]] Result<std::string> apply_optional_regex(
    std::string_view raw,
    const std::string& pattern) {
    if (pattern.empty()) {
        return std::string(raw);
    }
    try {
        const std::regex re(pattern, std::regex::ECMAScript);
        std::cmatch match;
        const char* begin = raw.data();
        const char* end = raw.data() + raw.size();
        if (!std::regex_search(begin, end, match, re)) {
            return Error::make(ErrorCode::ParseError,
                               "Response regex '" + pattern + "' did not match reply: '" +
                                   std::string(raw) + "'",
                               std::string(raw));
        }
        if (match.size() >= 2 && match[1].matched) {
            return match[1].str();
        }
        return match[0].str();
    } catch (const std::regex_error& ex) {
        return Error::make(ErrorCode::ParseError,
                           std::string("Invalid response_regex: ") + ex.what(),
                           pattern);
    }
}

[[nodiscard]] Result<double> parse_single_token(
    std::string_view token,
    double nan_threshold,
    std::string_view full_raw) {
    std::string_view s = internal::trim_ascii(token);
    if (s.empty()) {
        return Error::make(ErrorCode::ParseError, "Empty numeric SCPI response", std::string(full_raw));
    }

    // Strip surrounding quotes if present (e.g. "1.23" returned by odd firmware).
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        s = internal::trim_ascii(s.substr(1, s.size() - 2));
        if (s.empty()) {
            return Error::make(ErrorCode::ParseError, "Empty quoted SCPI response", std::string(full_raw));
        }
    }

    if (is_named_nonfinite(s)) {
        return Error::make(ErrorCode::InstrumentError, kOverrangeMessage, std::string(full_raw));
    }

    // std::from_chars does not accept a leading '+'.
    if (s.front() == '+') {
        s.remove_prefix(1);
        if (s.empty() || s.front() == '+' || s.front() == '-' || internal::is_ascii_space(s.front())) {
            return Error::make(ErrorCode::ParseError,
                               "Invalid leading sign in SCPI numeric response: '" + std::string(token) + "'",
                               std::string(full_raw));
        }
    }

    const size_t digit_pos = (s.front() == '-') ? 1u : 0u;
    if (digit_pos >= s.size() || !((s[digit_pos] >= '0' && s[digit_pos] <= '9') || s[digit_pos] == '.')) {
        return Error::make(ErrorCode::ParseError,
                           "Non-numeric SCPI response: '" + std::string(token) + "'",
                           std::string(full_raw));
    }

    double value = 0.0;
    const char* begin = s.data();
    const char* end = s.data() + s.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value, std::chars_format::general);
    if (ec == std::errc::result_out_of_range) {
        const std::string_view num_tok(begin, static_cast<size_t>(ptr - begin));
        if (!is_decimal_underflow(num_tok)) {
            return Error::make(ErrorCode::InstrumentError, kOverrangeMessage, std::string(full_raw));
        }
        const std::string_view trailing(ptr, static_cast<size_t>(end - ptr));
        if (!match_trailing_unit_scale(trailing).has_value()) {
            return Error::make(ErrorCode::ParseError,
                               "Unexpected trailing characters '" + std::string(internal::trim_ascii(trailing)) +
                                   "' in SCPI value '" + std::string(token) + "'",
                               std::string(full_raw));
        }
        return 0.0;
    }
    if (ec != std::errc{}) {
        return Error::make(ErrorCode::ParseError,
                           "Failed to parse numeric SCPI value: '" + std::string(token) + "'",
                           std::string(full_raw));
    }

    const std::string_view trailing(ptr, static_cast<size_t>(end - ptr));
    const auto scale = match_trailing_unit_scale(trailing);
    if (!scale.has_value()) {
        return Error::make(ErrorCode::ParseError,
                           "Unexpected trailing characters '" + std::string(internal::trim_ascii(trailing)) +
                               "' in SCPI value '" + std::string(token) + "'",
                           std::string(full_raw));
    }

    if (ScpiOutputParser::is_ieee_overrange_sentinel(value, nan_threshold)) {
        return Error::make(ErrorCode::InstrumentError, kOverrangeMessage, std::string(full_raw));
    }

    const double scaled = value * (*scale);
    if (ScpiOutputParser::is_ieee_overrange_sentinel(scaled, nan_threshold)) {
        return Error::make(ErrorCode::InstrumentError, kOverrangeMessage, std::string(full_raw));
    }
    return scaled;
}

} // namespace

bool ScpiOutputParser::is_ieee_overrange_sentinel(double v, double threshold) noexcept {
    return !std::isfinite(v) || std::abs(v) >= threshold;
}

Result<double> ScpiOutputParser::parse_scalar_double(std::string_view raw, const QuirkConfig& quirks) {
    std::string_view cleaned = internal::trim_ascii(internal::strip_trailing_crlf(raw));
    if (cleaned.empty()) {
        return Error::make(ErrorCode::ParseError, "Empty SCPI scalar response");
    }

    std::string extracted;
    if (!quirks.response_regex.empty()) {
        auto rx = apply_optional_regex(cleaned, quirks.response_regex);
        if (!rx) {
            return rx.error();
        }
        extracted = std::move(rx.value());
        cleaned = internal::trim_ascii(extracted);
    }

    if (quirks.csv_value_column > 0 ||
        cleaned.find(',') != std::string_view::npos ||
        cleaned.find(';') != std::string_view::npos) {
        const char delim = (cleaned.find(',') != std::string_view::npos) ? ',' : ';';
        const auto cols = internal::split_sv(cleaned, delim);
        if (quirks.csv_value_column < 0 ||
            static_cast<size_t>(quirks.csv_value_column) >= cols.size()) {
            return Error::make(ErrorCode::ParseError,
                               "CSV column index " + std::to_string(quirks.csv_value_column) +
                                   " out of range for response with " + std::to_string(cols.size()) +
                                   " column(s)",
                               std::string(raw));
        }
        cleaned = internal::trim_ascii(cols[static_cast<size_t>(quirks.csv_value_column)]);
    }

    return parse_single_token(cleaned, quirks.nan_overrange_threshold, raw);
}

Result<std::vector<double>> ScpiOutputParser::parse_csv_doubles(
    std::string_view raw,
    const QuirkConfig& quirks) {
    std::string_view cleaned = internal::trim_ascii(internal::strip_trailing_crlf(raw));
    if (cleaned.empty()) {
        return Error::make(ErrorCode::ParseError, "Empty SCPI CSV trace response");
    }

    std::string extracted;
    if (!quirks.response_regex.empty()) {
        auto rx = apply_optional_regex(cleaned, quirks.response_regex);
        if (!rx) {
            return rx.error();
        }
        extracted = std::move(rx.value());
        cleaned = internal::trim_ascii(extracted);
        if (cleaned.empty()) {
            return Error::make(ErrorCode::ParseError, "Regex extracted empty SCPI CSV trace", std::string(raw));
        }
    }

    std::vector<double> values;
    size_t start = 0;
    while (start <= cleaned.size()) {
        const size_t pos = cleaned.find_first_of(",;", start);
        const std::string_view part = (pos == std::string_view::npos)
            ? cleaned.substr(start)
            : cleaned.substr(start, pos - start);
        const std::string_view trimmed_part = internal::trim_ascii(part);

        if (trimmed_part.empty()) {
            // Allow a single trailing separator (e.g. "1.0,2.0,"), reject empty interior fields.
            if (pos == std::string_view::npos && !values.empty()) {
                break;
            }
            return Error::make(ErrorCode::ParseError,
                               "Empty field in SCPI CSV trace response",
                               std::string(raw));
        }

        auto parsed = parse_single_token(trimmed_part, quirks.nan_overrange_threshold, raw);
        if (!parsed) {
            return parsed.error();
        }
        values.push_back(parsed.value());

        if (pos == std::string_view::npos) {
            break;
        }
        start = pos + 1;
    }

    if (values.empty()) {
        return Error::make(ErrorCode::ParseError, "No numeric samples found in SCPI CSV response", std::string(raw));
    }
    return values;
}

Result<std::vector<double>> ScpiOutputParser::parse_binary_floats(
    const std::vector<uint8_t>& bytes,
    bool is_float64,
    bool big_endian,
    double nan_threshold) {
    const size_t elem_size = is_float64 ? sizeof(double) : sizeof(float);
    if (bytes.size() % elem_size != 0) {
        return Error::make(ErrorCode::ParseError,
                           "Binary float block length (" + std::to_string(bytes.size()) +
                               " bytes) is not a multiple of " + std::to_string(elem_size));
    }

    constexpr bool host_big_endian = (std::endian::native == std::endian::big);
    const bool need_swap = (big_endian != host_big_endian);

    const size_t count = bytes.size() / elem_size;
    std::vector<double> out;
    out.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        const uint8_t* ptr = bytes.data() + i * elem_size;
        double value = 0.0;
        if (is_float64) {
            uint64_t raw_bits = 0;
            std::memcpy(&raw_bits, ptr, sizeof(raw_bits));
            if (need_swap) {
                raw_bits = bswap64(raw_bits);
            }
            std::memcpy(&value, &raw_bits, sizeof(value));
        } else {
            uint32_t raw_bits = 0;
            std::memcpy(&raw_bits, ptr, sizeof(raw_bits));
            if (need_swap) {
                raw_bits = bswap32(raw_bits);
            }
            float fval = 0.0f;
            std::memcpy(&fval, &raw_bits, sizeof(fval));
            value = static_cast<double>(fval);
        }

        if (is_ieee_overrange_sentinel(value, nan_threshold)) {
            return Error::make(ErrorCode::InstrumentError,
                               kOverrangeMessage,
                               "binary_index=" + std::to_string(i));
        }
        out.push_back(value);
    }

    return out;
}

} // namespace rflab::drivers
