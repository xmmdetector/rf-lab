#pragma once

#include <rflab/core/measurement_types.hpp>

#include <nlohmann/json.hpp>

namespace rflab {

void to_json(nlohmann::json& j, Role v);
void from_json(const nlohmann::json& j, Role& v);

void to_json(nlohmann::json& j, ReadinessStatus v);
void from_json(const nlohmann::json& j, ReadinessStatus& v);

void to_json(nlohmann::json& j, MeasurementKind v);
void from_json(const nlohmann::json& j, MeasurementKind& v);

void to_json(nlohmann::json& j, const FrequencyRange& v);
void from_json(const nlohmann::json& j, FrequencyRange& v);

void to_json(nlohmann::json& j, const PowerRange& v);
void from_json(const nlohmann::json& j, PowerRange& v);

void to_json(nlohmann::json& j, const InstrumentCapabilities& v);
void from_json(const nlohmann::json& j, InstrumentCapabilities& v);

void to_json(nlohmann::json& j, const RoleAssignment& v);
void from_json(const nlohmann::json& j, RoleAssignment& v);

void to_json(nlohmann::json& j, const ScanEntry& v);
void from_json(const nlohmann::json& j, ScanEntry& v);

void to_json(nlohmann::json& j, const ScanReport& v);
void from_json(const nlohmann::json& j, ScanReport& v);

void to_json(nlohmann::json& j, const BiasChannelConfig& v);
void from_json(const nlohmann::json& j, BiasChannelConfig& v);

void to_json(nlohmann::json& j, const BiasReading& v);
void from_json(const nlohmann::json& j, BiasReading& v);

void to_json(nlohmann::json& j, const PulseTimingPlan& v);
void from_json(const nlohmann::json& j, PulseTimingPlan& v);

void to_json(nlohmann::json& j, const TimingViolation& v);
void from_json(const nlohmann::json& j, TimingViolation& v);

void to_json(nlohmann::json& j, const TimingValidationResult& v);
void from_json(const nlohmann::json& j, TimingValidationResult& v);

void to_json(nlohmann::json& j, const PowerSweepPoint& v);
void from_json(const nlohmann::json& j, PowerSweepPoint& v);

void to_json(nlohmann::json& j, const PowerSweepResult& v);
void from_json(const nlohmann::json& j, PowerSweepResult& v);

void to_json(nlohmann::json& j, const VnaPoint& v);
void from_json(const nlohmann::json& j, VnaPoint& v);

void to_json(nlohmann::json& j, const VnaSweepResult& v);
void from_json(const nlohmann::json& j, VnaSweepResult& v);

void to_json(nlohmann::json& j, const HarmonicPeak& v);
void from_json(const nlohmann::json& j, HarmonicPeak& v);

void to_json(nlohmann::json& j, const SpectrumResult& v);
void from_json(const nlohmann::json& j, SpectrumResult& v);

void to_json(nlohmann::json& j, const SwitchRoute& v);
void from_json(const nlohmann::json& j, SwitchRoute& v);

void to_json(nlohmann::json& j, SpecOutcome v);
void from_json(const nlohmann::json& j, SpecOutcome& v);

void to_json(nlohmann::json& j, const SpecLimit& v);
void from_json(const nlohmann::json& j, SpecLimit& v);

void to_json(nlohmann::json& j, const MeasurementEvaluation& v);
void from_json(const nlohmann::json& j, MeasurementEvaluation& v);

void to_json(nlohmann::json& j, const NoiseFigurePoint& v);
void from_json(const nlohmann::json& j, NoiseFigurePoint& v);

void to_json(nlohmann::json& j, const NoiseFigureResult& v);
void from_json(const nlohmann::json& j, NoiseFigureResult& v);

void to_json(nlohmann::json& j, const Imd3Point& v);
void from_json(const nlohmann::json& j, Imd3Point& v);

void to_json(nlohmann::json& j, const Imd3Result& v);
void from_json(const nlohmann::json& j, Imd3Result& v);

void to_json(nlohmann::json& j, const PhaseNoisePoint& v);
void from_json(const nlohmann::json& j, PhaseNoisePoint& v);

void to_json(nlohmann::json& j, const PhaseNoiseResult& v);
void from_json(const nlohmann::json& j, PhaseNoiseResult& v);

void to_json(nlohmann::json& j, const Vna4PortPoint& v);
void from_json(const nlohmann::json& j, Vna4PortPoint& v);

void to_json(nlohmann::json& j, const TdrPoint& v);
void from_json(const nlohmann::json& j, TdrPoint& v);

void to_json(nlohmann::json& j, const Vna4PortResult& v);
void from_json(const nlohmann::json& j, Vna4PortResult& v);

void to_json(nlohmann::json& j, const IqEvmResult& v);
void from_json(const nlohmann::json& j, IqEvmResult& v);

void to_json(nlohmann::json& j, const LoadPullPoint& v);
void from_json(const nlohmann::json& j, LoadPullPoint& v);

void to_json(nlohmann::json& j, const LoadPullContour& v);
void from_json(const nlohmann::json& j, LoadPullContour& v);

void to_json(nlohmann::json& j, const LoadPullResult& v);
void from_json(const nlohmann::json& j, LoadPullResult& v);

void to_json(nlohmann::json& j, const WaferDieResult& v);
void from_json(const nlohmann::json& j, WaferDieResult& v);

void to_json(nlohmann::json& j, const WaferMapResult& v);
void from_json(const nlohmann::json& j, WaferMapResult& v);

} // namespace rflab
