#include "rflab/cal/touchstone.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <locale>
#include <numeric>
#include <sstream>
#include <utility>

namespace rflab::cal {

namespace {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr std::size_t kMaxTouchstoneFileBytes = 16U * 1024U * 1024U; // 16 MiB

bool is_finite_complex(const Complex& c) noexcept {
    return std::isfinite(c.real()) && std::isfinite(c.imag());
}

std::string to_upper_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string_view trim_ascii(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::vector<std::string_view> split_whitespace(std::string_view sv) {
    std::vector<std::string_view> tokens;
    std::size_t i = 0;
    const std::size_t n = sv.size();
    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(sv[i])) != 0) {
            ++i;
        }
        if (i >= n) {
            break;
        }
        const std::size_t start = i;
        while (i < n && std::isspace(static_cast<unsigned char>(sv[i])) == 0) {
            ++i;
        }
        tokens.push_back(sv.substr(start, i - start));
    }
    return tokens;
}

bool parse_double_strict(std::string_view sv, double& out) {
    if (sv.empty()) {
        return false;
    }
    // std::from_chars does not allow leading '+' on some implementations; strip it safely.
    if (sv.front() == '+') {
        sv.remove_prefix(1);
        if (sv.empty() || sv.front() == '+' || sv.front() == '-') {
            return false;
        }
    }
    double val = 0.0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr != end || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

Complex pair_to_complex(double a, double b, TouchstoneFormat fmt) {
    switch (fmt) {
        case TouchstoneFormat::RI:
            return Complex{a, b};
        case TouchstoneFormat::MA: {
            const double rad = b * kDegToRad;
            return Complex{a * std::cos(rad), a * std::sin(rad)};
        }
        case TouchstoneFormat::DB: {
            const double mag = db_to_lin_mag(a);
            const double rad = b * kDegToRad;
            return Complex{mag * std::cos(rad), mag * std::sin(rad)};
        }
    }
    return Complex{a, b};
}

std::pair<double, double> complex_to_pair(const Complex& c, TouchstoneFormat fmt) {
    switch (fmt) {
        case TouchstoneFormat::RI:
            return {c.real(), c.imag()};
        case TouchstoneFormat::MA: {
            const double mag = std::abs(c);
            const double deg = (mag == 0.0) ? 0.0 : (std::arg(c) * kRadToDeg);
            return {mag, deg};
        }
        case TouchstoneFormat::DB: {
            const double mag = std::abs(c);
            const double db = lin_mag_to_db(mag);
            const double deg = (mag == 0.0) ? 0.0 : (std::arg(c) * kRadToDeg);
            return {db, deg};
        }
    }
    return {c.real(), c.imag()};
}

const char* format_to_token(TouchstoneFormat fmt) {
    switch (fmt) {
        case TouchstoneFormat::RI: return "RI";
        case TouchstoneFormat::MA: return "MA";
        case TouchstoneFormat::DB: return "DB";
    }
    return "RI";
}

Complex lerp_complex(const Complex& a, const Complex& b, double t) {
    return a + t * (b - a);
}

S2Matrix lerp_s2(const S2Matrix& a, const S2Matrix& b, double t) {
    return S2Matrix{
        lerp_complex(a.s11, b.s11, t),
        lerp_complex(a.s21, b.s21, t),
        lerp_complex(a.s12, b.s12, t),
        lerp_complex(a.s22, b.s22, t)
    };
}

int infer_ports_from_path(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) {
        return 2;
    }
    const std::string ext = to_upper_ascii(std::string_view(path).substr(dot));
    if (ext == ".S1P") {
        return 1;
    }
    if (ext == ".S2P") {
        return 2;
    }
    return 2;
}

} // namespace

