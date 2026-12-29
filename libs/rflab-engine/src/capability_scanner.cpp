#include <rflab/engine/capability_scanner.hpp>

#include <rflab/core/units.hpp>
#include <rflab/engine/chronograph.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace rflab::engine {

namespace {

constexpr double kFreqEpsHz = 1.0e-3;
constexpr double kPowerEpsDb = 1.0e-6;

bool role_supported_by_assignment(const RoleAssignment& assign, Role role) noexcept {
    const auto& roles = assign.capabilities.supported_roles;
    if (roles.empty()) {
        return true;
    }
    return std::find(roles.begin(), roles.end(), role) != roles.end();
}

const RoleAssignment* find_connected(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    Role role) noexcept {
    const auto it = assignments.find(role);
    if (it == assignments.end() || !it->second.connected) {
        return nullptr;
    }
    if (!role_supported_by_assignment(it->second, role)) {
        return nullptr;
    }
    return &it->second;
}

bool require_role(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    Role role,
    ScanEntry& entry,
    const RoleAssignment*& out_assignment) {
    entry.required_roles.push_back(role);
    const auto it = assignments.find(role);
    if (it == assignments.end()) {
        entry.missing_roles.push_back(role);
        entry.reasons.push_back(
            "Missing required role: " + std::string(role_to_string(role)) + ".");
        out_assignment = nullptr;
        return false;
    }
    if (!it->second.connected) {
        entry.missing_roles.push_back(role);
        entry.reasons.push_back(
            "Role " + std::string(role_to_string(role)) + " (" + it->second.resource_address +
            ") is assigned but not connected.");
        out_assignment = nullptr;
        return false;
    }
    if (!role_supported_by_assignment(it->second, role)) {
        entry.missing_roles.push_back(role);
        entry.reasons.push_back(
            "Assigned instrument '" + it->second.profile_id + "' does not support required role " +
            std::string(role_to_string(role)) + ".");
        out_assignment = nullptr;
        return false;
    }
    out_assignment = &it->second;
    return true;
}

bool check_freq_coverage(
    const RoleAssignment& assign,
    double min_hz,
    double max_hz,
    std::vector<std::string>& reasons,
    bool allow_unspecified_range = false) {
    const auto& fr = assign.capabilities.freq_range;
    if (!std::isfinite(fr.min_hz) || !std::isfinite(fr.max_hz) ||
        !std::isfinite(min_hz) || !std::isfinite(max_hz) ||
        fr.min_hz < 0.0 || (fr.max_hz > 0.0 && fr.min_hz > fr.max_hz)) {
        reasons.push_back(
            std::string(role_to_string(assign.role)) +
            " reports a non-finite or invalid frequency range.");
        return false;
    }
    if (fr.max_hz <= 0.0) {
        if (allow_unspecified_range) {
            return true;
        }
        reasons.push_back(
            std::string(role_to_string(assign.role)) +
            " reports an unspecified frequency range (0 Hz).");
        return false;
    }
    if (!(fr.min_hz <= min_hz + kFreqEpsHz && fr.max_hz + kFreqEpsHz >= max_hz)) {
        reasons.push_back(
            std::string(role_to_string(assign.role)) + " frequency range (" +
            format_freq_hz(fr.min_hz) + " - " + format_freq_hz(fr.max_hz) +
            ") does not cover requested band (" + format_freq_hz(min_hz) + " - " +
            format_freq_hz(max_hz) + ").");
        return false;
    }
    return true;
}

bool check_source_power(
    const RoleAssignment& source,
    double max_pin_dbm,
    std::vector<std::string>& reasons) {
    const auto& pr = source.capabilities.power_range;
    if (!std::isfinite(pr.min_dbm) || !std::isfinite(pr.max_dbm) ||
        !std::isfinite(max_pin_dbm) || pr.min_dbm > pr.max_dbm) {
        reasons.push_back(
            "Source reports a non-finite or invalid output power range.");
        return false;
    }
    if (!(pr.max_dbm + kPowerEpsDb >= max_pin_dbm)) {
        reasons.push_back(
            "Source max output power (" + format_power_dbm(pr.max_dbm) +
            ") is below requested max Pin (" + format_power_dbm(max_pin_dbm) + ").");
        return false;
    }
    if (!(pr.min_dbm <= max_pin_dbm + kPowerEpsDb)) {
        reasons.push_back(
            "Source min output power (" + format_power_dbm(pr.min_dbm) +
            ") exceeds requested max Pin (" + format_power_dbm(max_pin_dbm) + ").");
        return false;
    }
    return true;
}

bool check_scalar_calibration(
    const cal::ScalarBenchCalibration& scalar_cal,
    const ScanRequirements& reqs,
    int64_t eval_now_ms,
    std::vector<std::string>& reasons) {
    if (scalar_cal.is_valid_for(reqs.min_freq_hz, reqs.max_freq_hz, eval_now_ms)) {
        return true;
    }

    bool added_specific = false;
    if (scalar_cal.pin_path_loss.empty()) {
        reasons.push_back("Scalar Pin path-loss calibration table is missing.");
        added_specific = true;
    } else if (scalar_cal.pin_path_loss.min_freq_hz() > reqs.min_freq_hz + kFreqEpsHz ||
               scalar_cal.pin_path_loss.max_freq_hz() + kFreqEpsHz < reqs.max_freq_hz) {
        reasons.push_back(
            "Scalar Pin calibration band (" +
            format_freq_hz(scalar_cal.pin_path_loss.min_freq_hz()) + " - " +
            format_freq_hz(scalar_cal.pin_path_loss.max_freq_hz()) +
            ") does not cover requested band (" + format_freq_hz(reqs.min_freq_hz) + " - " +
            format_freq_hz(reqs.max_freq_hz) + ").");
        added_specific = true;
    }

    if (scalar_cal.pout_path_loss.empty()) {
        reasons.push_back("Scalar Pout path-loss calibration table is missing.");
        added_specific = true;
    } else if (scalar_cal.pout_path_loss.min_freq_hz() > reqs.min_freq_hz + kFreqEpsHz ||
               scalar_cal.pout_path_loss.max_freq_hz() + kFreqEpsHz < reqs.max_freq_hz) {
        reasons.push_back(
            "Scalar Pout calibration band (" +
            format_freq_hz(scalar_cal.pout_path_loss.min_freq_hz()) + " - " +
            format_freq_hz(scalar_cal.pout_path_loss.max_freq_hz()) +
            ") does not cover requested band (" + format_freq_hz(reqs.min_freq_hz) + " - " +
            format_freq_hz(reqs.max_freq_hz) + ").");
        added_specific = true;
    }

    if (!added_specific) {
        if (scalar_cal.calibrated_timestamp_ms <= 0) {
            reasons.push_back("Scalar bench calibration has no valid calibration timestamp.");
        } else {
            std::ostringstream oss;
            oss.imbue(std::locale::classic());
            oss << "Scalar bench calibration has expired (max age "
                << std::fixed << std::setprecision(1) << scalar_cal.max_age_hours << " h).";
            reasons.push_back(oss.str());
        }
    }

    return false;
}

bool validate_requirements_sanity(const ScanRequirements& reqs, std::vector<std::string>& reasons) {
    if (!std::isfinite(reqs.min_freq_hz) || !std::isfinite(reqs.max_freq_hz) ||
        !std::isfinite(reqs.max_pin_dbm)) {
        reasons.push_back("Scan requirements contain non-finite frequency or power values.");
        return false;
    }
    if (reqs.min_freq_hz < 0.0 || reqs.max_freq_hz <= 0.0 || reqs.min_freq_hz > reqs.max_freq_hz) {
        reasons.push_back("Invalid requested frequency band: min_freq_hz must be <= max_freq_hz and > 0.");
        return false;
    }
    return true;
}

ScanEntry eval_cw_power_sweep(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const cal::ScalarBenchCalibration& scalar_cal,
    const ScanRequirements& reqs,
    int64_t eval_now_ms) {
    ScanEntry entry;
    entry.kind = MeasurementKind::CwPowerSweep;
    entry.name = "CW Power Sweep";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* pout = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::PoutSensor, entry, pout)) {
        blocked = true;
    }

    const RoleAssignment* pin = find_connected(assignments, Role::PinSensor);

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (pout != nullptr) {
        if (!check_freq_coverage(*pout, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }
    if (pin != nullptr) {
        if (!check_freq_coverage(*pin, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    if (!check_scalar_calibration(scalar_cal, reqs, eval_now_ms, entry.reasons)) {
        entry.status = ReadinessStatus::NeedsCalibration;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Bench hardware and scalar calibration verified for CW power sweep.");
    return entry;
}

ScanEntry eval_pulsed_power_sweep(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const cal::ScalarBenchCalibration& scalar_cal,
    const ScanRequirements& reqs,
    int64_t eval_now_ms) {
    ScanEntry entry;
    entry.kind = MeasurementKind::PulsedPowerSweep;
    entry.name = "Pulsed Power Sweep";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* pout = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::PoutSensor, entry, pout)) {
        blocked = true;
    }

    const RoleAssignment* pin = find_connected(assignments, Role::PinSensor);

    // PulseTiming is required if pulsed drain is requested or if source lacks internal pulse capability
    const bool need_timing = reqs.pulse_plan.pulsed_drain ||
                             (source != nullptr && !source->capabilities.supports_pulse);
    const RoleAssignment* timing = nullptr;
    if (need_timing) {
        if (!require_role(assignments, Role::PulseTiming, entry, timing)) {
            blocked = true;
        }
    } else {
        timing = find_connected(assignments, Role::PulseTiming);
    }

    if (reqs.pulse_plan.pulsed_drain) {
        const RoleAssignment* bias = nullptr;
        if (!require_role(assignments, Role::BiasSupply, entry, bias)) {
            blocked = true;
        }
        (void)bias;
    }

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (pout != nullptr) {
        if (!check_freq_coverage(*pout, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }
    if (pin != nullptr) {
        if (!check_freq_coverage(*pin, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    const std::optional<InstrumentCapabilities> src_caps =
        (source != nullptr) ? std::make_optional(source->capabilities) : std::nullopt;
    const std::optional<InstrumentCapabilities> pin_caps =
        (pin != nullptr) ? std::make_optional(pin->capabilities) : std::nullopt;
    const std::optional<InstrumentCapabilities> pout_caps =
        (pout != nullptr) ? std::make_optional(pout->capabilities) : std::nullopt;
    const std::optional<InstrumentCapabilities> timing_caps =
        (timing != nullptr) ? std::make_optional(timing->capabilities) : std::nullopt;

    const TimingValidationResult timing_val =
        ChronographSolver::validate(reqs.pulse_plan, src_caps, pin_caps, pout_caps, timing_caps);
    if (!timing_val.valid) {
        blocked = true;
        for (const auto& v : timing_val.violations) {
            if (v.severity == "error") {
                entry.reasons.push_back("Chronograph [" + v.code + "]: " + v.message);
            }
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    if (!check_scalar_calibration(scalar_cal, reqs, eval_now_ms, entry.reasons)) {
        entry.status = ReadinessStatus::NeedsCalibration;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Pulsed RF instruments, chronograph timing, and scalar calibration verified.");
    for (const auto& v : timing_val.violations) {
        if (v.severity == "warning") {
            entry.reasons.push_back("Warning [" + v.code + "]: " + v.message);
        }
    }
    return entry;
}

ScanEntry eval_p1db_and_pae(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const cal::ScalarBenchCalibration& scalar_cal,
    const ScanRequirements& reqs,
    int64_t eval_now_ms) {
    ScanEntry entry;
    entry.kind = MeasurementKind::P1dBAndPae;
    entry.name = "P1dB & PAE Compression";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* pin = nullptr;
    const RoleAssignment* pout = nullptr;
    const RoleAssignment* bias = nullptr;

    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::PinSensor, entry, pin)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::PoutSensor, entry, pout)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::BiasSupply, entry, bias)) {
        blocked = true;
    }
    (void)bias;

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (pin != nullptr) {
        if (!check_freq_coverage(*pin, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }
    if (pout != nullptr) {
        if (!check_freq_coverage(*pout, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (reqs.require_pulsed) {
        const bool need_timing = reqs.pulse_plan.pulsed_drain ||
                                 (source != nullptr && !source->capabilities.supports_pulse);
        const RoleAssignment* timing = nullptr;
        if (need_timing) {
            if (!require_role(assignments, Role::PulseTiming, entry, timing)) {
                blocked = true;
            }
        } else {
            timing = find_connected(assignments, Role::PulseTiming);
        }

        const std::optional<InstrumentCapabilities> src_caps =
            (source != nullptr) ? std::make_optional(source->capabilities) : std::nullopt;
        const std::optional<InstrumentCapabilities> pin_caps =
            (pin != nullptr) ? std::make_optional(pin->capabilities) : std::nullopt;
        const std::optional<InstrumentCapabilities> pout_caps =
            (pout != nullptr) ? std::make_optional(pout->capabilities) : std::nullopt;
        const std::optional<InstrumentCapabilities> timing_caps =
            (timing != nullptr) ? std::make_optional(timing->capabilities) : std::nullopt;

        const TimingValidationResult timing_val =
            ChronographSolver::validate(reqs.pulse_plan, src_caps, pin_caps, pout_caps, timing_caps);
        if (!timing_val.valid) {
            blocked = true;
            for (const auto& v : timing_val.violations) {
                if (v.severity == "error") {
                    entry.reasons.push_back("Chronograph [" + v.code + "]: " + v.message);
                }
            }
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    if (!check_scalar_calibration(scalar_cal, reqs, eval_now_ms, entry.reasons)) {
        entry.status = ReadinessStatus::NeedsCalibration;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Full PA characterization bench (Source, Pin, Pout, Bias) and scalar cal verified.");
    return entry;
}

ScanEntry eval_vna_sparameters(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    bool vna_calibrated,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::VnaSParameters;
    entry.name = "VNA S-Parameters";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* vna = nullptr;
    if (!require_role(assignments, Role::Vna, entry, vna)) {
        blocked = true;
    }
    if (vna != nullptr) {
        if (!check_freq_coverage(*vna, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    if (!vna_calibrated) {
        entry.status = ReadinessStatus::NeedsCalibration;
        entry.reasons.push_back("VNA 2-port SOLT calibration is not loaded.");
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("VNA frequency coverage and SOLT calibration verified.");
    return entry;
}

ScanEntry eval_spectrum_harmonics(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::SpectrumHarmonics;
    entry.name = "Spectrum & Harmonics";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* sa = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::SpectrumAnalyzer, entry, sa)) {
        blocked = true;
    }

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }

    if (sa != nullptr) {
        const auto& fr = sa->capabilities.freq_range;
        const double second_harmonic_min_hz = 2.0 * reqs.min_freq_hz;
        if (!std::isfinite(fr.min_hz) || !std::isfinite(fr.max_hz) ||
            fr.min_hz < 0.0 || fr.max_hz <= 0.0 || fr.min_hz > fr.max_hz) {
            entry.reasons.push_back("SpectrumAnalyzer reports an unspecified or invalid frequency range.");
            blocked = true;
        } else {
            if (!(fr.min_hz <= reqs.min_freq_hz + kFreqEpsHz)) {
                entry.reasons.push_back(
                    "SpectrumAnalyzer min frequency (" + format_freq_hz(fr.min_hz) +
                    ") is above fundamental min frequency (" + format_freq_hz(reqs.min_freq_hz) + ").");
                blocked = true;
            }
            if (!(fr.max_hz + kFreqEpsHz >= reqs.max_freq_hz)) {
                entry.reasons.push_back(
                    "SpectrumAnalyzer max frequency (" + format_freq_hz(fr.max_hz) +
                    ") does not cover requested fundamental max frequency (" +
                    format_freq_hz(reqs.max_freq_hz) + ").");
                blocked = true;
            }
            if (!(fr.max_hz + kFreqEpsHz >= second_harmonic_min_hz)) {
                entry.reasons.push_back(
                    "SpectrumAnalyzer max frequency (" + format_freq_hz(fr.max_hz) +
                    ") is below 2nd harmonic of min_freq_hz (" +
                    format_freq_hz(second_harmonic_min_hz) + ").");
                blocked = true;
            }
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Source and SpectrumAnalyzer verified (at least 2nd harmonic observable).");
    if (sa != nullptr && sa->capabilities.freq_range.max_hz + kFreqEpsHz < 2.0 * reqs.max_freq_hz) {
        entry.reasons.push_back(
            "Note: 2nd harmonic at upper band edge (" + format_freq_hz(2.0 * reqs.max_freq_hz) +
            ") exceeds SpectrumAnalyzer max frequency (" +
            format_freq_hz(sa->capabilities.freq_range.max_hz) + ").");
    }
    return entry;
}

ScanEntry eval_acpr_channel_power(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::AcprChannelPower;
    entry.name = "ACPR & Channel Power";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* sa = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::SpectrumAnalyzer, entry, sa)) {
        blocked = true;
    }

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (sa != nullptr) {
        if (!check_freq_coverage(*sa, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Source and SpectrumAnalyzer frequency/power coverage verified for ACPR.");
    return entry;
}

ScanEntry eval_multi_port_switch_sweep(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::MultiPortSwitchSweep;
    entry.name = "Multi-Port Switch Sweep";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* sw = nullptr;
    if (!require_role(assignments, Role::SwitchMatrix, entry, sw)) {
        blocked = true;
    }

    if (sw != nullptr) {
        if (!check_freq_coverage(*sw, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons,
                                 /*allow_unspecified_range=*/true)) {
            blocked = true;
        }
        if (sw->capabilities.num_ports < 2) {
            blocked = true;
            entry.reasons.push_back(
                "SwitchMatrix reports " + std::to_string(sw->capabilities.num_ports) +
                " port(s); multi-port switch sweep requires >= 2 ports.");
        }
    }

    const RoleAssignment* vna = find_connected(assignments, Role::Vna);
    const RoleAssignment* source = find_connected(assignments, Role::Source);
    const RoleAssignment* pout = find_connected(assignments, Role::PoutSensor);

    const bool has_vna_path = (vna != nullptr);
    const bool has_scalar_path = (source != nullptr && pout != nullptr);

    if (!has_vna_path && !has_scalar_path) {
        blocked = true;
        entry.required_roles.push_back(Role::Vna);
        entry.missing_roles.push_back(Role::Vna);
        if (source == nullptr) {
            entry.missing_roles.push_back(Role::Source);
        }
        if (pout == nullptr) {
            entry.missing_roles.push_back(Role::PoutSensor);
        }
        entry.reasons.push_back(
            "Multi-port switch sweep requires VNA or (Source + PoutSensor) alongside SwitchMatrix.");
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    std::vector<std::string> vna_errors;
    bool vna_ok = false;
    if (has_vna_path) {
        entry.required_roles.push_back(Role::Vna);
        vna_ok = check_freq_coverage(*vna, reqs.min_freq_hz, reqs.max_freq_hz, vna_errors);
    }

    std::vector<std::string> scalar_errors;
    bool scalar_ok = false;
    if (has_scalar_path) {
        if (!has_vna_path) {
            entry.required_roles.push_back(Role::Source);
            entry.required_roles.push_back(Role::PoutSensor);
        }
        const bool src_f_ok = check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, scalar_errors);
        const bool src_p_ok = check_source_power(*source, reqs.max_pin_dbm, scalar_errors);
        const bool pout_f_ok = check_freq_coverage(*pout, reqs.min_freq_hz, reqs.max_freq_hz, scalar_errors);
        scalar_ok = src_f_ok && src_p_ok && pout_f_ok;
    }

    if (!vna_ok && !scalar_ok) {
        blocked = true;
        for (const auto& msg : vna_errors) {
            entry.reasons.push_back(msg);
        }
        for (const auto& msg : scalar_errors) {
            entry.reasons.push_back(msg);
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    if (vna_ok && scalar_ok) {
        entry.reasons.push_back("SwitchMatrix verified with both VNA and scalar (Source + Pout) engines.");
    } else if (vna_ok) {
        entry.reasons.push_back("SwitchMatrix + VNA multi-port sweep path verified.");
    } else {
        entry.reasons.push_back("SwitchMatrix + Source/Pout multi-port scalar sweep path verified.");
    }
    return entry;
}

ScanEntry eval_noise_figure_yfactor(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::NoiseFigureYFactor;
    entry.name = "Noise Figure (Y-Factor)";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* ns = nullptr;
    const RoleAssignment* sa = nullptr;
    if (!require_role(assignments, Role::NoiseSource, entry, ns)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::SpectrumAnalyzer, entry, sa)) {
        blocked = true;
    }

    if (ns != nullptr) {
        if (!check_freq_coverage(*ns, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }
    if (sa != nullptr) {
        if (!check_freq_coverage(*sa, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("ENR NoiseSource and SpectrumAnalyzer verified for Y-factor Noise Figure.");
    if (find_connected(assignments, Role::BiasSupply) != nullptr) {
        entry.reasons.push_back("Optional BiasSupply connected for active LNA/PA biasing.");
    }
    return entry;
}

ScanEntry eval_two_tone_imd3(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::TwoToneImd3;
    entry.name = "Two-Tone IMD3 / OIP3";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* aux_source = nullptr;
    const RoleAssignment* sa = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::AuxSource, entry, aux_source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::SpectrumAnalyzer, entry, sa)) {
        blocked = true;
    }

    if (source != nullptr && aux_source != nullptr &&
        !source->resource_address.empty() &&
        detail::iequals_ascii(source->resource_address, aux_source->resource_address)) {
        blocked = true;
        entry.reasons.push_back(
            "Two-tone IMD3 requires two distinct RF sources; Source and AuxSource share identical resource address '" +
            source->resource_address + "'.");
    }

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (aux_source != nullptr) {
        if (!check_freq_coverage(*aux_source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*aux_source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (sa != nullptr) {
        if (!check_freq_coverage(*sa, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Dual RF sources (Source + AuxSource) and SpectrumAnalyzer verified for IMD3/OIP3.");
    return entry;
}

ScanEntry eval_phase_noise(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::PhaseNoise;
    entry.name = "Phase Noise & RMS Jitter";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* sa = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::SpectrumAnalyzer, entry, sa)) {
        blocked = true;
    }

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (sa != nullptr) {
        if (!check_freq_coverage(*sa, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Source and SpectrumAnalyzer verified for SSB phase noise and jitter integration.");
    return entry;
}

ScanEntry eval_vna_4port_mixed_mode_tdr(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    bool vna_calibrated,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::Vna4PortMixedModeTdr;
    entry.name = "4-Port Mixed-Mode VNA & TDR";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* vna = nullptr;
    if (!require_role(assignments, Role::Vna, entry, vna)) {
        blocked = true;
    }
    if (vna != nullptr) {
        if (!check_freq_coverage(*vna, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (vna->capabilities.num_ports < 4) {
            blocked = true;
            entry.reasons.push_back(
                "VNA reports " + std::to_string(vna->capabilities.num_ports) +
                " port(s); 4-port mixed-mode S-parameters and TDR require >= 4 ports.");
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    if (!vna_calibrated) {
        entry.status = ReadinessStatus::NeedsCalibration;
        entry.reasons.push_back("4-port VNA calibration (TRL/SOLT) is not loaded.");
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("4-port VNA frequency coverage and calibration verified for mixed-mode S-params & TDR.");
    return entry;
}

ScanEntry eval_iq_modulation_evm_dpd(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::IqModulationEvmDpd;
    entry.name = "IQ Modulation, EVM & DPD";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* awg = find_connected(assignments, Role::Awg);
    const RoleAssignment* source = find_connected(assignments, Role::Source);
    const RoleAssignment* sa = find_connected(assignments, Role::SpectrumAnalyzer);
    const RoleAssignment* scope = find_connected(assignments, Role::Oscilloscope);

    bool tx_ok = false;
    if (awg == nullptr && source == nullptr) {
        blocked = true;
        entry.required_roles.push_back(Role::Awg);
        entry.missing_roles.push_back(Role::Awg);
        entry.reasons.push_back("Requires AWG (or RF Source) for modulated IQ stimulus.");
    } else {
        std::vector<std::string> tx_errors;
        if (awg != nullptr) {
            entry.required_roles.push_back(Role::Awg);
            tx_ok = check_freq_coverage(*awg, reqs.min_freq_hz, reqs.max_freq_hz, tx_errors,
                                        /*allow_unspecified_range=*/true);
        }
        if (source != nullptr) {
            if (awg == nullptr) {
                entry.required_roles.push_back(Role::Source);
            }
            const bool src_ok = check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, tx_errors);
            tx_ok = tx_ok || src_ok;
        }
        if (!tx_ok) {
            blocked = true;
            for (const auto& msg : tx_errors) {
                entry.reasons.push_back(msg);
            }
        }
    }

    bool rx_ok = false;
    if (sa == nullptr && scope == nullptr) {
        blocked = true;
        entry.required_roles.push_back(Role::SpectrumAnalyzer);
        entry.missing_roles.push_back(Role::SpectrumAnalyzer);
        entry.reasons.push_back("Requires SpectrumAnalyzer (or Oscilloscope) for IQ/eye demodulation.");
    } else {
        std::vector<std::string> rx_errors;
        if (sa != nullptr) {
            entry.required_roles.push_back(Role::SpectrumAnalyzer);
            rx_ok = check_freq_coverage(*sa, reqs.min_freq_hz, reqs.max_freq_hz, rx_errors);
        }
        if (scope != nullptr) {
            if (sa == nullptr) {
                entry.required_roles.push_back(Role::Oscilloscope);
            }
            const bool scope_ok = check_freq_coverage(*scope, reqs.min_freq_hz, reqs.max_freq_hz, rx_errors,
                                                      /*allow_unspecified_range=*/true);
            rx_ok = rx_ok || scope_ok;
        }
        if (!rx_ok) {
            blocked = true;
            for (const auto& msg : rx_errors) {
                entry.reasons.push_back(msg);
            }
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Modulated TX/RX bench verified for QAM EVM, MER, eye diagram, and DPD.");
    return entry;
}

ScanEntry eval_load_pull_contours(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::LoadPullContours;
    entry.name = "Load-Pull & Smith Contours";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* source = nullptr;
    const RoleAssignment* pout = nullptr;
    const RoleAssignment* tuner = nullptr;
    if (!require_role(assignments, Role::Source, entry, source)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::PoutSensor, entry, pout)) {
        blocked = true;
    }
    if (!require_role(assignments, Role::LoadPullTuner, entry, tuner)) {
        blocked = true;
    }

    const RoleAssignment* pin = find_connected(assignments, Role::PinSensor);

    if (source != nullptr) {
        if (!check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
        if (!check_source_power(*source, reqs.max_pin_dbm, entry.reasons)) {
            blocked = true;
        }
    }
    if (pout != nullptr) {
        if (!check_freq_coverage(*pout, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }
    if (tuner != nullptr) {
        if (!check_freq_coverage(*tuner, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons,
                                 /*allow_unspecified_range=*/true)) {
            blocked = true;
        }
    }
    if (pin != nullptr) {
        if (!check_freq_coverage(*pin, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons)) {
            blocked = true;
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    entry.reasons.push_back("Source, PoutSensor, and LoadPullTuner verified for Smith Chart load-pull contours.");
    return entry;
}

ScanEntry eval_wafer_map_sweep(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const ScanRequirements& reqs) {
    ScanEntry entry;
    entry.kind = MeasurementKind::WaferMapSweep;
    entry.name = "On-Wafer Prober Die Map";

    bool blocked = !validate_requirements_sanity(reqs, entry.reasons);

    const RoleAssignment* prober = nullptr;
    if (!require_role(assignments, Role::WaferProber, entry, prober)) {
        blocked = true;
    }
    if (prober != nullptr) {
        if (!check_freq_coverage(*prober, reqs.min_freq_hz, reqs.max_freq_hz, entry.reasons,
                                 /*allow_unspecified_range=*/true)) {
            blocked = true;
        }
    }

    const RoleAssignment* vna = find_connected(assignments, Role::Vna);
    const RoleAssignment* source = find_connected(assignments, Role::Source);
    const RoleAssignment* pout = find_connected(assignments, Role::PoutSensor);

    const bool has_vna_path = (vna != nullptr);
    const bool has_scalar_path = (source != nullptr && pout != nullptr);

    if (!has_vna_path && !has_scalar_path) {
        blocked = true;
        entry.required_roles.push_back(Role::Vna);
        entry.missing_roles.push_back(Role::Vna);
        if (source == nullptr) {
            entry.missing_roles.push_back(Role::Source);
        }
        if (pout == nullptr) {
            entry.missing_roles.push_back(Role::PoutSensor);
        }
        entry.reasons.push_back(
            "Wafer map sweep requires VNA or (Source + PoutSensor) alongside WaferProber.");
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    std::vector<std::string> vna_errors;
    bool vna_ok = false;
    if (has_vna_path) {
        entry.required_roles.push_back(Role::Vna);
        vna_ok = check_freq_coverage(*vna, reqs.min_freq_hz, reqs.max_freq_hz, vna_errors);
    }

    std::vector<std::string> scalar_errors;
    bool scalar_ok = false;
    if (has_scalar_path) {
        if (!has_vna_path) {
            entry.required_roles.push_back(Role::Source);
            entry.required_roles.push_back(Role::PoutSensor);
        }
        const bool src_f_ok = check_freq_coverage(*source, reqs.min_freq_hz, reqs.max_freq_hz, scalar_errors);
        const bool src_p_ok = check_source_power(*source, reqs.max_pin_dbm, scalar_errors);
        const bool pout_f_ok = check_freq_coverage(*pout, reqs.min_freq_hz, reqs.max_freq_hz, scalar_errors);
        scalar_ok = src_f_ok && src_p_ok && pout_f_ok;
    }

    if (!vna_ok && !scalar_ok) {
        blocked = true;
        for (const auto& msg : vna_errors) {
            entry.reasons.push_back(msg);
        }
        for (const auto& msg : scalar_errors) {
            entry.reasons.push_back(msg);
        }
    }

    if (blocked) {
        entry.status = ReadinessStatus::Blocked;
        return entry;
    }

    entry.status = ReadinessStatus::Available;
    if (vna_ok && scalar_ok) {
        entry.reasons.push_back("WaferProber verified with both VNA and scalar (Source + Pout) die-test engines.");
    } else if (vna_ok) {
        entry.reasons.push_back("WaferProber + VNA die-map path verified.");
    } else {
        entry.reasons.push_back("WaferProber + Source/Pout die-map path verified.");
    }
    return entry;
}

} // namespace

ScanReport CapabilityScanner::scan(
    const std::unordered_map<Role, RoleAssignment>& assignments,
    const cal::ScalarBenchCalibration& scalar_cal,
    bool vna_calibrated,
    const ScanRequirements& reqs,
    int64_t now_ms) {
    const int64_t eval_now_ms = (now_ms > 0) ? now_ms : current_timestamp_ms();

    ScanReport report{};
    report.timestamp_ms = eval_now_ms;

    // Populate bench snapshot in deterministic Role enum order
    for (const Role role : all_roles()) {
        if (const auto it = assignments.find(role); it != assignments.end()) {
            report.bench.push_back(it->second);
        }
    }

    report.measurements.reserve(14);
    report.measurements.push_back(eval_cw_power_sweep(assignments, scalar_cal, reqs, eval_now_ms));
    report.measurements.push_back(eval_pulsed_power_sweep(assignments, scalar_cal, reqs, eval_now_ms));
    report.measurements.push_back(eval_p1db_and_pae(assignments, scalar_cal, reqs, eval_now_ms));
    report.measurements.push_back(eval_vna_sparameters(assignments, vna_calibrated, reqs));
    report.measurements.push_back(eval_spectrum_harmonics(assignments, reqs));
    report.measurements.push_back(eval_acpr_channel_power(assignments, reqs));
    report.measurements.push_back(eval_multi_port_switch_sweep(assignments, reqs));
    report.measurements.push_back(eval_noise_figure_yfactor(assignments, reqs));
    report.measurements.push_back(eval_two_tone_imd3(assignments, reqs));
    report.measurements.push_back(eval_phase_noise(assignments, reqs));
    report.measurements.push_back(eval_vna_4port_mixed_mode_tdr(assignments, vna_calibrated, reqs));
    report.measurements.push_back(eval_iq_modulation_evm_dpd(assignments, reqs));
    report.measurements.push_back(eval_load_pull_contours(assignments, reqs));
    report.measurements.push_back(eval_wafer_map_sweep(assignments, reqs));

    return report;
}

} // namespace rflab::engine
