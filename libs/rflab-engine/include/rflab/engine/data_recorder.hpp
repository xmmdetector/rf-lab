#pragma once

#include <rflab/cal/touchstone.hpp>
#include <rflab/core/measurement_types.hpp>
#include <rflab/core/result.hpp>
#include <rflab/engine/sweep_plan.hpp>

#include <string>
#include <vector>

namespace rflab::engine {

/// Exports RF Lab measurement results to industry-standard CSV, Touchstone .s2p,
/// JSON, and Markdown engineering summary reports.
class DataRecorder {
public:
    [[nodiscard]] static Result<void> export_power_sweep_csv(
        const std::string& path,
        const PowerSweepResult& result);

    [[nodiscard]] static Result<void> export_vna_touchstone_s2p(
        const std::string& path,
        const VnaSweepResult& result,
        cal::TouchstoneFormat fmt = cal::TouchstoneFormat::RI);

    [[nodiscard]] static Result<void> export_spectrum_csv(
        const std::string& path,
        const SpectrumResult& result);

    [[nodiscard]] static Result<void> export_execution_json(
        const std::string& path,
        const SweepExecutionOutput& output);

    [[nodiscard]] static Result<void> export_markdown_report(
        const std::string& path,
        const SweepExecutionOutput& output);

    [[nodiscard]] static std::string build_markdown_report(
        const SweepExecutionOutput& output);

    /// Export JSON, Markdown summary report, and all individual CSV/.s2p traces into output_dir.
    /// Returns the list of written file paths on success.
    [[nodiscard]] static Result<std::vector<std::string>> export_bundle(
        const std::string& output_dir,
        const SweepExecutionOutput& output);
};

} // namespace rflab::engine
