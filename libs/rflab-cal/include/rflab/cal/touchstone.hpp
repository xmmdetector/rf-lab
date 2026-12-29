#pragma once

#include "rflab/core/result.hpp"
#include "rflab/core/types.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace rflab::cal {

/// 2-port complex scattering parameter matrix.
/// Field order matches Touchstone v1.1 .s2p column order: S11, S21, S12, S22.
struct S2Matrix {
    Complex s11{0.0, 0.0};
    Complex s21{0.0, 0.0};
    Complex s12{0.0, 0.0};
    Complex s22{0.0, 0.0};
};

/// Complex data representation used in Touchstone v1.1 files.
enum class TouchstoneFormat {
    RI, ///< Real, Imaginary
    MA, ///< Linear Magnitude, Angle (degrees)
    DB  ///< 20*log10(Magnitude) in dB, Angle (degrees)
};

/// Parsed 1-port (.s1p) or 2-port (.s2p) Touchstone S-parameter dataset.
/// Frequencies are always normalized to Hz and sorted in ascending order by parsers.
struct TouchstoneData {
    int num_ports{2};
    double z0_ohms{50.0};
    std::string comment;
    std::vector<double> freqs_hz;
    std::vector<Complex> s11;
    std::vector<S2Matrix> s2;
};

/// Load a Touchstone v1.1 .s1p or .s2p file from disk.
/// Infers default_ports = 1 for ".s1p" extension and 2 for ".s2p" (case-insensitive).
[[nodiscard]] Result<TouchstoneData> load_touchstone_file(const std::string& path);

/// Parse Touchstone v1.1 S-parameter text content.
/// Supports case-insensitive `# <freq_unit> S <fmt> R <z0>` option lines,
/// `!` comments (full-line and inline), arbitrary whitespace, and multi-line records.
[[nodiscard]] Result<TouchstoneData> parse_touchstone_string(std::string_view content,
                                                             int default_ports = 2);

/// Serialize and save a Touchstone v1.1 .s1p or .s2p file to disk.
[[nodiscard]] Result<void> save_touchstone_file(const std::string& path,
                                                const TouchstoneData& data,
                                                TouchstoneFormat fmt = TouchstoneFormat::RI);

/// Serialize a TouchstoneData struct into Touchstone v1.1 format (Hz frequency unit).
[[nodiscard]] std::string serialize_touchstone(const TouchstoneData& data,
                                               TouchstoneFormat fmt = TouchstoneFormat::RI);

/// Linearly interpolate complex S11 at freq_hz.
/// Works on both 1-port (data.s11) and 2-port (data.s2[].s11 fallback) datasets.
/// When clamp == true, out-of-range frequencies return the nearest boundary point;
/// when clamp == false, out-of-range frequencies return ErrorCode::InvalidArgument.
[[nodiscard]] Result<Complex> interpolate_s1(const TouchstoneData& data,
                                             double freq_hz,
                                             bool clamp = true);

/// Linearly interpolate complex 2-port S2Matrix at freq_hz.
/// When clamp == true, out-of-range frequencies return the nearest boundary point;
/// when clamp == false, out-of-range frequencies return ErrorCode::InvalidArgument.
[[nodiscard]] Result<S2Matrix> interpolate_s2(const TouchstoneData& data,
                                              double freq_hz,
                                              bool clamp = true);

} // namespace rflab::cal
