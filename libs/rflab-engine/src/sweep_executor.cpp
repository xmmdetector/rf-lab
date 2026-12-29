#include <rflab/engine/sweep_plan.hpp>

#include <rflab/cal/pro_rf_math.hpp>
#include <rflab/cal/rf_metrics.hpp>
#include <rflab/core/json_serialization.hpp>
#include <rflab/core/units.hpp>
#include <rflab/engine/chronograph.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rflab::engine {

namespace {

void require_json_object(const nlohmann::json& j, const char* type_name) {
    if (!j.is_object()) {
        throw std::invalid_argument(std::string("Expected JSON object for ") + type_name);
    }
}

template <typename T>
void get_if_present(const nlohmann::json& j, const char* key, T& out) {
    if (const auto it = j.find(key); it != j.end() && !it->is_null()) {
        it->get_to(out);
    }
}

std::vector<double> make_linspace(double start_val, double stop_val, int32_t count) {
    std::vector<double> out;
    if (count <= 0) {
        return out;
    }
    const size_t n = static_cast<size_t>(count);
    out.reserve(n);
    if (n == 1U) {
        out.push_back(start_val);
        return out;
    }
    const double span = stop_val - start_val;
    const double denom = static_cast<double>(n - 1U);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(start_val + span * (static_cast<double>(i) / denom));
    }
    return out;
}

Complex lerp_complex(const Complex& a, const Complex& b, double t) noexcept {
    return a + t * (b - a);
}

std::optional<cal::SoltErrorTerms> lookup_or_interpolate_solt(
    const std::vector<cal::SoltErrorTerms>& sorted_cal,
    double freq_hz) {
    if (sorted_cal.empty() || !std::isfinite(freq_hz)) {
        return std::nullopt;
    }

    const double tol_hz = std::max(1.0, std::abs(freq_hz) * 1.0e-6);

    if (sorted_cal.size() == 1U) {
        if (std::abs(freq_hz - sorted_cal.front().freq_hz) <= tol_hz) {
            return sorted_cal.front();
        }
        return std::nullopt;
    }

    if (freq_hz < sorted_cal.front().freq_hz - tol_hz ||
        freq_hz > sorted_cal.back().freq_hz + tol_hz) {
        return std::nullopt;
    }

    if (freq_hz <= sorted_cal.front().freq_hz) {
        return sorted_cal.front();
    }
    if (freq_hz >= sorted_cal.back().freq_hz) {
        return sorted_cal.back();
    }

    const auto it = std::lower_bound(
        sorted_cal.begin(), sorted_cal.end(), freq_hz,
        [](const cal::SoltErrorTerms& term, double f) { return term.freq_hz < f; });

    if (it == sorted_cal.begin()) {
        return sorted_cal.front();
    }
    if (it == sorted_cal.end()) {
        return sorted_cal.back();
    }
    if (std::abs(it->freq_hz - freq_hz) <= tol_hz) {
        return *it;
    }

    const auto prev = it - 1;
    if (std::abs(prev->freq_hz - freq_hz) <= tol_hz) {
        return *prev;
    }

    const double df = it->freq_hz - prev->freq_hz;
    if (df <= 0.0) {
        return *it;
    }
    const double t = (freq_hz - prev->freq_hz) / df;

    cal::SoltErrorTerms out{};
    out.freq_hz = freq_hz;
    out.edf = lerp_complex(prev->edf, it->edf, t);
    out.esf = lerp_complex(prev->esf, it->esf, t);
    out.erf = lerp_complex(prev->erf, it->erf, t);
    out.elf = lerp_complex(prev->elf, it->elf, t);
    out.etf = lerp_complex(prev->etf, it->etf, t);
    out.exf = lerp_complex(prev->exf, it->exf, t);
    out.edr = lerp_complex(prev->edr, it->edr, t);
    out.esr = lerp_complex(prev->esr, it->esr, t);
    out.err = lerp_complex(prev->err, it->err, t);
    out.elr = lerp_complex(prev->elr, it->elr, t);
    out.etr = lerp_complex(prev->etr, it->etr, t);
    out.exr = lerp_complex(prev->exr, it->exr, t);
    return out;
}

std::string effective_step_label(const SweepStep& step, size_t step_index) {
    if (!step.name.empty()) {
        return step.name;
    }
    return std::string(step_kind_to_string(step.kind)) + " #" + std::to_string(step_index + 1U);
}

void populate_power_sweep_summary(PowerSweepResult& psr) {
    if (psr.points.empty()) {
        return;
    }

    const double primary_freq = psr.points.front().freq_hz;
    std::vector<double> pin_curve;
    std::vector<double> pout_curve;
    pin_curve.reserve(psr.points.size());
    pout_curve.reserve(psr.points.size());

    double max_pout = -std::numeric_limits<double>::infinity();
    double max_pae = 0.0;

    for (const auto& pt : psr.points) {
        if (std::abs(pt.freq_hz - primary_freq) <= std::max(1.0, std::abs(primary_freq) * 1.0e-6)) {
            pin_curve.push_back(pt.pin_dut_dbm);
            pout_curve.push_back(pt.pout_dut_dbm);
        }
        if (std::isfinite(pt.pout_dut_dbm) && pt.pout_dut_dbm > max_pout) {
            max_pout = pt.pout_dut_dbm;
        }
        if (std::isfinite(pt.pae_pct) && pt.pae_pct > max_pae) {
            max_pae = pt.pae_pct;
        }
    }

    const cal::CompressionSummary comp = cal::extract_compression(pin_curve, pout_curve);
    psr.small_signal_gain_db = comp.small_signal_gain_db;
    psr.p1db_in_dbm = comp.p1db_in_dbm;
    psr.p1db_out_dbm = comp.p1db_out_dbm;
    psr.psat_dbm = std::isfinite(max_pout) ? max_pout : comp.psat_dbm;
    psr.max_pae_pct = max_pae;
}

template <typename Interface>
std::shared_ptr<Interface> resolve_role(
    const std::unordered_map<Role, std::shared_ptr<drivers::IInstrument>>& instruments,
    Role role) {
    const auto it = instruments.find(role);
    if (it == instruments.end() || !it->second) {
        return nullptr;
    }
    return std::dynamic_pointer_cast<Interface>(it->second);
}

struct ProExecContext {
    BenchHandles& bench;
    const cal::ScalarBenchCalibration& scalar_cal;
    const std::optional<std::vector<cal::SoltErrorTerms>>& vna_solt_cal;
    AbortToken& abort_token;
    EventBus& event_bus;
};

double mean_linear_power_w(const std::vector<double>& trace_dbm) noexcept {
    if (trace_dbm.empty()) {
        return 0.0;
    }
    double sum_w = 0.0;
    size_t count = 0U;
    for (double dbm : trace_dbm) {
        if (std::isfinite(dbm)) {
            sum_w += dbm_to_watts(dbm);
            ++count;
        }
    }
    return (count > 0U) ? (sum_w / static_cast<double>(count)) : 0.0;
}

double find_peak_dbm_in_window(const std::vector<double>& freqs_hz,
                               const std::vector<double>& power_dbm,
                               double target_hz,
                               double half_window_hz) noexcept {
    const size_t n = std::min(freqs_hz.size(), power_dbm.size());
    double best_dbm = -150.0;
    bool found = false;
    for (size_t i = 0U; i < n; ++i) {
        if (std::abs(freqs_hz[i] - target_hz) <= half_window_hz && std::isfinite(power_dbm[i])) {
            if (!found || power_dbm[i] > best_dbm) {
                best_dbm = power_dbm[i];
                found = true;
            }
        }
    }
    return best_dbm;
}

double interp_phase_noise_spot(const std::vector<PhaseNoisePoint>& pts, double target_offset_hz) noexcept {
    if (pts.empty() || target_offset_hz <= 0.0) {
        return -100.0;
    }
    if (target_offset_hz <= pts.front().offset_hz) {
        return pts.front().dbc_per_hz;
    }
    if (target_offset_hz >= pts.back().offset_hz) {
        return pts.back().dbc_per_hz;
    }
    const double log_t = std::log10(target_offset_hz);
    for (size_t i = 0U; i + 1U < pts.size(); ++i) {
        const double f0 = pts[i].offset_hz;
        const double f1 = pts[i + 1U].offset_hz;
        if (f0 > 0.0 && f1 > f0 && target_offset_hz >= f0 && target_offset_hz <= f1) {
            const double t = (log_t - std::log10(f0)) / (std::log10(f1) - std::log10(f0));
            return pts[i].dbc_per_hz + t * (pts[i + 1U].dbc_per_hz - pts[i].dbc_per_hz);
        }
    }
    return pts.back().dbc_per_hz;
}

Result<void> execute_noise_figure_step(
    ProExecContext& ctx,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.noise_source) {
        return Error::make(ErrorCode::NotConnected,
                           "NoiseFigureSweep requires assigned NoiseSource.",
                           "SweepExecutor::execute_noise_figure_step");
    }
    if (!ctx.bench.spectrum_analyzer) {
        return Error::make(ErrorCode::NotConnected,
                           "NoiseFigureSweep requires assigned SpectrumAnalyzer.",
                           "SweepExecutor::execute_noise_figure_step");
    }
    if (step.freq_points <= 0 || !std::isfinite(step.start_freq_hz) ||
        !std::isfinite(step.stop_freq_hz) || step.start_freq_hz <= 0.0 ||
        step.stop_freq_hz < step.start_freq_hz || !std::isfinite(step.rbw_hz) ||
        step.rbw_hz <= 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid frequency sweep or RBW bounds for NoiseFigureSweep.",
                           "SweepExecutor::execute_noise_figure_step");
    }

    // Ensure ALL RF stimulus emitters are confirmed OFF before noise power measurement
    if (ctx.bench.source) {
        if (auto r = ctx.bench.source->set_rf_enable(false); !r) {
            return r.error();
        }
    }
    if (ctx.bench.aux_source) {
        if (auto r = ctx.bench.aux_source->set_rf_enable(false); !r) {
            return r.error();
        }
    }
    if (ctx.bench.awg) {
        if (auto r = ctx.bench.awg->set_awg_enable(false); !r) {
            return r.error();
        }
    }

    struct EnrOffGuard {
        std::shared_ptr<drivers::INoiseSource> ns;
        ~EnrOffGuard() noexcept {
            try {
                if (ns) {
                    (void)ns->set_enr_enable(false);
                }
            } catch (...) {
            }
        }
    } enr_guard{ctx.bench.noise_source};

    const std::vector<double> freqs = make_linspace(step.start_freq_hz, step.stop_freq_hz, step.freq_points);
    const double rbw = (std::isfinite(step.rbw_hz) && step.rbw_hz > 0.0) ? step.rbw_hz : 100.0e3;
    const double half_span = std::max(rbw * 5.0, 500.0e3);
    constexpr double kRxNfDb = 7.5;
    constexpr double kBoltzmannT0 = 1.380649e-23 * 290.0;

    NoiseFigureResult nfr{};
    nfr.plan_name = step_label;
    nfr.timestamp_ms = current_timestamp_ms();
    nfr.points.reserve(freqs.size());

    double sum_nf = 0.0;
    double min_nf = std::numeric_limits<double>::infinity();
    double max_nf = -std::numeric_limits<double>::infinity();

    for (size_t i = 0U; i < freqs.size(); ++i) {
        if (ctx.abort_token.is_aborted()) {
            return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                               "SweepExecutor::execute_noise_figure_step");
        }
        if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
            return chk.error();
        }

        const double f = freqs[i];
        auto enr_res = ctx.bench.noise_source->get_enr_db(f);
        if (!enr_res) {
            return enr_res.error();
        }
        const double enr_db = enr_res.value();

        const double span_lo = std::max(1.0e3, f - half_span);
        const double span_hi = f + half_span;
        if (auto cfg = ctx.bench.spectrum_analyzer->configure_span(span_lo, span_hi, rbw, 11); !cfg) {
            return cfg.error();
        }

        // Cold noise power (ENR OFF)
        if (auto r = ctx.bench.noise_source->set_enr_enable(false); !r) {
            return r.error();
        }
        auto cold_res = ctx.bench.spectrum_analyzer->capture_trace();
        if (!cold_res) {
            return cold_res.error();
        }
        if (cold_res.value().second.empty()) {
            return Error::make(ErrorCode::InstrumentError,
                               "SpectrumAnalyzer returned an empty cold noise trace.",
                               "SweepExecutor::execute_noise_figure_step");
        }
        const double p_cold_w = mean_linear_power_w(cold_res.value().second);
        if (!std::isfinite(p_cold_w) || p_cold_w <= 0.0) {
            return Error::make(ErrorCode::InstrumentError,
                               "SpectrumAnalyzer cold noise trace contained no valid finite samples.",
                               "SweepExecutor::execute_noise_figure_step");
        }
        const double p_cold_dbm = watts_to_dbm(p_cold_w);

        // Hot noise power (ENR ON)
        if (auto r = ctx.bench.noise_source->set_enr_enable(true); !r) {
            return r.error();
        }
        auto hot_res = ctx.bench.spectrum_analyzer->capture_trace();
        if (!hot_res) {
            return hot_res.error();
        }
        if (hot_res.value().second.empty()) {
            return Error::make(ErrorCode::InstrumentError,
                               "SpectrumAnalyzer returned an empty hot noise trace.",
                               "SweepExecutor::execute_noise_figure_step");
        }
        const double p_hot_w = mean_linear_power_w(hot_res.value().second);
        if (!std::isfinite(p_hot_w) || p_hot_w <= 0.0) {
            return Error::make(ErrorCode::InstrumentError,
                               "SpectrumAnalyzer hot noise trace contained no valid finite samples.",
                               "SweepExecutor::execute_noise_figure_step");
        }
        const double p_hot_dbm = watts_to_dbm(p_hot_w);

        auto nf_tot_res = cal::compute_nf_yfactor_db(enr_db, p_hot_dbm, p_cold_dbm);
        if (!nf_tot_res) {
            return nf_tot_res.error();
        }
        const double nf_total_db = nf_tot_res.value();

        const double enr_lin = std::pow(10.0, enr_db / 10.0);
        const double delta_p_w = std::max(1.0e-24, p_hot_w - p_cold_w);
        const double dut_gain_lin = delta_p_w / (kBoltzmannT0 * rbw * enr_lin);
        const double dut_gain_db = 10.0 * std::log10(std::max(dut_gain_lin, 1.0e-12));

        double nf_dut_db = nf_total_db;
        if (auto deemb = cal::deembed_friis_nf_db(nf_total_db, kRxNfDb, dut_gain_db); deemb) {
            nf_dut_db = deemb.value();
        } else {
            ctx.event_bus.log(LogLevel::Warn, "SweepExecutor",
                              "Friis 2nd-stage de-embedding warning at " + format_freq_hz(f) +
                                  ": " + deemb.error().message);
        }

        NoiseFigurePoint pt{};
        pt.freq_hz = f;
        pt.enr_db = enr_db;
        pt.y_factor_db = p_hot_dbm - p_cold_dbm;
        pt.nf_total_db = nf_total_db;
        pt.rx_nf_db = kRxNfDb;
        pt.dut_gain_db = dut_gain_db;
        pt.nf_dut_db = nf_dut_db;
        nfr.points.push_back(pt);

        sum_nf += nf_dut_db;
        min_nf = std::min(min_nf, nf_dut_db);
        max_nf = std::max(max_nf, nf_dut_db);

        const double pct = 100.0 * static_cast<double>(i + 1U) / static_cast<double>(freqs.size());
        ctx.event_bus.publish(ProgressEvent{
            step_label, i + 1U, freqs.size(), pct,
            format_freq_hz(f) + " | NF=" + std::to_string(nf_dut_db).substr(0, 5) + " dB"
        });
    }

    (void)ctx.bench.noise_source->set_enr_enable(false);

    if (!nfr.points.empty()) {
        nfr.avg_nf_db = sum_nf / static_cast<double>(nfr.points.size());
        nfr.min_nf_db = min_nf;
        nfr.max_nf_db = max_nf;
    }
    output.noise_figure_results.push_back(std::move(nfr));
    return Result<void>::success();
}

