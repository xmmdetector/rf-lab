#include "rflab/cal/scalar_cal.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <exception>
#include <fstream>
#include <utility>

namespace rflab::cal {

namespace {

constexpr double kFreqEpsHz = 1e-9;

Result<double> interpolate_sorted_loss(const std::vector<LossPoint>& pts,
                                       double freq_hz,
                                       bool clamp) {
    if (pts.empty()) {
        return Error::make(ErrorCode::CalibrationRequired,
                           "Scalar loss table is empty",
                           "ScalarLossTable::loss_at_hz");
    }
    if (pts.size() == 1U) {
        if (clamp || std::abs(freq_hz - pts[0].freq_hz) <= kFreqEpsHz) {
            return pts[0].loss_db;
        }
        return Error::make(ErrorCode::CalibrationError,
                           "Frequency outside single-point scalar loss table",
                           "ScalarLossTable::loss_at_hz");
    }

    if (freq_hz < pts.front().freq_hz) {
        if (clamp) {
            return pts.front().loss_db;
        }
        return Error::make(ErrorCode::CalibrationError,
                           "Frequency below calibrated scalar loss table minimum",
                           "ScalarLossTable::loss_at_hz");
    }
    if (freq_hz > pts.back().freq_hz) {
        if (clamp) {
            return pts.back().loss_db;
        }
        return Error::make(ErrorCode::CalibrationError,
                           "Frequency above calibrated scalar loss table maximum",
                           "ScalarLossTable::loss_at_hz");
    }

    const auto it = std::lower_bound(
        pts.begin(), pts.end(), freq_hz,
        [](const LossPoint& pt, double f) { return pt.freq_hz < f; });

    if (it == pts.begin()) {
        return pts.front().loss_db;
    }
    if (it == pts.end()) {
        return pts.back().loss_db;
    }
    if (it->freq_hz == freq_hz) {
        return it->loss_db;
    }

    const auto prev = it - 1;
    const double df = it->freq_hz - prev->freq_hz;
    if (df <= 0.0) {
        return it->loss_db;
    }
    const double t = (freq_hz - prev->freq_hz) / df;
    return prev->loss_db + t * (it->loss_db - prev->loss_db);
}

nlohmann::json table_to_json(const ScalarLossTable& table) {
    nlohmann::json pts = nlohmann::json::array();
    for (const auto& p : table.points()) {
        pts.push_back({{"freq_hz", p.freq_hz}, {"loss_db", p.loss_db}});
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"unit_freq", "Hz"},
        {"unit_loss", "dB"},
        {"points", std::move(pts)}
    };
}

Result<ScalarLossTable> table_from_json(const nlohmann::json& j, const char* ctx) {
    if (!j.is_object() || !j.contains("points") || !j["points"].is_array()) {
        return Error::make(ErrorCode::ParseError,
                           "ScalarLossTable JSON missing 'points' array", ctx);
    }
    ScalarLossTable table;
    for (const auto& item : j["points"]) {
        if (!item.is_object() || !item.contains("freq_hz") || !item.contains("loss_db")) {
            return Error::make(ErrorCode::ParseError,
                               "ScalarLossTable point missing 'freq_hz' or 'loss_db'", ctx);
        }
        const double f = item["freq_hz"].get<double>();
        const double l = item["loss_db"].get<double>();
        if (!std::isfinite(f) || !std::isfinite(l) || f < 0.0) {
            return Error::make(ErrorCode::ParseError,
                               "ScalarLossTable point has invalid non-finite or negative frequency",
                               ctx);
        }
        table.add_point(f, l);
    }
    table.sort_and_dedup();
    return table;
}

} // namespace

void ScalarLossTable::add_point(double freq_hz, double loss_db) {
    if (!std::isfinite(freq_hz) || !std::isfinite(loss_db) || freq_hz < 0.0) {
        return;
    }
    points_.push_back(LossPoint{freq_hz, loss_db});
}

