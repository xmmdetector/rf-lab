#pragma once

#include <rflab/core/measurement_types.hpp>
#include <rflab/core/types.hpp>

#include <optional>
#include <string>
#include <vector>

namespace rflab::engine {

/// Single visual track segment rendered by the pulsed RF chronograph timeline.
struct ChronographTrackSegment {
    std::string name;
    double delay_s{0.0};
    double width_s{0.0};
    double period_s{0.0};
    std::string color_hint;
};

/// Validates real-world pulsed RF timing envelopes (Drain -> RF -> Sensor Gate)
/// and checks hardware pulse width / PRF capabilities across the bench.
class ChronographSolver {
public:
    static constexpr double kMinSensorEdgeMarginS = 200.0e-9; // 200 ns flat-top guard margin

    [[nodiscard]] static TimingValidationResult validate(
        const PulseTimingPlan& plan,
        const std::optional<InstrumentCapabilities>& source_caps = std::nullopt,
        const std::optional<InstrumentCapabilities>& pin_caps = std::nullopt,
        const std::optional<InstrumentCapabilities>& pout_caps = std::nullopt,
        const std::optional<InstrumentCapabilities>& timing_caps = std::nullopt,
        double max_duty_cycle_pct = 50.0);

    [[nodiscard]] static std::vector<ChronographTrackSegment> build_timeline(
        const PulseTimingPlan& plan);
};

} // namespace rflab::engine