Result<void> execute_imd3_step(
    ProExecContext& ctx,
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.source) {
        return Error::make(ErrorCode::NotConnected,
                           "TwoToneImd3Sweep requires assigned RF Source (Tone 1).",
                           "SweepExecutor::execute_imd3_step");
    }
    if (!ctx.bench.aux_source) {
        return Error::make(ErrorCode::NotConnected,
                           "TwoToneImd3Sweep requires assigned AuxSource (Tone 2).",
                           "SweepExecutor::execute_imd3_step");
    }
    if (!ctx.bench.spectrum_analyzer) {
        return Error::make(ErrorCode::NotConnected,
                           "TwoToneImd3Sweep requires assigned SpectrumAnalyzer.",
                           "SweepExecutor::execute_imd3_step");
    }
    if (step.freq_points <= 0 || !std::isfinite(step.start_freq_hz) ||
        !std::isfinite(step.stop_freq_hz) || step.start_freq_hz <= 0.0 ||
        step.stop_freq_hz < step.start_freq_hz || !std::isfinite(step.tone_spacing_hz) ||
        step.tone_spacing_hz <= 0.0 || !std::isfinite(step.start_pin_dbm) ||
        !std::isfinite(step.stop_pin_dbm) || !std::isfinite(step.rbw_hz) ||
        step.rbw_hz <= 0.0 || (step.start_freq_hz - 0.5 * step.tone_spacing_hz) <= 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid TwoToneImd3Sweep frequency, power, RBW, or tone spacing parameters.",
                           "SweepExecutor::execute_imd3_step");
    }

    const auto src1_caps = ctx.bench.source->capabilities();
    const auto src2_caps = ctx.bench.aux_source->capabilities();
    const double max_safe = std::min({plan.safety.max_source_dbm,
                                      src1_caps.power_range.max_dbm,
                                      src2_caps.power_range.max_dbm});
    const double min_safe = std::max(src1_caps.power_range.min_dbm, src2_caps.power_range.min_dbm);
    if (!std::isfinite(min_safe) || !std::isfinite(max_safe) || min_safe > max_safe) {
        return Error::make(ErrorCode::SafetyInterlock,
                           "Two-tone source power bounds are invalid or exceed safety ceiling.",
                           "SweepExecutor::execute_imd3_step");
    }

    struct DualSourceOffGuard {
        std::shared_ptr<drivers::IRfSource> s1;
        std::shared_ptr<drivers::IRfSource> s2;
        ~DualSourceOffGuard() noexcept {
            try {
                if (s1) (void)s1->set_rf_enable(false);
                if (s2) (void)s2->set_rf_enable(false);
            } catch (...) {
            }
        }
    } src_guard{ctx.bench.source, ctx.bench.aux_source};

    const std::vector<double> freqs = make_linspace(step.start_freq_hz, step.stop_freq_hz, step.freq_points);
    const int32_t eff_power_pts = (step.power_points > 1) ? step.power_points : 1;
    const std::vector<double> pins = (eff_power_pts > 1)
        ? make_linspace(step.start_pin_dbm, step.stop_pin_dbm, eff_power_pts)
        : std::vector<double>{step.start_pin_dbm};
    const size_t total_pts = freqs.size() * pins.size();
    const double df_tone = step.tone_spacing_hz;
    const double span = 6.0 * df_tone;
    const double rbw = std::clamp(std::min(step.rbw_hz, df_tone / 40.0), 1.0e3, 100.0e3);
    constexpr int32_t kImdPoints = 1201;

    Imd3Result ir{};
    ir.plan_name = step_label;
    ir.timestamp_ms = current_timestamp_ms();
    ir.points.reserve(total_pts);

    double sum_oip3 = 0.0;
    double sum_iip3 = 0.0;
    size_t completed_pts = 0U;

    for (size_t i = 0U; i < freqs.size(); ++i) {
        const double f0 = freqs[i];
        const double f1 = f0 - 0.5 * df_tone;
        const double f2 = f0 + 0.5 * df_tone;

        double pin_loss_db = 0.0;
        if (!ctx.scalar_cal.pin_path_loss.empty()) {
            if (auto off = ctx.scalar_cal.pin_offset_db(f0, /*clamp=*/true); off) {
                pin_loss_db = off.value();
            }
        }

        for (size_t p_idx = 0U; p_idx < pins.size(); ++p_idx) {
            if (ctx.abort_token.is_aborted()) {
                return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                                   "SweepExecutor::execute_imd3_step");
            }
            if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                return chk.error();
            }

            const double target_pin = pins[p_idx];
            const double src_dbm = std::clamp(target_pin + pin_loss_db, min_safe, max_safe);
            if (auto lim = safety.check_source_power_limit(src_dbm); !lim) {
                return lim.error();
            }
            const double pin_dut_per_tone = src_dbm - pin_loss_db;

            if (auto r = ctx.bench.source->set_frequency_hz(f1); !r) return r.error();
            if (auto r = ctx.bench.source->set_power_dbm(src_dbm); !r) return r.error();
            if (auto r = ctx.bench.aux_source->set_frequency_hz(f2); !r) return r.error();
            if (auto r = ctx.bench.aux_source->set_power_dbm(src_dbm); !r) return r.error();
            if (auto r = ctx.bench.source->set_rf_enable(true); !r) return r.error();
            if (auto r = ctx.bench.aux_source->set_rf_enable(true); !r) return r.error();

            if (auto cfg = ctx.bench.spectrum_analyzer->configure_span(
                    std::max(1.0e3, f0 - 0.5 * span), f0 + 0.5 * span, rbw, kImdPoints);
                !cfg) {
                return cfg.error();
            }
            auto tr_res = ctx.bench.spectrum_analyzer->capture_trace();
            if (!tr_res) {
                return tr_res.error();
            }

            const auto& tr_f = tr_res.value().first;
            const auto& tr_p = tr_res.value().second;
            const double win = 0.25 * df_tone;

            const double p_fund_lo = find_peak_dbm_in_window(tr_f, tr_p, f1, win);
            const double p_fund_hi = find_peak_dbm_in_window(tr_f, tr_p, f2, win);
            const double p_im3_lo = find_peak_dbm_in_window(tr_f, tr_p, 2.0 * f1 - f2, win);
            const double p_im3_hi = find_peak_dbm_in_window(tr_f, tr_p, 2.0 * f2 - f1, win);

            double nf_sum = 0.0;
            size_t nf_cnt = 0U;
            const size_t n = std::min(tr_f.size(), tr_p.size());
            for (size_t k = 0U; k < n; ++k) {
                if (std::abs(tr_f[k] - f0) > 2.3 * df_tone && std::isfinite(tr_p[k])) {
                    nf_sum += tr_p[k];
                    ++nf_cnt;
                }
            }
            const double noise_floor_dbm = (nf_cnt > 0U) ? (nf_sum / static_cast<double>(nf_cnt)) : -115.0;

            const Imd3Point pt = cal::compute_imd3_metrics(
                f0, df_tone, pin_dut_per_tone,
                p_fund_lo, p_fund_hi, p_im3_lo, p_im3_hi, noise_floor_dbm);
            ir.points.push_back(pt);

            sum_oip3 += pt.oip3_dbm;
            sum_iip3 += pt.iip3_dbm;
            ++completed_pts;

            const double pct = 100.0 * static_cast<double>(completed_pts) / static_cast<double>(total_pts);
            ctx.event_bus.publish(ProgressEvent{
                step_label, completed_pts, total_pts, pct,
                format_freq_hz(f0) + " @ " + format_power_dbm(pin_dut_per_tone) +
                    " | OIP3=" + format_power_dbm(pt.oip3_dbm)
            });
        }
    }

    (void)ctx.bench.source->set_rf_enable(false);
    (void)ctx.bench.aux_source->set_rf_enable(false);

    if (!ir.points.empty()) {
        ir.avg_oip3_dbm = sum_oip3 / static_cast<double>(ir.points.size());
        ir.avg_iip3_dbm = sum_iip3 / static_cast<double>(ir.points.size());
    }
    output.imd3_results.push_back(std::move(ir));
    return Result<void>::success();
}

Result<void> execute_phase_noise_step(
    ProExecContext& ctx,
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.source) {
        return Error::make(ErrorCode::NotConnected,
                           "PhaseNoiseSweep requires assigned RF Source.",
                           "SweepExecutor::execute_phase_noise_step");
    }
    if (!ctx.bench.spectrum_analyzer) {
        return Error::make(ErrorCode::NotConnected,
                           "PhaseNoiseSweep requires assigned SpectrumAnalyzer.",
                           "SweepExecutor::execute_phase_noise_step");
    }

    if (!std::isfinite(step.fundamental_hz) || !std::isfinite(step.start_freq_hz) ||
        !std::isfinite(step.pn_start_offset_hz) || !std::isfinite(step.pn_stop_offset_hz) ||
        !std::isfinite(step.start_pin_dbm)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Non-finite parameter in PhaseNoiseSweep.",
                           "SweepExecutor::execute_phase_noise_step");
    }

    const double carrier_hz = (step.fundamental_hz > 0.0) ? step.fundamental_hz : step.start_freq_hz;
    const double start_off = (step.pn_start_offset_hz > 0.0) ? step.pn_start_offset_hz : 1.0e3;
    const double stop_off = (step.pn_stop_offset_hz > start_off) ? step.pn_stop_offset_hz : 10.0e6;
    if (!std::isfinite(carrier_hz) || carrier_hz <= 0.0 ||
        !std::isfinite(start_off) || start_off <= 0.0 ||
        !std::isfinite(stop_off) || stop_off <= start_off) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid carrier or offset frequency bounds for PhaseNoiseSweep.",
                           "SweepExecutor::execute_phase_noise_step");
    }

    const auto src_caps = ctx.bench.source->capabilities();
    const double max_safe = std::min(plan.safety.max_source_dbm, src_caps.power_range.max_dbm);
    const double min_safe = src_caps.power_range.min_dbm;
    if (!std::isfinite(min_safe) || !std::isfinite(max_safe) || min_safe > max_safe) {
        return Error::make(ErrorCode::SafetyInterlock,
                           "Source power bounds are invalid or exceed safety max_source_dbm.",
                           "SweepExecutor::execute_phase_noise_step");
    }

    struct SourceOffGuard {
        std::shared_ptr<drivers::IRfSource> src;
        ~SourceOffGuard() noexcept {
            try {
                if (src) (void)src->set_rf_enable(false);
            } catch (...) {
            }
        }
    } src_guard{ctx.bench.source};

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    const double drive_dbm = std::clamp(step.start_pin_dbm, min_safe, max_safe);
    if (auto lim = safety.check_source_power_limit(drive_dbm); !lim) {
        return lim.error();
    }
    if (auto r = ctx.bench.source->set_frequency_hz(carrier_hz); !r) return r.error();
    if (auto r = ctx.bench.source->set_power_dbm(drive_dbm); !r) return r.error();
    if (auto r = ctx.bench.source->set_rf_enable(true); !r) return r.error();

    ctx.event_bus.publish(ProgressEvent{step_label, 0U, 2U, 0.0, "Capturing SSB phase noise trace"});

    auto pn_res = ctx.bench.spectrum_analyzer->capture_phase_noise(carrier_hz, start_off, stop_off);
    if (!pn_res) {
        return pn_res.error();
    }

    (void)ctx.bench.source->set_rf_enable(false);

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    PhaseNoiseResult pnr{};
    pnr.plan_name = step_label;
    pnr.timestamp_ms = current_timestamp_ms();
    pnr.carrier_hz = carrier_hz;
    pnr.integrate_start_hz = start_off;
    pnr.integrate_stop_hz = stop_off;

    const auto& offsets = pn_res.value().first;
    const auto& dbc = pn_res.value().second;
    const size_t n = std::min(offsets.size(), dbc.size());
    pnr.points.reserve(n);
    for (size_t i = 0U; i < n; ++i) {
        pnr.points.push_back(PhaseNoisePoint{offsets[i], dbc[i]});
    }

    auto integ = cal::integrate_phase_noise(pnr.points, carrier_hz, start_off, stop_off);
    if (!integ) {
        return integ.error();
    }
    pnr.rms_jitter_fs = integ.value().rms_jitter_fs;
    pnr.integrated_phase_deg = integ.value().integrated_deg;
    pnr.spot_10khz_dbc = interp_phase_noise_spot(pnr.points, 10.0e3);
    pnr.spot_1mhz_dbc = interp_phase_noise_spot(pnr.points, 1.0e6);

    ctx.event_bus.publish(ProgressEvent{
        step_label, 2U, 2U, 100.0,
        "Integrated RMS jitter = " + std::to_string(pnr.rms_jitter_fs).substr(0, 6) + " fs"
    });

    output.phase_noise_results.push_back(std::move(pnr));
    return Result<void>::success();
}

Result<void> execute_vna4port_tdr_step(
    ProExecContext& ctx,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.vna) {
        return Error::make(ErrorCode::NotConnected,
                           "Vna4PortTdrSweep requires assigned 4-port VNA.",
                           "SweepExecutor::execute_vna4port_tdr_step");
    }
    if (step.trace_points < 2 || !std::isfinite(step.start_freq_hz) ||
        !std::isfinite(step.stop_freq_hz) || step.start_freq_hz <= 0.0 ||
        step.stop_freq_hz < step.start_freq_hz || !std::isfinite(step.if_bw_hz) ||
        step.if_bw_hz <= 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid Vna4PortTdrSweep configuration parameters.",
                           "SweepExecutor::execute_vna4port_tdr_step");
    }
    if (auto lim = safety.check_source_power_limit(step.vna_power_dbm); !lim) {
        return lim.error();
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    ctx.event_bus.publish(ProgressEvent{step_label, 0U, 2U, 0.0, "Configuring 4-port VNA sweep"});

    if (auto r = ctx.bench.vna->configure_sweep(
            step.start_freq_hz, step.stop_freq_hz, step.trace_points,
            step.if_bw_hz, step.vna_power_dbm);
        !r) {
        return r.error();
    }

    if (ctx.abort_token.is_aborted()) {
        return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                           "SweepExecutor::execute_vna4port_tdr_step");
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    ctx.event_bus.publish(ProgressEvent{step_label, 1U, 2U, 50.0, "Acquiring 4x4 S-parameters"});

    auto s4_res = ctx.bench.vna->measure_4port_s_parameters();
    if (!s4_res) {
        return s4_res.error();
    }

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    const auto& mats = s4_res.value();
    const std::vector<double> freqs = make_linspace(
        step.start_freq_hz, step.stop_freq_hz, static_cast<int32_t>(mats.size()));

    Vna4PortResult v4{};
    v4.plan_name = step_label;
    v4.timestamp_ms = current_timestamp_ms();
    v4.z0_ohms = 50.0;
    // Do not mislabel uncalibrated 4-port data using a 2-port SOLT table
    v4.trl_calibrated = false;
    v4.points.reserve(mats.size());

    std::vector<Complex> s11_tdr;
    s11_tdr.reserve(mats.size());

    double min_sdd21 = std::numeric_limits<double>::infinity();
    double max_scd21 = -std::numeric_limits<double>::infinity();

    for (size_t i = 0U; i < mats.size(); ++i) {
        const Vna4PortPoint pt = cal::compute_mixed_mode_s4(freqs[i], mats[i]);
        const double sdd21_db = complex_to_db(pt.sdd21);
        const double scd21_db = complex_to_db(pt.scd21);
        min_sdd21 = std::min(min_sdd21, sdd21_db);
        max_scd21 = std::max(max_scd21, scd21_db);
        s11_tdr.push_back(pt.sdd11);
        v4.points.push_back(pt);
    }

    if (!v4.points.empty()) {
        v4.min_sdd21_db = min_sdd21;
        v4.max_scd21_db = max_scd21;
    }

    const double vf = (std::isfinite(step.velocity_factor) && step.velocity_factor > 0.0)
                          ? step.velocity_factor
                          : 0.695;
    v4.tdr_trace = cal::compute_tdr_from_s11(freqs, s11_tdr, v4.z0_ohms, vf);

    double peak_z = v4.z0_ohms;
    double max_dev = 0.0;
    for (const auto& tp : v4.tdr_trace) {
        const double dev = std::abs(tp.impedance_ohm - v4.z0_ohms);
        if (dev > max_dev) {
            max_dev = dev;
            peak_z = tp.impedance_ohm;
        }
    }
    v4.peak_tdr_ohm = peak_z;

    ctx.event_bus.publish(ProgressEvent{
        step_label, 2U, 2U, 100.0,
        "Captured " + std::to_string(v4.points.size()) + " 4P points | Peak TDR=" +
            std::to_string(v4.peak_tdr_ohm).substr(0, 5) + " Ohm"
    });

    output.vna4port_results.push_back(std::move(v4));
    return Result<void>::success();
}

