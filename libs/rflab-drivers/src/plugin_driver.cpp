#include "drivers_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rflab::drivers {

namespace {

void populate_roles_from_mask(uint32_t role_mask, std::vector<Role>& roles) {
    const uint32_t masked = role_mask & 0xFFU;
    for (const Role r : all_roles()) {
        const int32_t ord = static_cast<int32_t>(r);
        if (ord < 0 || ord >= 8) {
            continue;
        }
        const uint32_t bit = 1U << static_cast<uint32_t>(ord);
        if ((masked & bit) != 0 &&
            std::find(roles.begin(), roles.end(), r) == roles.end()) {
            roles.push_back(r);
        }
    }
}

class PluginDriver final : public IRfSource,
                           public IPowerSensor,
                           public IBiasSupply,
                           public IPulseTiming {
public:
    PluginDriver(
        std::shared_ptr<internal::LoadedPlugin> plugin,
        DriverProfile profile,
        std::string resource_address,
        uint32_t timeout_ms,
        void* instance_handle)
        : plugin_(std::move(plugin)),
          profile_(std::move(profile)),
          resource_address_(std::move(resource_address)),
          timeout_ms_(timeout_ms),
          handle_(instance_handle) {}

    ~PluginDriver() override {
        try {
            disconnect();
            std::lock_guard<std::mutex> lock(mutex_);
            if (handle_ != nullptr && plugin_ != nullptr && plugin_->vtable.destroy != nullptr) {
                plugin_->vtable.destroy(handle_);
                handle_ = nullptr;
            }
        } catch (...) {
            handle_ = nullptr;
        }
    }

    // -------------------------------------------------------------------------
    // IInstrument
    // -------------------------------------------------------------------------

    [[nodiscard]] std::string profile_id() const override {
        return profile_.profile_id;
    }

    [[nodiscard]] std::string resource_address() const override {
        return resource_address_;
    }

    [[nodiscard]] InstrumentCapabilities capabilities() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return profile_.capabilities;
    }

