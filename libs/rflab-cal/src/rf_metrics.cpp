#include "rflab/cal/rf_metrics.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace rflab::cal {

namespace {

struct SweepPoint {
    double pin_dbm{0.0};
    double pout_dbm{0.0};
    double gain_db{0.0};
};

bool find_compression_crossing(const std::vector<SweepPoint>& pts,
                               double target_gain_db,
                               double& pin_out,
                               double& pout_out) {
    for (std::size_t i = 1U; i < pts.size(); ++i) {
        const double g0 = pts[i - 1U].gain_db;
        const double g1 = pts[i].gain_db;
        if (g0 > target_gain_db && g1 <= target_gain_db) {
            const double dg = g1 - g0; // strictly negative
            const double t = (dg != 0.0)
                                 ? std::clamp((target_gain_db - g0) / dg, 0.0, 1.0)
                                 : 1.0;
            pin_out = pts[i - 1U].pin_dbm + t * (pts[i].pin_dbm - pts[i - 1U].pin_dbm);
            pout_out = pts[i - 1U].pout_dbm + t * (pts[i].pout_dbm - pts[i - 1U].pout_dbm);
            return true;
        }
    }
    return false;
}

} // namespace

CompressionSummary extract_compression(const std::vector<double>& pin_dbm,
                                       const std::vector<double>& pout_dbm) {
    CompressionSummary summary{};
    if (pin_dbm.empty() || pin_dbm.size() != pout_dbm.size()) {
        return summary;
    }

    std::vector<SweepPoint> pts;
    pts.reserve(pin_dbm.size());
    for (std::size_t i = 0; i < pin_dbm.size(); ++i) {
        if (std::isfinite(pin_dbm[i]) && std::isfinite(pout_dbm[i])) {
            const double gain_db = pout_dbm[i] - pin_dbm[i];
            if (std::isfinite(gain_db)) {
                pts.push_back(SweepPoint{pin_dbm[i], pout_dbm[i], gain_db});
            }
        }
    }
    if (pts.empty()) {
        return summary;
    }

    std::stable_sort(pts.begin(), pts.end(),
                     [](const SweepPoint& a, const SweepPoint& b) {
                         return a.pin_dbm < b.pin_dbm;
                     });

    // Saturated output power: maximum Pout observed across the sweep
    double psat = pts[0].pout_dbm;
    for (const auto& pt : pts) {
        if (pt.pout_dbm > psat) {
            psat = pt.pout_dbm;
        }
    }
    summary.psat_dbm = psat;

    // Small-signal gain: average up to the first 3 lowest-drive points when we have
    // a dense sweep (N >= 6) and those points lie in a flat linear region (spread <= 0.15 dB);
    // otherwise use the lowest-drive point directly to avoid bias on coarse sweeps.
    double g_ss = pts[0].gain_db;
    if (pts.size() >= 6U) {
        const double g_min = std::min(pts[0].gain_db, std::min(pts[1].gain_db, pts[2].gain_db));
        const double g_max = std::max(pts[0].gain_db, std::max(pts[1].gain_db, pts[2].gain_db));
        if ((g_max - g_min) <= 0.15) {
            g_ss = (pts[0].gain_db + pts[1].gain_db + pts[2].gain_db) / 3.0;
        }
    }
    summary.small_signal_gain_db = g_ss;

    summary.p1db_found = find_compression_crossing(pts, g_ss - 1.0,
                                                   summary.p1db_in_dbm,
                                                   summary.p1db_out_dbm);
    summary.p3db_found = find_compression_crossing(pts, g_ss - 3.0,
                                                   summary.p3db_in_dbm,
                                                   summary.p3db_out_dbm);

    return summary;
}

double compute_pae_pct(double pin_dbm, double pout_dbm, double p_dc_watts, double duty_cycle) {
    if (!std::isfinite(pin_dbm) || !std::isfinite(pout_dbm) ||
        !std::isfinite(p_dc_watts) || !std::isfinite(duty_cycle)) {
        return 0.0;
    }
    if (p_dc_watts <= 1e-12 || duty_cycle <= 0.0 || duty_cycle > 1.0) {
        return 0.0;
    }
    const double p_in_w = dbm_to_watts(pin_dbm);
    const double p_out_w = dbm_to_watts(pout_dbm);
    const double pae = 100.0 * duty_cycle * (p_out_w - p_in_w) / p_dc_watts;
    return std::isfinite(pae) ? pae : 0.0;
}