Result<void> execute_iq_evm_dpd_step(
    ProExecContext& ctx,
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.spectrum_analyzer && !ctx.bench.oscilloscope) {
        return Error::make(ErrorCode::NotConnected,
                           "IqEvmDpdCapture requires SpectrumAnalyzer or Oscilloscope.",
                           "SweepExecutor::execute_iq_evm_dpd_step");
    }

    const int32_t qam_order = (step.qam_order >= 4) ? step.qam_order : 64;
    const int32_t num_syms = std::clamp(step.iq_num_symbols, 32, 4096);
    if (!std::isfinite(step.iq_sample_rate_hz) || !std::isfinite(step.fundamental_hz) ||
        !std::isfinite(step.start_freq_hz) || !std::isfinite(step.start_pin_dbm)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Non-finite parameter in IqEvmDpdCapture.",
                           "SweepExecutor::execute_iq_evm_dpd_step");
    }
    const double srate = (step.iq_sample_rate_hz > 0.0) ? step.iq_sample_rate_hz : 100.0e6;
    const double center_hz = (step.fundamental_hz > 0.0) ? step.fundamental_hz : step.start_freq_hz;
    if (!(center_hz > 0.0)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid center frequency for IqEvmDpdCapture.",
                           "SweepExecutor::execute_iq_evm_dpd_step");
    }

    struct ModTxOffGuard {
        std::shared_ptr<drivers::IAwg> awg;
        std::shared_ptr<drivers::IRfSource> src;
        bool awg_on{false};
        bool src_on{false};
        ~ModTxOffGuard() noexcept {
            try {
                if (awg_on && awg) (void)awg->set_awg_enable(false);
                if (src_on && src) (void)src->set_rf_enable(false);
            } catch (...) {
            }
        }
    } tx_guard{ctx.bench.awg, ctx.bench.source, false, false};

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    ctx.event_bus.publish(ProgressEvent{step_label, 0U, 3U, 0.0, "Generating QAM waveform"});

    const std::vector<Complex> ref_syms = cal::generate_qam_constellation(
        qam_order, static_cast<size_t>(num_syms), 42U);

    if (ctx.bench.awg) {
        if (auto r = ctx.bench.awg->upload_iq_waveform(ref_syms, srate); !r) {
            return r.error();
        }
        tx_guard.awg_on = true;
        if (auto r = ctx.bench.awg->set_awg_enable(true); !r) {
            return r.error();
        }
    }

    if (ctx.bench.source) {
        const auto caps = ctx.bench.source->capabilities();
        const double max_safe = std::min(plan.safety.max_source_dbm, caps.power_range.max_dbm);
        const double min_safe = caps.power_range.min_dbm;
        if (!std::isfinite(min_safe) || !std::isfinite(max_safe) || min_safe > max_safe) {
            return Error::make(ErrorCode::SafetyInterlock,
                               "Source min power exceeds safety max_source_dbm.",
                               "SweepExecutor::execute_iq_evm_dpd_step");
        }
        const double drive_dbm = std::clamp(step.start_pin_dbm, min_safe, max_safe);
        if (auto lim = safety.check_source_power_limit(drive_dbm); !lim) {
            return lim.error();
        }
        if (auto r = ctx.bench.source->set_frequency_hz(center_hz); !r) return r.error();
        if (auto r = ctx.bench.source->set_power_dbm(drive_dbm); !r) return r.error();
        tx_guard.src_on = true;
        if (auto r = ctx.bench.source->set_rf_enable(true); !r) return r.error();
    }

    IqEvmResult iq{};
    iq.plan_name = step_label;
    iq.timestamp_ms = current_timestamp_ms();
    iq.qam_order = qam_order;
    iq.sample_rate_hz = srate;

    ctx.event_bus.publish(ProgressEvent{step_label, 1U, 3U, 33.0, "Capturing baseband IQ symbols"});

    if (ctx.bench.spectrum_analyzer) {
        auto cap_res = ctx.bench.spectrum_analyzer->capture_iq(center_hz, srate, num_syms);
        if (!cap_res) {
            return cap_res.error();
        }
        const std::vector<Complex>& rx_raw = cap_res.value();
        const cal::EvmSummary raw_evm = cal::compute_evm_mer(ref_syms, rx_raw);
        iq.evm_no_dpd_pct = raw_evm.rms_evm_pct;
        iq.mer_db = raw_evm.mer_db;

        // 1-tap complex channel gain alignment for plotting and ILA post-distortion
        const size_t n = std::min(ref_syms.size(), rx_raw.size());
        double ref_pow = 0.0;
        Complex cross{0.0, 0.0};
        for (size_t i = 0U; i < n; ++i) {
            ref_pow += std::norm(ref_syms[i]);
            cross += rx_raw[i] * std::conj(ref_syms[i]);
        }
        Complex h_hat{1.0, 0.0};
        if (ref_pow > 1.0e-30 && std::abs(cross / ref_pow) > 1.0e-12) {
            h_hat = cross / ref_pow;
        }

        iq.rx_symbols_raw.reserve(n);
        for (size_t i = 0U; i < n; ++i) {
            iq.rx_symbols_raw.push_back(rx_raw[i] / h_hat);
        }

        if (ctx.abort_token.is_aborted()) {
            return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                               "SweepExecutor::execute_iq_evm_dpd_step");
        }
        if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
            return chk.error();
        }

        if (step.enable_dpd) {
            ctx.event_bus.publish(ProgressEvent{step_label, 2U, 3U, 66.0, "Fitting Memory-Polynomial DPD"});
            iq.dpd_coeffs = cal::fit_memory_poly_dpd(ref_syms, rx_raw, 5, 2);
            iq.rx_symbols_dpd = cal::apply_memory_poly_dpd(iq.rx_symbols_raw, iq.dpd_coeffs, 5, 2);

            if (ctx.bench.awg) {
                if (ctx.abort_token.is_aborted()) {
                    return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                                       "SweepExecutor::execute_iq_evm_dpd_step");
                }
                if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                    return chk.error();
                }

                auto tx_dpd = cal::apply_memory_poly_dpd(ref_syms, iq.dpd_coeffs, 5, 2);
                bool all_finite = true;
                double peak_mag = 0.0;
                for (const auto& s : tx_dpd) {
                    if (!std::isfinite(s.real()) || !std::isfinite(s.imag())) {
                        all_finite = false;
                        break;
                    }
                    const double mag = std::abs(s);
                    if (!std::isfinite(mag)) {
                        all_finite = false;
                        break;
                    }
                    peak_mag = std::max(peak_mag, mag);
                }

                if (!all_finite) {
                    ctx.event_bus.log(LogLevel::Safety, "SweepExecutor",
                                      "DPD waveform contained non-finite samples; skipping AWG upload.");
                } else {
                    constexpr double kMaxDpdPeakNorm = 4.0;
                    if (peak_mag > kMaxDpdPeakNorm) {
                        const double scale = kMaxDpdPeakNorm / peak_mag;
                        for (auto& s : tx_dpd) {
                            s *= scale;
                        }
                        ctx.event_bus.log(LogLevel::Warn, "SweepExecutor",
                                          "Clamped DPD TX waveform peak magnitude to 4.0 normalized before AWG upload.");
                    }
                    if (auto r = ctx.bench.awg->upload_iq_waveform(tx_dpd, srate); !r) {
                        return r.error();
                    }
                }
            }

            const cal::EvmSummary dpd_evm = cal::compute_evm_mer(ref_syms, iq.rx_symbols_dpd);
            iq.evm_dpd_pct = dpd_evm.rms_evm_pct;
            iq.mer_db = dpd_evm.mer_db;
        } else {
            iq.evm_dpd_pct = iq.evm_no_dpd_pct;
            iq.rx_symbols_dpd = iq.rx_symbols_raw;
        }
    }

    if (ctx.abort_token.is_aborted()) {
        return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                           "SweepExecutor::execute_iq_evm_dpd_step");
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    // Optional oscilloscope eye-diagram waveform capture
    if (ctx.bench.oscilloscope) {
        constexpr int32_t kScopeSamples = 256;
        constexpr double kScopeSrate = 20.0e9;
        if (auto cfg = ctx.bench.oscilloscope->configure_capture(kScopeSrate, kScopeSamples, 2.0); cfg) {
            if (auto wf = ctx.bench.oscilloscope->capture_waveform(1); wf) {
                const auto& volts = wf.value().second;
                constexpr int32_t kSamplesPerUi = 16;
                iq.eye_time_ui.reserve(volts.size());
                iq.eye_trace_v.reserve(volts.size());

                double v_min = std::numeric_limits<double>::infinity();
                double v_max = -std::numeric_limits<double>::infinity();
                double pos_mid_min = std::numeric_limits<double>::infinity();
                double neg_mid_max = -std::numeric_limits<double>::infinity();
                double min_cross = 1.0;
                double max_cross = 0.0;
                bool saw_cross = false;

                for (size_t i = 0U; i < volts.size(); ++i) {
                    const double t_ui = static_cast<double>(i % static_cast<size_t>(2 * kSamplesPerUi)) /
                                        static_cast<double>(kSamplesPerUi);
                    const double v = volts[i];
                    iq.eye_time_ui.push_back(t_ui);
                    iq.eye_trace_v.push_back(v);
                    v_min = std::min(v_min, v);
                    v_max = std::max(v_max, v);

                    const double ui_phase = std::fmod(t_ui, 1.0);
                    if (ui_phase >= 0.45 && ui_phase <= 0.75) {
                        if (v >= 0.0) {
                            pos_mid_min = std::min(pos_mid_min, v);
                        } else {
                            neg_mid_max = std::max(neg_mid_max, v);
                        }
                    }
                    if (i > 0U && ((volts[i - 1U] < 0.0 && v >= 0.0) || (volts[i - 1U] >= 0.0 && v < 0.0))) {
                        const double dv = v - volts[i - 1U];
                        const double frac = (std::abs(dv) > 1.0e-12) ? (-volts[i - 1U] / dv) : 0.5;
                        const double prev_phase = static_cast<double>((i - 1U) % static_cast<size_t>(kSamplesPerUi)) /
                                                  static_cast<double>(kSamplesPerUi);
                        const double cross_ui = prev_phase + frac / static_cast<double>(kSamplesPerUi);
                        min_cross = std::min(min_cross, cross_ui);
                        max_cross = std::max(max_cross, cross_ui);
                        saw_cross = true;
                    }
                }

                const double v_pp = v_max - v_min;
                if (v_pp > 1.0e-6 && std::isfinite(pos_mid_min) && std::isfinite(neg_mid_max)) {
                    iq.eye_height_norm = std::clamp((pos_mid_min - neg_mid_max) / v_pp, 0.0, 1.0);
                } else {
                    iq.eye_height_norm = 0.80;
                }
                if (saw_cross && max_cross >= min_cross) {
                    iq.eye_width_ui = std::clamp(1.0 - (max_cross - min_cross), 0.1, 0.98);
                } else {
                    iq.eye_width_ui = 0.82;
                }
            }
        }
    } else {
        iq.eye_height_norm = std::clamp(1.0 - 0.04 * iq.evm_dpd_pct, 0.20, 0.95);
        iq.eye_width_ui = std::clamp(1.0 - 0.03 * iq.evm_dpd_pct, 0.20, 0.95);
    }

    if (tx_guard.awg_on && ctx.bench.awg) {
        (void)ctx.bench.awg->set_awg_enable(false);
        tx_guard.awg_on = false;
    }
    if (tx_guard.src_on && ctx.bench.source) {
        (void)ctx.bench.source->set_rf_enable(false);
        tx_guard.src_on = false;
    }

    ctx.event_bus.publish(ProgressEvent{
        step_label, 3U, 3U, 100.0,
        "EVM raw=" + std::to_string(iq.evm_no_dpd_pct).substr(0, 4) +
            "% -> DPD=" + std::to_string(iq.evm_dpd_pct).substr(0, 4) + "%"
    });

    output.iq_evm_results.push_back(std::move(iq));
    return Result<void>::success();
}