void ScalarLossTable::sort_and_dedup() {
    if (points_.size() <= 1U) {
        return;
    }
    std::stable_sort(points_.begin(), points_.end(),
                     [](const LossPoint& a, const LossPoint& b) {
                         return a.freq_hz < b.freq_hz;
                     });

    std::vector<LossPoint> deduped;
    deduped.reserve(points_.size());
    for (const auto& pt : points_) {
        if (!deduped.empty() && std::abs(pt.freq_hz - deduped.back().freq_hz) <= kFreqEpsHz) {
            // Keep the most recently added point for duplicate frequencies
            deduped.back() = pt;
        } else {
            deduped.push_back(pt);
        }
    }
    points_ = std::move(deduped);
}

void ScalarLossTable::clear() noexcept {
    points_.clear();
}

double ScalarLossTable::min_freq_hz() const noexcept {
    if (points_.empty()) {
        return 0.0;
    }
    const auto it = std::min_element(
        points_.begin(), points_.end(),
        [](const LossPoint& a, const LossPoint& b) { return a.freq_hz < b.freq_hz; });
    return it->freq_hz;
}

double ScalarLossTable::max_freq_hz() const noexcept {
    if (points_.empty()) {
        return 0.0;
    }
    const auto it = std::max_element(
        points_.begin(), points_.end(),
        [](const LossPoint& a, const LossPoint& b) { return a.freq_hz < b.freq_hz; });
    return it->freq_hz;
}

Result<double> ScalarLossTable::loss_at_hz(double freq_hz, bool clamp) const {
    if (!std::isfinite(freq_hz)) {
        return Error::make(ErrorCode::InvalidArgument, "Frequency must be finite",
                           "ScalarLossTable::loss_at_hz");
    }
    if (points_.empty()) {
        return Error::make(ErrorCode::CalibrationRequired, "Scalar loss table is empty",
                           "ScalarLossTable::loss_at_hz");
    }

    bool strictly_ascending = true;
    for (std::size_t i = 1U; i < points_.size(); ++i) {
        if (points_[i - 1U].freq_hz >= points_[i].freq_hz ||
            (points_[i].freq_hz - points_[i - 1U].freq_hz) <= kFreqEpsHz) {
            strictly_ascending = false;
            break;
        }
    }

    if (strictly_ascending) {
        return interpolate_sorted_loss(points_, freq_hz, clamp);
    }

    ScalarLossTable copy = *this;
    copy.sort_and_dedup();
    return interpolate_sorted_loss(copy.points_, freq_hz, clamp);
}

Result<ScalarLossTable> ScalarLossTable::from_touchstone_s21(const TouchstoneData& s2p) {
    if (s2p.num_ports != 2) {
        return Error::make(ErrorCode::InvalidArgument,
                           "from_touchstone_s21 requires 2-port TouchstoneData",
                           "ScalarLossTable::from_touchstone_s21");
    }
    if (s2p.freqs_hz.empty() || s2p.s2.size() != s2p.freqs_hz.size()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "TouchstoneData.s2 is empty or size mismatches freqs_hz",
                           "ScalarLossTable::from_touchstone_s21");
    }

    ScalarLossTable table;
    for (std::size_t i = 0; i < s2p.freqs_hz.size(); ++i) {
        const double mag = std::abs(s2p.s2[i].s21);
        double loss_db = -lin_mag_to_db(mag);
        if (loss_db == 0.0) {
            loss_db = 0.0; // avoid -0.0
        }
        table.add_point(s2p.freqs_hz[i], loss_db);
    }
    table.sort_and_dedup();
    return table;
}

Result<void> ScalarLossTable::save_json(const std::string& path) const {
    try {
        std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Error::make(ErrorCode::TransportIo,
                               "Failed to open scalar loss JSON for writing: " + path,
                               "ScalarLossTable::save_json");
        }
        const std::string dumped = table_to_json(*this).dump(2);
        ofs.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
        if (!ofs.good()) {
            return Error::make(ErrorCode::TransportIo,
                               "I/O error writing scalar loss JSON: " + path,
                               "ScalarLossTable::save_json");
        }
        return Result<void>::success();
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::InternalError, ex.what(), "ScalarLossTable::save_json");
    }
}

