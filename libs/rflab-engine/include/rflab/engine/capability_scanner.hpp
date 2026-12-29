#pragma once

#include <rflab/cal/scalar_cal.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>

#include <cstdint>
#include <unordered_map>

namespace rflab::engine {

/// Target RF band, drive level, and pulsed requirements evaluated by CapabilityScanner.
struct ScanRequirements {
    double min_freq_hz{1.0e9};
    double max_freq_hz{6.0e9};
    double max_pin_dbm{5.0};
    bool require_pulsed{false};
    PulseTimingPlan pulse_plan{};
};

/// Evaluates all 7 RF Lab measurement workflows against the currently connected bench
/// instruments, their live capabilities, pulsed chronograph rules, and calibration status.
class CapabilityScanner {
public:
    [[nodiscard]] static ScanReport scan(
        const std::unordered_map<Role, RoleAssignment>& assignments,
        const cal::ScalarBenchCalibration& scalar_cal,
        bool vna_calibrated,
        const ScanRequirements& reqs = {},
        int64_t now_ms = 0);
};

} // namespace rflab::engine