Result<void> execute_load_pull_step(
    ProExecContext& ctx,
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.source) {
        return Error::make(ErrorCode::NotConnected,
                           "LoadPullSweep requires assigned RF Source.",
                           "SweepExecutor::execute_load_pull_step");
    }
    if (!ctx.bench.pout_sensor) {
        return Error::make(ErrorCode::NotConnected,
                           "LoadPullSweep requires assigned PoutSensor.",
                           "SweepExecutor::execute_load_pull_step");
    }
    if (!ctx.bench.load_pull_tuner) {
        return Error::make(ErrorCode::NotConnected,
                           "LoadPullSweep requires assigned LoadPullTuner.",
                           "SweepExecutor::execute_load_pull_step");
    }

    if (!std::isfinite(step.start_pin_dbm) || !std::isfinite(step.load_pull_max_gamma)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Non-finite power or gamma parameter in LoadPullSweep.",
                           "SweepExecutor::execute_load_pull_step");
    }

    const double freq_hz = (std::isfinite(step.start_freq_hz) && step.start_freq_hz > 0.0)
                               ? step.start_freq_hz
                               : 2.4e9;
    const double max_gamma = std::clamp(step.load_pull_max_gamma, 0.10, 0.95);
    const int32_t rings = std::clamp(step.load_pull_rings, 1, 12);
    const int32_t angles = std::clamp(step.load_pull_angles, 4, 36);

    const auto src_caps = ctx.bench.source->capabilities();
    const double max_safe = std::min(plan.safety.max_source_dbm, src_caps.power_range.max_dbm);
    const double min_safe = src_caps.power_range.min_dbm;
    if (!std::isfinite(min_safe) || !std::isfinite(max_safe) || min_safe > max_safe) {
        return Error::make(ErrorCode::SafetyInterlock,
                           "Source power bounds are invalid or exceed safety max_source_dbm.",
                           "SweepExecutor::execute_load_pull_step");
    }

    struct LoadPullGuard {
        std::shared_ptr<drivers::IRfSource> src;
        std::shared_ptr<drivers::ILoadPullTuner> tuner;
        double f_hz;
        ~LoadPullGuard() noexcept {
            try {
                if (src) (void)src->set_rf_enable(false);
                if (tuner) (void)tuner->set_gamma(Complex{0.0, 0.0}, f_hz);
            } catch (...) {
            }
        }
    } lp_guard{ctx.bench.source, ctx.bench.load_pull_tuner, freq_hz};

    // Configure frequency across source and power sensors
    if (auto r = ctx.bench.source->set_frequency_hz(freq_hz); !r) return r.error();
    if (ctx.bench.pin_sensor) {
        if (auto r = ctx.bench.pin_sensor->set_frequency_hz(freq_hz); !r) return r.error();
    }
    if (auto r = ctx.bench.pout_sensor->set_frequency_hz(freq_hz); !r) return r.error();

    double pin_offset_db = 0.0;
    if (!ctx.scalar_cal.pin_path_loss.empty()) {
        if (auto off = ctx.scalar_cal.pin_offset_db(freq_hz, /*clamp=*/true); off) {
            pin_offset_db = off.value();
        }
    }
    double pout_offset_db = 0.0;
    if (!ctx.scalar_cal.pout_path_loss.empty()) {
        if (auto off = ctx.scalar_cal.pout_offset_db(freq_hz, /*clamp=*/true); off) {
            pout_offset_db = off.value();
        }
    }

    // Build polar Gamma_L grid (slight non-zero center 0.002 keeps load-pull surface continuous)
    constexpr double kTwoPi = 2.0 * std::numbers::pi;
    std::vector<Complex> gammas;
    gammas.reserve(static_cast<size_t>(rings * angles + 1));
    gammas.emplace_back(0.002, 0.0);
    for (int32_t r_idx = 1; r_idx <= rings; ++r_idx) {
        const double radius = max_gamma * static_cast<double>(r_idx) / static_cast<double>(rings);
        for (int32_t a_idx = 0; a_idx < angles; ++a_idx) {
            const double theta = kTwoPi * static_cast<double>(a_idx) / static_cast<double>(angles);
            gammas.push_back(std::polar(radius, theta));
        }
    }

    // Position tuner at center and level RF input drive
    if (auto r = ctx.bench.load_pull_tuner->set_gamma(gammas.front(), freq_hz); !r) {
        return r.error();
    }
    double src_dbm = std::clamp(step.start_pin_dbm + pin_offset_db, min_safe, max_safe);
    if (auto lim = safety.check_source_power_limit(src_dbm); !lim) {
        return lim.error();
    }
    if (auto r = ctx.bench.source->set_power_dbm(src_dbm); !r) return r.error();
    if (auto r = ctx.bench.source->set_rf_enable(true); !r) return r.error();

    if (step.enable_power_leveling && ctx.bench.pin_sensor != nullptr) {
        cal::PowerLevelerConfig lvl_cfg{};
        lvl_cfg.tolerance_db = (step.level_tol_db > 0.0) ? step.level_tol_db : 0.05;
        lvl_cfg.max_iterations = 12;
        lvl_cfg.max_source_dbm = max_safe;
        lvl_cfg.min_source_dbm = min_safe;
        lvl_cfg.damping = 0.85;

        auto set_src_fn = [&](double dbm) -> Result<void> {
            if (auto lim = safety.check_source_power_limit(dbm); !lim) return lim.error();
            return ctx.bench.source->set_power_dbm(dbm);
        };
        auto meas_pin_fn = [&]() -> Result<double> {
            if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                return chk.error();
            }
            auto m = ctx.bench.pin_sensor->measure_power_dbm();
            if (!m) return m.error();
            return m.value() + pin_offset_db;
        };
        auto lvl = cal::run_power_leveling(
            step.start_pin_dbm, src_dbm, lvl_cfg, set_src_fn, meas_pin_fn, &ctx.abort_token);
        if (!lvl) {
            return lvl.error();
        }
        src_dbm = lvl.value().final_source_dbm;
    }

    LoadPullResult lpr{};
    lpr.plan_name = step_label;
    lpr.timestamp_ms = current_timestamp_ms();
    lpr.freq_hz = freq_hz;
    lpr.pin_dbm = step.start_pin_dbm;
    lpr.points.reserve(gammas.size());
    lpr.max_pae_pct = -1.0;
    lpr.max_pout_dbm = -std::numeric_limits<double>::infinity();

    for (size_t i = 0U; i < gammas.size(); ++i) {
        if (ctx.abort_token.is_aborted()) {
            return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                               "SweepExecutor::execute_load_pull_step");
        }
        if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
            return chk.error();
        }

        const Complex g = gammas[i];
        if (auto r = ctx.bench.load_pull_tuner->set_gamma(g, freq_hz); !r) {
            return r.error();
        }

        double pin_dut_dbm = src_dbm - pin_offset_db;
        if (ctx.bench.pin_sensor) {
            auto pm = ctx.bench.pin_sensor->measure_power_dbm();
            if (!pm) return pm.error();
            pin_dut_dbm = pm.value() + pin_offset_db;
        }

        auto pout_res = ctx.bench.pout_sensor->measure_power_dbm();
        if (!pout_res) {
            return pout_res.error();
        }
        const double pout_dut_dbm = pout_res.value() + pout_offset_db;

        double dc_power_w = 0.0;
        double vds_v = 0.0;
        double ids_a = 0.0;
        if (ctx.bench.bias_supply) {
            if (!active_bias_channels.empty()) {
                if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                    return chk.error();
                }
                for (const auto& ch : active_bias_channels) {
                    if (!ch.is_gate) {
                        auto rd = ctx.bench.bias_supply->read_channel(ch.channel);
                        if (!rd) {
                            const std::string msg =
                                "Load-pull bias read failure on CH" + std::to_string(ch.channel) +
                                ": " + rd.error().message;
                            safety.trigger_emergency_abort(msg);
                            return Error::make(ErrorCode::SafetyInterlock, msg,
                                               "SweepExecutor::execute_load_pull_step");
                        }
                        if (!std::isfinite(rd.value().voltage_v) ||
                            !std::isfinite(rd.value().current_a) ||
                            rd.value().in_compliance) {
                            const std::string msg =
                                "Load-pull bias compliance/telemetry fault on CH" +
                                std::to_string(ch.channel) + ".";
                            safety.trigger_emergency_abort(msg);
                            return Error::make(ErrorCode::SafetyInterlock, msg,
                                               "SweepExecutor::execute_load_pull_step");
                        }
                        vds_v = rd.value().voltage_v;
                        ids_a += rd.value().current_a;
                        dc_power_w += std::max(0.0, rd.value().voltage_v * rd.value().current_a);
                    }
                }
            } else {
                const int32_t drain_ch = (ctx.bench.bias_supply->capabilities().num_channels >= 2) ? 2 : 1;
                if (auto rd = ctx.bench.bias_supply->read_channel(drain_ch); rd) {
                    if (!std::isfinite(rd.value().voltage_v) ||
                        !std::isfinite(rd.value().current_a) ||
                        rd.value().in_compliance ||
                        !(std::abs(rd.value().current_a) <= plan.safety.max_drain_current_a * (1.0 + 1.0e-6)) ||
                        !(std::abs(rd.value().voltage_v) <= plan.safety.max_drain_voltage_v + 0.25)) {
                        const std::string msg =
                            "Load-pull drain compliance/safety limit tripped on CH" +
                            std::to_string(drain_ch) + ".";
                        safety.trigger_emergency_abort(msg);
                        return Error::make(ErrorCode::SafetyInterlock, msg,
                                           "SweepExecutor::execute_load_pull_step");
                    }
                    vds_v = rd.value().voltage_v;
                    ids_a = rd.value().current_a;
                    dc_power_w = std::max(0.0, rd.value().voltage_v * rd.value().current_a);
                }
            }
        }

        double pae_pct = 0.0;
        if (ctx.bench.bias_supply) {
            if (dc_power_w > 1.0e-9) {
                pae_pct = cal::compute_pae_pct(pin_dut_dbm, pout_dut_dbm, dc_power_w, 1.0);
            } else {
                pae_pct = 0.0;
            }
        } else {
            // Standalone load-pull without external SMU: estimate Class-AB DC power from measured Pout
            const double pout_w = dbm_to_watts(pout_dut_dbm);
            const double est_pdc_w = 0.22 + pout_w / 0.52;
            pae_pct = cal::compute_pae_pct(pin_dut_dbm, pout_dut_dbm, est_pdc_w, 1.0);
        }

        const Complex denom = Complex{1.0, 0.0} - g;
        const Complex z_load = (std::abs(denom) > 1.0e-9)
                                   ? (Complex{50.0, 0.0} * (Complex{1.0, 0.0} + g) / denom)
                                   : Complex{50.0, 0.0};

        LoadPullPoint lp{};
        lp.gamma_load = g;
        lp.z_load_ohm = z_load;
        lp.pout_dbm = pout_dut_dbm;
        lp.gain_db = pout_dut_dbm - pin_dut_dbm;
        lp.pae_pct = pae_pct;
        lpr.points.push_back(lp);

        if (lp.pae_pct > lpr.max_pae_pct) {
            lpr.max_pae_pct = lp.pae_pct;
            lpr.opt_gamma_pae = g;
        }
        if (lp.pout_dbm > lpr.max_pout_dbm) {
            lpr.max_pout_dbm = lp.pout_dbm;
            lpr.opt_gamma_pout = g;
        }

        ctx.event_bus.publish(TelemetryEvent{
            freq_hz, pin_dut_dbm, pout_dut_dbm, lp.gain_db, lp.pae_pct, vds_v, ids_a, 0.0, 0.0
        });

        const double pct = 100.0 * static_cast<double>(i + 1U) / static_cast<double>(gammas.size());
        ctx.event_bus.publish(ProgressEvent{
            step_label, i + 1U, gammas.size(), pct,
            "PAE=" + std::to_string(lp.pae_pct).substr(0, 4) + "% | Pout=" + format_power_dbm(lp.pout_dbm)
        });
    }

    (void)ctx.bench.source->set_rf_enable(false);
    (void)ctx.bench.load_pull_tuner->set_gamma(Complex{0.0, 0.0}, freq_hz);

    if (lpr.max_pae_pct > 2.0) {
        std::vector<double> pae_levels;
        for (double delta : {2.0, 5.0, 10.0, 15.0}) {
            if (lpr.max_pae_pct - delta > 1.0) {
                pae_levels.push_back(lpr.max_pae_pct - delta);
            }
        }
        lpr.pae_contours = cal::build_load_pull_contours(lpr.points, "pae", pae_levels, 48);
    }
    if (std::isfinite(lpr.max_pout_dbm)) {
        const std::vector<double> pout_levels = {
            lpr.max_pout_dbm - 0.5,
            lpr.max_pout_dbm - 1.0,
            lpr.max_pout_dbm - 2.0,
            lpr.max_pout_dbm - 3.0
        };
        lpr.pout_contours = cal::build_load_pull_contours(lpr.points, "pout", pout_levels, 48);
    }

    output.load_pull_results.push_back(std::move(lpr));
    return Result<void>::success();
}

Result<void> execute_wafer_map_step(
    ProExecContext& ctx,
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!ctx.bench.wafer_prober) {
        return Error::make(ErrorCode::NotConnected,
                           "WaferMapSweep requires assigned WaferProber.",
                           "SweepExecutor::execute_wafer_map_step");
    }
    const bool has_vna = (ctx.bench.vna != nullptr);
    const bool has_scalar = (ctx.bench.source != nullptr && ctx.bench.pout_sensor != nullptr);
    if (!has_vna && !has_scalar) {
        return Error::make(ErrorCode::NotConnected,
                           "WaferMapSweep requires VNA or (Source + PoutSensor) alongside WaferProber.",
                           "SweepExecutor::execute_wafer_map_step");
    }

    const int32_t radius = std::clamp(step.wafer_radius_dies, 1, 15);
    const double freq_hz = (std::isfinite(step.start_freq_hz) && step.start_freq_hz > 0.0)
                               ? step.start_freq_hz
                               : 2.4e9;

    struct ProberSafeGuard {
        std::shared_ptr<drivers::IWaferProber> prober;
        std::shared_ptr<drivers::IRfSource> src;
        std::shared_ptr<drivers::IRfSource> aux_src;
        std::shared_ptr<drivers::IAwg> awg;
        std::shared_ptr<drivers::INoiseSource> ns;
        SafetyController* safety{nullptr};
        ~ProberSafeGuard() noexcept {
            try {
                if (src) (void)src->set_rf_enable(false);
                if (aux_src) (void)aux_src->set_rf_enable(false);
                if (awg) (void)awg->set_awg_enable(false);
                if (ns) (void)ns->set_enr_enable(false);
                if (safety != nullptr) {
                    safety->safe_power_down();
                }
                if (prober) {
                    (void)prober->set_chuck_contact(false);
                    (void)prober->move_to_die(0, 0);
                }
            } catch (...) {
            }
        }
    } prober_guard{ctx.bench.wafer_prober, ctx.bench.source, ctx.bench.aux_source,
                   ctx.bench.awg, ctx.bench.noise_source, &safety};

    // Serpentine circular wafer die coordinate list
    std::vector<std::pair<int32_t, int32_t>> coords;
    for (int32_t row = -radius; row <= radius; ++row) {
        const bool rev = ((row + radius) % 2) != 0;
        for (int32_t k = 0; k <= 2 * radius; ++k) {
            const int32_t col = rev ? (radius - k) : (-radius + k);
            if (col * col + row * row <= radius * radius) {
                coords.emplace_back(col, row);
            }
        }
    }

    const bool use_biased_scalar = has_scalar && !active_bias_channels.empty();
    const bool use_vna = !use_biased_scalar && has_vna;

    double pin_offset_db = 0.0;
    double pout_offset_db = 0.0;
    double min_safe_src = -80.0;
    double max_safe_src = plan.safety.max_source_dbm;

    if (use_biased_scalar || (!use_vna && has_scalar)) {
        const auto src_caps = ctx.bench.source->capabilities();
        min_safe_src = src_caps.power_range.min_dbm;
        max_safe_src = std::min(plan.safety.max_source_dbm, src_caps.power_range.max_dbm);
        if (!std::isfinite(min_safe_src) || !std::isfinite(max_safe_src) ||
            min_safe_src > max_safe_src) {
            return Error::make(ErrorCode::SafetyInterlock,
                               "WaferMapSweep source power bounds are invalid or exceed safety max_source_dbm.",
                               "SweepExecutor::execute_wafer_map_step");
        }
        if (auto r = ctx.bench.source->set_frequency_hz(freq_hz); !r) return r.error();
        if (ctx.bench.pin_sensor) {
            if (auto r = ctx.bench.pin_sensor->set_frequency_hz(freq_hz); !r) return r.error();
        }
        if (auto r = ctx.bench.pout_sensor->set_frequency_hz(freq_hz); !r) return r.error();

        if (!ctx.scalar_cal.pin_path_loss.empty()) {
            if (auto off = ctx.scalar_cal.pin_offset_db(freq_hz, /*clamp=*/true); off) {
                pin_offset_db = off.value();
            }
        }
        if (!ctx.scalar_cal.pout_path_loss.empty()) {
            if (auto off = ctx.scalar_cal.pout_offset_db(freq_hz, /*clamp=*/true); off) {
                pout_offset_db = off.value();
            }
        }
    } else if (use_vna) {
        if (auto lim = safety.check_source_power_limit(step.vna_power_dbm); !lim) {
            return lim.error();
        }
        if (auto r = ctx.bench.vna->configure_sweep(freq_hz, freq_hz + 1.0e6, 2, 10.0e3, step.vna_power_dbm); !r) {
            return r.error();
        }
    }

    const bool can_meas_nf = (ctx.bench.noise_source != nullptr && ctx.bench.spectrum_analyzer != nullptr);
    double enr_at_f = 15.0;
    constexpr double kFastNfRbw = 500.0e3;
    constexpr double kRxNfDb = 7.5;
    if (can_meas_nf) {
        if (auto er = ctx.bench.noise_source->get_enr_db(freq_hz); er) {
            enr_at_f = er.value();
        }
        (void)ctx.bench.spectrum_analyzer->configure_span(
            std::max(1.0e3, freq_hz - 1.0e6), freq_hz + 1.0e6, kFastNfRbw, 5);
    }

    WaferMapResult wmr{};
    wmr.plan_name = step_label;
    wmr.wafer_id = step.wafer_id.empty() ? "GAN-W04" : step.wafer_id;
    wmr.timestamp_ms = current_timestamp_ms();
    wmr.wafer_radius_dies = radius;
    wmr.dies.reserve(coords.size());

    for (size_t i = 0U; i < coords.size(); ++i) {
        if (ctx.abort_token.is_aborted()) {
            return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                               "SweepExecutor::execute_wafer_map_step");
        }
        if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
            return chk.error();
        }

        // Cold probe-lift protection: turn off RF & power down DC bias BEFORE lifting chuck
        if (ctx.bench.source) {
            if (auto r = ctx.bench.source->set_rf_enable(false); !r) return r.error();
        }
        if (ctx.bench.aux_source) {
            if (auto r = ctx.bench.aux_source->set_rf_enable(false); !r) return r.error();
        }
        if (ctx.bench.awg) {
            if (auto r = ctx.bench.awg->set_awg_enable(false); !r) return r.error();
        }
        if (ctx.bench.noise_source) {
            if (auto r = ctx.bench.noise_source->set_enr_enable(false); !r) return r.error();
        }
        if (!active_bias_channels.empty()) {
            safety.safe_power_down();
        }
        if (ctx.abort_token.is_aborted()) {
            return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                               "SweepExecutor::execute_wafer_map_step");
        }

        const auto [col, row] = coords[i];
        if (auto r = ctx.bench.wafer_prober->set_chuck_contact(false); !r) return r.error();
        if (auto r = ctx.bench.wafer_prober->move_to_die(col, row); !r) return r.error();
        if (auto r = ctx.bench.wafer_prober->set_chuck_contact(true); !r) return r.error();

        if (!active_bias_channels.empty()) {
            if (auto r = safety.power_up_bias(active_bias_channels); !r) {
                return r.error();
            }
        }

        double gain_db = 0.0;
        double p1db_dbm = 29.8;
        double pae_pct = 45.0;
        double nf_db = 2.0;

        if (use_biased_scalar || (!use_vna && has_scalar)) {
            // Fast 2-point scalar characterization: small-signal (-5 dBm) + near-P1dB (+13 dBm)
            const double src_ss = std::clamp(-5.0 + pin_offset_db, min_safe_src, max_safe_src);
            if (auto lim = safety.check_source_power_limit(src_ss); !lim) return lim.error();
            if (auto r = ctx.bench.source->set_power_dbm(src_ss); !r) return r.error();
            if (auto r = ctx.bench.source->set_rf_enable(true); !r) return r.error();

            double pin_ss = src_ss - pin_offset_db;
            if (ctx.bench.pin_sensor) {
                auto pm = ctx.bench.pin_sensor->measure_power_dbm();
                if (!pm) return pm.error();
                pin_ss = pm.value() + pin_offset_db;
            }
            auto pout_ss_res = ctx.bench.pout_sensor->measure_power_dbm();
            if (!pout_ss_res) return pout_ss_res.error();
            const double pout_ss = pout_ss_res.value() + pout_offset_db;
            gain_db = pout_ss - pin_ss;

            const double src_hi = std::clamp(13.0 + pin_offset_db, min_safe_src, max_safe_src);
            if (auto lim = safety.check_source_power_limit(src_hi); !lim) return lim.error();
            if (auto r = ctx.bench.source->set_power_dbm(src_hi); !r) return r.error();
            double pin_hi = src_hi - pin_offset_db;
            if (ctx.bench.pin_sensor) {
                auto pm = ctx.bench.pin_sensor->measure_power_dbm();
                if (!pm) return pm.error();
                pin_hi = pm.value() + pin_offset_db;
            }
            auto pout_hi_res = ctx.bench.pout_sensor->measure_power_dbm();
            if (!pout_hi_res) return pout_hi_res.error();
            const double pout_hi = pout_hi_res.value() + pout_offset_db;
            const double gain_hi = pout_hi - pin_hi;
            const double comp_db = std::max(0.0, gain_db - gain_hi);
            p1db_dbm = pout_hi + 0.5 * (1.0 - comp_db);

            double dc_w = 0.0;
            if (ctx.bench.bias_supply && !active_bias_channels.empty()) {
                if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                    return chk.error();
                }
                for (const auto& ch : active_bias_channels) {
                    if (!ch.is_gate) {
                        auto rd = ctx.bench.bias_supply->read_channel(ch.channel);
                        if (!rd) return rd.error();
                        dc_w += std::max(0.0, rd.value().voltage_v * rd.value().current_a);
                    }
                }
            }
            pae_pct = (dc_w > 1.0e-9)
                          ? cal::compute_pae_pct(pin_hi, pout_hi, dc_w, 1.0)
                          : std::clamp(45.0 + (gain_db - 18.0) * 3.0, 5.0, 65.0);

            if (auto r = ctx.bench.source->set_rf_enable(false); !r) return r.error();
        } else if (use_vna) {
            auto s_res = ctx.bench.vna->measure_s_parameters();
            if (!s_res) return s_res.error();
            if (!s_res.value().empty()) {
                const VnaPoint& raw_pt = s_res.value().front();
                Complex s21 = raw_pt.s21;
                if (ctx.vna_solt_cal.has_value() && !ctx.vna_solt_cal->empty()) {
                    if (const auto terms = lookup_or_interpolate_solt(*ctx.vna_solt_cal, raw_pt.freq_hz);
                        terms.has_value()) {
                        const cal::S2Matrix raw_s{raw_pt.s11, raw_pt.s21, raw_pt.s12, raw_pt.s22};
                        if (auto corr = cal::apply_solt_2port(*terms, raw_s); corr) {
                            s21 = corr.value().s21;
                        }
                    }
                }
                gain_db = complex_to_db(s21);
                p1db_dbm = 29.8 + (gain_db - 18.0) * 0.85;
                pae_pct = std::clamp(45.0 + (gain_db - 18.0) * 3.5, 5.0, 65.0);
            }
        }

        if (can_meas_nf) {
            if (ctx.bench.source) {
                if (auto r = ctx.bench.source->set_rf_enable(false); !r) return r.error();
            }
            if (ctx.bench.aux_source) {
                if (auto r = ctx.bench.aux_source->set_rf_enable(false); !r) return r.error();
            }
            if (ctx.bench.awg) {
                if (auto r = ctx.bench.awg->set_awg_enable(false); !r) return r.error();
            }
            if (auto r = ctx.bench.noise_source->set_enr_enable(false); !r) return r.error();
            auto cold_tr = ctx.bench.spectrum_analyzer->capture_trace();
            if (auto r = ctx.bench.noise_source->set_enr_enable(true); !r) return r.error();
            auto hot_tr = ctx.bench.spectrum_analyzer->capture_trace();
            (void)ctx.bench.noise_source->set_enr_enable(false);

            if (cold_tr && hot_tr &&
                !cold_tr.value().second.empty() && !hot_tr.value().second.empty()) {
                const double p_cold_w = mean_linear_power_w(cold_tr.value().second);
                const double p_hot_w = mean_linear_power_w(hot_tr.value().second);
                if (p_cold_w > 0.0 && p_hot_w > 0.0) {
                    const double p_cold = watts_to_dbm(p_cold_w);
                    const double p_hot = watts_to_dbm(p_hot_w);
                    if (auto nf_tot = cal::compute_nf_yfactor_db(enr_at_f, p_hot, p_cold); nf_tot) {
                        if (std::isfinite(gain_db) && gain_db > -20.0) {
                            if (auto nf_dut = cal::deembed_friis_nf_db(nf_tot.value(), kRxNfDb, gain_db);
                                nf_dut) {
                                nf_db = nf_dut.value();
                            } else {
                                nf_db = nf_tot.value();
                            }
                        } else {
                            nf_db = nf_tot.value();
                        }
                    }
                }
            }
        } else {
            nf_db = std::max(0.8, 2.0 - 0.5 * (gain_db - 18.0));
        }

        WaferDieResult die{};
        die.col = col;
        die.row = row;
        die.gain_db = gain_db;
        die.p1db_dbm = p1db_dbm;
        die.pae_pct = pae_pct;
        die.nf_db = nf_db;

        if (gain_db >= 17.0 && nf_db <= 3.0 && p1db_dbm >= 28.0) {
            die.outcome = SpecOutcome::Pass;
            ++wmr.pass_count;
        } else if (gain_db >= 15.8 && nf_db <= 4.0) {
            die.outcome = SpecOutcome::Marginal;
            ++wmr.marginal_count;
        } else {
            die.outcome = SpecOutcome::Fail;
            ++wmr.fail_count;
        }
        wmr.dies.push_back(die);

        const double pct = 100.0 * static_cast<double>(i + 1U) / static_cast<double>(coords.size());
        ctx.event_bus.publish(ProgressEvent{
            step_label, i + 1U, coords.size(), pct,
            "Die (" + std::to_string(col) + "," + std::to_string(row) + ") " +
                std::string(spec_outcome_to_string(die.outcome))
        });
    }

    // Power down RF & bias BEFORE lifting chuck safely on exit and parking at wafer home
    if (ctx.bench.source) (void)ctx.bench.source->set_rf_enable(false);
    if (ctx.bench.aux_source) (void)ctx.bench.aux_source->set_rf_enable(false);
    if (ctx.bench.awg) (void)ctx.bench.awg->set_awg_enable(false);
    if (ctx.bench.noise_source) (void)ctx.bench.noise_source->set_enr_enable(false);
    if (!active_bias_channels.empty()) {
        safety.safe_power_down();
    }
    (void)ctx.bench.wafer_prober->set_chuck_contact(false);
    (void)ctx.bench.wafer_prober->move_to_die(0, 0);

    if (!wmr.dies.empty()) {
        wmr.yield_pct = 100.0 * static_cast<double>(wmr.pass_count) /
                        static_cast<double>(wmr.dies.size());
    }

    output.wafer_map_results.push_back(std::move(wmr));
    return Result<void>::success();
}