Result<TouchstoneData> load_touchstone_file(const std::string& path) {
    std::ifstream ifs(path, std::ios::in | std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return Error::make(ErrorCode::NotFound, "Failed to open Touchstone file: " + path,
                           "load_touchstone_file");
    }
    const std::streamoff end_off = static_cast<std::streamoff>(ifs.tellg());
    if (end_off > 0 &&
        static_cast<std::uintmax_t>(end_off) > static_cast<std::uintmax_t>(kMaxTouchstoneFileBytes)) {
        return Error::make(ErrorCode::ParseError,
                           "Touchstone file exceeds 16 MiB size limit: " + path,
                           "load_touchstone_file");
    }
    ifs.seekg(0, std::ios::beg);
    if (ifs.fail()) {
        ifs.clear();
    }

    std::string content;
    if (end_off > 0) {
        content.reserve(static_cast<std::size_t>(end_off));
    }

    char buf[8192];
    while (ifs.good()) {
        ifs.read(buf, static_cast<std::streamsize>(sizeof(buf)));
        const std::streamsize got = ifs.gcount();
        if (got > 0) {
            if (content.size() + static_cast<std::size_t>(got) > kMaxTouchstoneFileBytes) {
                return Error::make(ErrorCode::ParseError,
                                   "Touchstone file exceeds 16 MiB size limit: " + path,
                                   "load_touchstone_file");
            }
            content.append(buf, static_cast<std::size_t>(got));
        }
    }
    if (ifs.bad()) {
        return Error::make(ErrorCode::TransportIo, "I/O error reading Touchstone file: " + path,
                           "load_touchstone_file");
    }
    return parse_touchstone_string(content, infer_ports_from_path(path));
}

