#pragma once

#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>

#include <string>
#include <string_view>

namespace rflab {

[[nodiscard]] std::string format_freq_hz(double hz, int precision = 3);
[[nodiscard]] Result<double> parse_freq_hz(std::string_view text);

[[nodiscard]] std::string format_power_dbm(double dbm, int precision = 2);

[[nodiscard]] std::string format_time_s(double seconds, int precision = 3);
[[nodiscard]] Result<double> parse_time_s(std::string_view text);

[[nodiscard]] std::string format_voltage_v(double volts, int precision = 3);
[[nodiscard]] std::string format_current_a(double amps, int precision = 3);

[[nodiscard]] Result<double> parse_double_strict(std::string_view text);

} // namespace rflab