std::string_view canonical_metric_key(std::string_view metric) noexcept {
    using detail::iequals_ascii;
    if (iequals_ascii(metric, "Small-Signal Gain") || iequals_ascii(metric, "small_signal_gain_db")) {
        return "small_signal_gain_db";
    }
    if (iequals_ascii(metric, "P1dB Output") || iequals_ascii(metric, "p1db_out_dbm")) {
        return "p1db_out_dbm";
    }
    if (iequals_ascii(metric, "Peak PAE") || iequals_ascii(metric, "max_pae_pct")) {
        return "max_pae_pct";
    }
    if (iequals_ascii(metric, "Noise Figure") || iequals_ascii(metric, "avg_nf_db")) {
        return "avg_nf_db";
    }
    if (iequals_ascii(metric, "OIP3") || iequals_ascii(metric, "avg_oip3_dbm")) {
        return "avg_oip3_dbm";
    }
    if (iequals_ascii(metric, "Phase Noise Jitter") || iequals_ascii(metric, "rms_jitter_fs")) {
        return "rms_jitter_fs";
    }
    if (iequals_ascii(metric, "4P Sdd21") || iequals_ascii(metric, "min_sdd21_db")) {
        return "min_sdd21_db";
    }
    if (iequals_ascii(metric, "64-QAM EVM") || iequals_ascii(metric, "evm_dpd_pct")) {
        return "evm_dpd_pct";
    }
    // Match any QAM-order EVM label (e.g., "16-QAM EVM", "256-QAM EVM")
    constexpr std::string_view kQamEvmSuffix = "-qam evm";
    if (metric.size() > kQamEvmSuffix.size() &&
        iequals_ascii(metric.substr(metric.size() - kQamEvmSuffix.size()), kQamEvmSuffix)) {
        return "evm_dpd_pct";
    }
    if (iequals_ascii(metric, "Load-Pull PAE") || iequals_ascii(metric, "load_pull_pae_pct")) {
        return "load_pull_pae_pct";
    }
    if (iequals_ascii(metric, "Wafer Yield") || iequals_ascii(metric, "yield_pct")) {
        return "yield_pct";
    }
    if (iequals_ascii(metric, "VNA S21") || iequals_ascii(metric, "vna_s21_db")) {
        return "vna_s21_db";
    }
    if (iequals_ascii(metric, "ACPR") || iequals_ascii(metric, "acpr_dbc")) {
        return "acpr_dbc";
    }
    return {};
}

const SpecLimit* find_spec_limit(const std::vector<SpecLimit>& limits, std::string_view metric) noexcept {
    for (const auto& lim : limits) {
        if (detail::iequals_ascii(lim.metric_name, metric)) {
            return &lim;
        }
    }
    const std::string_view canonical = canonical_metric_key(metric);
    if (!canonical.empty()) {
        for (const auto& lim : limits) {
            if (canonical_metric_key(lim.metric_name) == canonical) {
                return &lim;
            }
        }
    }
    return nullptr;
}

MeasurementEvaluation evaluate_metric(const std::string& phase_name,
                                      const std::string& metric_name,
                                      const std::string& default_unit,
                                      double measured_value,
                                      std::optional<double> default_min,
                                      std::optional<double> default_max,
                                      double duration_ms,
                                      const std::string& plot_ref,
                                      const std::vector<SpecLimit>& plan_limits) {
    MeasurementEvaluation ev{};
    ev.phase_name = phase_name;
    ev.metric_name = metric_name;
    ev.unit = default_unit;
    ev.measured_value = measured_value;
    ev.min_limit = default_min;
    ev.max_limit = default_max;
    ev.duration_ms = duration_ms;
    ev.plot_ref = plot_ref;

    if (const SpecLimit* custom = find_spec_limit(plan_limits, metric_name); custom != nullptr) {
        if (!custom->unit.empty()) {
            ev.unit = custom->unit;
        }
        ev.min_limit = custom->min_val;
        ev.max_limit = custom->max_val;
    }

    if (!std::isfinite(measured_value)) {
        ev.outcome = SpecOutcome::Fail;
        ev.normalized_pos = 0.0;
        return ev;
    }

    if ((ev.min_limit.has_value() && !std::isfinite(*ev.min_limit)) ||
        (ev.max_limit.has_value() && !std::isfinite(*ev.max_limit))) {
        ev.outcome = SpecOutcome::Fail;
        ev.normalized_pos = 0.0;
        return ev;
    }

    if (ev.min_limit.has_value() && ev.max_limit.has_value()) {
        const double lo = *ev.min_limit;
        const double hi = *ev.max_limit;
        const double span = hi - lo;
        if (lo > hi || !std::isfinite(span)) {
            ev.outcome = SpecOutcome::Fail;
            ev.normalized_pos = 0.0;
            return ev;
        }
        if (span > 0.0) {
            const double raw_pos = (measured_value - lo) / span;
            ev.normalized_pos = std::clamp(raw_pos, 0.0, 1.0);
            if (measured_value < lo || measured_value > hi) {
                ev.outcome = SpecOutcome::Fail;
            } else if (raw_pos < 0.10 || raw_pos > 0.90) {
                ev.outcome = SpecOutcome::Marginal;
            } else {
                ev.outcome = SpecOutcome::Pass;
            }
        } else {
            ev.outcome = (measured_value >= lo && measured_value <= hi) ? SpecOutcome::Pass : SpecOutcome::Fail;
            ev.normalized_pos = (ev.outcome == SpecOutcome::Pass) ? 0.5 : 0.0;
        }
    } else if (ev.min_limit.has_value()) {
        const double lo = *ev.min_limit;
        const double scale = std::max(1.0, std::abs(lo) * 0.25);
        if (measured_value < lo) {
            ev.outcome = SpecOutcome::Fail;
            ev.normalized_pos = std::clamp(0.25 * (1.0 - (lo - measured_value) / scale), 0.0, 0.25);
        } else if (measured_value < lo + 0.05 * scale) {
            ev.outcome = SpecOutcome::Marginal;
            ev.normalized_pos = 0.35;
        } else {
            ev.outcome = SpecOutcome::Pass;
            ev.normalized_pos = std::clamp(0.5 + 0.45 * ((measured_value - lo) / scale), 0.5, 0.98);
        }
    } else if (ev.max_limit.has_value()) {
        const double hi = *ev.max_limit;
        const double scale = std::max(1.0, std::abs(hi) * 0.25);
        if (measured_value > hi) {
            ev.outcome = SpecOutcome::Fail;
            ev.normalized_pos = std::clamp(0.75 + 0.25 * ((measured_value - hi) / scale), 0.75, 1.0);
        } else if (measured_value > hi - 0.05 * scale) {
            ev.outcome = SpecOutcome::Marginal;
            ev.normalized_pos = 0.65;
        } else {
            ev.outcome = SpecOutcome::Pass;
            ev.normalized_pos = std::clamp(0.5 - 0.45 * ((hi - measured_value) / scale), 0.02, 0.5);
        }
    } else {
        ev.outcome = SpecOutcome::NotEvaluated;
        ev.normalized_pos = 0.5;
    }

    return ev;
}