Result<ScalarLossTable> ScalarLossTable::load_json(const std::string& path) {
    try {
        std::ifstream ifs(path, std::ios::in | std::ios::binary);
        if (!ifs.is_open()) {
            return Error::make(ErrorCode::NotFound,
                               "Failed to open scalar loss JSON file: " + path,
                               "ScalarLossTable::load_json");
        }
        nlohmann::json j;
        ifs >> j;
        return table_from_json(j, "ScalarLossTable::load_json");
    } catch (const nlohmann::json::exception& ex) {
        return Error::make(ErrorCode::ParseError, ex.what(), "ScalarLossTable::load_json");
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::TransportIo, ex.what(), "ScalarLossTable::load_json");
    }
}

Result<double> ScalarBenchCalibration::pin_offset_db(double freq_hz, bool clamp) const {
    return pin_path_loss.loss_at_hz(freq_hz, clamp);
}

Result<double> ScalarBenchCalibration::pout_offset_db(double freq_hz, bool clamp) const {
    return pout_path_loss.loss_at_hz(freq_hz, clamp);
}

Result<double> ScalarBenchCalibration::deembed_pin_dbm(double freq_hz,
                                                       double meas_pin_dbm,
                                                       bool clamp) const {
    if (!std::isfinite(meas_pin_dbm)) {
        return Error::make(ErrorCode::InvalidArgument, "Measured Pin power must be finite",
                           "ScalarBenchCalibration::deembed_pin_dbm");
    }
    auto off = pin_offset_db(freq_hz, clamp);
    if (!off) {
        return off.error();
    }
    return meas_pin_dbm + off.value();
}

Result<double> ScalarBenchCalibration::deembed_pout_dbm(double freq_hz,
                                                        double meas_pout_dbm,
                                                        bool clamp) const {
    if (!std::isfinite(meas_pout_dbm)) {
        return Error::make(ErrorCode::InvalidArgument, "Measured Pout power must be finite",
                           "ScalarBenchCalibration::deembed_pout_dbm");
    }
    auto off = pout_offset_db(freq_hz, clamp);
    if (!off) {
        return off.error();
    }
    return meas_pout_dbm + off.value();
}

void ScalarBenchCalibration::set_input_coupler_loss(
    double coupling_db,
    const ScalarLossTable& coupler_to_dut_cable_loss) {
    if (!std::isfinite(coupling_db)) {
        return;
    }
    pin_path_loss.clear();
    for (const auto& pt : coupler_to_dut_cable_loss.points()) {
        pin_path_loss.add_point(pt.freq_hz, coupling_db - pt.loss_db);
    }
    pin_path_loss.sort_and_dedup();
}

void ScalarBenchCalibration::set_input_inline_cable_loss(
    const ScalarLossTable& cable_after_pin_sensor) {
    pin_path_loss.clear();
    for (const auto& pt : cable_after_pin_sensor.points()) {
        const double off = -pt.loss_db;
        pin_path_loss.add_point(pt.freq_hz, (off == 0.0) ? 0.0 : off);
    }
    pin_path_loss.sort_and_dedup();
}

bool ScalarBenchCalibration::is_valid_for(double f_min_hz,
                                          double f_max_hz,
                                          int64_t now_ms) const {
    if (!std::isfinite(f_min_hz) || !std::isfinite(f_max_hz) || f_min_hz > f_max_hz) {
        return false;
    }
    if (!std::isfinite(max_age_hours) || max_age_hours < 0.0) {
        return false;
    }
    if (pin_path_loss.empty() || pout_path_loss.empty()) {
        return false;
    }
    if (pin_path_loss.min_freq_hz() > f_min_hz || pin_path_loss.max_freq_hz() < f_max_hz) {
        return false;
    }
    if (pout_path_loss.min_freq_hz() > f_min_hz || pout_path_loss.max_freq_hz() < f_max_hz) {
        return false;
    }

    if (now_ms > 0 && max_age_hours > 0.0) {
        if (calibrated_timestamp_ms <= 0) {
            return false;
        }
        const double age_ms = static_cast<double>(now_ms - calibrated_timestamp_ms);
        const double max_age_ms = max_age_hours * 3'600'000.0;
        if (age_ms < 0.0 || age_ms > max_age_ms) {
            return false;
        }
    }
    return true;
}

