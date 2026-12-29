#pragma once

#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/sim/rf_physics.hpp>

#include <cstdint>
#include <memory>
#include <string>

namespace rflab::sim {

struct VirtualBenchConfig {
    uint16_t base_port{5025};          ///< Listening base port (0 requests OS-assigned ephemeral ports).
    std::string bind_host{"127.0.0.1"};
    DutPhysicsParams physics{};
};

struct VirtualBenchEndpoints {
    std::string source_addr;       ///< base+0: Keysight N5182B
    std::string pin_addr;          ///< base+1: Keysight U2044XA
    std::string pout_addr;         ///< base+2: Rohde&Schwarz NRP8S
    std::string bias_addr;         ///< base+3: Keithley 2450 (dual-ch SMU model)
    std::string timing_addr;       ///< base+4: Keysight 81150A
    std::string vna_addr;          ///< base+5: Keysight N5242B (2P + 4P S-param)
    std::string spectrum_addr;     ///< base+6: Rohde&Schwarz FSW-26 (SA + PN + IQ)
    std::string switch_addr;       ///< base+7: Keysight 34980A
    std::string noise_source_addr; ///< base+8: Keysight N4002A ENR Noise Source
    std::string scope_addr;        ///< base+9: Keysight MXR608A Oscilloscope
    std::string awg_addr;          ///< base+10: Keysight M8195A AWG
    std::string tuner_addr;        ///< base+11: Maury MT982EU Load-Pull Tuner
    std::string prober_addr;       ///< base+12: FormFactor Summit200 Wafer Prober
    std::string aux_source_addr;   ///< base+13: Rohde&Schwarz SMB100A (Tone 2 / AuxSource)
};

/// Multi-port WinSock2 TCP SCPI server emulating an 8-instrument mixed-brand RF lab
/// coupled to a shared physically accurate RF power amplifier bench model.
class VirtualBenchServer {
public:
    explicit VirtualBenchServer(VirtualBenchConfig config = {});
    ~VirtualBenchServer();

    VirtualBenchServer(const VirtualBenchServer&) = delete;
    VirtualBenchServer& operator=(const VirtualBenchServer&) = delete;
    VirtualBenchServer(VirtualBenchServer&&) = delete;
    VirtualBenchServer& operator=(VirtualBenchServer&&) = delete;

    /// Bind and start all 8 TCP SCPI listeners. Safe to call with `base_port == 0`
    /// to obtain collision-free ephemeral ports for parallel tests.
    [[nodiscard]] Result<VirtualBenchEndpoints> start();

    /// Stop the server loop, close all client and listening sockets, and join threads.
    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept;
    [[nodiscard]] VirtualBenchEndpoints endpoints() const;
    [[nodiscard]] uint16_t port_for(Role role) const noexcept;

    [[nodiscard]] SharedBenchState& state() noexcept;
    [[nodiscard]] const SharedBenchState& state() const noexcept;
    [[nodiscard]] FaultInjectionState& faults() noexcept;
    [[nodiscard]] const FaultInjectionState& faults() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace rflab::sim