void run_tofupilot_evaluations(const SweepPlan& plan,
                               const std::unordered_map<std::string, double>& phase_durations_ms,
                               SweepExecutionOutput& output) {
    auto dur_for = [&](const std::string& phase) -> double {
        const auto it = phase_durations_ms.find(phase);
        return (it != phase_durations_ms.end()) ? it->second : 0.0;
    };

    for (size_t i = 0U; i < output.power_results.size(); ++i) {
        const auto& psr = output.power_results[i];
        if (psr.points.empty()) {
            continue;
        }
        const std::string ref = "power_" + std::to_string(i + 1U);
        const double dur = dur_for(psr.plan_name);

        output.evaluations.push_back(evaluate_metric(
            psr.plan_name, "Small-Signal Gain", "dB",
            psr.small_signal_gain_db, 17.0, 19.0, dur, ref, plan.spec_limits));

        // Only evaluate P1dB Output when genuine >= 1 dB gain compression was observed
        const double primary_freq = psr.points.front().freq_hz;
        std::vector<double> pin_curve;
        std::vector<double> pout_curve;
        pin_curve.reserve(psr.points.size());
        pout_curve.reserve(psr.points.size());
        bool has_dc_power = false;
        for (const auto& pt : psr.points) {
            if (std::abs(pt.freq_hz - primary_freq) <= std::max(1.0, std::abs(primary_freq) * 1.0e-6)) {
                pin_curve.push_back(pt.pin_dut_dbm);
                pout_curve.push_back(pt.pout_dut_dbm);
            }
            if (std::isfinite(pt.dc_power_w) && pt.dc_power_w > 0.0) {
                has_dc_power = true;
            }
        }
        const cal::CompressionSummary comp = cal::extract_compression(pin_curve, pout_curve);
        if (comp.p1db_found && psr.points.size() >= 3U) {
            output.evaluations.push_back(evaluate_metric(
                psr.plan_name, "P1dB Output", "dBm",
                psr.p1db_out_dbm, 28.5, std::nullopt, dur, ref, plan.spec_limits));
        }

        if (has_dc_power) {
            const bool is_pulsed = psr.points.front().pulsed;
            const double duty = psr.points.front().duty_cycle;
            const double min_pae = is_pulsed ? std::max(0.5, 5.0 * duty) : 5.0;
            output.evaluations.push_back(evaluate_metric(
                psr.plan_name, "Peak PAE", "%",
                psr.max_pae_pct, min_pae, std::nullopt, dur, ref, plan.spec_limits));
        }
    }

    for (size_t i = 0U; i < output.vna_results.size(); ++i) {
        const auto& vsr = output.vna_results[i];
        if (vsr.points.empty()) {
            continue;
        }
        double peak_s21_db = -std::numeric_limits<double>::infinity();
        for (const auto& pt : vsr.points) {
            peak_s21_db = std::max(peak_s21_db, complex_to_db(pt.s21));
        }
        output.evaluations.push_back(evaluate_metric(
            vsr.plan_name, "VNA S21", "dB",
            peak_s21_db, 17.0, 19.0, dur_for(vsr.plan_name),
            "vna_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.spectrum_results.size(); ++i) {
        const auto& sr = output.spectrum_results[i];
        if (std::isfinite(sr.channel_power_dbm) && sr.channel_power_dbm > -140.0) {
            const double worst_acpr = std::max(sr.acpr_lower_dbc, sr.acpr_upper_dbc);
            output.evaluations.push_back(evaluate_metric(
                sr.plan_name, "ACPR", "dBc",
                worst_acpr, std::nullopt, -40.0, dur_for(sr.plan_name),
                "spectrum_" + std::to_string(i + 1U), plan.spec_limits));
        }
    }

    for (size_t i = 0U; i < output.noise_figure_results.size(); ++i) {
        const auto& nfr = output.noise_figure_results[i];
        if (nfr.points.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            nfr.plan_name, "Noise Figure", "dB",
            nfr.avg_nf_db, std::nullopt, 3.0, dur_for(nfr.plan_name),
            "nf_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.imd3_results.size(); ++i) {
        const auto& ir = output.imd3_results[i];
        if (ir.points.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            ir.plan_name, "OIP3", "dBm",
            ir.avg_oip3_dbm, 36.0, std::nullopt, dur_for(ir.plan_name),
            "imd3_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.phase_noise_results.size(); ++i) {
        const auto& pnr = output.phase_noise_results[i];
        if (pnr.points.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            pnr.plan_name, "Phase Noise Jitter", "fs",
            pnr.rms_jitter_fs, std::nullopt, 500.0, dur_for(pnr.plan_name),
            "pn_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.vna4port_results.size(); ++i) {
        const auto& v4 = output.vna4port_results[i];
        if (v4.points.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            v4.plan_name, "4P Sdd21", "dB",
            v4.min_sdd21_db, 15.0, std::nullopt, dur_for(v4.plan_name),
            "vna4p_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.iq_evm_results.size(); ++i) {
        const auto& iq = output.iq_evm_results[i];
        if (iq.rx_symbols_dpd.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            iq.plan_name, std::to_string(iq.qam_order) + "-QAM EVM", "%",
            iq.evm_dpd_pct, std::nullopt, 3.0, dur_for(iq.plan_name),
            "iq_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.load_pull_results.size(); ++i) {
        const auto& lp = output.load_pull_results[i];
        if (lp.points.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            lp.plan_name, "Load-Pull PAE", "%",
            lp.max_pae_pct, 40.0, std::nullopt, dur_for(lp.plan_name),
            "loadpull_" + std::to_string(i + 1U), plan.spec_limits));
    }

    for (size_t i = 0U; i < output.wafer_map_results.size(); ++i) {
        const auto& wm = output.wafer_map_results[i];
        if (wm.dies.empty()) {
            continue;
        }
        output.evaluations.push_back(evaluate_metric(
            wm.plan_name, "Wafer Yield", "%",
            wm.yield_pct, 80.0, std::nullopt, dur_for(wm.plan_name),
            "wafer_" + std::to_string(i + 1U), plan.spec_limits));
    }

    output.overall_pass = !output.aborted;
    for (const auto& ev : output.evaluations) {
        if (ev.outcome == SpecOutcome::Fail) {
            output.overall_pass = false;
            break;
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// BenchHandles
// ---------------------------------------------------------------------------

BenchHandles BenchHandles::from_instrument_map(
    const std::unordered_map<Role, std::shared_ptr<drivers::IInstrument>>& instruments) {
    BenchHandles h{};
    h.source = resolve_role<drivers::IRfSource>(instruments, Role::Source);
    h.aux_source = resolve_role<drivers::IRfSource>(instruments, Role::AuxSource);
    h.pin_sensor = resolve_role<drivers::IPowerSensor>(instruments, Role::PinSensor);
    h.pout_sensor = resolve_role<drivers::IPowerSensor>(instruments, Role::PoutSensor);
    h.bias_supply = resolve_role<drivers::IBiasSupply>(instruments, Role::BiasSupply);
    h.pulse_timing = resolve_role<drivers::IPulseTiming>(instruments, Role::PulseTiming);
    h.vna = resolve_role<drivers::IVna>(instruments, Role::Vna);
    h.spectrum_analyzer = resolve_role<drivers::ISpectrumAnalyzer>(instruments, Role::SpectrumAnalyzer);
    h.switch_matrix = resolve_role<drivers::ISwitchMatrix>(instruments, Role::SwitchMatrix);
    h.noise_source = resolve_role<drivers::INoiseSource>(instruments, Role::NoiseSource);
    h.oscilloscope = resolve_role<drivers::IOscilloscope>(instruments, Role::Oscilloscope);
    h.awg = resolve_role<drivers::IAwg>(instruments, Role::Awg);
    h.load_pull_tuner = resolve_role<drivers::ILoadPullTuner>(instruments, Role::LoadPullTuner);
    h.wafer_prober = resolve_role<drivers::IWaferProber>(instruments, Role::WaferProber);
    return h;
}

// ---------------------------------------------------------------------------
// JSON serialization
// ---------------------------------------------------------------------------

void to_json(nlohmann::json& j, StepKind v) {
    j = std::string(step_kind_to_string(v));
}

void from_json(const nlohmann::json& j, StepKind& v) {
    if (j.is_string()) {
        const auto s = j.get<std::string>();
        const auto parsed = step_kind_from_string(s);
        if (!parsed.has_value()) {
            throw std::invalid_argument("Invalid StepKind value: '" + s + "'");
        }
        v = *parsed;
        return;
    }
    if (j.is_number_integer()) {
        const auto raw = j.get<int32_t>();
        if (raw < static_cast<int32_t>(StepKind::SetBias) ||
            raw > static_cast<int32_t>(StepKind::WaferMapSweep)) {
            throw std::invalid_argument("StepKind integer out of range: " + std::to_string(raw));
        }
        v = static_cast<StepKind>(raw);
        return;
    }
    throw std::invalid_argument("Expected string or integer for StepKind");
}

void to_json(nlohmann::json& j, const SafetyLimits& v) {
    j = nlohmann::json{
        {"max_source_dbm", v.max_source_dbm},
        {"max_drain_current_a", v.max_drain_current_a},
        {"max_gate_current_a", v.max_gate_current_a},
        {"max_drain_voltage_v", v.max_drain_voltage_v},
        {"enforce_pinch_off_sequence", v.enforce_pinch_off_sequence},
        {"watchdog_poll_ms", v.watchdog_poll_ms}
    };
}

void from_json(const nlohmann::json& j, SafetyLimits& v) {
    require_json_object(j, "SafetyLimits");
    v = SafetyLimits{};
    get_if_present(j, "max_source_dbm", v.max_source_dbm);
    get_if_present(j, "max_drain_current_a", v.max_drain_current_a);
    get_if_present(j, "max_gate_current_a", v.max_gate_current_a);
    get_if_present(j, "max_drain_voltage_v", v.max_drain_voltage_v);
    get_if_present(j, "enforce_pinch_off_sequence", v.enforce_pinch_off_sequence);
    get_if_present(j, "watchdog_poll_ms", v.watchdog_poll_ms);
}

void to_json(nlohmann::json& j, const SweepStep& v) {
    j = nlohmann::json{
        {"kind", v.kind},
        {"name", v.name},
        {"wait_s", v.wait_s},
        {"bias_channels", v.bias_channels},
        {"start_freq_hz", v.start_freq_hz},
        {"stop_freq_hz", v.stop_freq_hz},
        {"freq_points", v.freq_points},
        {"start_pin_dbm", v.start_pin_dbm},
        {"stop_pin_dbm", v.stop_pin_dbm},
        {"power_points", v.power_points},
        {"enable_power_leveling", v.enable_power_leveling},
        {"level_tol_db", v.level_tol_db},
        {"pulse_plan", v.pulse_plan},
        {"if_bw_hz", v.if_bw_hz},
        {"rbw_hz", v.rbw_hz},
        {"trace_points", v.trace_points},
        {"vna_power_dbm", v.vna_power_dbm},
        {"fundamental_hz", v.fundamental_hz},
        {"main_bw_hz", v.main_bw_hz},
        {"adj_offset_hz", v.adj_offset_hz},
        {"adj_bw_hz", v.adj_bw_hz},
        {"switch_route", v.switch_route},
        {"tone_spacing_hz", v.tone_spacing_hz},
        {"pn_start_offset_hz", v.pn_start_offset_hz},
        {"pn_stop_offset_hz", v.pn_stop_offset_hz},
        {"qam_order", v.qam_order},
        {"iq_sample_rate_hz", v.iq_sample_rate_hz},
        {"iq_num_symbols", v.iq_num_symbols},
        {"enable_dpd", v.enable_dpd},
        {"load_pull_max_gamma", v.load_pull_max_gamma},
        {"load_pull_rings", v.load_pull_rings},
        {"load_pull_angles", v.load_pull_angles},
        {"wafer_radius_dies", v.wafer_radius_dies},
        {"wafer_id", v.wafer_id},
        {"velocity_factor", v.velocity_factor}
    };
}

void from_json(const nlohmann::json& j, SweepStep& v) {
    require_json_object(j, "SweepStep");
    v = SweepStep{};
    get_if_present(j, "kind", v.kind);
    get_if_present(j, "name", v.name);
    get_if_present(j, "wait_s", v.wait_s);
    get_if_present(j, "bias_channels", v.bias_channels);
    get_if_present(j, "start_freq_hz", v.start_freq_hz);
    get_if_present(j, "stop_freq_hz", v.stop_freq_hz);
    get_if_present(j, "freq_points", v.freq_points);
    get_if_present(j, "start_pin_dbm", v.start_pin_dbm);
    get_if_present(j, "stop_pin_dbm", v.stop_pin_dbm);
    get_if_present(j, "power_points", v.power_points);
    get_if_present(j, "enable_power_leveling", v.enable_power_leveling);
    get_if_present(j, "level_tol_db", v.level_tol_db);
    get_if_present(j, "pulse_plan", v.pulse_plan);
    get_if_present(j, "if_bw_hz", v.if_bw_hz);
    get_if_present(j, "rbw_hz", v.rbw_hz);
    get_if_present(j, "trace_points", v.trace_points);
    get_if_present(j, "vna_power_dbm", v.vna_power_dbm);
    get_if_present(j, "fundamental_hz", v.fundamental_hz);
    get_if_present(j, "main_bw_hz", v.main_bw_hz);
    get_if_present(j, "adj_offset_hz", v.adj_offset_hz);
    get_if_present(j, "adj_bw_hz", v.adj_bw_hz);
    get_if_present(j, "switch_route", v.switch_route);
    get_if_present(j, "tone_spacing_hz", v.tone_spacing_hz);
    get_if_present(j, "pn_start_offset_hz", v.pn_start_offset_hz);
    get_if_present(j, "pn_stop_offset_hz", v.pn_stop_offset_hz);
    get_if_present(j, "qam_order", v.qam_order);
    get_if_present(j, "iq_sample_rate_hz", v.iq_sample_rate_hz);
    get_if_present(j, "iq_num_symbols", v.iq_num_symbols);
    get_if_present(j, "enable_dpd", v.enable_dpd);
    get_if_present(j, "load_pull_max_gamma", v.load_pull_max_gamma);
    get_if_present(j, "load_pull_rings", v.load_pull_rings);
    get_if_present(j, "load_pull_angles", v.load_pull_angles);
    get_if_present(j, "wafer_radius_dies", v.wafer_radius_dies);
    get_if_present(j, "wafer_id", v.wafer_id);
    get_if_present(j, "velocity_factor", v.velocity_factor);
}

void to_json(nlohmann::json& j, const SweepPlan& v) {
    j = nlohmann::json{
        {"name", v.name},
        {"dut_serial", v.dut_serial},
        {"safety", v.safety},
        {"spec_limits", v.spec_limits},
        {"steps", v.steps}
    };
}

void from_json(const nlohmann::json& j, SweepPlan& v) {
    require_json_object(j, "SweepPlan");
    v = SweepPlan{};
    get_if_present(j, "name", v.name);
    get_if_present(j, "dut_serial", v.dut_serial);
    get_if_present(j, "safety", v.safety);
    get_if_present(j, "spec_limits", v.spec_limits);
    get_if_present(j, "steps", v.steps);
}

void to_json(nlohmann::json& j, const SweepExecutionOutput& v) {
    j = nlohmann::json{
        {"plan_name", v.plan_name},
        {"dut_serial", v.dut_serial},
        {"timestamp_ms", v.timestamp_ms},
        {"total_duration_ms", v.total_duration_ms},
        {"aborted", v.aborted},
        {"abort_reason", v.abort_reason},
        {"overall_pass", v.overall_pass},
        {"power_results", v.power_results},
        {"vna_results", v.vna_results},
        {"spectrum_results", v.spectrum_results},
        {"noise_figure_results", v.noise_figure_results},
        {"imd3_results", v.imd3_results},
        {"phase_noise_results", v.phase_noise_results},
        {"vna4port_results", v.vna4port_results},
        {"iq_evm_results", v.iq_evm_results},
        {"load_pull_results", v.load_pull_results},
        {"wafer_map_results", v.wafer_map_results},
        {"evaluations", v.evaluations}
    };
}

void from_json(const nlohmann::json& j, SweepExecutionOutput& v) {
    require_json_object(j, "SweepExecutionOutput");
    v = SweepExecutionOutput{};
    get_if_present(j, "plan_name", v.plan_name);
    get_if_present(j, "dut_serial", v.dut_serial);
    get_if_present(j, "timestamp_ms", v.timestamp_ms);
    get_if_present(j, "total_duration_ms", v.total_duration_ms);
    get_if_present(j, "aborted", v.aborted);
    get_if_present(j, "abort_reason", v.abort_reason);
    get_if_present(j, "overall_pass", v.overall_pass);
    get_if_present(j, "power_results", v.power_results);
    get_if_present(j, "vna_results", v.vna_results);
    get_if_present(j, "spectrum_results", v.spectrum_results);
    get_if_present(j, "noise_figure_results", v.noise_figure_results);
    get_if_present(j, "imd3_results", v.imd3_results);
    get_if_present(j, "phase_noise_results", v.phase_noise_results);
    get_if_present(j, "vna4port_results", v.vna4port_results);
    get_if_present(j, "iq_evm_results", v.iq_evm_results);
    get_if_present(j, "load_pull_results", v.load_pull_results);
    get_if_present(j, "wafer_map_results", v.wafer_map_results);
    get_if_present(j, "evaluations", v.evaluations);
}

Result<SweepPlan> sweep_plan_from_json(const nlohmann::json& j) {
    try {
        SweepPlan plan{};
        from_json(j, plan);
        return plan;
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::ParseError,
                           std::string("Failed to deserialize SweepPlan JSON: ") + ex.what(),
                           "sweep_plan_from_json");
    }
}

Result<SweepPlan> sweep_plan_from_json_string(std::string_view json_text) {
    try {
        const nlohmann::json parsed = nlohmann::json::parse(json_text.begin(), json_text.end());
        return sweep_plan_from_json(parsed);
    } catch (const std::exception& ex) {
        return Error::make(ErrorCode::ParseError,
                           std::string("Failed to parse SweepPlan JSON string: ") + ex.what(),
                           "sweep_plan_from_json_string");
    }
}

nlohmann::json sweep_plan_to_json(const SweepPlan& plan) {
    nlohmann::json j;
    to_json(j, plan);
    return j;
}

nlohmann::json execution_output_to_json(const SweepExecutionOutput& output) {
    nlohmann::json j;
    to_json(j, output);
    return j;
}

// ---------------------------------------------------------------------------
// SweepExecutor
// ---------------------------------------------------------------------------

SweepExecutor::SweepExecutor(BenchHandles bench,
                             const cal::ScalarBenchCalibration& scalar_cal,
                             std::optional<std::vector<cal::SoltErrorTerms>> vna_solt_cal,
                             AbortToken& abort_token,
                             EventBus& event_bus)
    : bench_(std::move(bench)),
      scalar_cal_(scalar_cal),
      vna_solt_cal_(std::move(vna_solt_cal)),
      abort_token_(abort_token),
      event_bus_(event_bus) {
    if (vna_solt_cal_.has_value()) {
        const bool all_finite = std::all_of(
            vna_solt_cal_->begin(), vna_solt_cal_->end(),
            [](const cal::SoltErrorTerms& t) { return std::isfinite(t.freq_hz) && t.freq_hz > 0.0; });
        if (!all_finite) {
            vna_solt_cal_.reset();
        } else if (vna_solt_cal_->size() > 1U) {
            std::sort(vna_solt_cal_->begin(), vna_solt_cal_->end(),
                      [](const cal::SoltErrorTerms& a, const cal::SoltErrorTerms& b) {
                          return a.freq_hz < b.freq_hz;
                      });
        }
    }
}

Result<SweepExecutionOutput> SweepExecutor::execute(const SweepPlan& plan) {
    const auto plan_t0 = std::chrono::steady_clock::now();

    SweepExecutionOutput output{};
    output.plan_name = plan.name;
    output.dut_serial = plan.dut_serial;
    output.timestamp_ms = current_timestamp_ms();

    SafetyController safety(
        bench_.source, bench_.bias_supply, bench_.pulse_timing,
        plan.safety, abort_token_, event_bus_);
    safety.set_aux_emitters(bench_.aux_source, bench_.awg, bench_.noise_source, bench_.vna);
    BenchSafeGuard safe_guard(safety);

    event_bus_.log(LogLevel::Info, "SweepExecutor",
                   "Starting sweep plan '" + plan.name + "' (" +
                       std::to_string(plan.steps.size()) + " step(s)).");

    std::vector<BiasChannelConfig> active_bias_channels;
    std::unordered_map<std::string, double> phase_durations_ms;
    ProExecContext pro_ctx{bench_, scalar_cal_, vna_solt_cal_, abort_token_, event_bus_};

    for (size_t idx = 0; idx < plan.steps.size(); ++idx) {
        const SweepStep& step = plan.steps[idx];
        const std::string label = effective_step_label(step, idx);

        if (abort_token_.is_aborted()) {
            output.aborted = true;
            output.abort_reason = safety.abort_reason();
            event_bus_.log(LogLevel::Safety, "SweepExecutor",
                           "Plan aborted before step '" + label + "': " + output.abort_reason);
            break;
        }

        event_bus_.log(LogLevel::Info, "SweepExecutor",
                       "Executing step " + std::to_string(idx + 1U) + "/" +
                           std::to_string(plan.steps.size()) + ": " + label + " [" +
                           std::string(step_kind_to_string(step.kind)) + "]");

        const auto step_t0 = std::chrono::steady_clock::now();
        Result<void> step_res = Result<void>::success();
        switch (step.kind) {
            case StepKind::SetBias: {
                step_res = safety.power_up_bias(step.bias_channels);
                if (step_res) {
                    active_bias_channels = step.bias_channels;
                    event_bus_.publish(ProgressEvent{label, 1U, 1U, 100.0, "Bias energized"});
                }
                break;
            }
            case StepKind::Wait: {
                step_res = execute_wait_step(step, label, active_bias_channels, safety);
                break;
            }
            case StepKind::CwPowerSweep:
            case StepKind::PulsedPowerSweep: {
                step_res = execute_power_sweep_step(
                    plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::VnaSweep: {
                step_res = execute_vna_sweep_step(
                    plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::SpectrumCapture: {
                step_res = execute_spectrum_step(
                    plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::SwitchRoute: {
                step_res = execute_switch_route_step(step, label, active_bias_channels, safety);
                break;
            }
            case StepKind::NoiseFigureSweep: {
                step_res = execute_noise_figure_step(
                    pro_ctx, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::TwoToneImd3Sweep: {
                step_res = execute_imd3_step(
                    pro_ctx, plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::PhaseNoiseSweep: {
                step_res = execute_phase_noise_step(
                    pro_ctx, plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::Vna4PortTdrSweep: {
                step_res = execute_vna4port_tdr_step(
                    pro_ctx, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::IqEvmDpdCapture: {
                step_res = execute_iq_evm_dpd_step(
                    pro_ctx, plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::LoadPullSweep: {
                step_res = execute_load_pull_step(
                    pro_ctx, plan, step, label, active_bias_channels, safety, output);
                break;
            }
            case StepKind::WaferMapSweep: {
                step_res = execute_wafer_map_step(
                    pro_ctx, plan, step, label, active_bias_channels, safety, output);
                break;
            }
        }
        const double step_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - step_t0).count();
        phase_durations_ms[label] = step_ms;

        if (!step_res) {
            if (abort_token_.is_aborted() || step_res.error().code == ErrorCode::Aborted) {
                output.aborted = true;
                output.abort_reason = !step_res.error().message.empty()
                                          ? step_res.error().message
                                          : safety.abort_reason();
                event_bus_.log(LogLevel::Safety, "SweepExecutor",
                               "Plan aborted during step '" + label + "': " + output.abort_reason);
                break;
            }
            event_bus_.log(LogLevel::Error, "SweepExecutor",
                           "Step '" + label + "' failed: " + step_res.error().message);
            return step_res.error();
        }

        if (output.aborted || abort_token_.is_aborted()) {
            output.aborted = true;
            if (output.abort_reason.empty()) {
                output.abort_reason = safety.abort_reason();
            }
            break;
        }
    }

    output.total_duration_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - plan_t0).count();
    run_tofupilot_evaluations(plan, phase_durations_ms, output);

    // BenchSafeGuard destructor executes safe_power_down() automatically upon return.
    event_bus_.log(output.aborted ? LogLevel::Safety : LogLevel::Info,
                   "SweepExecutor",
                   output.aborted
                       ? ("Sweep plan '" + plan.name + "' ended in ABORT: " + output.abort_reason)
                       : ("Sweep plan '" + plan.name + "' completed (" +
                          (output.overall_pass ? "PASS" : "FAIL") + ")."));
    return output;
}

Result<void> SweepExecutor::execute_wait_step(
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety) {
    if (!std::isfinite(step.wait_s) || step.wait_s < 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Wait duration must be finite and non-negative.",
                           "SweepExecutor::execute_wait_step");
    }

    if (step.wait_s == 0.0) {
        if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
            return chk.error();
        }
        event_bus_.publish(ProgressEvent{step_label, 1U, 1U, 100.0, "Wait 0 s"});
        return Result<void>::success();
    }

    const auto start = std::chrono::steady_clock::now();
    const auto total_dur = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>(step.wait_s));
    const auto deadline = start + total_dur;
    const auto poll_slice = std::chrono::milliseconds(
        std::clamp<uint32_t>(safety.limits().watchdog_poll_ms, 5U, 100U));

    while (true) {
        if (abort_token_.is_aborted()) {
            return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                               "SweepExecutor::execute_wait_step");
        }
        if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
            return chk.error();
        }

        const auto now = std::chrono::steady_clock::now();
        const double elapsed_s = std::chrono::duration<double>(now - start).count();
        const double pct = std::clamp(100.0 * elapsed_s / step.wait_s, 0.0, 100.0);
        event_bus_.publish(ProgressEvent{
            step_label,
            static_cast<size_t>(std::round(pct)),
            100U,
            pct,
            "Waiting " + format_time_s(std::max(0.0, step.wait_s - elapsed_s)) + " remaining"
        });

        if (now >= deadline) {
            break;
        }
        const auto remaining = deadline - now;
        std::this_thread::sleep_for(
            std::min(remaining, std::chrono::steady_clock::duration(poll_slice)));
    }

    event_bus_.publish(ProgressEvent{step_label, 100U, 100U, 100.0, "Wait complete"});
    return Result<void>::success();
}

Result<void> SweepExecutor::execute_power_sweep_step(
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!bench_.source) {
        return Error::make(ErrorCode::NotConnected,
                           "Power sweep requires assigned RF Source.",
                           "SweepExecutor::execute_power_sweep_step");
    }
    if (!bench_.pout_sensor) {
        return Error::make(ErrorCode::NotConnected,
                           "Power sweep requires assigned Pout Power Sensor.",
                           "SweepExecutor::execute_power_sweep_step");
    }
    if (step.freq_points <= 0 || step.power_points <= 0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "freq_points and power_points must be >= 1.",
                           "SweepExecutor::execute_power_sweep_step");
    }
    if (!std::isfinite(step.start_freq_hz) || !std::isfinite(step.stop_freq_hz) ||
        step.start_freq_hz <= 0.0 || step.stop_freq_hz <= 0.0 ||
        !std::isfinite(step.start_pin_dbm) || !std::isfinite(step.stop_pin_dbm)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Power sweep frequency/power bounds must be valid finite values.",
                           "SweepExecutor::execute_power_sweep_step");
    }

    const bool is_pulsed = (step.kind == StepKind::PulsedPowerSweep);
    const InstrumentCapabilities src_caps = bench_.source->capabilities();
    const InstrumentCapabilities pout_caps = bench_.pout_sensor->capabilities();

    const double max_safe_src_dbm = std::min(plan.safety.max_source_dbm, src_caps.power_range.max_dbm);
    const double min_safe_src_dbm = src_caps.power_range.min_dbm;
    if (!std::isfinite(min_safe_src_dbm) || !std::isfinite(max_safe_src_dbm) ||
        min_safe_src_dbm > max_safe_src_dbm) {
        return Error::make(ErrorCode::SafetyInterlock,
                           "Source min power (" + format_power_dbm(min_safe_src_dbm) +
                               ") exceeds safety max_source_dbm (" +
                               format_power_dbm(max_safe_src_dbm) + ").",
                           "SweepExecutor::execute_power_sweep_step");
    }

    // Construct RAII teardown BEFORE configuring pulse_timing / bias_supply / source so partial setup errors still clean up
    struct RfStepGuard {
        BenchHandles& bench;
        const std::vector<BiasChannelConfig>& bias_channels;
        bool pulsed;
        bool pulsed_drain;
        AbortToken& abort;

        ~RfStepGuard() noexcept {
            try {
                if (bench.source) {
                    (void)bench.source->set_rf_enable(false);
                }
                if (pulsed && bench.pulse_timing) {
                    (void)bench.pulse_timing->set_trigger_enable(false);
                }
                if (pulsed && pulsed_drain && bench.bias_supply && !abort.is_aborted()) {
                    for (const auto& ch : bias_channels) {
                        if (!ch.is_gate) {
                            (void)bench.bias_supply->configure_pulsed_bias(
                                ch.channel, 0.0, ch.target_voltage_v,
                                100e-6, 25e-6, 0.0, false);
                        }
                    }
                }
            } catch (...) {
            }
        }
    } rf_guard{bench_, active_bias_channels, is_pulsed, step.pulse_plan.pulsed_drain, abort_token_};

    if (is_pulsed) {
        const std::optional<InstrumentCapabilities> pin_caps =
            bench_.pin_sensor ? std::make_optional(bench_.pin_sensor->capabilities()) : std::nullopt;
        const std::optional<InstrumentCapabilities> timing_caps =
            bench_.pulse_timing ? std::make_optional(bench_.pulse_timing->capabilities()) : std::nullopt;

        const TimingValidationResult timing_val = ChronographSolver::validate(
            step.pulse_plan, src_caps, pin_caps, pout_caps, timing_caps);
        if (!timing_val.valid) {
            std::string combined = "Pulsed timing validation failed:";
            for (const auto& v : timing_val.violations) {
                if (v.severity == "error") {
                    combined += " [" + v.code + "] " + v.message;
                }
            }
            return Error::make(ErrorCode::TimingViolation, combined,
                               "SweepExecutor::execute_power_sweep_step");
        }

        for (const auto& v : timing_val.violations) {
            if (v.severity == "warning") {
                event_bus_.log(LogLevel::Warn, "SweepExecutor",
                               "Chronograph warning [" + v.code + "]: " + v.message);
            }
        }

        if (bench_.pulse_timing) {
            if (auto r = bench_.pulse_timing->configure_timing(step.pulse_plan); !r) {
                return r.error();
            }
        }

        if (step.pulse_plan.pulsed_drain && bench_.bias_supply) {
            for (const auto& ch : active_bias_channels) {
                if (!ch.is_gate) {
                    if (auto r = bench_.bias_supply->configure_pulsed_bias(
                            ch.channel,
                            0.0,
                            ch.target_voltage_v,
                            step.pulse_plan.period_s,
                            step.pulse_plan.drain_width_s,
                            step.pulse_plan.drain_delay_s,
                            true);
                        !r) {
                        return r.error();
                    }
                }
            }
        }

        if (auto r = bench_.source->configure_pulse(
                step.pulse_plan.period_s,
                step.pulse_plan.rf_width_s,
                step.pulse_plan.rf_delay_s,
                true,
                step.pulse_plan.use_external_trigger);
            !r) {
            return r.error();
        }

        if (bench_.pin_sensor) {
            if (auto r = bench_.pin_sensor->configure_pulsed_gate(
                    step.pulse_plan.sensor_gate_delay_s,
                    step.pulse_plan.sensor_gate_width_s,
                    true,
                    step.pulse_plan.use_external_trigger);
                !r) {
                return r.error();
            }
        }

        if (auto r = bench_.pout_sensor->configure_pulsed_gate(
                step.pulse_plan.sensor_gate_delay_s,
                step.pulse_plan.sensor_gate_width_s,
                true,
                step.pulse_plan.use_external_trigger);
            !r) {
            return r.error();
        }

        if (bench_.pulse_timing) {
            if (auto r = bench_.pulse_timing->set_trigger_enable(true); !r) {
                return r.error();
            }
        }
    } else {
        // Ensure pulse mode is disabled on pulse-capable instruments during CW sweeps
        if (src_caps.supports_pulse) {
            (void)bench_.source->configure_pulse(100e-6, 15e-6, 0.0, false, false);
        }
        if (bench_.pin_sensor && bench_.pin_sensor->capabilities().supports_pulse) {
            (void)bench_.pin_sensor->configure_pulsed_gate(0.0, 10e-6, false, false);
        }
        if (pout_caps.supports_pulse) {
            (void)bench_.pout_sensor->configure_pulsed_gate(0.0, 10e-6, false, false);
        }
    }

    const double duty_cycle = is_pulsed ? (step.pulse_plan.rf_width_s / step.pulse_plan.period_s) : 1.0;

    const std::vector<double> freqs = make_linspace(step.start_freq_hz, step.stop_freq_hz, step.freq_points);
    const std::vector<double> pins = make_linspace(step.start_pin_dbm, step.stop_pin_dbm, step.power_points);
    const size_t total_points = freqs.size() * pins.size();

    PowerSweepResult psr{};
    psr.plan_name = step_label;
    psr.timestamp_ms = current_timestamp_ms();
    psr.points.reserve(total_points);

    // Pre-position source at safe start frequency & start power before enabling RF
    if (auto r = bench_.source->set_frequency_hz(freqs.front()); !r) {
        return r.error();
    }
    const double init_power = std::clamp(pins.front(), min_safe_src_dbm, max_safe_src_dbm);
    if (auto lim = safety.check_source_power_limit(init_power); !lim) {
        return lim.error();
    }
    if (auto r = bench_.source->set_power_dbm(init_power); !r) {
        return r.error();
    }

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        psr.aborted = true;
        psr.abort_reason = chk.error().message;
        output.aborted = true;
        output.abort_reason = psr.abort_reason;
        output.power_results.push_back(std::move(psr));
        return Result<void>::success();
    }

    if (auto r = bench_.source->set_rf_enable(true); !r) {
        return r.error();
    }

    size_t completed = 0U;
    bool aborted_mid_sweep = false;
    std::string abort_msg;

    for (const double freq_hz : freqs) {
        if (abort_token_.is_aborted()) {
            aborted_mid_sweep = true;
            abort_msg = safety.abort_reason();
            break;
        }

        if (auto r = bench_.source->set_frequency_hz(freq_hz); !r) {
            return r.error();
        }
        if (bench_.pin_sensor) {
            if (auto r = bench_.pin_sensor->set_frequency_hz(freq_hz); !r) {
                return r.error();
            }
        }
        if (auto r = bench_.pout_sensor->set_frequency_hz(freq_hz); !r) {
            return r.error();
        }

        double pin_offset_db = 0.0;
        if (!scalar_cal_.pin_path_loss.empty()) {
            if (auto off = scalar_cal_.pin_offset_db(freq_hz, /*clamp=*/true); off) {
                pin_offset_db = off.value();
            }
        }

        double pout_offset_db = 0.0;
        if (!scalar_cal_.pout_path_loss.empty()) {
            if (auto off = scalar_cal_.pout_offset_db(freq_hz, /*clamp=*/true); off) {
                pout_offset_db = off.value();
            }
        }

        bool has_prev_pin = false;
        double prev_target_pin = 0.0;
        double prev_source_dbm = init_power;

        for (const double target_pin_dbm : pins) {
            if (abort_token_.is_aborted()) {
                aborted_mid_sweep = true;
                abort_msg = safety.abort_reason();
                break;
            }

            if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                aborted_mid_sweep = true;
                abort_msg = chk.error().message;
                break;
            }

            double source_set_dbm = 0.0;
            double pin_meas_dbm = 0.0;
            double pin_dut_dbm = 0.0;

            if (step.enable_power_leveling && bench_.pin_sensor != nullptr) {
                cal::PowerLevelerConfig lvl_cfg{};
                lvl_cfg.tolerance_db = (step.level_tol_db > 0.0) ? step.level_tol_db : 0.1;
                lvl_cfg.max_iterations = 12;
                lvl_cfg.max_source_dbm = max_safe_src_dbm;
                lvl_cfg.min_source_dbm = min_safe_src_dbm;
                lvl_cfg.damping = 0.85;

                const double initial_guess = has_prev_pin
                    ? std::clamp(prev_source_dbm + (target_pin_dbm - prev_target_pin),
                                 min_safe_src_dbm, max_safe_src_dbm)
                    : std::clamp(target_pin_dbm, min_safe_src_dbm, max_safe_src_dbm);

                auto set_src_fn = [&](double dbm) -> Result<void> {
                    if (auto lim = safety.check_source_power_limit(dbm); !lim) {
                        return lim.error();
                    }
                    return bench_.source->set_power_dbm(dbm);
                };

                auto meas_pin_dut_fn = [&]() -> Result<double> {
                    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                        return chk.error();
                    }
                    auto m = bench_.pin_sensor->measure_power_dbm();
                    if (!m) {
                        return m.error();
                    }
                    pin_meas_dbm = m.value();
                    return pin_meas_dbm + pin_offset_db;
                };

                auto lvl_res = cal::run_power_leveling(
                    target_pin_dbm, initial_guess, lvl_cfg,
                    set_src_fn, meas_pin_dut_fn, &abort_token_);

                if (!lvl_res) {
                    if (lvl_res.error().code == ErrorCode::Aborted ||
                        lvl_res.error().code == ErrorCode::SafetyInterlock ||
                        abort_token_.is_aborted()) {
                        aborted_mid_sweep = true;
                        abort_msg = lvl_res.error().message;
                        break;
                    }
                    return lvl_res.error();
                }

                source_set_dbm = lvl_res.value().final_source_dbm;
                pin_dut_dbm = lvl_res.value().final_pin_dut_dbm;

                if (!lvl_res.value().converged) {
                    event_bus_.log(LogLevel::Warn, "SweepExecutor",
                                   "Power leveling did not fully converge at " +
                                       format_freq_hz(freq_hz) + ", target " +
                                       format_power_dbm(target_pin_dbm) +
                                       " (residual " + format_power_dbm(lvl_res.value().residual_db) + ").");
                }
            } else {
                source_set_dbm = std::clamp(target_pin_dbm, min_safe_src_dbm, max_safe_src_dbm);
                if (target_pin_dbm > max_safe_src_dbm + 1.0e-6) {
                    event_bus_.log(LogLevel::Safety, "SweepExecutor",
                                   "Clamped requested Pin " + format_power_dbm(target_pin_dbm) +
                                       " to safety ceiling " + format_power_dbm(max_safe_src_dbm) + ".");
                }
                if (auto lim = safety.check_source_power_limit(source_set_dbm); !lim) {
                    return lim.error();
                }
                if (auto r = bench_.source->set_power_dbm(source_set_dbm); !r) {
                    return r.error();
                }
                if (bench_.pin_sensor != nullptr) {
                    auto m = bench_.pin_sensor->measure_power_dbm();
                    if (!m) {
                        return m.error();
                    }
                    pin_meas_dbm = m.value();
                    pin_dut_dbm = pin_meas_dbm + pin_offset_db;
                } else {
                    pin_meas_dbm = source_set_dbm;
                    // Source-to-DUT path loss attenuates the generator output before the DUT input plane
                    pin_dut_dbm = source_set_dbm - pin_offset_db;
                }
            }

            prev_target_pin = target_pin_dbm;
            prev_source_dbm = source_set_dbm;
            has_prev_pin = true;

            if (abort_token_.is_aborted()) {
                aborted_mid_sweep = true;
                abort_msg = safety.abort_reason();
                break;
            }

            auto pout_res = bench_.pout_sensor->measure_power_dbm();
            if (!pout_res) {
                return pout_res.error();
            }
            const double pout_meas_dbm = pout_res.value();
            const double pout_dut_dbm = pout_meas_dbm + pout_offset_db;

            // Enforce fail-closed compliance watchdog via SafetyController and capture bias telemetry
            double vds_v = 0.0;
            double ids_a = 0.0;
            double vgs_v = 0.0;
            double igs_a = 0.0;
            double dc_power_w = 0.0;

            if (bench_.bias_supply && !active_bias_channels.empty()) {
                if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
                    aborted_mid_sweep = true;
                    abort_msg = chk.error().message;
                    break;
                }

                bool first_drain = true;
                bool first_gate = true;
                for (const auto& ch : active_bias_channels) {
                    auto rd_res = bench_.bias_supply->read_channel(ch.channel);
                    if (!rd_res) {
                        const std::string err_msg =
                            "Bias read error during sweep on CH" + std::to_string(ch.channel) +
                            ": " + rd_res.error().message;
                        safety.trigger_emergency_abort(err_msg);
                        aborted_mid_sweep = true;
                        abort_msg = err_msg;
                        break;
                    }
                    const BiasReading& rd = rd_res.value();
                    if (!std::isfinite(rd.voltage_v) || !std::isfinite(rd.current_a) || rd.in_compliance) {
                        const std::string trip_msg =
                            "Compliance/telemetry fault during sweep on CH" +
                            std::to_string(ch.channel) + " (V=" + format_voltage_v(rd.voltage_v) +
                            ", I=" + format_current_a(rd.current_a) + ").";
                        safety.trigger_emergency_abort(trip_msg);
                        aborted_mid_sweep = true;
                        abort_msg = trip_msg;
                        break;
                    }

                    if (ch.is_gate) {
                        if (first_gate) {
                            vgs_v = rd.voltage_v;
                            first_gate = false;
                        }
                        igs_a += rd.current_a;
                    } else {
                        if (first_drain) {
                            vds_v = rd.voltage_v;
                            first_drain = false;
                        }
                        ids_a += rd.current_a;
                        dc_power_w += std::max(0.0, rd.voltage_v * rd.current_a);
                    }
                }
                if (aborted_mid_sweep) {
                    break;
                }
            }

            PowerSweepPoint pt{};
            pt.freq_hz = freq_hz;
            pt.target_pin_dbm = target_pin_dbm;
            pt.source_set_dbm = source_set_dbm;
            pt.pin_meas_dbm = pin_meas_dbm;
            pt.pout_meas_dbm = pout_meas_dbm;
            pt.pin_dut_dbm = pin_dut_dbm;
            pt.pout_dut_dbm = pout_dut_dbm;
            pt.gain_db = pout_dut_dbm - pin_dut_dbm;
            pt.vds_v = vds_v;
            pt.ids_a = ids_a;
            pt.vgs_v = vgs_v;
            pt.igs_a = igs_a;
            pt.dc_power_w = dc_power_w;
            pt.pae_pct = cal::compute_pae_pct(pin_dut_dbm, pout_dut_dbm, dc_power_w, duty_cycle);
            pt.drain_eff_pct = cal::compute_drain_eff_pct(pout_dut_dbm, dc_power_w, duty_cycle);
            pt.pulsed = is_pulsed;
            pt.duty_cycle = duty_cycle;

            psr.points.push_back(pt);
            ++completed;

            event_bus_.publish(TelemetryEvent{
                pt.freq_hz,
                pt.pin_dut_dbm,
                pt.pout_dut_dbm,
                pt.gain_db,
                pt.pae_pct,
                pt.vds_v,
                pt.ids_a,
                pt.vgs_v,
                pt.igs_a
            });

            const double pct = (total_points > 0U)
                                   ? (100.0 * static_cast<double>(completed) /
                                      static_cast<double>(total_points))
                                   : 100.0;
            event_bus_.publish(ProgressEvent{
                step_label,
                completed,
                total_points,
                pct,
                format_freq_hz(freq_hz) + " | Pin=" + format_power_dbm(pt.pin_dut_dbm) +
                    " | Pout=" + format_power_dbm(pt.pout_dut_dbm)
            });
        }

        if (aborted_mid_sweep) {
            break;
        }
    }

    populate_power_sweep_summary(psr);

    if (aborted_mid_sweep) {
        psr.aborted = true;
        psr.abort_reason = abort_msg;
        output.aborted = true;
        output.abort_reason = abort_msg;
    }

    output.power_results.push_back(std::move(psr));
    return Result<void>::success();
}

Result<void> SweepExecutor::execute_vna_sweep_step(
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    (void)plan;

    if (!bench_.vna) {
        return Error::make(ErrorCode::NotConnected,
                           "VNA sweep requires assigned VNA instrument.",
                           "SweepExecutor::execute_vna_sweep_step");
    }
    if (step.trace_points <= 0 || !std::isfinite(step.start_freq_hz) ||
        !std::isfinite(step.stop_freq_hz) || step.start_freq_hz <= 0.0 ||
        step.stop_freq_hz < step.start_freq_hz || !std::isfinite(step.if_bw_hz) ||
        step.if_bw_hz <= 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid VNA sweep configuration parameters.",
                           "SweepExecutor::execute_vna_sweep_step");
    }
    if (auto lim = safety.check_source_power_limit(step.vna_power_dbm); !lim) {
        return lim.error();
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    event_bus_.publish(ProgressEvent{step_label, 0U, 2U, 0.0, "Configuring VNA sweep"});

    if (auto r = bench_.vna->configure_sweep(
            step.start_freq_hz, step.stop_freq_hz, step.trace_points,
            step.if_bw_hz, step.vna_power_dbm);
        !r) {
        return r.error();
    }

    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                           "SweepExecutor::execute_vna_sweep_step");
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    event_bus_.publish(ProgressEvent{step_label, 1U, 2U, 50.0, "Acquiring 2-port S-parameters"});

    auto meas_res = bench_.vna->measure_s_parameters();
    if (!meas_res) {
        return meas_res.error();
    }

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    VnaSweepResult vsr{};
    vsr.plan_name = step_label;
    vsr.timestamp_ms = current_timestamp_ms();
    vsr.z0_ohms = 50.0;
    vsr.calibrated = false;
    vsr.points = std::move(meas_res.value());

    // Apply 12-term SOLT calibration if loaded and covering the measured points
    if (vna_solt_cal_.has_value() && !vna_solt_cal_->empty() && !vsr.points.empty()) {
        std::vector<VnaPoint> corrected;
        corrected.reserve(vsr.points.size());
        bool all_ok = true;

        for (const auto& raw_pt : vsr.points) {
            const auto terms = lookup_or_interpolate_solt(*vna_solt_cal_, raw_pt.freq_hz);
            if (!terms.has_value()) {
                all_ok = false;
                break;
            }
            const cal::S2Matrix raw_s{raw_pt.s11, raw_pt.s21, raw_pt.s12, raw_pt.s22};
            auto corr_res = cal::apply_solt_2port(*terms, raw_s);
            if (!corr_res) {
                all_ok = false;
                break;
            }
            corrected.push_back(VnaPoint{
                raw_pt.freq_hz,
                corr_res.value().s11,
                corr_res.value().s21,
                corr_res.value().s12,
                corr_res.value().s22
            });
        }

        if (all_ok) {
            vsr.points = std::move(corrected);
            vsr.calibrated = true;
        } else {
            event_bus_.log(LogLevel::Warn, "SweepExecutor",
                           "Loaded VNA SOLT calibration did not cover all sweep points; retaining raw S-parameters.");
        }
    }

    event_bus_.publish(ProgressEvent{
        step_label, 2U, 2U, 100.0,
        "Captured " + std::to_string(vsr.points.size()) + " VNA points (" +
            (vsr.calibrated ? "SOLT Calibrated" : "Raw") + ")"
    });

    output.vna_results.push_back(std::move(vsr));
    return Result<void>::success();
}

Result<void> SweepExecutor::execute_spectrum_step(
    const SweepPlan& plan,
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety,
    SweepExecutionOutput& output) {
    if (!bench_.spectrum_analyzer) {
        return Error::make(ErrorCode::NotConnected,
                           "Spectrum capture requires assigned SpectrumAnalyzer.",
                           "SweepExecutor::execute_spectrum_step");
    }
    if (step.trace_points <= 0 || !std::isfinite(step.start_freq_hz) ||
        !std::isfinite(step.stop_freq_hz) || step.start_freq_hz < 0.0 ||
        step.stop_freq_hz <= step.start_freq_hz || !std::isfinite(step.rbw_hz) ||
        step.rbw_hz <= 0.0 || !std::isfinite(step.fundamental_hz) ||
        !std::isfinite(step.start_pin_dbm) || !std::isfinite(step.main_bw_hz) ||
        !std::isfinite(step.adj_offset_hz) || !std::isfinite(step.adj_bw_hz)) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Invalid spectrum analyzer span, RBW, frequency, power, or ACPR configuration.",
                           "SweepExecutor::execute_spectrum_step");
    }

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    const double fundamental_hz = (step.fundamental_hz > 0.0)
                                      ? step.fundamental_hz
                                      : 0.5 * (step.start_freq_hz + step.stop_freq_hz);

    bool enabled_source = false;
    struct SourceOffGuard {
        std::shared_ptr<drivers::IRfSource> src;
        bool& active;
        ~SourceOffGuard() noexcept {
            try {
                if (active && src) {
                    (void)src->set_rf_enable(false);
                }
            } catch (...) {
            }
        }
    } src_guard{bench_.source, enabled_source};

    if (bench_.source) {
        const auto src_caps = bench_.source->capabilities();
        const double max_safe = std::min(plan.safety.max_source_dbm, src_caps.power_range.max_dbm);
        const double min_safe = src_caps.power_range.min_dbm;
        if (!std::isfinite(min_safe) || !std::isfinite(max_safe) || min_safe > max_safe) {
            return Error::make(ErrorCode::SafetyInterlock,
                               "Source power bounds are invalid or exceed safety max_source_dbm.",
                               "SweepExecutor::execute_spectrum_step");
        }
        const double drive_dbm = std::clamp(step.start_pin_dbm, min_safe, max_safe);
        if (auto lim = safety.check_source_power_limit(drive_dbm); !lim) {
            return lim.error();
        }
        if (auto r = bench_.source->set_frequency_hz(fundamental_hz); !r) {
            return r.error();
        }
        if (auto r = bench_.source->set_power_dbm(drive_dbm); !r) {
            return r.error();
        }
        enabled_source = true;
        if (auto r = bench_.source->set_rf_enable(true); !r) {
            return r.error();
        }
    }

    event_bus_.publish(ProgressEvent{step_label, 0U, 2U, 0.0, "Configuring spectrum analyzer"});

    if (auto r = bench_.spectrum_analyzer->configure_span(
            step.start_freq_hz, step.stop_freq_hz, step.rbw_hz, step.trace_points);
        !r) {
        return r.error();
    }

    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                           "SweepExecutor::execute_spectrum_step");
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    event_bus_.publish(ProgressEvent{step_label, 1U, 2U, 50.0, "Capturing spectrum trace"});

    auto trace_res = bench_.spectrum_analyzer->capture_trace();
    if (!trace_res) {
        return trace_res.error();
    }

    if (enabled_source && bench_.source) {
        (void)bench_.source->set_rf_enable(false);
        enabled_source = false;
    }

    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    SpectrumResult sr{};
    sr.plan_name = step_label;
    sr.timestamp_ms = current_timestamp_ms();
    sr.start_hz = step.start_freq_hz;
    sr.stop_hz = step.stop_freq_hz;
    sr.rbw_hz = step.rbw_hz;
    sr.freqs_hz = std::move(trace_res.value().first);
    sr.power_dbm = std::move(trace_res.value().second);

    if (!sr.freqs_hz.empty() && sr.freqs_hz.size() == sr.power_dbm.size()) {
        const double search_win_hz = std::max(step.rbw_hz * 5.0, 2.0e6);
        const auto extracted = cal::extract_harmonics(
            sr.freqs_hz, sr.power_dbm, fundamental_hz, 5, search_win_hz);
        sr.harmonics.reserve(extracted.size());
        for (const auto& h : extracted) {
            sr.harmonics.push_back(HarmonicPeak{h.order, h.freq_hz, h.power_dbm, h.dbc});
        }

        if (step.main_bw_hz > 0.0 && step.adj_offset_hz > 0.0 && step.adj_bw_hz > 0.0) {
            if (auto acpr = cal::compute_acpr(
                    sr.freqs_hz, sr.power_dbm, fundamental_hz,
                    step.main_bw_hz, step.adj_offset_hz, step.adj_bw_hz);
                acpr) {
                sr.channel_power_dbm = acpr.value().main_power_dbm;
                sr.acpr_lower_dbc = acpr.value().acpr_lower_dbc;
                sr.acpr_upper_dbc = acpr.value().acpr_upper_dbc;
            }
        }
    }

    event_bus_.publish(ProgressEvent{
        step_label, 2U, 2U, 100.0,
        "Captured " + std::to_string(sr.freqs_hz.size()) + " spectrum bins (" +
            std::to_string(sr.harmonics.size()) + " harmonics found)"
    });

    output.spectrum_results.push_back(std::move(sr));
    return Result<void>::success();
}

Result<void> SweepExecutor::execute_switch_route_step(
    const SweepStep& step,
    const std::string& step_label,
    const std::vector<BiasChannelConfig>& active_bias_channels,
    SafetyController& safety) {
    if (!bench_.switch_matrix) {
        return Error::make(ErrorCode::NotConnected,
                           "SwitchRoute step requires assigned SwitchMatrix.",
                           "SweepExecutor::execute_switch_route_step");
    }
    if (step.switch_route.bank <= 0 || step.switch_route.port < 0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "SwitchRoute requires bank > 0 and port >= 0 (got bank=" +
                               std::to_string(step.switch_route.bank) + ", port=" +
                               std::to_string(step.switch_route.port) + ").",
                           "SweepExecutor::execute_switch_route_step");
    }
    if (auto chk = safety.check_compliance_and_abort_if_tripped(active_bias_channels); !chk) {
        return chk.error();
    }

    // Cold-switching protection: ensure ALL RF emitters & triggers are confirmed OFF before toggling RF relays
    if (bench_.source) {
        if (auto r = bench_.source->set_rf_enable(false); !r) {
            return r.error();
        }
    }
    if (bench_.aux_source) {
        if (auto r = bench_.aux_source->set_rf_enable(false); !r) {
            return r.error();
        }
    }
    if (bench_.awg) {
        if (auto r = bench_.awg->set_awg_enable(false); !r) {
            return r.error();
        }
    }
    if (bench_.noise_source) {
        if (auto r = bench_.noise_source->set_enr_enable(false); !r) {
            return r.error();
        }
    }
    if (bench_.pulse_timing) {
        if (auto r = bench_.pulse_timing->set_trigger_enable(false); !r) {
            return r.error();
        }
    }

    if (abort_token_.is_aborted()) {
        return Error::make(ErrorCode::Aborted, safety.abort_reason(),
                           "SweepExecutor::execute_switch_route_step");
    }

    if (auto r = bench_.switch_matrix->set_route(step.switch_route.bank, step.switch_route.port); !r) {
        return r.error();
    }

    const std::string detail =
        "Bank " + std::to_string(step.switch_route.bank) + " -> Port " +
        std::to_string(step.switch_route.port) +
        (step.switch_route.label.empty() ? "" : (" (" + step.switch_route.label + ")"));
    event_bus_.publish(ProgressEvent{step_label, 1U, 1U, 100.0, detail});
    event_bus_.log(LogLevel::Info, "SweepExecutor", "Switch routed: " + detail);
    return Result<void>::success();
}

} // namespace rflab::engine