Result<TouchstoneData> parse_touchstone_string(std::string_view content, int default_ports) {
    if (default_ports != 1 && default_ports != 2) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Touchstone parser supports only 1-port or 2-port data",
                           "parse_touchstone_string");
    }

    // Touchstone v1.1 defaults: # GHz S MA R 50
    double freq_scale = 1e9;
    TouchstoneFormat fmt = TouchstoneFormat::MA;
    double z0_ohms = 50.0;
    int num_ports = default_ports;
    bool option_line_seen = false;
    bool two_port_order_12_21 = false;

    std::string comments;
    std::vector<double> numeric_tokens;

    std::size_t pos = 0;
    const std::size_t total_len = content.size();
    std::size_t line_num = 0;

    while (pos < total_len) {
        ++line_num;
        std::size_t nl = content.find('\n', pos);
        std::string_view raw_line;
        if (nl == std::string_view::npos) {
            raw_line = content.substr(pos);
            pos = total_len;
        } else {
            raw_line = content.substr(pos, nl - pos);
            pos = nl + 1;
        }
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.remove_suffix(1);
        }

        // Split off '!' comment
        std::string_view code_part = raw_line;
        const std::size_t bang = raw_line.find('!');
        if (bang != std::string_view::npos) {
            std::string_view cmt = raw_line.substr(bang + 1);
            if (!cmt.empty() && cmt.front() == ' ') {
                cmt.remove_prefix(1);
            }
            if (trim_ascii(raw_line.substr(0, bang)).empty()) {
                if (!comments.empty()) {
                    comments.push_back('\n');
                }
                comments.append(cmt.data(), cmt.size());
            }
            code_part = raw_line.substr(0, bang);
        }

        const std::string_view trimmed = trim_ascii(code_part);
        if (trimmed.empty()) {
            continue;
        }

        // Optional Touchstone v2.0 bracketed metadata (minimal interoperability)
        if (trimmed.front() == '[') {
            const std::string upper_line = to_upper_ascii(trimmed);
            constexpr std::string_view kNumPortsKey = "[NUMBER OF PORTS]";
            constexpr std::string_view kTwoPortOrderKey = "[TWO-PORT DATA ORDER]";
            if (upper_line.rfind(kNumPortsKey, 0) == 0) {
                const auto rest = trim_ascii(trimmed.substr(kNumPortsKey.size()));
                double p = 0.0;
                if (!parse_double_strict(rest, p) || (p != 1.0 && p != 2.0)) {
                    return Error::make(ErrorCode::ParseError,
                                       "Unsupported [Number of Ports] value on line " +
                                           std::to_string(line_num),
                                       "parse_touchstone_string");
                }
                num_ports = static_cast<int>(p);
            } else if (upper_line.rfind(kTwoPortOrderKey, 0) == 0) {
                const std::string order_tok =
                    to_upper_ascii(trim_ascii(trimmed.substr(kTwoPortOrderKey.size())));
                if (order_tok == "12_21") {
                    two_port_order_12_21 = true;
                } else if (order_tok == "21_12") {
                    two_port_order_12_21 = false;
                } else {
                    return Error::make(ErrorCode::ParseError,
                                       "Unsupported [Two-Port Data Order] value '" + order_tok +
                                           "' on line " + std::to_string(line_num),
                                       "parse_touchstone_string");
                }
            } else if (upper_line.rfind("[NOISE DATA]", 0) == 0 ||
                       upper_line.rfind("[END]", 0) == 0) {
                break;
            }
            continue;
        }

        // Option line: # [freq_unit] [param] [format] [R z0]
        if (trimmed.front() == '#') {
            if (option_line_seen) {
                return Error::make(ErrorCode::ParseError,
                                   "Duplicate Touchstone option line on line " +
                                       std::to_string(line_num),
                                   "parse_touchstone_string");
            }
            if (!numeric_tokens.empty()) {
                return Error::make(ErrorCode::ParseError,
                                   "Touchstone option line appears after S-parameter data on line " +
                                       std::to_string(line_num),
                                   "parse_touchstone_string");
            }
            option_line_seen = true;
            const auto opts = split_whitespace(trimmed.substr(1));
            for (std::size_t i = 0; i < opts.size(); ++i) {
                const std::string tok = to_upper_ascii(opts[i]);
                if (tok == "HZ") {
                    freq_scale = 1.0;
                } else if (tok == "KHZ") {
                    freq_scale = 1e3;
                } else if (tok == "MHZ") {
                    freq_scale = 1e6;
                } else if (tok == "GHZ") {
                    freq_scale = 1e9;
                } else if (tok == "S") {
                    // S-parameters (supported)
                } else if (tok == "Y" || tok == "Z" || tok == "G" || tok == "H") {
                    return Error::make(ErrorCode::ParseError,
                                       "Unsupported Touchstone parameter type '" + tok +
                                           "' (only S-parameters are supported)",
                                       "parse_touchstone_string");
                } else if (tok == "RI") {
                    fmt = TouchstoneFormat::RI;
                } else if (tok == "MA") {
                    fmt = TouchstoneFormat::MA;
                } else if (tok == "DB") {
                    fmt = TouchstoneFormat::DB;
                } else if (tok == "R") {
                    if (i + 1 >= opts.size()) {
                        return Error::make(ErrorCode::ParseError,
                                           "Missing reference resistance after 'R' on option line",
                                           "parse_touchstone_string");
                    }
                    double r_val = 0.0;
                    if (!parse_double_strict(opts[++i], r_val) || r_val <= 0.0) {
                        return Error::make(ErrorCode::ParseError,
                                           "Invalid reference resistance value on option line",
                                           "parse_touchstone_string");
                    }
                    z0_ohms = r_val;
                } else {
                    return Error::make(ErrorCode::ParseError,
                                       "Unknown Touchstone option token '" + tok + "'",
                                       "parse_touchstone_string");
                }
            }
            continue;
        }

        // Data line tokens
        const auto toks = split_whitespace(trimmed);
        for (const auto& t : toks) {
            double val = 0.0;
            if (!parse_double_strict(t, val)) {
                return Error::make(ErrorCode::ParseError,
                                   "Invalid numeric value '" + std::string(t) + "' on line " +
                                       std::to_string(line_num),
                                   "parse_touchstone_string");
            }
            numeric_tokens.push_back(val);
        }
    }

    if (numeric_tokens.empty()) {
        return Error::make(ErrorCode::ParseError,
                           "No S-parameter data points found in Touchstone content",
                           "parse_touchstone_string");
    }

    const std::size_t values_per_point = (num_ports == 1) ? 3U : 9U;
    if (numeric_tokens.size() % values_per_point != 0U) {
        return Error::make(ErrorCode::ParseError,
                           "Incomplete Touchstone record: got " +
                               std::to_string(numeric_tokens.size()) +
                               " numeric values, expected a multiple of " +
                               std::to_string(values_per_point),
                           "parse_touchstone_string");
    }

    const std::size_t count = numeric_tokens.size() / values_per_point;

    TouchstoneData data;
    data.num_ports = num_ports;
    data.z0_ohms = z0_ohms;
    data.comment = std::move(comments);
    data.freqs_hz.reserve(count);

    if (num_ports == 1) {
        data.s11.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t base = i * 3U;
            const double f_hz = numeric_tokens[base] * freq_scale;
            if (!std::isfinite(f_hz) || f_hz < 0.0) {
                return Error::make(ErrorCode::ParseError,
                                   "Negative or non-finite frequency in Touchstone data",
                                   "parse_touchstone_string");
            }
            const Complex c = pair_to_complex(numeric_tokens[base + 1U],
                                              numeric_tokens[base + 2U], fmt);
            if (!is_finite_complex(c)) {
                return Error::make(ErrorCode::ParseError,
                                   "Non-finite complex S-parameter value in Touchstone data",
                                   "parse_touchstone_string");
            }
            data.freqs_hz.push_back(f_hz);
            data.s11.push_back(c);
        }
    } else {
        data.s2.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t base = i * 9U;
            const double f_hz = numeric_tokens[base] * freq_scale;
            if (!std::isfinite(f_hz) || f_hz < 0.0) {
                return Error::make(ErrorCode::ParseError,
                                   "Negative or non-finite frequency in Touchstone data",
                                   "parse_touchstone_string");
            }
            // Touchstone default 21_12 order: freq, S11, S21, S12, S22
            // Touchstone v2.0 12_21 order:    freq, S11, S12, S21, S22
            const Complex c1 = pair_to_complex(numeric_tokens[base + 1U], numeric_tokens[base + 2U], fmt);
            const Complex c2 = pair_to_complex(numeric_tokens[base + 3U], numeric_tokens[base + 4U], fmt);
            const Complex c3 = pair_to_complex(numeric_tokens[base + 5U], numeric_tokens[base + 6U], fmt);
            const Complex c4 = pair_to_complex(numeric_tokens[base + 7U], numeric_tokens[base + 8U], fmt);
            if (!is_finite_complex(c1) || !is_finite_complex(c2) ||
                !is_finite_complex(c3) || !is_finite_complex(c4)) {
                return Error::make(ErrorCode::ParseError,
                                   "Non-finite complex S-parameter value in Touchstone data",
                                   "parse_touchstone_string");
            }
            data.freqs_hz.push_back(f_hz);
            data.s2.push_back(two_port_order_12_21
                                  ? S2Matrix{c1, c3, c2, c4}
                                  : S2Matrix{c1, c2, c3, c4});
        }
    }

    // Ensure ascending frequency order for binary-search interpolation
    if (!std::is_sorted(data.freqs_hz.begin(), data.freqs_hz.end())) {
        std::vector<std::size_t> order(count);
        std::iota(order.begin(), order.end(), 0U);
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return data.freqs_hz[a] < data.freqs_hz[b];
        });

        std::vector<double> sorted_freqs;
        sorted_freqs.reserve(count);
        for (std::size_t idx : order) {
            sorted_freqs.push_back(data.freqs_hz[idx]);
        }
        data.freqs_hz = std::move(sorted_freqs);

        if (num_ports == 1) {
            std::vector<Complex> sorted_s11;
            sorted_s11.reserve(count);
            for (std::size_t idx : order) {
                sorted_s11.push_back(data.s11[idx]);
            }
            data.s11 = std::move(sorted_s11);
        } else {
            std::vector<S2Matrix> sorted_s2;
            sorted_s2.reserve(count);
            for (std::size_t idx : order) {
                sorted_s2.push_back(data.s2[idx]);
            }
            data.s2 = std::move(sorted_s2);
        }
    }

    return data;
}

