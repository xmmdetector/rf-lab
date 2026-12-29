#include <rflab/engine/data_recorder.hpp>

#include <rflab/cal/pro_rf_math.hpp>
#include <rflab/cal/rf_metrics.hpp>
#include <rflab/core/units.hpp>

#include <algorithm>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace rflab::engine {

namespace {

Result<void> ensure_parent_directory(const std::string& file_path, const char* ctx) {
    try {
        const std::filesystem::path p(file_path);
        const std::filesystem::path parent = p.parent_path();
        if (!parent.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                return Error::make(ErrorCode::TransportIo,
                                   "Failed to create output directory '" + parent.string() +
                                       "': " + ec.message(),
                                   ctx);
            }
        }
        return Result<void>::success();
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::TransportIo, ex.what(), ctx);
    }
}

Result<void> write_text_file(const std::string& path,
                             const std::string& content,
                             const char* ctx) {
    if (auto dir_res = ensure_parent_directory(path, ctx); !dir_res) {
        return dir_res.error();
    }
    try {
        std::ofstream ofs(path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Error::make(ErrorCode::TransportIo,
                               "Failed to open file for writing: " + path,
                               ctx);
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!ofs.good()) {
            return Error::make(ErrorCode::TransportIo,
                               "I/O error while writing file: " + path,
                               ctx);
        }
        return Result<void>::success();
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::TransportIo, ex.what(), ctx);
    }
}

std::string format_fixed(double v, int prec = 2) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    if (!std::isfinite(v)) {
        return std::isnan(v) ? "NaN" : ((v < 0.0) ? "-Inf" : "Inf");
    }
    oss << std::fixed << std::setprecision(prec) << v;
    return oss.str();
}