    Result<void> connect() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_) {
            return Result<void>::success();
        }
        if (plugin_->vtable.connect == nullptr) {
            return Error::make(ErrorCode::DllLoadFailed, "Plugin missing connect callback", resource_address_);
        }
        const int32_t rc = plugin_->vtable.connect(handle_);
        if (rc != 0) {
            return Error::make(ErrorCode::TransportIo,
                               "Plugin connect failed with code " + std::to_string(rc),
                               resource_address_);
        }
        connected_ = true;
        return Result<void>::success();
    }

    void disconnect() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (connected_ && plugin_ != nullptr && plugin_->vtable.disconnect != nullptr) {
            (void)plugin_->vtable.disconnect(handle_);
        }
        connected_ = false;
    }

    [[nodiscard]] bool is_connected() const noexcept override {
        std::lock_guard<std::mutex> lock(mutex_);
        return connected_;
    }

    Result<std::string> identify() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.identify == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin missing identify callback", resource_address_);
        }
        std::array<char, 512> buf{};
        const int32_t rc = plugin_->vtable.identify(handle_, buf.data(), buf.size());
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin identify failed with code " + std::to_string(rc),
                               resource_address_);
        }
        buf.back() = '\0';
        return std::string(buf.data());
    }

    Result<void> reset() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.emergency_off != nullptr) {
            const int32_t rc = plugin_->vtable.emergency_off(handle_);
            if (rc != 0) {
                return Error::make(ErrorCode::InstrumentError,
                                   "Plugin reset (emergency_off) failed with code " + std::to_string(rc),
                                   resource_address_);
            }
        }
        bias_outputs_.clear();
        return Result<void>::success();
    }

    Result<void> emergency_off() override {
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (handle_ == nullptr || plugin_ == nullptr || plugin_->vtable.emergency_off == nullptr) {
                return Error::make(ErrorCode::NotConnected, "Plugin driver not initialized", resource_address_);
            }
            const int32_t rc = plugin_->vtable.emergency_off(handle_);
            if (rc != 0) {
                return Error::make(ErrorCode::InstrumentError,
                                   "Plugin emergency_off failed with code " + std::to_string(rc),
                                   resource_address_);
            }
            for (auto& [ch, en] : bias_outputs_) {
                (void)ch;
                en = false;
            }
            return Result<void>::success();
        } catch (...) {
            return Error::make(ErrorCode::InternalError, "Plugin emergency_off exception", resource_address_);
        }
    }

    Result<std::vector<std::string>> installed_options() override {
        return std::vector<std::string>{};
    }

    Result<void> probe_live_capabilities() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        return Result<void>::success();
    }

    void set_wire_trace_callback(transport::WireTraceCallback cb) override {
        std::lock_guard<std::mutex> lock(mutex_);
        trace_cb_ = std::move(cb);
    }

    // -------------------------------------------------------------------------
    // IRfSource
    // -------------------------------------------------------------------------

    Result<void> set_frequency_hz(double hz) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.set_freq_hz == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement set_freq_hz", resource_address_);
        }
        const int32_t rc = plugin_->vtable.set_freq_hz(handle_, hz);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin set_freq_hz failed with code " + std::to_string(rc),
                               resource_address_);
        }
        cached_freq_hz_ = hz;
        return Result<void>::success();
    }

    Result<void> set_power_dbm(double dbm) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.set_power_dbm == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement set_power_dbm", resource_address_);
        }
        const int32_t rc = plugin_->vtable.set_power_dbm(handle_, dbm);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin set_power_dbm failed with code " + std::to_string(rc),
                               resource_address_);
        }
        cached_power_dbm_ = dbm;
        return Result<void>::success();
    }

    Result<void> set_rf_enable(bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.set_rf_enable == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement set_rf_enable", resource_address_);
        }
        const int32_t rc = plugin_->vtable.set_rf_enable(handle_, enabled ? 1 : 0);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin set_rf_enable failed with code " + std::to_string(rc),
                               resource_address_);
        }
        return Result<void>::success();
    }

    Result<void> configure_pulse(double period_s, double width_s, double delay_s,
                                 bool enabled, bool) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.configure_pulse == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement configure_pulse", resource_address_);
        }
        const int32_t rc = plugin_->vtable.configure_pulse(handle_, period_s, width_s, delay_s, enabled ? 1 : 0);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin configure_pulse failed with code " + std::to_string(rc),
                               resource_address_);
        }
        return Result<void>::success();
    }

    Result<double> get_frequency_hz() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        return cached_freq_hz_;
    }

    Result<double> get_power_dbm() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        return cached_power_dbm_;
    }

    // -------------------------------------------------------------------------
    // IPowerSensor
    // -------------------------------------------------------------------------

    Result<void> configure_pulsed_gate(double delay_s, double width_s,
                                       bool enabled, bool) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.configure_pulse == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement configure_pulse", resource_address_);
        }
        const int32_t rc = plugin_->vtable.configure_pulse(handle_, 0.0, width_s, delay_s, enabled ? 1 : 0);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin configure_pulsed_gate failed with code " + std::to_string(rc),
                               resource_address_);
        }
        return Result<void>::success();
    }

    Result<void> zero_and_calibrate() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        return Result<void>::success();
    }

    Result<double> measure_power_dbm() override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.measure_power_dbm == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement measure_power_dbm", resource_address_);
        }
        double dbm = -150.0;
        const int32_t rc = plugin_->vtable.measure_power_dbm(handle_, &dbm);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin measure_power_dbm failed with code " + std::to_string(rc),
                               resource_address_);
        }
        if (!std::isfinite(dbm)) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin measure_power_dbm returned non-finite value",
                               resource_address_);
        }
        return dbm;
    }

    // -------------------------------------------------------------------------
    // IBiasSupply
    // -------------------------------------------------------------------------

    Result<void> set_channel(int32_t channel, double voltage_v, double current_limit_a) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.set_bias == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement set_bias", resource_address_);
        }
        const int32_t rc = plugin_->vtable.set_bias(handle_, channel, voltage_v, current_limit_a);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin set_bias failed with code " + std::to_string(rc),
                               resource_address_);
        }
        return Result<void>::success();
    }

    Result<void> set_output_enable(int32_t channel, bool enabled) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.set_bias_enable == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement set_bias_enable", resource_address_);
        }
        const int32_t rc = plugin_->vtable.set_bias_enable(handle_, channel, enabled ? 1 : 0);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin set_bias_enable failed with code " + std::to_string(rc),
                               resource_address_);
        }
        bias_outputs_[channel] = enabled;
        return Result<void>::success();
    }

    Result<BiasReading> read_channel(int32_t channel) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.read_bias == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement read_bias", resource_address_);
        }
        double v = 0.0;
        double i = 0.0;
        const int32_t rc = plugin_->vtable.read_bias(handle_, channel, &v, &i);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin read_bias failed with code " + std::to_string(rc),
                               resource_address_);
        }
        if (!std::isfinite(v) || !std::isfinite(i)) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin read_bias returned non-finite value",
                               resource_address_);
        }
        BiasReading reading;
        reading.channel = channel;
        reading.voltage_v = v;
        reading.current_a = i;
        if (const auto it = bias_outputs_.find(channel); it != bias_outputs_.end()) {
            reading.output_enabled = it->second;
        }
        return reading;
    }

    Result<void> configure_pulsed_bias(int32_t, double, double, double, double, double, bool) override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Plugin C ABI v1 does not define configure_pulsed_bias",
                           resource_address_);
    }

    // -------------------------------------------------------------------------
    // IPulseTiming
    // -------------------------------------------------------------------------

    Result<void> configure_timing(const PulseTimingPlan& plan) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "Plugin driver not connected", resource_address_);
        }
        if (plugin_->vtable.configure_pulse == nullptr) {
            return Error::make(ErrorCode::CapabilityBlocked, "Plugin does not implement configure_pulse", resource_address_);
        }
        const int32_t rc = plugin_->vtable.configure_pulse(
            handle_, plan.period_s, plan.rf_width_s, plan.rf_delay_s, plan.enabled ? 1 : 0);
        if (rc != 0) {
            return Error::make(ErrorCode::InstrumentError,
                               "Plugin configure_timing failed with code " + std::to_string(rc),
                               resource_address_);
        }
        return Result<void>::success();
    }

    Result<void> set_trigger_enable(bool) override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Plugin C ABI v1 does not define trigger enable",
                           resource_address_);
    }

    Result<void> software_trigger() override {
        return Error::make(ErrorCode::CapabilityBlocked,
                           "Plugin C ABI v1 does not define software_trigger",
                           resource_address_);
    }