std::string serialize_touchstone(const TouchstoneData& data, TouchstoneFormat fmt) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::setprecision(15);

    if (!data.comment.empty()) {
        std::size_t pos = 0;
        while (pos < data.comment.size()) {
            const std::size_t nl = data.comment.find('\n', pos);
            std::string_view line;
            if (nl == std::string::npos) {
                line = std::string_view(data.comment).substr(pos);
                pos = data.comment.size();
            } else {
                line = std::string_view(data.comment).substr(pos, nl - pos);
                pos = nl + 1U;
            }
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            oss << "! " << line << '\n';
        }
    }

    oss << "# HZ S " << format_to_token(fmt) << " R " << data.z0_ohms << '\n';

    if (data.num_ports == 1) {
        const std::size_t n = std::min(data.freqs_hz.size(), data.s11.size());
        for (std::size_t i = 0; i < n; ++i) {
            const auto [a, b] = complex_to_pair(data.s11[i], fmt);
            oss << data.freqs_hz[i] << ' ' << a << ' ' << b << '\n';
        }
    } else {
        const std::size_t n = std::min(data.freqs_hz.size(), data.s2.size());
        for (std::size_t i = 0; i < n; ++i) {
            const auto [s11a, s11b] = complex_to_pair(data.s2[i].s11, fmt);
            const auto [s21a, s21b] = complex_to_pair(data.s2[i].s21, fmt);
            const auto [s12a, s12b] = complex_to_pair(data.s2[i].s12, fmt);
            const auto [s22a, s22b] = complex_to_pair(data.s2[i].s22, fmt);
            oss << data.freqs_hz[i]
                << ' ' << s11a << ' ' << s11b
                << ' ' << s21a << ' ' << s21b
                << ' ' << s12a << ' ' << s12b
                << ' ' << s22a << ' ' << s22b << '\n';
        }
    }

    return oss.str();
}