Result<void> ScalarBenchCalibration::save_json(const std::string& path) const {
    try {
        nlohmann::json j{
            {"schema_version", 1},
            {"calibrated_timestamp_ms", calibrated_timestamp_ms},
            {"max_age_hours", max_age_hours},
            {"pin_path_loss", table_to_json(pin_path_loss)},
            {"pout_path_loss", table_to_json(pout_path_loss)}
        };
        std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Error::make(ErrorCode::TransportIo,
                               "Failed to open bench calibration JSON for writing: " + path,
                               "ScalarBenchCalibration::save_json");
        }
        const std::string dumped = j.dump(2);
        ofs.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));
        if (!ofs.good()) {
            return Error::make(ErrorCode::TransportIo,
                               "I/O error writing bench calibration JSON: " + path,
                               "ScalarBenchCalibration::save_json");
        }
        return Result<void>::success();
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::InternalError, ex.what(), "ScalarBenchCalibration::save_json");
    }
}

Result<ScalarBenchCalibration> ScalarBenchCalibration::load_json(const std::string& path) {
    try {
        std::ifstream ifs(path, std::ios::in | std::ios::binary);
        if (!ifs.is_open()) {
            return Error::make(ErrorCode::NotFound,
                               "Failed to open bench calibration JSON: " + path,
                               "ScalarBenchCalibration::load_json");
        }
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object() || !j.contains("pin_path_loss") || !j.contains("pout_path_loss")) {
            return Error::make(ErrorCode::ParseError,
                               "Bench calibration JSON missing pin_path_loss or pout_path_loss",
                               "ScalarBenchCalibration::load_json");
        }

        auto pin_res = table_from_json(j["pin_path_loss"], "ScalarBenchCalibration::load_json");
        if (!pin_res) {
            return pin_res.error();
        }
        auto pout_res = table_from_json(j["pout_path_loss"], "ScalarBenchCalibration::load_json");
        if (!pout_res) {
            return pout_res.error();
        }

        ScalarBenchCalibration cal;
        cal.pin_path_loss = std::move(pin_res.value());
        cal.pout_path_loss = std::move(pout_res.value());
        if (j.contains("calibrated_timestamp_ms")) {
            cal.calibrated_timestamp_ms = j["calibrated_timestamp_ms"].get<int64_t>();
        }
        if (j.contains("max_age_hours")) {
            const double age_h = j["max_age_hours"].get<double>();
            if (!std::isfinite(age_h) || age_h < 0.0) {
                return Error::make(ErrorCode::ParseError,
                                   "Bench calibration JSON has invalid max_age_hours",
                                   "ScalarBenchCalibration::load_json");
            }
            cal.max_age_hours = age_h;
        }
        return cal;
    } catch (const nlohmann::json::exception& ex) {
        return Error::make(ErrorCode::ParseError, ex.what(), "ScalarBenchCalibration::load_json");
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::TransportIo, ex.what(), "ScalarBenchCalibration::load_json");
    }
}