private:
    std::shared_ptr<internal::LoadedPlugin> plugin_;
    DriverProfile profile_;
    std::string resource_address_;
    uint32_t timeout_ms_{3000};

    mutable std::mutex mutex_;
    void* handle_{nullptr};
    bool connected_{false};
    double cached_freq_hz_{0.0};
    double cached_power_dbm_{0.0};
    std::unordered_map<int32_t, bool> bias_outputs_;
    transport::WireTraceCallback trace_cb_;
};

} // namespace

namespace internal {

Result<std::pair<std::shared_ptr<LoadedPlugin>, DriverProfile>> load_plugin_library(
    const std::string& dll_path) {
    auto loaded = std::make_shared<LoadedPlugin>();
    loaded->dll_path = dll_path;

    auto lres = loaded->dll.load(dll_path);
    if (!lres) {
        return lres.error();
    }

    auto sym = loaded->dll.require_symbol(RFLAB_PLUGIN_ENTRYPOINT_NAME);
    if (!sym) {
        return sym.error();
    }
    auto init_fn = reinterpret_cast<rflab_plugin_init_fn>(sym.value());

    rflab_plugin_info_t info{};
    rflab_driver_vtable_t vtable{};
    const int32_t rc = init_fn(&info, &vtable);
    if (rc != 0) {
        return Error::make(ErrorCode::DllLoadFailed,
                           "Plugin '" + dll_path + "' rflab_plugin_init returned " + std::to_string(rc),
                           dll_path);
    }

    if (info.abi_version != RFLAB_PLUGIN_ABI_VERSION) {
        return Error::make(ErrorCode::DllLoadFailed,
                           "Plugin ABI version mismatch: expected " +
                               std::to_string(RFLAB_PLUGIN_ABI_VERSION) + ", got " +
                               std::to_string(info.abi_version),
                           dll_path);
    }

    if (vtable.create == nullptr || vtable.destroy == nullptr ||
        vtable.connect == nullptr || vtable.disconnect == nullptr ||
        vtable.identify == nullptr || vtable.emergency_off == nullptr) {
        return Error::make(ErrorCode::DllLoadFailed,
                           "Plugin vtable is missing one or more required lifecycle callbacks",
                           dll_path);
    }

    loaded->info = info;
    loaded->vtable = vtable;
    loaded->name = info.name ? info.name : "";
    loaded->version = info.version ? info.version : "1.0.0";
    loaded->vendor = info.vendor ? info.vendor : "";
    loaded->profile_id = info.profile_id ? info.profile_id : "";
    loaded->capabilities_json = info.capabilities_json ? info.capabilities_json : "";

    if (loaded->profile_id.empty()) {
        return Error::make(ErrorCode::DllLoadFailed,
                           "Plugin returned empty profile_id",
                           dll_path);
    }

    DriverProfile profile;
    profile.profile_id = loaded->profile_id;
    profile.manufacturer = loaded->vendor;
    profile.model = loaded->name;
    profile.idn_match = loaded->name;
    profile.quirks.dialect = "plugin";
    profile.quirks.probe_opt_on_connect = false;
    profile.quirks.probe_min_max_on_connect = false;

    if (!loaded->capabilities_json.empty()) {
        try {
            const auto j = nlohmann::json::parse(loaded->capabilities_json);
            j.get_to(profile.capabilities);
            if (profile.capabilities.num_channels < 0 || profile.capabilities.num_channels > 1024 ||
                profile.capabilities.num_ports < 0 || profile.capabilities.num_ports > 1024) {
                return Error::make(ErrorCode::ParseError,
                                   "Plugin capabilities num_channels/num_ports must be in range [0, 1024]",
                                   dll_path);
            }
        } catch (const std::exception& ex) {
            return Error::make(ErrorCode::ParseError,
                               std::string("Invalid plugin capabilities_json: ") + ex.what(),
                               dll_path);
        }
    }

    if (profile.capabilities.profile_id.empty()) {
        profile.capabilities.profile_id = profile.profile_id;
    }
    if (profile.capabilities.manufacturer.empty()) {
        profile.capabilities.manufacturer = profile.manufacturer;
    }
    if (profile.capabilities.model.empty()) {
        profile.capabilities.model = profile.model;
    }
    populate_roles_from_mask(info.role_mask, profile.capabilities.supported_roles);

    return std::pair<std::shared_ptr<LoadedPlugin>, DriverProfile>{std::move(loaded), std::move(profile)};
}

Result<std::shared_ptr<IInstrument>> make_plugin_driver(
    std::shared_ptr<LoadedPlugin> plugin,
    DriverProfile profile,
    std::string resource_address,
    uint32_t timeout_ms) {
    if (plugin == nullptr || plugin->vtable.create == nullptr || plugin->vtable.destroy == nullptr) {
        return Error::make(ErrorCode::DllLoadFailed, "Plugin library missing create/destroy callbacks", resource_address);
    }
    const nlohmann::json cfg = {
        {"timeout_ms", timeout_ms},
        {"profile_id", profile.profile_id}
    };
    const std::string cfg_str = cfg.dump();
    void* handle = plugin->vtable.create(resource_address.c_str(), cfg_str.c_str());
    if (handle == nullptr) {
        return Error::make(ErrorCode::InstrumentError,
                           "Plugin create() returned NULL for '" + resource_address + "'",
                           resource_address);
    }
    struct PluginHandleGuard {
        void (*destroy_fn)(void*);
        void* handle;
        ~PluginHandleGuard() {
            if (handle != nullptr && destroy_fn != nullptr) {
                destroy_fn(handle);
            }
        }
    } handle_guard{plugin->vtable.destroy, handle};

    std::shared_ptr<IInstrument> drv = std::make_shared<PluginDriver>(
        std::move(plugin),
        std::move(profile),
        std::move(resource_address),
        timeout_ms,
        handle);
    handle_guard.handle = nullptr;
    return drv;
}

} // namespace internal

} // namespace rflab::drivers