Result<void> save_touchstone_file(const std::string& path,
                                  const TouchstoneData& data,
                                  TouchstoneFormat fmt) {
    if (data.num_ports != 1 && data.num_ports != 2) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TouchstoneData.num_ports must be 1 or 2",
                           "save_touchstone_file");
    }
    if (data.freqs_hz.empty()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Cannot save empty TouchstoneData",
                           "save_touchstone_file");
    }
    if (data.num_ports == 1 && data.s11.size() != data.freqs_hz.size()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TouchstoneData.s11 size does not match freqs_hz size",
                           "save_touchstone_file");
    }
    if (data.num_ports == 2 && data.s2.size() != data.freqs_hz.size()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TouchstoneData.s2 size does not match freqs_hz size",
                           "save_touchstone_file");
    }

    std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return Error::make(ErrorCode::TransportIo, "Failed to open Touchstone file for writing: " + path,
                           "save_touchstone_file");
    }
    const std::string text = serialize_touchstone(data, fmt);
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!ofs.good()) {
        return Error::make(ErrorCode::TransportIo, "I/O error writing Touchstone file: " + path,
                           "save_touchstone_file");
    }
    return Result<void>::success();
}

Result<Complex> interpolate_s1(const TouchstoneData& data, double freq_hz, bool clamp) {
    if (!std::isfinite(freq_hz)) {
        return Error::make(ErrorCode::InvalidArgument, "Frequency must be finite", "interpolate_s1");
    }
    if (data.freqs_hz.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "TouchstoneData has no frequency points",
                           "interpolate_s1");
    }

    const bool use_s11 = (data.s11.size() == data.freqs_hz.size());
    const bool use_s2_fallback = (!use_s11 && data.s2.size() == data.freqs_hz.size());
    if (!use_s11 && !use_s2_fallback) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TouchstoneData S-parameter array size does not match freqs_hz",
                           "interpolate_s1");
    }

    auto get_s11 = [&](std::size_t idx) -> Complex {
        return use_s11 ? data.s11[idx] : data.s2[idx].s11;
    };

    const std::size_t n = data.freqs_hz.size();
    if (n == 1U) {
        if (clamp || std::abs(freq_hz - data.freqs_hz[0]) <= 1e-9) {
            return get_s11(0);
        }
        return Error::make(ErrorCode::InvalidArgument,
                           "Frequency out of single-point Touchstone range",
                           "interpolate_s1");
    }

    if (freq_hz < data.freqs_hz.front()) {
        if (clamp) {
            return get_s11(0);
        }
        return Error::make(ErrorCode::InvalidArgument,
                           "Frequency below Touchstone minimum frequency",
                           "interpolate_s1");
    }
    if (freq_hz > data.freqs_hz.back()) {
        if (clamp) {
            return get_s11(n - 1U);
        }
        return Error::make(ErrorCode::InvalidArgument,
                           "Frequency above Touchstone maximum frequency",
                           "interpolate_s1");
    }

    const auto it = std::lower_bound(data.freqs_hz.begin(), data.freqs_hz.end(), freq_hz);
    if (it == data.freqs_hz.begin()) {
        return get_s11(0);
    }
    if (it == data.freqs_hz.end()) {
        return get_s11(n - 1U);
    }
    const std::size_t i1 = static_cast<std::size_t>(it - data.freqs_hz.begin());
    if (data.freqs_hz[i1] == freq_hz) {
        return get_s11(i1);
    }
    const std::size_t i0 = i1 - 1U;
    const double df = data.freqs_hz[i1] - data.freqs_hz[i0];
    if (df <= 0.0) {
        return get_s11(i0);
    }
    const double t = (freq_hz - data.freqs_hz[i0]) / df;
    return lerp_complex(get_s11(i0), get_s11(i1), t);
}