double compute_drain_eff_pct(double pout_dbm, double p_dc_watts, double duty_cycle) {
    if (!std::isfinite(pout_dbm) || !std::isfinite(p_dc_watts) || !std::isfinite(duty_cycle)) {
        return 0.0;
    }
    if (p_dc_watts <= 1e-12 || duty_cycle <= 0.0 || duty_cycle > 1.0) {
        return 0.0;
    }
    const double p_out_w = dbm_to_watts(pout_dbm);
    const double eff = 100.0 * duty_cycle * p_out_w / p_dc_watts;
    return std::isfinite(eff) ? eff : 0.0;
}

double compute_vswr(const Complex& gamma) {
    const double mag = std::abs(gamma);
    if (!std::isfinite(mag) || mag >= 1.0 - 1e-12) {
        return std::numeric_limits<double>::infinity();
    }
    return (1.0 + mag) / (1.0 - mag);
}

double compute_return_loss_db(const Complex& gamma) {
    if (!std::isfinite(gamma.real()) || !std::isfinite(gamma.imag())) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double mag = std::abs(gamma);
    if (!std::isfinite(mag)) {
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double rl = -lin_mag_to_db(mag);
    return (rl == 0.0) ? 0.0 : rl;
}

Result<AcprMetrics> compute_acpr(const std::vector<double>& freqs_hz,
                                 const std::vector<double>& power_dbm,
                                 double center_hz,
                                 double main_bw_hz,
                                 double adj_offset_hz,
                                 double adj_bw_hz) {
    if (freqs_hz.empty() || freqs_hz.size() != power_dbm.size()) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Spectrum frequency and power arrays must be non-empty and equal length",
                           "compute_acpr");
    }
    if (!std::isfinite(center_hz) || !std::isfinite(main_bw_hz) ||
        !std::isfinite(adj_offset_hz) || !std::isfinite(adj_bw_hz) ||
        main_bw_hz <= 0.0 || adj_offset_hz <= 0.0 || adj_bw_hz <= 0.0) {
        return Error::make(ErrorCode::InvalidArgument,
                           "ACPR bandwidths and offset must be positive finite values",
                           "compute_acpr");
    }
    if (adj_offset_hz < 0.5 * (main_bw_hz + adj_bw_hz) - 1e-6) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Adjacent channels overlap main channel bandwidth",
                           "compute_acpr");
    }

    std::vector<std::pair<double, double>> bins;
    bins.reserve(freqs_hz.size());
    for (std::size_t i = 0U; i < freqs_hz.size(); ++i) {
        if (std::isfinite(freqs_hz[i]) && std::isfinite(power_dbm[i])) {
            bins.emplace_back(freqs_hz[i], power_dbm[i]);
        }
    }
    std::stable_sort(bins.begin(), bins.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<std::pair<double, double>> unique_bins;
    unique_bins.reserve(bins.size());
    for (const auto& pt : bins) {
        if (!unique_bins.empty() && std::abs(pt.first - unique_bins.back().first) <= 1e-9) {
            unique_bins.back().second = pt.second;
        } else {
            unique_bins.push_back(pt);
        }
    }

    const double main_lo = center_hz - 0.5 * main_bw_hz;
    const double main_hi = center_hz + 0.5 * main_bw_hz;

    const double lower_center = center_hz - adj_offset_hz;
    const double lower_lo = lower_center - 0.5 * adj_bw_hz;
    const double lower_hi = lower_center + 0.5 * adj_bw_hz;

    const double upper_center = center_hz + adj_offset_hz;
    const double upper_lo = upper_center - 0.5 * adj_bw_hz;
    const double upper_hi = upper_center + 0.5 * adj_bw_hz;

    double main_w = 0.0;
    double lower_w = 0.0;
    double upper_w = 0.0;
    std::size_t main_bins = 0U;
    std::size_t lower_bins = 0U;
    std::size_t upper_bins = 0U;
    bool has_upper_right_edge = false;
    double upper_right_edge_w = 0.0;

    for (const auto& [f, p_dbm] : unique_bins) {
        const double p_w = dbm_to_watts(p_dbm);
        if (!std::isfinite(p_w)) {
            continue;
        }
        if (f >= main_lo && f < main_hi) {
            main_w += p_w;
            ++main_bins;
        } else if (f >= lower_lo && f < lower_hi) {
            lower_w += p_w;
            ++lower_bins;
        } else if (f >= upper_lo && f < upper_hi) {
            upper_w += p_w;
            ++upper_bins;
        } else if (f == upper_hi) {
            has_upper_right_edge = true;
            upper_right_edge_w = p_w;
        }
    }

    if (upper_bins == 0U && has_upper_right_edge) {
        upper_w += upper_right_edge_w;
        ++upper_bins;
    }

    if (main_bins == 0U) {
        return Error::make(ErrorCode::InvalidArgument,
                           "No spectrum bins found inside main channel bandwidth",
                           "compute_acpr");
    }
    if (lower_bins == 0U || upper_bins == 0U) {
        return Error::make(ErrorCode::InvalidArgument,
                           "Spectrum trace does not cover both lower and upper adjacent channels",
                           "compute_acpr");
    }

    AcprMetrics metrics{};
    metrics.main_power_dbm = watts_to_dbm(main_w);
    metrics.lower_adj_dbm = watts_to_dbm(lower_w);
    metrics.upper_adj_dbm = watts_to_dbm(upper_w);
    metrics.acpr_lower_dbc = metrics.lower_adj_dbm - metrics.main_power_dbm;
    metrics.acpr_upper_dbc = metrics.upper_adj_dbm - metrics.main_power_dbm;
    return metrics;
}