std::string sanitize_markdown_text(std::string_view raw, bool escape_backticks = false) {
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        if (c == '\r' || c == '\n') {
            out.push_back(' ');
        } else if (c == '|') {
            out.append("\\|");
        } else if (c == '<') {
            out.append("&lt;");
        } else if (c == '>') {
            out.append("&gt;");
        } else if (escape_backticks && c == '`') {
            out.push_back('\'');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string sanitize_filename_token(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (const char c : raw) {
        const bool ok = (c >= 'a' && c <= 'z') ||
                        (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') ||
                        c == '-' || c == '_';
        out.push_back(ok ? c : '_');
    }
    if (out.empty()) {
        return "trace";
    }
    return out;
}

Result<void> export_noise_figure_csv(const std::string& path, const NoiseFigureResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "freq_hz,enr_db,y_factor_db,nf_total_db,rx_nf_db,dut_gain_db,nf_dut_db\n";
    for (const auto& pt : result.points) {
        oss << std::setprecision(12) << pt.freq_hz << ','
            << std::fixed << std::setprecision(6)
            << pt.enr_db << ','
            << pt.y_factor_db << ','
            << pt.nf_total_db << ','
            << pt.rx_nf_db << ','
            << pt.dut_gain_db << ','
            << pt.nf_dut_db << '\n';
        oss.unsetf(std::ios::floatfield);
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_noise_figure_csv");
}

Result<void> export_imd3_csv(const std::string& path, const Imd3Result& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "center_freq_hz,tone_spacing_hz,pin_per_tone_dbm,p_fund_low_dbm,p_fund_high_dbm,"
           "p_im3_low_dbm,p_im3_high_dbm,imd3_dbc,oip3_dbm,iip3_dbm,sfdr_db\n";
    for (const auto& pt : result.points) {
        oss << std::setprecision(12) << pt.center_freq_hz << ','
            << std::setprecision(12) << pt.tone_spacing_hz << ','
            << std::fixed << std::setprecision(6)
            << pt.pin_per_tone_dbm << ','
            << pt.p_fund_low_dbm << ','
            << pt.p_fund_high_dbm << ','
            << pt.p_im3_low_dbm << ','
            << pt.p_im3_high_dbm << ','
            << pt.imd3_dbc << ','
            << pt.oip3_dbm << ','
            << pt.iip3_dbm << ','
            << pt.sfdr_db << '\n';
        oss.unsetf(std::ios::floatfield);
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_imd3_csv");
}

Result<void> export_phase_noise_csv(const std::string& path, const PhaseNoiseResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "offset_hz,dbc_per_hz\n";
    for (const auto& pt : result.points) {
        oss << std::setprecision(12) << pt.offset_hz << ','
            << std::fixed << std::setprecision(6) << pt.dbc_per_hz << '\n';
        oss.unsetf(std::ios::floatfield);
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_phase_noise_csv");
}

Result<void> export_vna4port_s4p(const std::string& path, const Vna4PortResult& result) {
    return write_text_file(path, cal::serialize_s4p(result), "DataRecorder::export_vna4port_s4p");
}

Result<void> export_tdr_csv(const std::string& path, const Vna4PortResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "time_ns,distance_mm,rho,impedance_ohm\n";
    for (const auto& pt : result.tdr_trace) {
        oss << std::fixed << std::setprecision(6)
            << pt.time_ns << ','
            << pt.distance_mm << ','
            << pt.rho << ','
            << pt.impedance_ohm << '\n';
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_tdr_csv");
}

Result<void> export_iq_evm_csv(const std::string& path, const IqEvmResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "symbol_index,raw_i,raw_q,dpd_i,dpd_q\n";
    const size_t n = std::max(result.rx_symbols_raw.size(), result.rx_symbols_dpd.size());
    for (size_t i = 0U; i < n; ++i) {
        const Complex raw = (i < result.rx_symbols_raw.size()) ? result.rx_symbols_raw[i] : Complex{0.0, 0.0};
        const Complex dpd = (i < result.rx_symbols_dpd.size()) ? result.rx_symbols_dpd[i] : Complex{0.0, 0.0};
        oss << i << ','
            << std::fixed << std::setprecision(6)
            << raw.real() << ',' << raw.imag() << ','
            << dpd.real() << ',' << dpd.imag() << '\n';
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_iq_evm_csv");
}

Result<void> export_load_pull_csv(const std::string& path, const LoadPullResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "gamma_re,gamma_im,z_re_ohm,z_im_ohm,pout_dbm,gain_db,pae_pct\n";
    for (const auto& pt : result.points) {
        oss << std::fixed << std::setprecision(6)
            << pt.gamma_load.real() << ','
            << pt.gamma_load.imag() << ','
            << pt.z_load_ohm.real() << ','
            << pt.z_load_ohm.imag() << ','
            << pt.pout_dbm << ','
            << pt.gain_db << ','
            << pt.pae_pct << '\n';
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_load_pull_csv");
}

Result<void> export_wafer_map_csv(const std::string& path, const WaferMapResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "col,row,gain_db,p1db_dbm,pae_pct,nf_db,outcome\n";
    for (const auto& die : result.dies) {
        oss << die.col << ','
            << die.row << ','
            << std::fixed << std::setprecision(6)
            << die.gain_db << ','
            << die.p1db_dbm << ','
            << die.pae_pct << ','
            << die.nf_db << ','
            << spec_outcome_to_string(die.outcome) << '\n';
    }
    return write_text_file(path, oss.str(), "DataRecorder::export_wafer_map_csv");
}

} // namespace

Result<void> DataRecorder::export_power_sweep_csv(
    const std::string& path,
    const PowerSweepResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "freq_hz,target_pin_dbm,source_set_dbm,pin_meas_dbm,pout_meas_dbm,"
           "pin_dut_dbm,pout_dut_dbm,gain_db,vds_v,ids_a,vgs_v,igs_a,"
           "dc_power_w,pae_pct,drain_eff_pct,pulsed,duty_cycle\n";

    for (const auto& pt : result.points) {
        oss << std::setprecision(12) << pt.freq_hz << ','
            << std::fixed << std::setprecision(6)
            << pt.target_pin_dbm << ','
            << pt.source_set_dbm << ','
            << pt.pin_meas_dbm << ','
            << pt.pout_meas_dbm << ','
            << pt.pin_dut_dbm << ','
            << pt.pout_dut_dbm << ','
            << pt.gain_db << ','
            << pt.vds_v << ','
            << std::setprecision(9) << pt.ids_a << ','
            << std::setprecision(6) << pt.vgs_v << ','
            << std::setprecision(9) << pt.igs_a << ','
            << std::setprecision(6) << pt.dc_power_w << ','
            << pt.pae_pct << ','
            << pt.drain_eff_pct << ','
            << (pt.pulsed ? 1 : 0) << ','
            << pt.duty_cycle << '\n';
        oss.unsetf(std::ios::floatfield);
    }

    return write_text_file(path, oss.str(), "DataRecorder::export_power_sweep_csv");
}

Result<void> DataRecorder::export_vna_touchstone_s2p(
    const std::string& path,
    const VnaSweepResult& result,
    cal::TouchstoneFormat fmt) {
    if (result.points.empty()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Cannot export empty VnaSweepResult to Touchstone .s2p.",
                           "DataRecorder::export_vna_touchstone_s2p");
    }

    if (auto dir_res = ensure_parent_directory(path, "DataRecorder::export_vna_touchstone_s2p"); !dir_res) {
        return dir_res.error();
    }

    cal::TouchstoneData ts{};
    ts.num_ports = 2;
    ts.z0_ohms = (result.z0_ohms > 0.0) ? result.z0_ohms : 50.0;
    ts.comment = "RF Lab VNA S-Parameter Export | Plan: " + result.plan_name +
                 " | Calibrated: " + (result.calibrated ? "YES" : "NO");
    ts.freqs_hz.reserve(result.points.size());
    ts.s2.reserve(result.points.size());

    for (const auto& pt : result.points) {
        ts.freqs_hz.push_back(pt.freq_hz);
        ts.s2.push_back(cal::S2Matrix{pt.s11, pt.s21, pt.s12, pt.s22});
    }

    return cal::save_touchstone_file(path, ts, fmt);
}

Result<void> DataRecorder::export_spectrum_csv(
    const std::string& path,
    const SpectrumResult& result) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "freq_hz,power_dbm\n";

    const size_t n = std::min(result.freqs_hz.size(), result.power_dbm.size());
    for (size_t i = 0; i < n; ++i) {
        oss << std::setprecision(12) << result.freqs_hz[i] << ','
            << std::fixed << std::setprecision(6) << result.power_dbm[i] << '\n';
        oss.unsetf(std::ios::floatfield);
    }

    return write_text_file(path, oss.str(), "DataRecorder::export_spectrum_csv");
}

Result<void> DataRecorder::export_execution_json(
    const std::string& path,
    const SweepExecutionOutput& output) {
    try {
        const std::string payload = execution_output_to_json(output).dump(2) + "\n";
        return write_text_file(path, payload, "DataRecorder::export_execution_json");
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::InternalError, ex.what(),
                           "DataRecorder::export_execution_json");
    }
}

std::string DataRecorder::build_markdown_report(const SweepExecutionOutput& output) {
    std::ostringstream md;
    md.imbue(std::locale::classic());

    md << "# RF Lab Measurement Summary Report\n\n";
    md << "- **Plan Name:** "
       << (output.plan_name.empty() ? "Unnamed Plan" : sanitize_markdown_text(output.plan_name))
       << "\n";
    if (!output.dut_serial.empty()) {
        md << "- **DUT Serial:** " << sanitize_markdown_text(output.dut_serial) << "\n";
    }
    md << "- **Execution Status:** "
       << (output.aborted
               ? ("ABORTED (`" + sanitize_markdown_text(output.abort_reason, /*escape_backticks=*/true) + "`)")
               : "COMPLETED")
       << "\n";
    md << "- **Overall Verdict:** " << (output.overall_pass ? "PASS" : "FAIL") << "\n";
    if (output.total_duration_ms > 0.0) {
        md << "- **Total Duration:** " << format_fixed(output.total_duration_ms, 1) << " ms\n";
    }
    md << "- **Power Sweeps:** " << output.power_results.size() << "\n";
    md << "- **VNA S-Parameter Sweeps:** " << output.vna_results.size() << "\n";
    md << "- **Spectrum Captures:** " << output.spectrum_results.size() << "\n";
    if (!output.noise_figure_results.empty()) {
        md << "- **Noise Figure Sweeps:** " << output.noise_figure_results.size() << "\n";
    }
    if (!output.imd3_results.empty()) {
        md << "- **Two-Tone IMD3 Sweeps:** " << output.imd3_results.size() << "\n";
    }
    if (!output.phase_noise_results.empty()) {
        md << "- **Phase Noise Captures:** " << output.phase_noise_results.size() << "\n";
    }
    if (!output.vna4port_results.empty()) {
        md << "- **4-Port Mixed-Mode VNA / TDR Sweeps:** " << output.vna4port_results.size() << "\n";
    }
    if (!output.iq_evm_results.empty()) {
        md << "- **IQ EVM / DPD Captures:** " << output.iq_evm_results.size() << "\n";
    }
    if (!output.load_pull_results.empty()) {
        md << "- **Load-Pull Sweeps:** " << output.load_pull_results.size() << "\n";
    }
    if (!output.wafer_map_results.empty()) {
        md << "- **Wafer Map Sweeps:** " << output.wafer_map_results.size() << "\n";
    }
    md << "\n";

    if (!output.evaluations.empty()) {
        md << "## Spec Evaluations (Pass / Fail)\n\n";
        md << "| Phase | Metric | Measured | Min Limit | Max Limit | Unit | Duration (ms) | Outcome |\n";
        md << "| :--- | :--- | ---: | ---: | ---: | :--- | ---: | :--- |\n";
        for (const auto& ev : output.evaluations) {
            const std::string min_str = ev.min_limit.has_value() ? format_fixed(*ev.min_limit, 2) : "-";
            const std::string max_str = ev.max_limit.has_value() ? format_fixed(*ev.max_limit, 2) : "-";
            md << "| " << (ev.phase_name.empty() ? "-" : sanitize_markdown_text(ev.phase_name))
               << " | " << sanitize_markdown_text(ev.metric_name)
               << " | " << format_fixed(ev.measured_value, 2)
               << " | " << min_str
               << " | " << max_str
               << " | " << sanitize_markdown_text(ev.unit)
               << " | " << format_fixed(ev.duration_ms, 1)
               << " | " << spec_outcome_to_string(ev.outcome)
               << " |\n";
        }
        md << "\n";
    }

    if (!output.power_results.empty()) {
        md << "## Power Sweep Results\n\n";
        md << "| Sweep | Mode | Points | SS Gain (dB) | P1dB In (dBm) | P1dB Out (dBm) | Psat (dBm) | Max PAE (%) | Status |\n";
        md << "| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | :--- |\n";

        for (const auto& psr : output.power_results) {
            const bool is_pulsed = !psr.points.empty() && psr.points.front().pulsed;
            const std::string mode = is_pulsed
                ? ("Pulsed (" + format_fixed(psr.points.front().duty_cycle * 100.0, 1) + "%)")
                : "CW";
            md << "| " << (psr.plan_name.empty() ? "Power Sweep" : sanitize_markdown_text(psr.plan_name))
               << " | " << mode
               << " | " << psr.points.size()
               << " | " << format_fixed(psr.small_signal_gain_db, 2)
               << " | " << format_fixed(psr.p1db_in_dbm, 2)
               << " | " << format_fixed(psr.p1db_out_dbm, 2)
               << " | " << format_fixed(psr.psat_dbm, 2)
               << " | " << format_fixed(psr.max_pae_pct, 2)
               << " | " << (psr.aborted ? "ABORTED" : "OK")
               << " |\n";
        }
        md << "\n";
    }

    if (!output.vna_results.empty()) {
        md << "## VNA S-Parameter Results\n\n";
        md << "| Sweep | Band | Points | Z0 (Ohm) | Calibrated | Min |S21| (dB) | Max |S21| (dB) | Worst RL S11 (dB) | Worst VSWR S11 |\n";
        md << "| :--- | :--- | ---: | ---: | :--- | ---: | ---: | ---: | ---: |\n";

        for (const auto& vsr : output.vna_results) {
            std::string band = "N/A";
            double min_s21_db = std::numeric_limits<double>::infinity();
            double max_s21_db = -std::numeric_limits<double>::infinity();
            double worst_rl_db = std::numeric_limits<double>::infinity();
            double worst_vswr = 1.0;

            if (!vsr.points.empty()) {
                band = format_freq_hz(vsr.points.front().freq_hz) + " - " +
                       format_freq_hz(vsr.points.back().freq_hz);
                for (const auto& pt : vsr.points) {
                    const double s21_db = complex_to_db(pt.s21);
                    min_s21_db = std::min(min_s21_db, s21_db);
                    max_s21_db = std::max(max_s21_db, s21_db);
                    const double rl = cal::compute_return_loss_db(pt.s11);
                    worst_rl_db = std::min(worst_rl_db, rl);
                    const double vswr = cal::compute_vswr(pt.s11);
                    if (std::isfinite(vswr)) {
                        worst_vswr = std::max(worst_vswr, vswr);
                    } else {
                        worst_vswr = std::numeric_limits<double>::infinity();
                    }
                }
            } else {
                min_s21_db = 0.0;
                max_s21_db = 0.0;
                worst_rl_db = 0.0;
            }

            md << "| " << (vsr.plan_name.empty() ? "VNA Sweep" : sanitize_markdown_text(vsr.plan_name))
               << " | " << band
               << " | " << vsr.points.size()
               << " | " << format_fixed(vsr.z0_ohms, 1)
               << " | " << (vsr.calibrated ? "SOLT" : "Raw")
               << " | " << format_fixed(min_s21_db, 2)
               << " | " << format_fixed(max_s21_db, 2)
               << " | " << format_fixed(worst_rl_db, 2)
               << " | " << format_fixed(worst_vswr, 2)
               << " |\n";
        }
        md << "\n";
    }

    if (!output.spectrum_results.empty()) {
        md << "## Spectrum & Linearity Results\n\n";
        for (const auto& sr : output.spectrum_results) {
            md << "### " << (sr.plan_name.empty() ? "Spectrum Capture" : sanitize_markdown_text(sr.plan_name)) << "\n\n";
            md << "- **Span:** " << format_freq_hz(sr.start_hz) << " to "
               << format_freq_hz(sr.stop_hz) << " (RBW " << format_freq_hz(sr.rbw_hz) << ")\n";
            md << "- **Channel Power:** " << format_power_dbm(sr.channel_power_dbm) << "\n";
            md << "- **ACPR Lower / Upper:** " << format_fixed(sr.acpr_lower_dbc, 2)
               << " dBc / " << format_fixed(sr.acpr_upper_dbc, 2) << " dBc\n\n";

            if (!sr.harmonics.empty()) {
                md << "| Harmonic | Frequency | Power (dBm) | Relative (dBc) |\n";
                md << "| ---: | :--- | ---: | ---: |\n";
                for (const auto& h : sr.harmonics) {
                    md << "| H" << h.order
                       << " | " << format_freq_hz(h.freq_hz)
                       << " | " << format_fixed(h.power_dbm, 2)
                       << " | " << format_fixed(h.dbc, 2)
                       << " |\n";
                }
                md << "\n";
            }
        }
    }

    if (!output.noise_figure_results.empty()) {
        md << "## Noise Figure (Y-Factor) Results\n\n";
        md << "| Sweep | Points | Avg NF (dB) | Min NF (dB) | Max NF (dB) |\n";
        md << "| :--- | ---: | ---: | ---: | ---: |\n";
        for (const auto& nfr : output.noise_figure_results) {
            md << "| " << (nfr.plan_name.empty() ? "Noise Figure" : sanitize_markdown_text(nfr.plan_name))
               << " | " << nfr.points.size()
               << " | " << format_fixed(nfr.avg_nf_db, 2)
               << " | " << format_fixed(nfr.min_nf_db, 2)
               << " | " << format_fixed(nfr.max_nf_db, 2)
               << " |\n";
        }
        md << "\n";
    }

    if (!output.imd3_results.empty()) {
        md << "## Two-Tone IMD3 / OIP3 Results\n\n";
        md << "| Sweep | Points | Avg OIP3 (dBm) | Avg IIP3 (dBm) |\n";
        md << "| :--- | ---: | ---: | ---: |\n";
        for (const auto& ir : output.imd3_results) {
            md << "| " << (ir.plan_name.empty() ? "Two-Tone IMD3" : sanitize_markdown_text(ir.plan_name))
               << " | " << ir.points.size()
               << " | " << format_fixed(ir.avg_oip3_dbm, 2)
               << " | " << format_fixed(ir.avg_iip3_dbm, 2)
               << " |\n";
        }
        md << "\n";
    }

    if (!output.phase_noise_results.empty()) {
        md << "## Phase Noise & RMS Jitter Results\n\n";
        md << "| Sweep | Carrier | RMS Jitter (fs) | Integrated Phase (deg) | Spot 10 kHz (dBc/Hz) | Spot 1 MHz (dBc/Hz) |\n";
        md << "| :--- | :--- | ---: | ---: | ---: | ---: |\n";
        for (const auto& pnr : output.phase_noise_results) {
            md << "| " << (pnr.plan_name.empty() ? "Phase Noise" : sanitize_markdown_text(pnr.plan_name))
               << " | " << format_freq_hz(pnr.carrier_hz)
               << " | " << format_fixed(pnr.rms_jitter_fs, 2)
               << " | " << format_fixed(pnr.integrated_phase_deg, 4)
               << " | " << format_fixed(pnr.spot_10khz_dbc, 2)
               << " | " << format_fixed(pnr.spot_1mhz_dbc, 2)
               << " |\n";
        }
        md << "\n";
    }

    if (!output.vna4port_results.empty()) {
        md << "## 4-Port Mixed-Mode VNA & TDR Results\n\n";
        md << "| Sweep | Points | Min |Sdd21| (dB) | Max |Scd21| (dB) | Peak TDR (Ohm) | Calibrated |\n";
        md << "| :--- | ---: | ---: | ---: | ---: | :--- |\n";
        for (const auto& v4 : output.vna4port_results) {
            md << "| " << (v4.plan_name.empty() ? "4-Port VNA" : sanitize_markdown_text(v4.plan_name))
               << " | " << v4.points.size()
               << " | " << format_fixed(v4.min_sdd21_db, 2)
               << " | " << format_fixed(v4.max_scd21_db, 2)
               << " | " << format_fixed(v4.peak_tdr_ohm, 2)
               << " | " << (v4.trl_calibrated ? "TRL/SOLT" : "Raw")
               << " |\n";
        }
        md << "\n";
    }

    if (!output.iq_evm_results.empty()) {
        md << "## IQ Modulation, EVM & DPD Results\n\n";
        md << "| Sweep | Modulation | Raw EVM (%) | DPD EVM (%) | MER (dB) | Eye Height (norm) | Eye Width (UI) |\n";
        md << "| :--- | :--- | ---: | ---: | ---: | ---: | ---: |\n";
        for (const auto& iq : output.iq_evm_results) {
            md << "| " << (iq.plan_name.empty() ? "IQ EVM" : sanitize_markdown_text(iq.plan_name))
               << " | " << iq.qam_order << "-QAM"
               << " | " << format_fixed(iq.evm_no_dpd_pct, 2)
               << " | " << format_fixed(iq.evm_dpd_pct, 2)
               << " | " << format_fixed(iq.mer_db, 2)
               << " | " << format_fixed(iq.eye_height_norm, 2)
               << " | " << format_fixed(iq.eye_width_ui, 2)
               << " |\n";
        }
        md << "\n";
    }

    if (!output.load_pull_results.empty()) {
        md << "## Load-Pull & Smith Chart Results\n\n";
        md << "| Sweep | Freq | Points | Peak PAE (%) | Opt Gamma (PAE) | Peak Pout (dBm) | Opt Gamma (Pout) |\n";
        md << "| :--- | :--- | ---: | ---: | :--- | ---: | :--- |\n";
        for (const auto& lp : output.load_pull_results) {
            md << "| " << (lp.plan_name.empty() ? "Load-Pull" : sanitize_markdown_text(lp.plan_name))
               << " | " << format_freq_hz(lp.freq_hz)
               << " | " << lp.points.size()
               << " | " << format_fixed(lp.max_pae_pct, 2)
               << " | (" << format_fixed(lp.opt_gamma_pae.real(), 3) << ", " << format_fixed(lp.opt_gamma_pae.imag(), 3) << ")"
               << " | " << format_fixed(lp.max_pout_dbm, 2)
               << " | (" << format_fixed(lp.opt_gamma_pout.real(), 3) << ", " << format_fixed(lp.opt_gamma_pout.imag(), 3) << ")"
               << " |\n";
        }
        md << "\n";
    }

    if (!output.wafer_map_results.empty()) {
        md << "## On-Wafer Prober Die Map Results\n\n";
        md << "| Sweep | Wafer ID | Total Dies | Pass | Marginal | Fail | Yield (%) |\n";
        md << "| :--- | :--- | ---: | ---: | ---: | ---: | ---: |\n";
        for (const auto& wm : output.wafer_map_results) {
            md << "| " << (wm.plan_name.empty() ? "Wafer Map" : sanitize_markdown_text(wm.plan_name))
               << " | " << sanitize_markdown_text(wm.wafer_id)
               << " | " << wm.dies.size()
               << " | " << wm.pass_count
               << " | " << wm.marginal_count
               << " | " << wm.fail_count
               << " | " << format_fixed(wm.yield_pct, 1)
               << " |\n";
        }
        md << "\n";
    }

    return md.str();
}

Result<void> DataRecorder::export_markdown_report(
    const std::string& path,
    const SweepExecutionOutput& output) {
    return write_text_file(path, build_markdown_report(output),
                           "DataRecorder::export_markdown_report");
}

Result<std::vector<std::string>> DataRecorder::export_bundle(
    const std::string& output_dir,
    const SweepExecutionOutput& output) {
    if (output_dir.empty()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Output directory path must not be empty.",
                           "DataRecorder::export_bundle");
    }

    std::error_code ec;
    const std::filesystem::path root(output_dir);
    std::filesystem::create_directories(root, ec);
    if (ec) {
        return Error::make(ErrorCode::TransportIo,
                           "Failed to create export bundle directory '" + output_dir +
                               "': " + ec.message(),
                           "DataRecorder::export_bundle");
    }

    std::vector<std::string> written;

    const std::string json_path = (root / "execution_output.json").string();
    if (auto r = export_execution_json(json_path, output); !r) {
        return r.error();
    }
    written.push_back(json_path);

    const std::string md_path = (root / "summary_report.md").string();
    if (auto r = export_markdown_report(md_path, output); !r) {
        return r.error();
    }
    written.push_back(md_path);

    for (size_t i = 0; i < output.power_results.size(); ++i) {
        const auto& psr = output.power_results[i];
        const std::string fname = "power_sweep_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(psr.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_power_sweep_csv(p, psr); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.vna_results.size(); ++i) {
        const auto& vsr = output.vna_results[i];
        if (vsr.points.empty()) {
            continue;
        }
        const std::string fname = "vna_sweep_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(vsr.plan_name) + ".s2p";
        const std::string p = (root / fname).string();
        if (auto r = export_vna_touchstone_s2p(p, vsr); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.spectrum_results.size(); ++i) {
        const auto& sr = output.spectrum_results[i];
        const std::string fname = "spectrum_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(sr.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_spectrum_csv(p, sr); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.noise_figure_results.size(); ++i) {
        const auto& nfr = output.noise_figure_results[i];
        const std::string fname = "noise_figure_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(nfr.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_noise_figure_csv(p, nfr); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.imd3_results.size(); ++i) {
        const auto& ir = output.imd3_results[i];
        const std::string fname = "imd3_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(ir.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_imd3_csv(p, ir); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.phase_noise_results.size(); ++i) {
        const auto& pnr = output.phase_noise_results[i];
        const std::string fname = "phase_noise_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(pnr.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_phase_noise_csv(p, pnr); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.vna4port_results.size(); ++i) {
        const auto& v4 = output.vna4port_results[i];
        if (!v4.points.empty()) {
            const std::string fname = "vna4port_" + std::to_string(i + 1U) + "_" +
                                      sanitize_filename_token(v4.plan_name) + ".s4p";
            const std::string p = (root / fname).string();
            if (auto r = export_vna4port_s4p(p, v4); !r) {
                return r.error();
            }
            written.push_back(p);
        }
        if (!v4.tdr_trace.empty()) {
            const std::string fname = "tdr_" + std::to_string(i + 1U) + "_" +
                                      sanitize_filename_token(v4.plan_name) + ".csv";
            const std::string p = (root / fname).string();
            if (auto r = export_tdr_csv(p, v4); !r) {
                return r.error();
            }
            written.push_back(p);
        }
    }

    for (size_t i = 0; i < output.iq_evm_results.size(); ++i) {
        const auto& iq = output.iq_evm_results[i];
        if (iq.rx_symbols_raw.empty() && iq.rx_symbols_dpd.empty()) {
            continue;
        }
        const std::string fname = "iq_evm_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(iq.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_iq_evm_csv(p, iq); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.load_pull_results.size(); ++i) {
        const auto& lp = output.load_pull_results[i];
        const std::string fname = "load_pull_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(lp.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_load_pull_csv(p, lp); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    for (size_t i = 0; i < output.wafer_map_results.size(); ++i) {
        const auto& wm = output.wafer_map_results[i];
        const std::string fname = "wafer_map_" + std::to_string(i + 1U) + "_" +
                                  sanitize_filename_token(wm.plan_name) + ".csv";
        const std::string p = (root / fname).string();
        if (auto r = export_wafer_map_csv(p, wm); !r) {
            return r.error();
        }
        written.push_back(p);
    }

    return written;
}

} // namespace rflab::engine