Result<S2Matrix> interpolate_s2(const TouchstoneData& data, double freq_hz, bool clamp) {
    if (!std::isfinite(freq_hz)) {
        return Error::make(ErrorCode::InvalidArgument, "Frequency must be finite", "interpolate_s2");
    }
    if (data.num_ports != 2) {
        return Error::make(ErrorCode::InvalidArgument,
                           "interpolate_s2 requires 2-port TouchstoneData",
                           "interpolate_s2");
    }
    if (data.freqs_hz.empty() || data.s2.size() != data.freqs_hz.size()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TouchstoneData.s2 is empty or mismatched with freqs_hz",
                           "interpolate_s2");
    }

    const std::size_t n = data.freqs_hz.size();
    if (n == 1U) {
        if (clamp || std::abs(freq_hz - data.freqs_hz[0]) <= 1e-9) {
            return data.s2[0];
        }
        return Error::make(ErrorCode::InvalidArgument,
                           "Frequency out of single-point Touchstone range",
                           "interpolate_s2");
    }

    if (freq_hz < data.freqs_hz.front()) {
        if (clamp) {
            return data.s2.front();
        }
        return Error::make(ErrorCode::InvalidArgument,
                           "Frequency below Touchstone minimum frequency",
                           "interpolate_s2");
    }
    if (freq_hz > data.freqs_hz.back()) {
        if (clamp) {
            return data.s2.back();
        }
        return Error::make(ErrorCode::InvalidArgument,
                           "Frequency above Touchstone maximum frequency",
                           "interpolate_s2");
    }

    const auto it = std::lower_bound(data.freqs_hz.begin(), data.freqs_hz.end(), freq_hz);
    if (it == data.freqs_hz.begin()) {
        return data.s2.front();
    }
    if (it == data.freqs_hz.end()) {
        return data.s2.back();
    }
    const std::size_t i1 = static_cast<std::size_t>(it - data.freqs_hz.begin());
    if (data.freqs_hz[i1] == freq_hz) {
        return data.s2[i1];
    }
    const std::size_t i0 = i1 - 1U;
    const double df = data.freqs_hz[i1] - data.freqs_hz[i0];
    if (df <= 0.0) {
        return data.s2[i0];
    }
    const double t = (freq_hz - data.freqs_hz[i0]) / df;
    return lerp_s2(data.s2[i0], data.s2[i1], t);
}

} // namespace rflab::cal
