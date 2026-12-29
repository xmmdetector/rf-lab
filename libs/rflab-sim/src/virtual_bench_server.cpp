#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef FD_SETSIZE
#define FD_SETSIZE 256
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "rflab/sim/virtual_bench.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rflab::sim {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
void close_native_socket(NativeSocket s) noexcept {
    if (s != INVALID_SOCKET) {
        closesocket(s);
    }
}
void set_nonblocking(NativeSocket s) noexcept {
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidSocket = -1;
void close_native_socket(NativeSocket s) noexcept {
    if (s >= 0) {
        close(s);
    }
}
void set_nonblocking(NativeSocket s) noexcept {
    const int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(s, F_SETFL, flags | O_NONBLOCK);
    }
}
#endif

constexpr std::size_t kNumInstruments = 14;
constexpr std::size_t kMaxSimHistoryEntries = 4096U;
constexpr std::size_t kMaxClientsPerInstrument = 16U;
constexpr const char* kOverrangeSentinel = "+9.91000000E+37";
constexpr const char* kNoError = "+0,\"No error\"";

constexpr std::array<const char*, kNumInstruments> kInstrumentIdns = {
    "Keysight Technologies,N5182B,MY59001234,B.01.90",
    "Keysight Technologies,U2044XA,MY59100001,A.02.10",
    "Rohde&Schwarz,NRP8S,104512,02.30",
    "KEITHLEY INSTRUMENTS,MODEL 2450,04501234,1.7.10",
    "Keysight Technologies,81150A,MY58002211,2.0.5",
    "Keysight Technologies,N5242B,MY59205544,A.15.20",
    "Rohde&Schwarz,FSW-26,101234,5.10",
    "Keysight Technologies,34980A,MY57009988,2.45",
    "Keysight Technologies,N4002A,MY59004002,1.10",
    "Keysight Technologies,MXR608A,MY59006080,11.40",
    "Keysight Technologies,M8195A,MY59008195,4.20",
    "Maury Microwave,MT982EU,MM9820042,3.15",
    "FormFactor,Summit200,FF2000881,6.40",
    "Rohde&Schwarz,SMB100A,108411,4.20"
};

// -----------------------------------------------------------------------------
// String / formatting helpers (locale-independent)
// -----------------------------------------------------------------------------

