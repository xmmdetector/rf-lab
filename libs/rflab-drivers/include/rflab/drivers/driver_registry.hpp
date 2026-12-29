#pragma once

#include <rflab/core/result.hpp>
#include <rflab/core/types.hpp>
#include <rflab/drivers/roles.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rflab::drivers {

// All ~10 real-world SCPI/VISA/PXI firmware quirk knobs configurable per model in JSON
struct QuirkConfig {
    std::string dialect{"scpi"}; // scpi | tsp | pxi_ni_rfsg | pxi_ni_rfsa | pxi_ni_dcpower | ivi_c | plugin
    std::string eol{"\n"};
    double nan_overrange_threshold{9.0e36}; // IEEE 488.2 +/-9.91E+37 sentinel detection
    int32_t csv_value_column{0};
    bool force_ascii_data{true};
    bool force_byte_order_swap{true};
    bool init_cont_off_before_fetch{true};
    bool use_opc_sync{true};
    bool drain_error_queue{false};
    uint32_t settling_delay_ms{0};
    bool probe_min_max_on_connect{false};
    bool probe_opt_on_connect{true};
    std::string response_regex; // optional capture group 1 override for odd formatted replies
};

struct OptionOverride {
    std::string option_token;
    std::optional<double> max_freq_hz;
    std::optional<double> min_freq_hz;
    std::optional<double> max_power_dbm;
    std::optional<bool> supports_pulse;
    std::optional<double> min_pulse_width_s;
};

struct DriverProfile {
    std::string profile_id;
    std::string manufacturer;
    std::string model;
    std::string idn_match; // substring or regex matching *IDN?
    InstrumentCapabilities capabilities;
    QuirkConfig quirks;
    std::vector<std::string> init_commands;
    std::unordered_map<std::string, std::string> commands;
    std::vector<OptionOverride> option_overrides;
};

// Defensive SCPI response parser handling CRLF, units, CSV columns, +/-9.91E+37 NaN sentinels, binary blocks
struct ScpiOutputParser {
    static Result<double> parse_scalar_double(std::string_view raw, const QuirkConfig& quirks = {});
    static Result<std::vector<double>> parse_csv_doubles(std::string_view raw, const QuirkConfig& quirks = {});
    static Result<std::vector<double>> parse_binary_floats(const std::vector<uint8_t>& bytes,
                                                           bool is_float64 = true,
                                                           bool big_endian = false,
                                                           double nan_threshold = 9.0e36);
    static bool is_ieee_overrange_sentinel(double v, double threshold = 9.0e36) noexcept;
};

class DriverRegistry {
public:
    DriverRegistry();
    ~DriverRegistry();

    DriverRegistry(const DriverRegistry&) = delete;
    DriverRegistry& operator=(const DriverRegistry&) = delete;

    Result<size_t> load_profiles_from_directory(const std::string& dir_path);
    Result<DriverProfile> load_profile_file(const std::string& json_path);
    Result<void> register_profile(DriverProfile profile);

    // Load external C plugin DLL conforming to sdk/rflab_plugin.h
    Result<std::string> load_plugin_dll(const std::string& dll_path);

    [[nodiscard]] std::vector<DriverProfile> list_profiles() const;
    [[nodiscard]] std::optional<DriverProfile> find_profile(std::string_view profile_id) const;
    [[nodiscard]] std::optional<DriverProfile> match_idn(std::string_view idn) const;

    // Instantiate a driver implementing all roles declared in the profile
    Result<std::shared_ptr<IInstrument>> instantiate(std::string_view profile_id,
                                                     std::string_view resource_address,
                                                     uint32_t timeout_ms = 3000) const;

    // Profile compiler helper: convert simple vendor command CSV into validated JSON profile
    static Result<DriverProfile> compile_profile_from_csv(const std::string& csv_path);
    static Result<void> save_profile_json(const DriverProfile& profile, const std::string& out_json_path);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace rflab::drivers
