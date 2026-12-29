#pragma once

#include "rflab/cal/touchstone.hpp"
#include "rflab/core/result.hpp"
#include "rflab/core/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rflab::cal {

/// Single frequency-loss calibration point.
/// Sign convention: positive loss_db represents passive attenuation (e.g., +2.5 dB cable loss).
struct LossPoint {
    double freq_hz{0.0};
    double loss_db{0.0};
};

/// Frequency-indexed scalar loss/offset table with linear dB-vs-Hz interpolation and JSON persistence.
class ScalarLossTable {
public:
    void add_point(double freq_hz, double loss_db);
    void sort_and_dedup();
    void clear() noexcept;

    [[nodiscard]] bool empty() const noexcept { return points_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return points_.size(); }
    [[nodiscard]] double min_freq_hz() const noexcept;
    [[nodiscard]] double max_freq_hz() const noexcept;
    [[nodiscard]] const std::vector<LossPoint>& points() const noexcept { return points_; }

    /// Linearly interpolate loss (dB) at freq_hz.
    /// When clamp == false (default), frequencies outside [min_freq_hz, max_freq_hz] return CalibrationError.
    [[nodiscard]] Result<double> loss_at_hz(double freq_hz, bool clamp = false) const;

    /// Convert a 2-port Touchstone dataset's forward transmission into positive path loss:
    ///   loss_db(f) = -20 * log10(|S21(f)|)
    [[nodiscard]] static Result<ScalarLossTable> from_touchstone_s21(const TouchstoneData& s2p);

    [[nodiscard]] Result<void> save_json(const std::string& path) const;
    [[nodiscard]] static Result<ScalarLossTable> load_json(const std::string& path);

private:
    std::vector<LossPoint> points_;
};

/// Full scalar RF bench calibration referring both Pin and Pout sensors to the DUT reference planes.
///
/// EXPLICIT SIGN CONVENTION (100% symmetric for input and output reference planes):
///   Positive dB in `pin_path_loss` and `pout_path_loss` represents effective attenuation
///   from the DUT reference plane to the corresponding power sensor, so:
///
///     Pin_dut_dBm  = Pin_sensor_dBm  + pin_path_loss(f)
///     Pout_dut_dBm = Pout_sensor_dBm + pout_path_loss(f)
///
/// Physical examples:
///   - Output path: 30 dB attenuator + 1.5 dB cable between DUT output and Pout sensor
///       => pout_path_loss = +31.5 dB  => Pout_dut = Pout_sensor + 31.5 dB.
///   - Input coupler path: 20 dB directional coupler + 0.5 dB sensor cable on coupled arm,
///     and 1.5 dB inline cable between coupler main-line and DUT input
///       => pin_path_loss = (20.0 + 0.5) - 1.5 = +19.0 dB
///       => Pin_dut = Pin_sensor + 19.0 dB.
///   - Simple inline cable after Pin sensor reference plane (no coupler): 2.0 dB cable to DUT
///       => pin_path_loss = -2.0 dB (or use set_input_inline_cable_loss)
///       => Pin_dut = Pin_sensor - 2.0 dB.
struct ScalarBenchCalibration {
    ScalarLossTable pin_path_loss;
    ScalarLossTable pout_path_loss;
    int64_t calibrated_timestamp_ms{0};
    double max_age_hours{24.0};

    /// Effective dB offset added to Pin sensor reading to obtain Pin at the DUT input plane.
    [[nodiscard]] Result<double> pin_offset_db(double freq_hz, bool clamp = false) const;

    /// Effective dB offset added to Pout sensor reading to obtain Pout at the DUT output plane.
    [[nodiscard]] Result<double> pout_offset_db(double freq_hz, bool clamp = false) const;

    /// Compute Pin at DUT input plane: Pin_dut = meas_pin_dbm + pin_offset_db(freq_hz).
    [[nodiscard]] Result<double> deembed_pin_dbm(double freq_hz,
                                                 double meas_pin_dbm,
                                                 bool clamp = false) const;

    /// Compute Pout at DUT output plane: Pout_dut = meas_pout_dbm + pout_offset_db(freq_hz).
    [[nodiscard]] Result<double> deembed_pout_dbm(double freq_hz,
                                                  double meas_pout_dbm,
                                                  bool clamp = false) const;

    /// Populate pin_path_loss from a known input coupler coupling factor (dB, positive)
    /// and a positive loss table for the cable between coupler thru port and DUT input plane:
    ///   pin_path_loss(f) = coupling_db - coupler_to_dut_cable_loss(f)
    void set_input_coupler_loss(double coupling_db,
                                const ScalarLossTable& coupler_to_dut_cable_loss);

    /// Populate pin_path_loss from a simple passive inline cable between the Pin reference plane
    /// and the DUT input plane (positive cable loss => negative pin_path_loss offset so
    /// Pin_dut = Pin_meas - cable_loss).
    void set_input_inline_cable_loss(const ScalarLossTable& cable_after_pin_sensor);

    /// Verify both Pin and Pout tables are non-empty, cover [f_min_hz, f_max_hz],
    /// and (when now_ms > 0 and max_age_hours > 0) have not expired past max_age_hours.
    [[nodiscard]] bool is_valid_for(double f_min_hz,
                                    double f_max_hz,
                                    int64_t now_ms = 0) const;

    [[nodiscard]] Result<void> save_json(const std::string& path) const;
    [[nodiscard]] static Result<ScalarBenchCalibration> load_json(const std::string& path);
};

/// Configuration for closed-loop RF source power leveling at the DUT input plane.
struct PowerLevelerConfig {
    double tolerance_db{0.05};
    int max_iterations{12};
    double max_source_dbm{20.0};
    double min_source_dbm{-80.0};
    double damping{0.85};
};

/// Result of closed-loop power leveling.
/// residual_db = final_pin_dut_dbm - target_pin_dut_dbm.
struct LevelingOutcome {
    bool converged{false};
    int iterations{0};
    double final_source_dbm{0.0};
    double final_pin_dut_dbm{0.0};
    double residual_db{0.0};
};

/// Iteratively adjust RF source power so measured Pin at the DUT input plane reaches target_pin_dut_dbm
/// within cfg.tolerance_db, respecting hardware safety clamps [cfg.min_source_dbm, cfg.max_source_dbm]
/// and cooperative AbortToken cancellation.
[[nodiscard]] Result<LevelingOutcome> run_power_leveling(
    double target_pin_dut_dbm,
    double initial_source_dbm,
    const PowerLevelerConfig& cfg,
    const std::function<Result<void>(double)>& set_source_dbm,
    const std::function<Result<double>()>& measure_pin_dut_dbm,
    AbortToken* abort = nullptr);

} // namespace rflab::cal