char to_upper_ascii(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

bool is_vowel_upper(char c) noexcept {
    return c == 'A' || c == 'E' || c == 'I' || c == 'O' || c == 'U';
}

bool is_space_ascii(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string_view trim_sv(std::string_view sv) noexcept {
    while (!sv.empty() && is_space_ascii(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_space_ascii(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string to_upper_copy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back(to_upper_ascii(c));
    }
    return out;
}

bool ieq(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (to_upper_ascii(a[i]) != to_upper_ascii(b[i])) {
            return false;
        }
    }
    return true;
}

void append_double(std::string& out, double val, std::chars_format fmt, int prec) {
    char buf[64]{};
    const auto res = std::to_chars(buf, buf + sizeof(buf), val, fmt, prec);
    if (res.ec == std::errc{}) {
        out.append(buf, static_cast<std::size_t>(res.ptr - buf));
    } else {
        out.append("0");
    }
}

std::string fmt_sci(double val, int prec = 9) {
    std::string s;
    s.reserve(24);
    append_double(s, val, std::chars_format::scientific, prec);
    return s;
}

std::string fmt_general(double val, int prec = 12) {
    std::string s;
    s.reserve(24);
    append_double(s, val, std::chars_format::general, prec);
    return s;
}

std::string fmt_fixed(double val, int prec = 6) {
    std::string s;
    s.reserve(24);
    append_double(s, val, std::chars_format::fixed, prec);
    return s;
}

std::vector<std::string_view> split_semicolon_commands(std::string_view line) {
    std::vector<std::string_view> parts;
    bool in_quotes = false;
    std::size_t start = 0;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '"') {
            in_quotes = !in_quotes;
        } else if (line[i] == ';' && !in_quotes) {
            const std::string_view seg = trim_sv(line.substr(start, i - start));
            if (!seg.empty()) {
                parts.push_back(seg);
            }
            start = i + 1;
        }
    }
    const std::string_view tail = trim_sv(line.substr(start));
    if (!tail.empty()) {
        parts.push_back(tail);
    }
    return parts;
}

struct ScpiToken {
    std::string name;  ///< Canonical uppercase SCPI short form.
    int32_t suffix{0}; ///< Trailing numeric suffix (0 if absent).
};

/// Convert an uppercase SCPI mnemonic to canonical IEEE 488.2 short form.
ScpiToken normalize_token(std::string_view raw) {
    ScpiToken tok;
    std::size_t alpha_end = raw.size();
    while (alpha_end > 0 && raw[alpha_end - 1] >= '0' && raw[alpha_end - 1] <= '9') {
        --alpha_end;
    }

    if (alpha_end < raw.size()) {
        const std::string_view digits = raw.substr(alpha_end);
        int32_t num = 0;
        const auto res = std::from_chars(digits.data(), digits.data() + digits.size(), num);
        if (res.ec == std::errc{}) {
            tok.suffix = num;
        }
    }

    std::string upper = to_upper_copy(raw.substr(0, alpha_end));
    if (upper.size() >= 5) {
        const char fourth = upper[3];
        upper.resize(is_vowel_upper(fourth) ? 3 : 4);
    }
    // Common vendor alias normalization.
    if (upper == "BWID") {
        upper = "BAND";
    }
    tok.name = std::move(upper);
    return tok;
}

struct ParsedScpi {
    std::string raw_cmd;
    std::string header_upper;
    std::vector<ScpiToken> tokens;
    bool is_query{false};
    std::string_view arg;
};

ParsedScpi parse_scpi_command(std::string_view cmd) {
    ParsedScpi p;
    const std::string_view trimmed = trim_sv(cmd);
    p.raw_cmd.assign(trimmed);

    std::size_t ws = 0;
    while (ws < trimmed.size() && !is_space_ascii(trimmed[ws])) {
        ++ws;
    }
    std::string_view hdr = trimmed.substr(0, ws);
    p.arg = trim_sv(trimmed.substr(ws));

    if (!hdr.empty() && hdr.back() == '?') {
        p.is_query = true;
        hdr.remove_suffix(1);
    }

    p.header_upper = to_upper_copy(hdr);
    if (!hdr.empty() && hdr.front() == ':') {
        hdr.remove_prefix(1);
    }

    if (!hdr.empty() && hdr.front() == '*') {
        p.tokens.push_back(ScpiToken{to_upper_copy(hdr), 0});
        return p;
    }

    std::size_t pos = 0;
    while (pos <= hdr.size()) {
        const std::size_t colon = hdr.find(':', pos);
        const std::string_view part = (colon == std::string_view::npos)
            ? hdr.substr(pos)
            : hdr.substr(pos, colon - pos);
        if (!part.empty()) {
            p.tokens.push_back(normalize_token(part));
        }
        if (colon == std::string_view::npos) {
            break;
        }
        pos = colon + 1;
    }
    return p;
}

bool match_path(const ParsedScpi& p, std::initializer_list<const char*> names) noexcept {
    if (p.tokens.size() != names.size()) {
        return false;
    }
    std::size_t i = 0;
    for (const char* n : names) {
        if (p.tokens[i].name != n) {
            return false;
        }
        ++i;
    }
    return true;
}

std::optional<bool> parse_scpi_bool(std::string_view arg) noexcept {
    arg = trim_sv(arg);
    if (ieq(arg, "1") || ieq(arg, "ON") || ieq(arg, "TRUE")) {
        return true;
    }
    if (ieq(arg, "0") || ieq(arg, "OFF") || ieq(arg, "FALSE")) {
        return false;
    }
    return std::nullopt;
}

std::optional<double> parse_scpi_double(std::string_view arg) {
    arg = trim_sv(arg);
    if (arg.empty()) {
        return std::nullopt;
    }
    // Strip surrounding quotes if present.
    if (arg.size() >= 2 && arg.front() == '"' && arg.back() == '"') {
        arg = trim_sv(arg.substr(1, arg.size() - 2));
    }

    // Separate numeric token from optional unit suffix.
    std::string num_str;
    std::size_t i = 0;
    while (i < arg.size() && !is_space_ascii(arg[i])) {
        const char c = arg[i];
        const bool is_num_char = (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.' ||
                                 c == 'e' || c == 'E';
        if (!is_num_char) {
            break;
        }
        num_str.push_back(c);
        ++i;
    }
    if (num_str.empty()) {
        return std::nullopt;
    }

    // Strip a single leading '+' since std::from_chars rejects it for floating-point numbers.
    const char* parse_begin = num_str.data();
    const char* parse_end = parse_begin + num_str.size();
    if (parse_begin < parse_end && *parse_begin == '+') {
        ++parse_begin;
    }
    if (parse_begin == parse_end) {
        return std::nullopt;
    }

    double value = 0.0;
    const auto res = std::from_chars(parse_begin, parse_end, value);
    if (res.ec != std::errc{} || res.ptr != parse_end || !std::isfinite(value)) {
        return std::nullopt;
    }

    const std::string unit = to_upper_copy(trim_sv(arg.substr(i)));
    double scale = 1.0;
    if (unit.empty() || unit == "HZ" || unit == "S" || unit == "SEC" ||
        unit == "V" || unit == "A" || unit == "W" ||
        unit == "DBM" || unit == "DB" || unit == "DEG" || unit == "OHM") {
        scale = 1.0;
    } else if (unit == "GHZ") {
        scale = 1.0e9;
    } else if (unit == "MHZ") {
        scale = 1.0e6;
    } else if (unit == "KHZ") {
        scale = 1.0e3;
    } else if (unit == "MS" || unit == "MV" || unit == "MA" || unit == "MW") {
        scale = 1.0e-3;
    } else if (unit == "US" || unit == "UV" || unit == "UA" || unit == "UW") {
        scale = 1.0e-6;
    } else if (unit == "NS" || unit == "NV" || unit == "NA" || unit == "NW") {
        scale = 1.0e-9;
    } else if (unit == "PS") {
        scale = 1.0e-12;
    } else {
        return std::nullopt;
    }

    const double scaled = value * scale;
    if (!std::isfinite(scaled)) {
        return std::nullopt;
    }
    return scaled;
}

std::optional<int32_t> parse_scpi_int(std::string_view arg) {
    const auto d = parse_scpi_double(arg);
    if (!d.has_value() || !std::isfinite(*d)) {
        return std::nullopt;
    }
    const double rounded = std::round(*d);
    constexpr double kMinInt32 = static_cast<double>(std::numeric_limits<int32_t>::min());
    constexpr double kMaxInt32 = static_cast<double>(std::numeric_limits<int32_t>::max());
    if (!std::isfinite(rounded) || rounded < kMinInt32 || rounded > kMaxInt32) {
        return std::nullopt;
    }
    return static_cast<int32_t>(rounded);
}

std::vector<int32_t> parse_channel_list(std::string_view arg) {
    std::vector<int32_t> out;
    arg = trim_sv(arg);
    if (arg.size() >= 2 && arg.front() == '(' && arg.back() == ')') {
        arg = trim_sv(arg.substr(1, arg.size() - 2));
    }
    if (!arg.empty() && arg.front() == '@') {
        arg.remove_prefix(1);
    }
    std::size_t pos = 0;
    while (pos < arg.size()) {
        const std::size_t comma = arg.find(',', pos);
        const std::string_view part = trim_sv(comma == std::string_view::npos
            ? arg.substr(pos)
            : arg.substr(pos, comma - pos));
        if (auto n = parse_scpi_int(part); n.has_value()) {
            out.push_back(*n);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return out;
}

std::pair<int32_t, int32_t> decode_bank_port(int32_t channel_code) noexcept {
    if (channel_code >= 1000) {
        return {channel_code / 1000, channel_code % 1000};
    }
    if (channel_code >= 100) {
        return {channel_code / 100, channel_code % 100};
    }
    return {channel_code, 0};
}

const char* standard_name_for_port(int32_t port) noexcept {
    switch (port) {
        case 1:  return "DUT";
        case 2:  return "THRU";
        case 3:  return "OPEN";
        case 4:  return "SHORT";
        case 5:  return "LOAD";
        case 6:  return "ISOL";
        default: return "DUT";
    }
}

std::vector<std::string_view> split_csv_sv(std::string_view arg) {
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    while (pos <= arg.size()) {
        const std::size_t comma = arg.find(',', pos);
        const std::string_view tok = trim_sv(comma == std::string_view::npos
            ? arg.substr(pos)
            : arg.substr(pos, comma - pos));
        if (!tok.empty()) {
            out.push_back(tok);
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return out;
}

void push_err(std::queue<std::string>& q, std::string msg) {
    if (q.size() < 16) {
        q.push(std::move(msg));
    }
}

void record_rf_command(std::vector<std::string>& log, std::string cmd) {
    if (log.size() >= kMaxSimHistoryEntries) {
        const std::size_t excess = log.size() - kMaxSimHistoryEntries + 1U;
        log.erase(log.begin(), log.begin() + static_cast<std::ptrdiff_t>(excess));
    }
    log.push_back(std::move(cmd));
}

void record_bias_transition(BiasSupplyState& bias, int32_t ch, std::string action, double val) {
    if (bias.history.size() >= kMaxSimHistoryEntries) {
        const std::size_t excess = bias.history.size() - kMaxSimHistoryEntries + 1U;
        bias.history.erase(bias.history.begin(),
                           bias.history.begin() + static_cast<std::ptrdiff_t>(excess));
    }
    bias.history.push_back(BiasTransition{current_timestamp_ms(), ch, std::move(action), val});
}

void reset_instrument_locked(std::size_t idx, SharedBenchState& s, std::queue<std::string>& err_q) {
    while (!err_q.empty()) {
        err_q.pop();
    }
    switch (idx) {
        case 0: // Source
            s.source.freq_hz = 2.4e9;
            s.source.power_dbm = -20.0;
            s.source.rf_enabled = false;
            s.source.pulse_enabled = false;
            s.source.pulse_period_s = 100e-6;
            s.source.pulse_width_s = 15e-6;
            s.source.pulse_delay_s = 5e-6;
            s.source.pulse_ext_trig = false;
            record_rf_command(s.source.rf_command_log, "*RST");
            break;
        case 1: // PinSensor
            s.pin_sensor = PowerSensorState{};
            break;
        case 2: // PoutSensor
            s.pout_sensor = PowerSensorState{};
            break;
        case 3: // BiasSupply
            if (s.bias.ch2.enabled) {
                s.bias.ch2.enabled = false;
                record_bias_transition(s.bias, 2, "OUTP OFF", 0.0);
            }
            if (s.bias.ch1.enabled) {
                s.bias.ch1.enabled = false;
                record_bias_transition(s.bias, 1, "OUTP OFF", 0.0);
            }
            s.bias.ch1 = BiasChannelState{0.0, 0.05, false, false, false};
            s.bias.ch2 = BiasChannelState{0.0, 1.5, false, false, false};
            s.bias.selected_channel = 1;
            s.bias.inst_nsel_used = false;
            record_bias_transition(s.bias, 0, "*RST", 0.0);
            break;
        case 4: // PulseTiming
            s.timing = PulseTimingState{};
            break;
        case 5: // VNA
            s.vna = VnaState{};
            break;
        case 6: // Spectrum
            s.spectrum = SpectrumState{};
            break;
        case 7: // SwitchMatrix
            s.switches.bank_routes.clear();
            s.vna.active_cal_standard = "DUT";
            break;
        case 8: // NoiseSource
            s.noise_source = NoiseSourceState{};
            break;
        case 9: // Oscilloscope
            s.scope = ScopeState{};
            break;
        case 10: // AWG
            s.awg = AwgState{};
            break;
        case 11: // LoadPullTuner
            s.tuner = LoadPullTunerState{};
            break;
        case 12: // WaferProber
            s.prober = WaferProberState{};
            break;
        case 13: // AuxSource
            s.aux_source = AuxSourceState{};
            record_rf_command(s.aux_source.rf_command_log, "*RST");
            break;
        default:
            break;
    }
}

// -----------------------------------------------------------------------------
// Per-instrument SCPI handlers (called with state.mutex held)
// -----------------------------------------------------------------------------

template <typename SrcState>
std::optional<std::string> handle_source_state(const ParsedScpi& p,
                                               SrcState& src,
                                               double min_freq_hz,
                                               double max_freq_hz,
                                               const char* min_freq_str,
                                               const char* max_freq_str,
                                               double min_pow_dbm,
                                               double max_pow_dbm,
                                               const char* min_pow_str,
                                               const char* max_pow_str,
                                               std::queue<std::string>& err_q) {
    if (match_path(p, {"SOUR", "FREQ"}) ||
        match_path(p, {"SOUR", "FREQ", "CW"}) ||
        match_path(p, {"SOUR", "FREQ", "FIX"})) {
        if (p.is_query) {
            if (ieq(p.arg, "MIN")) {
                return min_freq_str;
            }
            if (ieq(p.arg, "MAX")) {
                return max_freq_str;
            }
            return fmt_sci(src.freq_hz, 9);
        }
        const auto v = parse_scpi_double(p.arg);
        if (!v.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        if (*v < min_freq_hz || *v > max_freq_hz) {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        src.freq_hz = std::clamp(*v, min_freq_hz, max_freq_hz);
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "POW"}) ||
        match_path(p, {"SOUR", "POW", "LEV"}) ||
        match_path(p, {"SOUR", "POW", "AMPL"}) ||
        match_path(p, {"SOUR", "POW", "LEV", "IMM", "AMPL"})) {
        if (p.is_query) {
            if (ieq(p.arg, "MIN")) {
                return min_pow_str;
            }
            if (ieq(p.arg, "MAX")) {
                return max_pow_str;
            }
            return fmt_fixed(src.power_dbm, 4);
        }
        const auto v = parse_scpi_double(p.arg);
        if (!v.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        if (*v < min_pow_dbm || *v > max_pow_dbm) {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        src.power_dbm = std::clamp(*v, min_pow_dbm, max_pow_dbm);
        return std::nullopt;
    }

    if (match_path(p, {"OUTP"}) || match_path(p, {"OUTP", "STAT"})) {
        if (p.is_query) {
            return src.rf_enabled ? "1" : "0";
        }
        const auto b = parse_scpi_bool(p.arg);
        if (!b.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        src.rf_enabled = *b;
        record_rf_command(src.rf_command_log, p.raw_cmd);
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "PULM", "STAT"})) {
        if (p.is_query) {
            return src.pulse_enabled ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            src.pulse_enabled = *b;
            record_rf_command(src.rf_command_log, p.raw_cmd);
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "PULM", "SOUR"})) {
        if (p.is_query) {
            return src.pulse_ext_trig ? "EXT" : "INT";
        }
        const std::string u = to_upper_copy(p.arg);
        if (u.starts_with("EXT")) {
            src.pulse_ext_trig = true;
        } else if (u.starts_with("INT")) {
            src.pulse_ext_trig = false;
        } else {
            push_err(err_q, "-224,\"Illegal parameter value\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "PULM", "INT", "PER"}) || match_path(p, {"SOUR", "PULM", "PER"})) {
        if (p.is_query) {
            return fmt_sci(src.pulse_period_s, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            src.pulse_period_s = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "PULM", "INT", "PWID"}) ||
        match_path(p, {"SOUR", "PULM", "INT", "WIDT"}) ||
        match_path(p, {"SOUR", "PULM", "PWID"}) ||
        match_path(p, {"SOUR", "PULM", "WIDT"})) {
        if (p.is_query) {
            return fmt_sci(src.pulse_width_s, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            src.pulse_width_s = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "PULM", "INT", "DEL"}) || match_path(p, {"SOUR", "PULM", "DEL"})) {
        if (p.is_query) {
            return fmt_sci(src.pulse_delay_s, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v >= 0.0) {
            src.pulse_delay_s = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "MOD", "STAT"})) {
        return p.is_query ? std::optional<std::string>{"0"} : std::nullopt;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_source(const ParsedScpi& p,
                                         SharedBenchState& s,
                                         std::queue<std::string>& err_q) {
    return handle_source_state(p, s.source,
                               9000.0, 6.0e9, "9000", "6000000000",
                               -144.0, 25.0, "-144", "25",
                               err_q);
}

std::optional<std::string> handle_aux_source(const ParsedScpi& p,
                                             SharedBenchState& s,
                                             std::queue<std::string>& err_q) {
    return handle_source_state(p, s.aux_source,
                               100000.0, 20.0e9, "100000", "20000000000",
                               -120.0, 25.0, "-120", "25",
                               err_q);
}

std::optional<std::string> handle_power_sensor(const ParsedScpi& p,
                                               bool is_pin,
                                               SharedBenchState& s,
                                               std::queue<std::string>& err_q) {
    auto& sensor = is_pin ? s.pin_sensor : s.pout_sensor;
    auto sample_dbm = [&]() -> double {
        return is_pin ? s.compute_pin_sensor_dbm_locked() : s.compute_pout_sensor_dbm_locked();
    };
    auto format_reading = [&](double dbm) -> std::string {
        if (s.faults.inject_overrange_sentinel) {
            return kOverrangeSentinel;
        }
        if (ieq(sensor.power_unit, "W")) {
            return fmt_sci(dbm_to_watts(dbm), 8);
        }
        return fmt_fixed(dbm, 6);
    };

    if (match_path(p, {"SENS", "FREQ"}) || match_path(p, {"SENS", "FREQ", "CW"})) {
        if (p.is_query) {
            return fmt_sci(sensor.freq_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sensor.freq_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"TRIG", "SOUR"})) {
        if (p.is_query) {
            return sensor.trig_source;
        }
        const std::string u = to_upper_copy(p.arg);
        if (u.starts_with("EXT")) {
            sensor.trig_source = "EXT";
            sensor.pulsed_gate = true;
        } else if (u.starts_with("IMM")) {
            sensor.trig_source = "IMM";
            sensor.pulsed_gate = false;
        } else if (u.starts_with("INT")) {
            sensor.trig_source = "INT";
            sensor.pulsed_gate = false;
        } else if (u.starts_with("BUS")) {
            sensor.trig_source = "BUS";
        } else {
            push_err(err_q, "-224,\"Illegal parameter value\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "SWE", "OFFS", "TIME"}) ||
        match_path(p, {"SENS", "SWE", "DEL"}) ||
        match_path(p, {"SENS", "TRAC", "OFFS", "TIME"})) {
        if (p.is_query) {
            return fmt_sci(sensor.gate_delay_s, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v >= 0.0) {
            sensor.gate_delay_s = *v;
            sensor.pulsed_gate = true;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "SWE", "TIME"}) ||
        match_path(p, {"SENS", "SWE", "WIDT"}) ||
        match_path(p, {"SENS", "SWE", "APER"}) ||
        match_path(p, {"SENS", "TRAC", "TIME"})) {
        if (p.is_query) {
            return fmt_sci(sensor.gate_width_s, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sensor.gate_width_s = *v;
            sensor.pulsed_gate = true;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"CAL", "ZERO", "AUTO"})) {
        if (p.is_query) {
            return sensor.zeroed ? "ONCE" : "OFF";
        }
        sensor.zeroed = true;
        return std::nullopt;
    }

    if (match_path(p, {"CAL", "ALL"}) ||
        match_path(p, {"SENS", "AVER", "STAT"}) ||
        match_path(p, {"SENS", "AVER", "COUN"}) ||
        match_path(p, {"SENS", "FUNC"}) ||
        match_path(p, {"SENS", "MRAT"}) ||
        match_path(p, {"SENS", "DET", "FUNC"}) ||
        match_path(p, {"SENS", "TRAC", "POIN"}) ||
        match_path(p, {"TRIG", "COUN"}) ||
        match_path(p, {"CALC", "FEED"})) {
        return p.is_query ? std::optional<std::string>{"0"} : std::nullopt;
    }

    if (match_path(p, {"UNIT", "POW"}) || match_path(p, {"SENS", "POW", "UNIT"})) {
        if (p.is_query) {
            return sensor.power_unit;
        }
        const std::string u = to_upper_copy(p.arg);
        if (u == "W" || u == "WATT") {
            sensor.power_unit = "W";
        } else {
            sensor.power_unit = "DBM";
        }
        return std::nullopt;
    }

    if (match_path(p, {"INIT", "CONT"})) {
        if (p.is_query) {
            return sensor.init_cont ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            sensor.init_cont = *b;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"INIT", "IMM"}) || match_path(p, {"INIT"})) {
        sensor.last_reading_dbm = sample_dbm();
        sensor.has_triggered_reading = true;
        return std::nullopt;
    }

    if (match_path(p, {"FETC"}) ||
        match_path(p, {"FETC", "POW"}) ||
        match_path(p, {"FETC", "SCAL", "POW"}) ||
        match_path(p, {"FETC", "CW", "POW"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const double dbm = (sensor.init_cont || !sensor.has_triggered_reading)
            ? sample_dbm()
            : sensor.last_reading_dbm;
        return format_reading(dbm);
    }

    if (match_path(p, {"READ"}) ||
        match_path(p, {"READ", "POW"}) ||
        match_path(p, {"READ", "SCAL", "POW"}) ||
        match_path(p, {"READ", "CW", "POW"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        sensor.last_reading_dbm = sample_dbm();
        sensor.has_triggered_reading = true;
        return format_reading(sensor.last_reading_dbm);
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

int32_t resolve_bias_channel(const ParsedScpi& p, const BiasSupplyState& bias) noexcept {
    for (const auto& tok : p.tokens) {
        if (tok.suffix == 1 || tok.suffix == 2) {
            return tok.suffix;
        }
    }
    return (bias.selected_channel == 2) ? 2 : 1;
}

std::optional<std::string> handle_bias(const ParsedScpi& p,
                                       SharedBenchState& s,
                                       std::queue<std::string>& err_q) {
    auto& bias = s.bias;

    if (match_path(p, {"INST", "NSEL"})) {
        if (p.is_query) {
            return std::to_string(bias.selected_channel);
        }
        const auto ch = parse_scpi_int(p.arg);
        if (!ch.has_value() || (*ch != 1 && *ch != 2)) {
            push_err(err_q, "-222,\"Data out of range\"");
            return std::nullopt;
        }
        bias.selected_channel = *ch;
        bias.inst_nsel_used = true;
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "FUNC"}) || match_path(p, {"SOUR", "FUNC", "MODE"})) {
        return p.is_query ? std::optional<std::string>{"VOLT"} : std::nullopt;
    }

    if (match_path(p, {"SOUR", "VOLT"}) ||
        match_path(p, {"SOUR", "VOLT", "LEV"}) ||
        match_path(p, {"SOUR", "VOLT", "LEV", "IMM", "AMPL"})) {
        const int32_t ch_num = resolve_bias_channel(p, bias);
        auto& ch = (ch_num == 2) ? bias.ch2 : bias.ch1;
        if (p.is_query) {
            return fmt_fixed(ch.set_v, 6);
        }
        const auto v = parse_scpi_double(p.arg);
        if (!v.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        ch.set_v = *v;
        record_bias_transition(bias, ch_num, "VOLT", *v);
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "CURR", "LIM"}) ||
        match_path(p, {"SOUR", "CURR", "LIM", "LEV"}) ||
        match_path(p, {"SOUR", "CURR", "PROT"}) ||
        match_path(p, {"SOUR", "VOLT", "ILIM"})) {
        const int32_t ch_num = resolve_bias_channel(p, bias);
        auto& ch = (ch_num == 2) ? bias.ch2 : bias.ch1;
        if (p.is_query) {
            return fmt_fixed(ch.ilim_a, 6);
        }
        const auto v = parse_scpi_double(p.arg);
        if (!v.has_value() || *v <= 0.0) {
            push_err(err_q, "-222,\"Data out of range\"");
            return std::nullopt;
        }
        ch.ilim_a = *v;
        ch.in_compliance = false;
        record_bias_transition(bias, ch_num, "CURR:LIM", *v);
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "PULS"}) || match_path(p, {"SOUR", "FUNC", "SHAP"})) {
        const int32_t ch_num = resolve_bias_channel(p, bias);
        auto& ch = (ch_num == 2) ? bias.ch2 : bias.ch1;
        if (p.is_query) {
            return ch.pulse_mode ? "1" : "0";
        }
        if (const auto comma_pos = p.arg.rfind(','); comma_pos != std::string::npos) {
            // 6-argument form: :SOUR<ch>:PULS base_v,pulse_v,period,width,delay,en
            const std::string_view en_tok = trim_sv(std::string_view(p.arg).substr(comma_pos + 1));
            if (const auto b = parse_scpi_bool(en_tok); b.has_value()) {
                ch.pulse_mode = *b;
                record_bias_transition(bias, ch_num, *b ? "PULS ON" : "PULS OFF", *b ? 1.0 : 0.0);
                return std::nullopt;
            }
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            ch.pulse_mode = *b;
            record_bias_transition(bias, ch_num, *b ? "PULS ON" : "PULS OFF", *b ? 1.0 : 0.0);
        } else {
            const std::string u = to_upper_copy(p.arg);
            if (u.starts_with("PULS")) {
                ch.pulse_mode = true;
                record_bias_transition(bias, ch_num, "PULS ON", 1.0);
            } else if (u == "DC") {
                ch.pulse_mode = false;
                record_bias_transition(bias, ch_num, "PULS OFF", 0.0);
            } else {
                push_err(err_q, "-104,\"Data type error\"");
            }
        }
        return std::nullopt;
    }

    if (match_path(p, {"OUTP", "ALL"})) {
        if (p.is_query) {
            return (bias.ch1.enabled || bias.ch2.enabled) ? "1" : "0";
        }
        const auto b = parse_scpi_bool(p.arg);
        if (!b.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        if (!*b) {
            bias.ch2.enabled = false;
            record_bias_transition(bias, 2, "OUTP OFF", 0.0);
            bias.ch1.enabled = false;
            record_bias_transition(bias, 1, "OUTP OFF", 0.0);
        } else {
            bias.ch1.enabled = true;
            record_bias_transition(bias, 1, "OUTP ON", 1.0);
            bias.ch2.enabled = true;
            record_bias_transition(bias, 2, "OUTP ON", 1.0);
        }
        return std::nullopt;
    }

    if (match_path(p, {"OUTP"}) || match_path(p, {"OUTP", "STAT"})) {
        const bool has_explicit_suffix = (p.tokens[0].suffix == 1 || p.tokens[0].suffix == 2);
        if (p.is_query) {
            const int32_t ch_num = resolve_bias_channel(p, bias);
            const auto& ch = (ch_num == 2) ? bias.ch2 : bias.ch1;
            return ch.enabled ? "1" : "0";
        }
        const auto b = parse_scpi_bool(p.arg);
        if (!b.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        if (!has_explicit_suffix && !bias.inst_nsel_used && !*b) {
            // Bare emergency ":OUTP OFF" when channel selection was never used disables both channels safely.
            bias.ch2.enabled = false;
            record_bias_transition(bias, 2, "OUTP OFF", 0.0);
            bias.ch1.enabled = false;
            record_bias_transition(bias, 1, "OUTP OFF", 0.0);
            return std::nullopt;
        }
        const int32_t ch_num = has_explicit_suffix ? p.tokens[0].suffix : resolve_bias_channel(p, bias);
        auto& ch = (ch_num == 2) ? bias.ch2 : bias.ch1;
        ch.enabled = *b;
        record_bias_transition(bias, ch_num, *b ? "OUTP ON" : "OUTP OFF", *b ? 1.0 : 0.0);
        return std::nullopt;
    }

    if (match_path(p, {"MEAS", "VOLT"}) || match_path(p, {"MEAS", "VOLT", "DC"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const int32_t ch_num = resolve_bias_channel(p, bias);
        const BiasReading r = s.compute_bias_reading_locked(ch_num);
        return fmt_fixed(r.voltage_v, 6);
    }

    if (match_path(p, {"MEAS", "CURR"}) || match_path(p, {"MEAS", "CURR", "DC"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const int32_t ch_num = resolve_bias_channel(p, bias);
        const BiasReading r = s.compute_bias_reading_locked(ch_num);
        return fmt_fixed(r.current_a, 6);
    }

    if (match_path(p, {"MEAS", "ALL"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const int32_t ch_num = resolve_bias_channel(p, bias);
        const BiasReading r = s.compute_bias_reading_locked(ch_num);
        return fmt_fixed(r.voltage_v, 6) + "," + fmt_fixed(r.current_a, 6);
    }

    if (match_path(p, {"SOUR", "CURR", "LIM", "TRIP"}) ||
        match_path(p, {"SOUR", "VOLT", "ILIM", "TRIP"})) {
        const int32_t ch_num = resolve_bias_channel(p, bias);
        const BiasReading r = s.compute_bias_reading_locked(ch_num);
        return r.in_compliance ? "1" : "0";
    }

    if (match_path(p, {"STAT", "QUES", "COND"})) {
        const BiasReading r1 = s.compute_bias_reading_locked(1);
        const BiasReading r2 = s.compute_bias_reading_locked(2);
        return (r1.in_compliance || r2.in_compliance) ? "1" : "0";
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

int32_t resolve_pulse_channel(const ParsedScpi& p) noexcept {
    for (const auto& tok : p.tokens) {
        if (tok.suffix >= 1 && tok.suffix <= 3) {
            return tok.suffix;
        }
    }
    return 1;
}

std::optional<std::string> handle_timing(const ParsedScpi& p,
                                         SharedBenchState& s,
                                         std::queue<std::string>& err_q) {
    auto& tm = s.timing;

    if (match_path(p, {"PULS", "PER"}) || match_path(p, {"SOUR", "PULS", "PER"})) {
        if (p.is_query) {
            return fmt_sci(tm.period_s, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            tm.period_s = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"FREQ"})) {
        if (p.is_query) {
            return fmt_sci((tm.period_s > 0.0) ? (1.0 / tm.period_s) : 0.0, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            tm.period_s = 1.0 / *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"PULS", "DEL"}) || match_path(p, {"SOUR", "PULS", "DEL"})) {
        const std::size_t ch = static_cast<std::size_t>(resolve_pulse_channel(p) - 1);
        if (p.is_query) {
            return fmt_sci(tm.delay_s[ch], 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v >= 0.0) {
            tm.delay_s[ch] = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"PULS", "WIDT"}) || match_path(p, {"SOUR", "PULS", "WIDT"})) {
        const std::size_t ch = static_cast<std::size_t>(resolve_pulse_channel(p) - 1);
        if (p.is_query) {
            return fmt_sci(tm.width_s[ch], 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            tm.width_s[ch] = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"OUTP"}) || match_path(p, {"OUTP", "STAT"})) {
        const int32_t sfx = p.tokens[0].suffix;
        if (p.is_query) {
            if (sfx >= 1 && sfx <= 3) {
                return tm.outputs_enabled[static_cast<std::size_t>(sfx - 1)] ? "1" : "0";
            }
            return tm.all_outputs_enabled ? "1" : "0";
        }
        const auto b = parse_scpi_bool(p.arg);
        if (!b.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        if (sfx >= 1 && sfx <= 3) {
            tm.outputs_enabled[static_cast<std::size_t>(sfx - 1)] = *b;
            tm.all_outputs_enabled = tm.outputs_enabled[0] && tm.outputs_enabled[1] && tm.outputs_enabled[2];
        } else {
            tm.outputs_enabled.fill(*b);
            tm.all_outputs_enabled = *b;
        }
        return std::nullopt;
    }

    if (match_path(p, {"TRIG", "SOUR"})) {
        return p.is_query ? std::optional<std::string>{"IMM"} : std::nullopt;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_vna(const ParsedScpi& p,
                                      SharedBenchState& s,
                                      std::queue<std::string>& err_q) {
    auto& vna = s.vna;

    if (match_path(p, {"SENS", "FREQ", "STAR"})) {
        if (p.is_query) {
            return fmt_sci(vna.start_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            vna.start_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "FREQ", "STOP"})) {
        if (p.is_query) {
            return fmt_sci(vna.stop_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            vna.stop_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "SWE", "POIN"})) {
        if (p.is_query) {
            return std::to_string(vna.num_points);
        }
        if (const auto n = parse_scpi_int(p.arg); n.has_value() && *n >= 2) {
            vna.num_points = std::clamp(*n, 2, 10001);
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "BAND"}) || match_path(p, {"SENS", "BAND", "RES"})) {
        if (p.is_query) {
            return fmt_sci(vna.if_bw_hz, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            vna.if_bw_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "POW"}) || match_path(p, {"SOUR", "POW", "LEV"})) {
        if (p.is_query) {
            return fmt_fixed(vna.power_dbm, 4);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value()) {
            vna.power_dbm = *v;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"OUTP"}) || match_path(p, {"OUTP", "STAT"}) ||
        match_path(p, {"SOUR", "PULM", "STAT"})) {
        if (p.is_query) {
            return "0";
        }
        if (!parse_scpi_bool(p.arg).has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"FORM", "DATA"})) {
        if (p.is_query) {
            return vna.data_format;
        }
        vna.data_format = to_upper_copy(p.arg);
        return std::nullopt;
    }

    if (match_path(p, {"FORM", "BORD"})) {
        if (p.is_query) {
            return vna.byte_order;
        }
        vna.byte_order = to_upper_copy(p.arg);
        return std::nullopt;
    }

    if (match_path(p, {"INIT", "CONT"})) {
        if (p.is_query) {
            return vna.init_cont ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            vna.init_cont = *b;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"INIT", "IMM"}) ||
        match_path(p, {"INIT"}) ||
        match_path(p, {"CALC", "PAR", "SEL"}) ||
        match_path(p, {"CALC", "PAR", "DEF"})) {
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "FREQ", "DATA"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const int32_t n = std::clamp(vna.num_points, 2, 10001);
        const double f0 = vna.start_hz;
        const double f1 = std::max(vna.stop_hz, f0);
        std::string out;
        out.reserve(static_cast<std::size_t>(n) * 18);
        for (int32_t i = 0; i < n; ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            const double f = f0 + (f1 - f0) * (static_cast<double>(i) / static_cast<double>(n - 1));
            append_double(out, f, std::chars_format::general, 12);
        }
        return out;
    }

    if (match_path(p, {"CALC", "DATA", "S4P"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const int32_t n = std::clamp(vna.num_points, 2, 10001);
        const double f0 = vna.start_hz;
        const double f1 = std::max(vna.stop_hz, f0);
        std::string out;
        out.reserve(static_cast<std::size_t>(n) * 520U);
        for (int32_t i = 0; i < n; ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            const double f = f0 + (f1 - f0) * (static_cast<double>(i) / static_cast<double>(n - 1));
            const std::array<Complex, 16> s4 = s.compute_vna_4port_s4_locked(f);
            append_double(out, f, std::chars_format::general, 12);
            for (const Complex& c : s4) {
                out.push_back(',');
                append_double(out, c.real(), std::chars_format::general, 12);
                out.push_back(',');
                append_double(out, c.imag(), std::chars_format::general, 12);
            }
        }
        return out;
    }

    if (match_path(p, {"CALC", "DATA", "S2P"}) || match_path(p, {"CALC", "DATA", "SNP"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const int32_t n = std::clamp(vna.num_points, 2, 10001);
        const double f0 = vna.start_hz;
        const double f1 = std::max(vna.stop_hz, f0);
        std::string out;
        out.reserve(static_cast<std::size_t>(n) * 150);
        for (int32_t i = 0; i < n; ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            const double f = f0 + (f1 - f0) * (static_cast<double>(i) / static_cast<double>(n - 1));
            const cal::S2Matrix m = s.compute_vna_raw_s2_locked(f);
            append_double(out, f, std::chars_format::general, 12);
            const std::array<double, 8> vals = {
                m.s11.real(), m.s11.imag(),
                m.s21.real(), m.s21.imag(),
                m.s12.real(), m.s12.imag(),
                m.s22.real(), m.s22.imag()
            };
            for (double v : vals) {
                out.push_back(',');
                append_double(out, v, std::chars_format::general, 12);
            }
        }
        return out;
    }

    if (match_path(p, {"CALC", "DATA"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const std::string param = to_upper_copy(p.arg);
        const int32_t n = std::clamp(vna.num_points, 2, 10001);
        const double f0 = vna.start_hz;
        const double f1 = std::max(vna.stop_hz, f0);
        std::string out;
        out.reserve(static_cast<std::size_t>(n) * 36);
        for (int32_t i = 0; i < n; ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            const double f = f0 + (f1 - f0) * (static_cast<double>(i) / static_cast<double>(n - 1));
            const cal::S2Matrix m = s.compute_vna_raw_s2_locked(f);
            Complex c = m.s11;
            if (param.find("S21") != std::string::npos) {
                c = m.s21;
            } else if (param.find("S12") != std::string::npos) {
                c = m.s12;
            } else if (param.find("S22") != std::string::npos) {
                c = m.s22;
            }
            append_double(out, c.real(), std::chars_format::general, 12);
            out.push_back(',');
            append_double(out, c.imag(), std::chars_format::general, 12);
        }
        return out;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_spectrum(const ParsedScpi& p,
                                           SharedBenchState& s,
                                           std::queue<std::string>& err_q) {
    auto& sa = s.spectrum;

    if (match_path(p, {"SENS", "FREQ", "STAR"})) {
        if (p.is_query) {
            return fmt_sci(sa.start_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v >= 0.0) {
            sa.start_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "FREQ", "STOP"})) {
        if (p.is_query) {
            return fmt_sci(sa.stop_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.stop_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "FREQ", "CENT"})) {
        const double span = std::max(sa.stop_hz - sa.start_hz, 1.0);
        if (p.is_query) {
            return fmt_sci(0.5 * (sa.start_hz + sa.stop_hz), 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v >= 0.0) {
            sa.start_hz = std::max(0.0, *v - 0.5 * span);
            sa.stop_hz = *v + 0.5 * span;
            sa.iq_center_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "FREQ", "SPAN"})) {
        const double center = 0.5 * (sa.start_hz + sa.stop_hz);
        if (p.is_query) {
            return fmt_sci(std::max(sa.stop_hz - sa.start_hz, 0.0), 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.start_hz = std::max(0.0, center - 0.5 * *v);
            sa.stop_hz = center + 0.5 * *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "BAND", "RES"}) || match_path(p, {"SENS", "BAND"})) {
        if (p.is_query) {
            return fmt_sci(sa.rbw_hz, 6);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.rbw_hz = std::clamp(*v, 1.0, 100.0e6);
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "SWE", "POIN"})) {
        if (p.is_query) {
            return std::to_string(sa.num_points);
        }
        if (const auto n = parse_scpi_int(p.arg); n.has_value() && *n >= 2) {
            sa.num_points = std::clamp(*n, 2, 20001);
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"INIT", "CONT"})) {
        if (p.is_query) {
            return sa.init_cont ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            sa.init_cont = *b;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"INIT", "IMM"}) ||
        match_path(p, {"INIT"}) ||
        match_path(p, {"FORM", "DATA"}) ||
        match_path(p, {"FORM", "BORD"})) {
        return p.is_query ? std::optional<std::string>{"ASC"} : std::nullopt;
    }

    if (match_path(p, {"SENS", "LPL", "FREQ", "CARR"})) {
        if (p.is_query) {
            return fmt_sci(sa.pn_carrier_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.pn_carrier_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "LPL", "FREQ", "OFFS", "STAR"})) {
        if (p.is_query) {
            return fmt_sci(sa.pn_start_offset_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.pn_start_offset_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "LPL", "FREQ", "OFFS", "STOP"})) {
        if (p.is_query) {
            return fmt_sci(sa.pn_stop_offset_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.pn_stop_offset_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"TRAC", "LPL", "DATA"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const auto [offsets, dbc] = s.compute_phase_noise_trace_locked(
            sa.pn_carrier_hz, sa.pn_start_offset_hz, sa.pn_stop_offset_hz);
        std::string out;
        out.reserve(offsets.size() * 32U);
        for (std::size_t i = 0U; i < offsets.size(); ++i) {
            if (i > 0U) {
                out.push_back(',');
            }
            append_double(out, offsets[i], std::chars_format::general, 12);
            out.push_back(',');
            append_double(out, dbc[i], std::chars_format::fixed, 4);
        }
        return out;
    }

    if (match_path(p, {"SENS", "IQ", "SRAT"})) {
        if (p.is_query) {
            return fmt_sci(sa.iq_sample_rate_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sa.iq_sample_rate_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SENS", "IQ", "POIN"})) {
        if (p.is_query) {
            return std::to_string(sa.iq_num_samples);
        }
        if (const auto n = parse_scpi_int(p.arg); n.has_value() && *n >= 16) {
            sa.iq_num_samples = std::clamp(*n, 16, 16384);
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"FETC", "IQ", "DATA"}) || match_path(p, {"TRAC", "IQ", "DATA"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const auto iq = s.compute_iq_capture_locked(
            sa.iq_center_hz, sa.iq_sample_rate_hz, sa.iq_num_samples);
        std::string out;
        out.reserve(iq.size() * 32U);
        for (std::size_t i = 0U; i < iq.size(); ++i) {
            if (i > 0U) {
                out.push_back(',');
            }
            append_double(out, iq[i].real(), std::chars_format::general, 10);
            out.push_back(',');
            append_double(out, iq[i].imag(), std::chars_format::general, 10);
        }
        return out;
    }

    if (match_path(p, {"TRAC", "DATA"}) || match_path(p, {"TRAC"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const auto [freqs, powers] = s.compute_spectrum_trace_locked();
        (void)freqs;
        std::string out;
        out.reserve(powers.size() * 14);
        for (std::size_t i = 0; i < powers.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            append_double(out, powers[i], std::chars_format::fixed, 4);
        }
        return out;
    }

    if (match_path(p, {"TRAC", "X"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        const auto [freqs, powers] = s.compute_spectrum_trace_locked();
        (void)powers;
        std::string out;
        out.reserve(freqs.size() * 18);
        for (std::size_t i = 0; i < freqs.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            append_double(out, freqs[i], std::chars_format::general, 12);
        }
        return out;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_switch(const ParsedScpi& p,
                                         SharedBenchState& s,
                                         std::queue<std::string>& err_q) {
    auto& sw = s.switches;

    if (match_path(p, {"ROUT", "OPEN", "ALL"})) {
        sw.bank_routes.clear();
        s.vna.active_cal_standard = "DUT";
        return std::nullopt;
    }

    if (match_path(p, {"ROUT", "OPEN"})) {
        const auto chans = parse_channel_list(p.arg);
        if (chans.empty()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        for (int32_t code : chans) {
            const auto [bank, port] = decode_bank_port(code);
            auto it = sw.bank_routes.find(bank);
            if (it != sw.bank_routes.end() && (port == 0 || it->second == port)) {
                sw.bank_routes.erase(it);
                if (bank == 1) {
                    s.vna.active_cal_standard = "DUT";
                }
            }
        }
        return std::nullopt;
    }

    if (match_path(p, {"ROUT", "CLOS"})) {
        if (p.is_query) {
            const auto chans = parse_channel_list(p.arg);
            if (chans.empty()) {
                if (sw.bank_routes.empty()) {
                    return "0";
                }
                std::string out;
                bool first = true;
                for (const auto& [bank, port] : sw.bank_routes) {
                    if (!first) {
                        out.push_back(',');
                    }
                    first = false;
                    out += std::to_string(bank * 100 + port);
                }
                return out;
            }
            const int32_t code = chans.front();
            const auto [bank, port] = decode_bank_port(code);
            const auto it = sw.bank_routes.find(bank);
            if (port == 0) {
                if (it == sw.bank_routes.end()) {
                    return "0";
                }
                return std::to_string(bank * 100 + it->second);
            }
            return (it != sw.bank_routes.end() && it->second == port) ? "1" : "0";
        }

        const auto chans = parse_channel_list(p.arg);
        if (chans.empty()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        for (int32_t code : chans) {
            const auto [bank, port] = decode_bank_port(code);
            if (bank <= 0 || port <= 0) {
                push_err(err_q, "-222,\"Data out of range\"");
                continue;
            }
            sw.bank_routes[bank] = port;
            if (bank == 1) {
                s.vna.active_cal_standard = standard_name_for_port(port);
            }
        }
        return std::nullopt;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_noise_source(const ParsedScpi& p,
                                               SharedBenchState& s,
                                               std::queue<std::string>& err_q) {
    auto& ns = s.noise_source;

    if (match_path(p, {"SOUR", "NOIS", "STAT"}) ||
        match_path(p, {"NOIS", "STAT"}) ||
        match_path(p, {"OUTP"}) ||
        match_path(p, {"OUTP", "STAT"})) {
        if (p.is_query) {
            return ns.enr_enabled ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            ns.enr_enabled = *b;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SOUR", "NOIS", "ENR"}) || match_path(p, {"NOIS", "ENR"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        double freq_hz = s.params.center_freq_hz;
        if (!p.arg.empty()) {
            if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v >= 0.0) {
                freq_hz = *v;
            }
        }
        return fmt_fixed(s.compute_enr_db_locked(freq_hz), 4);
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_scope(const ParsedScpi& p,
                                        SharedBenchState& s,
                                        std::queue<std::string>& err_q) {
    auto& sc = s.scope;

    if (match_path(p, {"ACQ", "SRAT"})) {
        if (p.is_query) {
            return fmt_sci(sc.sample_rate_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sc.sample_rate_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"ACQ", "POIN"})) {
        if (p.is_query) {
            return std::to_string(sc.num_samples);
        }
        if (const auto n = parse_scpi_int(p.arg); n.has_value() && *n >= 16) {
            sc.num_samples = std::clamp(*n, 16, 16384);
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"CHAN", "RANG"})) {
        if (p.is_query) {
            return fmt_fixed(sc.v_range, 4);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            sc.v_range = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"SING"}) ||
        match_path(p, {"RUN"}) ||
        match_path(p, {"DIG"}) ||
        match_path(p, {"INIT"}) ||
        match_path(p, {"INIT", "IMM"}) ||
        match_path(p, {"FORM", "DATA"}) ||
        match_path(p, {"FORM", "BORD"}) ||
        match_path(p, {"WAV", "FORM"})) {
        return p.is_query ? std::optional<std::string>{"ASC"} : std::nullopt;
    }

    if (match_path(p, {"WAV", "DATA"})) {
        if (!p.is_query) {
            push_err(err_q, "-113,\"Undefined header\"");
            return std::nullopt;
        }
        int32_t ch = 1;
        if (!p.arg.empty()) {
            const std::string upper = to_upper_copy(p.arg);
            std::size_t pos = upper.size();
            while (pos > 0U && upper[pos - 1U] >= '0' && upper[pos - 1U] <= '9') {
                --pos;
            }
            if (pos < upper.size()) {
                if (const auto parsed = parse_scpi_int(std::string_view(upper).substr(pos)); parsed.has_value()) {
                    ch = std::max(1, *parsed);
                }
            }
        }
        const auto [time_s, volts] = s.compute_scope_waveform_locked(ch);
        std::string out;
        out.reserve(volts.size() * 32U);
        for (std::size_t i = 0U; i < volts.size(); ++i) {
            if (i > 0U) {
                out.push_back(',');
            }
            append_double(out, time_s[i], std::chars_format::scientific, 9);
            out.push_back(',');
            append_double(out, volts[i], std::chars_format::fixed, 6);
        }
        return out;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_awg(const ParsedScpi& p,
                                      SharedBenchState& s,
                                      std::queue<std::string>& err_q) {
    auto& awg = s.awg;

    if (match_path(p, {"SOUR", "ROSC", "SRAT"}) ||
        match_path(p, {"SOUR", "FREQ", "RAST"}) ||
        match_path(p, {"FREQ", "RAST"})) {
        if (p.is_query) {
            return fmt_sci(awg.sample_rate_hz, 9);
        }
        if (const auto v = parse_scpi_double(p.arg); v.has_value() && *v > 0.0) {
            awg.sample_rate_hz = *v;
        } else {
            push_err(err_q, "-222,\"Data out of range\"");
        }
        return std::nullopt;
    }

    if (match_path(p, {"TRAC", "IQ", "DATA"}) || match_path(p, {"TRAC", "DATA"})) {
        if (p.is_query) {
            return std::to_string(awg.num_points);
        }
        const auto parts = split_csv_sv(p.arg);
        if (!parts.empty()) {
            if (const auto n = parse_scpi_int(parts.front()); n.has_value() && *n >= 4) {
                awg.num_points = std::clamp(*n, 4, 65536);
            }
        }
        return std::nullopt;
    }

    if (match_path(p, {"OUTP"}) || match_path(p, {"OUTP", "STAT"})) {
        if (p.is_query) {
            return awg.enabled ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            awg.enabled = *b;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_tuner(const ParsedScpi& p,
                                        SharedBenchState& s,
                                        std::queue<std::string>& err_q) {
    auto& tun = s.tuner;

    if (match_path(p, {"TUN", "GAMM"})) {
        if (p.is_query) {
            return fmt_fixed(tun.gamma_load.real(), 6) + "," + fmt_fixed(tun.gamma_load.imag(), 6);
        }
        const auto parts = split_csv_sv(p.arg);
        if (parts.size() < 2U) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        const auto re = parse_scpi_double(parts[0]);
        const auto im = parse_scpi_double(parts[1]);
        if (!re.has_value() || !im.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        Complex g{*re, *im};
        const double mag = std::abs(g);
        if (mag > 0.99) {
            g *= (0.99 / mag);
        }
        tun.gamma_load = g;
        if (parts.size() >= 3U) {
            if (const auto hz = parse_scpi_double(parts[2]); hz.has_value() && *hz > 0.0) {
                tun.freq_hz = *hz;
            }
        }
        return std::nullopt;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> handle_prober(const ParsedScpi& p,
                                         SharedBenchState& s,
                                         std::queue<std::string>& err_q) {
    auto& pr = s.prober;

    if (match_path(p, {"PROB", "DIE"})) {
        if (p.is_query) {
            return std::to_string(pr.col) + "," + std::to_string(pr.row);
        }
        const auto parts = split_csv_sv(p.arg);
        if (parts.size() < 2U) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        const auto c = parse_scpi_int(parts[0]);
        const auto r = parse_scpi_int(parts[1]);
        if (!c.has_value() || !r.has_value()) {
            push_err(err_q, "-104,\"Data type error\"");
            return std::nullopt;
        }
        pr.col = *c;
        pr.row = *r;
        return std::nullopt;
    }

    if (match_path(p, {"PROB", "CHUC"})) {
        if (p.is_query) {
            return pr.chuck_contact ? "1" : "0";
        }
        if (const auto b = parse_scpi_bool(p.arg); b.has_value()) {
            pr.chuck_contact = *b;
        } else {
            push_err(err_q, "-104,\"Data type error\"");
        }
        return std::nullopt;
    }

    push_err(err_q, "-113,\"Undefined header\"");
    return std::nullopt;
}

std::optional<std::string> dispatch_single(std::size_t inst_idx,
                                           std::string_view raw_cmd,
                                           SharedBenchState& s,
                                           std::queue<std::string>& err_q) {
    const ParsedScpi p = parse_scpi_command(raw_cmd);
    if (p.tokens.empty()) {
        return std::nullopt;
    }

    // IEEE 488.2 common commands on all instruments
    if (p.tokens[0].name == "*IDN" && p.is_query) {
        return std::string(kInstrumentIdns[inst_idx]);
    }
    if (p.tokens[0].name == "*OPT" && p.is_query) {
        if (inst_idx == 0) {
            return "506,UNW,1E1";
        }
        if (inst_idx == 13) {
            return "B120";
        }
        return "0";
    }
    if (p.tokens[0].name == "*OPC") {
        return p.is_query ? std::optional<std::string>{"1"} : std::nullopt;
    }
    if (p.tokens[0].name == "*RST") {
        reset_instrument_locked(inst_idx, s, err_q);
        return std::nullopt;
    }
    if (p.tokens[0].name == "*CLS") {
        while (!err_q.empty()) {
            err_q.pop();
        }
        return std::nullopt;
    }
    if (p.tokens[0].name == "*STB" && p.is_query) {
        return "0";
    }
    if (p.tokens[0].name == "*ESR" && p.is_query) {
        return "0";
    }
    if (p.tokens[0].name == "*TRG") {
        if (inst_idx == 1) {
            s.pin_sensor.last_reading_dbm = s.compute_pin_sensor_dbm_locked();
            s.pin_sensor.has_triggered_reading = true;
        } else if (inst_idx == 2) {
            s.pout_sensor.last_reading_dbm = s.compute_pout_sensor_dbm_locked();
            s.pout_sensor.has_triggered_reading = true;
        }
        return std::nullopt;
    }
    if (match_path(p, {"SYST", "ERR"}) && p.is_query) {
        if (err_q.empty()) {
            return std::string(kNoError);
        }
        std::string err = std::move(err_q.front());
        err_q.pop();
        return err;
    }

    switch (inst_idx) {
        case 0:  return handle_source(p, s, err_q);
        case 1:  return handle_power_sensor(p, true, s, err_q);
        case 2:  return handle_power_sensor(p, false, s, err_q);
        case 3:  return handle_bias(p, s, err_q);
        case 4:  return handle_timing(p, s, err_q);
        case 5:  return handle_vna(p, s, err_q);
        case 6:  return handle_spectrum(p, s, err_q);
        case 7:  return handle_switch(p, s, err_q);
        case 8:  return handle_noise_source(p, s, err_q);
        case 9:  return handle_scope(p, s, err_q);
        case 10: return handle_awg(p, s, err_q);
        case 11: return handle_tuner(p, s, err_q);
        case 12: return handle_prober(p, s, err_q);
        case 13: return handle_aux_source(p, s, err_q);
        default: return std::nullopt;
    }
}

bool send_all_nonblocking(NativeSocket sock, std::string_view data, const std::atomic<bool>& stop_flag) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::size_t sent_total = 0;
    while (sent_total < data.size()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        const std::size_t remaining = data.size() - sent_total;
        const int chunk = static_cast<int>(std::min<std::size_t>(remaining, 65536));
        const int n = ::send(sock, data.data() + sent_total, chunk, 0);
        if (n > 0) {
            sent_total += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0) {
            return false;
        }
#ifdef _WIN32
        const int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            return false;
        }
#else
        if (errno != EWOULDBLOCK && errno != EAGAIN) {
            return false;
        }
#endif
        if (stop_flag.load(std::memory_order_acquire) ||
            std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
#ifndef _WIN32
        if (sock >= FD_SETSIZE) {
            return false;
        }
#endif
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 10000;
#ifdef _WIN32
        const int sr = ::select(0, nullptr, &wfds, nullptr, &tv);
#else
        const int sr = ::select(sock + 1, nullptr, &wfds, nullptr, &tv);
#endif
        if (sr < 0) {
            return false;
        }
    }
    return true;
}

std::string make_visa_addr(const std::string& host, uint16_t port) {
    const std::string advertised = (host.empty() || host == "0.0.0.0") ? "127.0.0.1" : host;
    return "TCPIP0::" + advertised + "::" + std::to_string(port) + "::SOCKET";
}

} // namespace

// -----------------------------------------------------------------------------
// VirtualBenchServer::Impl
// -----------------------------------------------------------------------------

struct VirtualBenchServer::Impl {
    struct ClientConn {
        NativeSocket sock{kInvalidSocket};
        std::size_t inst_idx{0};
        std::string rx_buffer;
    };

    VirtualBenchConfig config;
    SharedBenchState state;
    std::array<NativeSocket, kNumInstruments> listeners{};
    std::array<uint16_t, kNumInstruments> ports{};
    std::array<std::queue<std::string>, kNumInstruments> error_queues;
    std::vector<ClientConn> clients;

    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::thread io_thread;
    bool wsa_initialized{false};

    explicit Impl(VirtualBenchConfig cfg) : config(std::move(cfg)) {
        listeners.fill(kInvalidSocket);
        ports.fill(0);
        state.params = config.physics;
    }

    ~Impl() {
        stop();
    }

    bool init_network_stack() {
#ifdef _WIN32
        if (!wsa_initialized) {
            WSADATA wsa{};
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
                return false;
            }
            wsa_initialized = true;
        }
#endif
        return true;
    }

    void cleanup_network_stack() noexcept {
#ifdef _WIN32
        if (wsa_initialized) {
            WSACleanup();
            wsa_initialized = false;
        }
#endif
    }

    void close_all_sockets() noexcept {
        for (auto& c : clients) {
            close_native_socket(c.sock);
            c.sock = kInvalidSocket;
        }
        clients.clear();
        for (auto& l : listeners) {
            close_native_socket(l);
            l = kInvalidSocket;
        }
    }

    Result<VirtualBenchEndpoints> start() {
        if (running.load(std::memory_order_acquire)) {
            return Error::make(ErrorCode::InvalidArgument, "VirtualBenchServer is already running");
        }
        if (!init_network_stack()) {
            return Error::make(ErrorCode::TransportIo, "WSAStartup failed");
        }

        const std::string host = config.bind_host.empty() ? "127.0.0.1" : config.bind_host;
        in_addr resolved_addr{};
        if (::inet_pton(AF_INET, host.c_str(), &resolved_addr) != 1) {
            addrinfo hints{};
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            if (::getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) {
                cleanup_network_stack();
                return Error::make(ErrorCode::InvalidArgument, "Failed to resolve bind host: " + host);
            }
            const auto* sin = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
            resolved_addr = sin->sin_addr;
            ::freeaddrinfo(res);
        }

        for (std::size_t i = 0; i < kNumInstruments; ++i) {
            NativeSocket s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (s == kInvalidSocket) {
                close_all_sockets();
                cleanup_network_stack();
                return Error::make(ErrorCode::TransportIo, "Failed to create TCP listening socket");
            }
#ifndef _WIN32
            if (s >= FD_SETSIZE) {
                close_native_socket(s);
                close_all_sockets();
                cleanup_network_stack();
                return Error::make(ErrorCode::TransportIo,
                                   "Listening socket descriptor exceeds FD_SETSIZE");
            }
#endif

#ifdef _WIN32
            const BOOL exclusive = TRUE;
            ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                         reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
#else
            const int reuse = 1;
            ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
#endif

            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr = resolved_addr;
            const uint16_t desired_port = (config.base_port == 0)
                ? static_cast<uint16_t>(0)
                : static_cast<uint16_t>(config.base_port + static_cast<uint16_t>(i));
            addr.sin_port = htons(desired_port);

            if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), static_cast<int>(sizeof(addr))) != 0) {
                close_native_socket(s);
                close_all_sockets();
                cleanup_network_stack();
                return Error::make(ErrorCode::TransportIo,
                                   "Failed to bind virtual instrument port " + std::to_string(desired_port));
            }

            sockaddr_in bound_addr{};
            socklen_t bound_len = static_cast<socklen_t>(sizeof(bound_addr));
            if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound_addr), &bound_len) != 0) {
                close_native_socket(s);
                close_all_sockets();
                cleanup_network_stack();
                return Error::make(ErrorCode::TransportIo, "getsockname failed on virtual instrument socket");
            }

            if (::listen(s, 8) != 0) {
                close_native_socket(s);
                close_all_sockets();
                cleanup_network_stack();
                return Error::make(ErrorCode::TransportIo, "listen() failed on virtual instrument socket");
            }

            set_nonblocking(s);
            listeners[i] = s;
            ports[i] = ntohs(bound_addr.sin_port);
        }

        stop_requested.store(false, std::memory_order_release);
        running.store(true, std::memory_order_release);
        io_thread = std::thread([this]() { run_loop(); });

        return build_endpoints();
    }

    void stop() noexcept {
        stop_requested.store(true, std::memory_order_release);
        if (io_thread.joinable()) {
            io_thread.join();
        }
        close_all_sockets();
        running.store(false, std::memory_order_release);
        cleanup_network_stack();
    }

    VirtualBenchEndpoints build_endpoints() const {
        return VirtualBenchEndpoints{
            make_visa_addr(config.bind_host, ports[0]),
            make_visa_addr(config.bind_host, ports[1]),
            make_visa_addr(config.bind_host, ports[2]),
            make_visa_addr(config.bind_host, ports[3]),
            make_visa_addr(config.bind_host, ports[4]),
            make_visa_addr(config.bind_host, ports[5]),
            make_visa_addr(config.bind_host, ports[6]),
            make_visa_addr(config.bind_host, ports[7]),
            make_visa_addr(config.bind_host, ports[8]),
            make_visa_addr(config.bind_host, ports[9]),
            make_visa_addr(config.bind_host, ports[10]),
            make_visa_addr(config.bind_host, ports[11]),
            make_visa_addr(config.bind_host, ports[12]),
            make_visa_addr(config.bind_host, ports[13])
        };
    }

    void accept_pending(std::size_t inst_idx) {
        for (;;) {
            sockaddr_in peer{};
            socklen_t peer_len = static_cast<socklen_t>(sizeof(peer));
            NativeSocket client_sock = ::accept(listeners[inst_idx],
                                                reinterpret_cast<sockaddr*>(&peer),
                                                &peer_len);
            if (client_sock == kInvalidSocket) {
                break;
            }
#ifndef _WIN32
            if (client_sock >= FD_SETSIZE) {
                close_native_socket(client_sock);
                continue;
            }
#endif
            std::size_t inst_client_count = 0U;
            for (const auto& existing : clients) {
                if (existing.inst_idx == inst_idx) {
                    ++inst_client_count;
                }
            }
            if (inst_client_count >= kMaxClientsPerInstrument ||
                clients.size() + kNumInstruments >= static_cast<std::size_t>(FD_SETSIZE)) {
                close_native_socket(client_sock);
                continue;
            }
            const int nodelay = 1;
            ::setsockopt(client_sock, IPPROTO_TCP, TCP_NODELAY,
                         reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
            set_nonblocking(client_sock);
            clients.push_back(ClientConn{client_sock, inst_idx, {}});
        }
    }

    /// Returns false if the client connection should be closed and removed.
    bool process_client_read(ClientConn& client) {
        char buf[4096];
        for (;;) {
            const int n = ::recv(client.sock, buf, static_cast<int>(sizeof(buf)), 0);
            if (n > 0) {
                client.rx_buffer.append(buf, static_cast<std::size_t>(n));
                if (client.rx_buffer.size() > 1024 * 1024) {
                    return false;
                }
                continue;
            }
            if (n == 0) {
                return false;
            }
#ifdef _WIN32
            const int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK) {
                break;
            }
#else
            if (errno == EWOULDBLOCK || errno == EAGAIN) {
                break;
            }
#endif
            return false;
        }

        for (;;) {
            const std::size_t nl = client.rx_buffer.find('\n');
            if (nl == std::string::npos) {
                break;
            }
            std::string line = client.rx_buffer.substr(0, nl);
            client.rx_buffer.erase(0, nl + 1);
            const std::string_view trimmed = trim_sv(line);
            if (trimmed.empty()) {
                continue;
            }

            std::string response;
            bool force_close = false;
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                if (client.inst_idx == 1 &&
                    state.faults.inject_pin_disconnect.exchange(false, std::memory_order_acq_rel)) {
                    force_close = true;
                } else {
                    const auto cmds = split_semicolon_commands(trimmed);
                    bool first_resp = true;
                    for (std::string_view cmd : cmds) {
                        auto r = dispatch_single(client.inst_idx, cmd, state, error_queues[client.inst_idx]);
                        if (r.has_value()) {
                            if (!first_resp) {
                                response.push_back(';');
                            }
                            first_resp = false;
                            response.append(*r);
                        }
                    }
                }
            }

            if (force_close) {
                return false;
            }
            if (!response.empty()) {
                response.push_back('\n');
                if (!send_all_nonblocking(client.sock, response, stop_requested)) {
                    return false;
                }
            }
        }
        return true;
    }

    void run_loop() {
        while (!stop_requested.load(std::memory_order_acquire)) {
            fd_set rfds;
            FD_ZERO(&rfds);
            int max_fd = 0;

            for (std::size_t i = 0; i < kNumInstruments; ++i) {
                if (listeners[i] != kInvalidSocket) {
#ifndef _WIN32
                    if (listeners[i] >= FD_SETSIZE) {
                        continue;
                    }
                    max_fd = std::max(max_fd, listeners[i]);
#endif
                    FD_SET(listeners[i], &rfds);
                }
            }
            for (const auto& c : clients) {
                if (c.sock != kInvalidSocket) {
#ifndef _WIN32
                    if (c.sock >= FD_SETSIZE) {
                        continue;
                    }
                    max_fd = std::max(max_fd, c.sock);
#endif
                    FD_SET(c.sock, &rfds);
                }
            }

            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 10000; // 10 ms responsive shutdown cadence
            const int ready = ::select(max_fd + 1, &rfds, nullptr, nullptr, &tv);
            if (ready <= 0) {
                continue;
            }

            for (std::size_t i = 0; i < kNumInstruments; ++i) {
                if (listeners[i] != kInvalidSocket && FD_ISSET(listeners[i], &rfds)) {
                    accept_pending(i);
                }
            }

            std::size_t idx = 0;
            while (idx < clients.size()) {
                if (FD_ISSET(clients[idx].sock, &rfds)) {
                    if (!process_client_read(clients[idx])) {
                        close_native_socket(clients[idx].sock);
                        clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(idx));
                        continue;
                    }
                }
                ++idx;
            }
        }
    }
};

// -----------------------------------------------------------------------------
// VirtualBenchServer forwarding API
// -----------------------------------------------------------------------------

VirtualBenchServer::VirtualBenchServer(VirtualBenchConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

VirtualBenchServer::~VirtualBenchServer() = default;

Result<VirtualBenchEndpoints> VirtualBenchServer::start() {
    return impl_->start();
}

void VirtualBenchServer::stop() noexcept {
    impl_->stop();
}

bool VirtualBenchServer::is_running() const noexcept {
    return impl_->running.load(std::memory_order_acquire);
}

VirtualBenchEndpoints VirtualBenchServer::endpoints() const {
    return impl_->build_endpoints();
}

uint16_t VirtualBenchServer::port_for(Role role) const noexcept {
    const int32_t idx = static_cast<int32_t>(role);
    if (idx < 0 || idx >= static_cast<int32_t>(kNumInstruments)) {
        return 0;
    }
    return impl_->ports[static_cast<std::size_t>(idx)];
}

SharedBenchState& VirtualBenchServer::state() noexcept {
    return impl_->state;
}

const SharedBenchState& VirtualBenchServer::state() const noexcept {
    return impl_->state;
}

FaultInjectionState& VirtualBenchServer::faults() noexcept {
    return impl_->state.faults;
}

const FaultInjectionState& VirtualBenchServer::faults() const noexcept {
    return impl_->state.faults;
}

} // namespace rflab::sim