std::vector<HarmonicEntry> extract_harmonics(const std::vector<double>& freqs_hz,
                                             const std::vector<double>& power_dbm,
                                             double fundamental_hz,
                                             int max_order,
                                             double search_window_hz) {
    std::vector<HarmonicEntry> result;
    if (freqs_hz.empty() || freqs_hz.size() != power_dbm.size() ||
        !std::isfinite(fundamental_hz) || fundamental_hz <= 0.0 ||
        max_order < 1 || !std::isfinite(search_window_hz) || search_window_hz < 0.0) {
        return result;
    }

    result.reserve(static_cast<std::size_t>(max_order));
    bool has_fundamental = false;
    double fundamental_dbm = -150.0;
    const double eff_win = std::min(search_window_hz, 0.49 * fundamental_hz);

    for (int n = 1; n <= max_order; ++n) {
        const double target_hz = fundamental_hz * static_cast<double>(n);
        const double f_lo = std::max(0.0, target_hz - eff_win);
        const double f_hi = target_hz + eff_win;

        bool found = false;
        double best_freq = target_hz;
        double best_power = -std::numeric_limits<double>::infinity();

        for (std::size_t i = 0; i < freqs_hz.size(); ++i) {
            const double f = freqs_hz[i];
            const double p = power_dbm[i];
            if (!std::isfinite(f) || !std::isfinite(p)) {
                continue;
            }
            if (f >= f_lo && f <= f_hi) {
                if (!found || p > best_power) {
                    found = true;
                    best_power = p;
                    best_freq = f;
                }
            }
        }

        if (found) {
            HarmonicEntry entry{};
            entry.order = static_cast<int32_t>(n);
            entry.freq_hz = best_freq;
            entry.power_dbm = best_power;
            entry.dbc = 0.0;
            if (n == 1) {
                has_fundamental = true;
                fundamental_dbm = best_power;
            }
            result.push_back(entry);
        }
    }

    if (has_fundamental) {
        for (auto& entry : result) {
            const double dbc = entry.power_dbm - fundamental_dbm;
            entry.dbc = (dbc == 0.0) ? 0.0 : dbc;
        }
    } else {
        for (auto& entry : result) {
            entry.dbc = std::numeric_limits<double>::quiet_NaN();
        }
    }

    return result;
}

} // namespace rflab::cal