Result<LevelingOutcome> run_power_leveling(
    double target_pin_dut_dbm,
    double initial_source_dbm,
    const PowerLevelerConfig& cfg,
    const std::function<Result<void>(double)>& set_source_dbm,
    const std::function<Result<double>()>& measure_pin_dut_dbm,
    AbortToken* abort) {
    if (!set_source_dbm || !measure_pin_dut_dbm) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Power leveler callbacks must not be null",
                           "run_power_leveling");
    }
    if (!std::isfinite(target_pin_dut_dbm) || !std::isfinite(initial_source_dbm)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Target and initial source power must be finite",
                           "run_power_leveling");
    }
    if (!std::isfinite(cfg.tolerance_db) || cfg.tolerance_db <= 0.0 ||
        cfg.max_iterations <= 0 ||
        !std::isfinite(cfg.min_source_dbm) || !std::isfinite(cfg.max_source_dbm) ||
        cfg.min_source_dbm > cfg.max_source_dbm ||
        !std::isfinite(cfg.damping) || cfg.damping <= 0.0 || cfg.damping > 1.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid PowerLevelerConfig parameters",
                           "run_power_leveling");
    }

    double current_src = std::clamp(initial_source_dbm, cfg.min_source_dbm, cfg.max_source_dbm);
    double effective_damping = cfg.damping;
    bool has_prev = false;
    double prev_src = 0.0;
    double prev_pin = 0.0;
    double prev_residual_db = 0.0;
    int flat_step_count = 0;

    LevelingOutcome outcome{};

    for (int iter = 1; iter <= cfg.max_iterations; ++iter) {
        if (abort != nullptr && abort->is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort->reason(), "run_power_leveling");
        }

        auto set_res = set_source_dbm(current_src);
        if (!set_res) {
            return set_res.error();
        }

        if (abort != nullptr && abort->is_aborted()) {
            return Error::make(ErrorCode::Aborted, abort->reason(), "run_power_leveling");
        }

        auto meas_res = measure_pin_dut_dbm();
        if (!meas_res) {
            return meas_res.error();
        }
        const double meas_pin = meas_res.value();
        if (!std::isfinite(meas_pin)) {
            return Error::make(ErrorCode::InstrumentError,
                               "Measured Pin power is non-finite",
                               "run_power_leveling");
        }

        const double residual_db = meas_pin - target_pin_dut_dbm;
        if (!std::isfinite(residual_db)) {
            return Error::make(ErrorCode::CalibrationError,
                               "Power leveling residual is non-finite",
                               "run_power_leveling");
        }
        const double error_to_target = -residual_db;

        outcome.iterations = iter;
        outcome.final_source_dbm = current_src;
        outcome.final_pin_dut_dbm = meas_pin;
        outcome.residual_db = residual_db;

        if (std::abs(residual_db) <= cfg.tolerance_db) {
            outcome.converged = true;
            return outcome;
        }

        // Estimate local incremental slope dPin/dSrc when a valid prior step exists,
        // clamped to [0.25, 2.0] for noise immunity while accelerating convergence
        // through compressing pre-drivers.
        double slope = 1.0;
        if (has_prev) {
            const double d_src = current_src - prev_src;
            const double d_pin = meas_pin - prev_pin;

            if (std::abs(d_src) >= 0.5) {
                const double est_slope = d_pin / d_src;
                if (!std::isfinite(est_slope) || est_slope < -0.1) {
                    return Error::make(ErrorCode::CalibrationError,
                                       "Power leveling aborted: negative Pin/Source slope detected",
                                       "run_power_leveling");
                }
                if (std::abs(d_pin) < 0.02) {
                    ++flat_step_count;
                    if (flat_step_count >= 2) {
                        return Error::make(ErrorCode::CalibrationError,
                                           "Power leveling aborted: flat saturation / unresponsive Pin sensor",
                                           "run_power_leveling");
                    }
                } else {
                    flat_step_count = 0;
                }
            } else {
                flat_step_count = 0;
            }

            if (std::abs(d_src) >= 0.1 && std::abs(d_pin) >= 0.02) {
                const double est_slope = d_pin / d_src;
                if (std::isfinite(est_slope) && est_slope > 0.0) {
                    slope = std::clamp(est_slope, 0.25, 2.0);
                }
            }

            const bool sign_reversed =
                (residual_db > 0.0 && prev_residual_db < 0.0) ||
                (residual_db < 0.0 && prev_residual_db > 0.0);
            if (sign_reversed && std::abs(residual_db) > std::abs(prev_residual_db)) {
                if (effective_damping > 1e-9) {
                    effective_damping *= 0.5;
                }
            }
        }

        const double step_db = effective_damping * (error_to_target / slope);
        if (!std::isfinite(step_db)) {
            return Error::make(ErrorCode::CalibrationError,
                               "Power leveling computed non-finite step size",
                               "run_power_leveling");
        }
        const double next_src = std::clamp(current_src + step_db,
                                           cfg.min_source_dbm,
                                           cfg.max_source_dbm);

        // Stop early if hard-clamped against min or max source safety rail
        if (next_src == current_src) {
            if (flat_step_count >= 1) {
                return Error::make(ErrorCode::CalibrationError,
                                   "Power leveling aborted: flat saturation / unresponsive Pin sensor at source rail",
                                   "run_power_leveling");
            }
            outcome.converged = false;
            return outcome;
        }

        prev_src = current_src;
        prev_pin = meas_pin;
        prev_residual_db = residual_db;
        has_prev = true;
        current_src = next_src;
    }

    outcome.converged = false;
    return outcome;
}

} // namespace rflab::cal
