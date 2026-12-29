#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "rflab/core/result.hpp"
#include "rflab/transport/transport.hpp"

#if defined(_WIN64)
  #define RFLAB_IVI_FUNC
#elif defined(_WIN32)
  #define RFLAB_IVI_FUNC __stdcall
#else
  #define RFLAB_IVI_FUNC
#endif

namespace rflab::transport {

using PxiStatus  = int32_t;
using PxiSession = uint32_t;
using PxiBool    = uint16_t;
using PxiAttr    = uint32_t;

inline constexpr PxiStatus kPxiSuccess = 0;
inline constexpr PxiBool kPxiFalse = 0;
inline constexpr PxiBool kPxiTrue  = 1;

// Standard IVI-3.2 inherent string attribute IDs
inline constexpr PxiAttr kIviAttrInstrumentFirmwareRevision = 1050510U;
inline constexpr PxiAttr kIviAttrInstrumentManufacturer     = 1050511U;
inline constexpr PxiAttr kIviAttrInstrumentModel            = 1050512U;

struct PxiComplexF64 {
    double real{0.0};
    double imag{0.0};
};

// RAII dynamic library wrapper using opaque handle (no <windows.h> in public headers).
class DynamicLibrary {
public:
    DynamicLibrary() = default;
    ~DynamicLibrary() noexcept;

    DynamicLibrary(const DynamicLibrary&) = delete;
    DynamicLibrary& operator=(const DynamicLibrary&) = delete;

    DynamicLibrary(DynamicLibrary&& other) noexcept;
    DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;

    Result<void> load(const std::string& library_name_or_path);
    Result<void> load_first(std::initializer_list<const char*> candidates);
    void unload() noexcept;

    [[nodiscard]] bool is_loaded() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }

    [[nodiscard]] void* raw_symbol(const char* name) const noexcept;
    [[nodiscard]] Result<void*> require_symbol(const char* name) const;

    template <typename Fn>
    [[nodiscard]] Fn resolve(const char* name) const noexcept {
        static_assert(std::is_pointer_v<Fn>, "Fn must be a function pointer type");
        return reinterpret_cast<Fn>(raw_symbol(name));
    }

private:
    void* handle_{nullptr};
    std::string path_;
};

// Typed C function table for NI-RFSG (niRFSG_64.dll)
struct NiRfsgApi {
    using InitFn                 = PxiStatus(RFLAB_IVI_FUNC*)(const char*, PxiBool, PxiBool, PxiSession*);
    using CloseFn                = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using ResetFn                = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using SelfTestFn             = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int16_t*, char*);
    using ErrorMessageFn         = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiStatus, char*);
    using ConfigureRfFn          = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, double, double);
    using ConfigureOutputFn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiBool);
    using ConfigureRefClockFn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double);
    using InitiateFn             = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using AbortFn                = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using CheckGenStatusFn       = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiBool*);
    using SetAttrReal64Fn        = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double);
    using GetAttrReal64Fn        = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double*);
    using SetAttrInt32Fn         = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, int32_t);
    using SetAttrStringFn        = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, const char*);
    using GetAttrStringFn        = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, int32_t, char*);

    DynamicLibrary dll;

    InitFn              init{nullptr};
    CloseFn             close{nullptr};
    ResetFn             reset{nullptr};
    SelfTestFn          self_test{nullptr};
    ErrorMessageFn      error_message_fn{nullptr};
    ConfigureRfFn       configure_rf{nullptr};
    ConfigureOutputFn   configure_output_enabled{nullptr};
    ConfigureRefClockFn configure_ref_clock{nullptr};
    InitiateFn          initiate{nullptr};
    AbortFn             abort{nullptr};
    CheckGenStatusFn    check_generation_status{nullptr};
    SetAttrReal64Fn     set_attr_real64{nullptr};
    GetAttrReal64Fn     get_attr_real64{nullptr};
    SetAttrInt32Fn      set_attr_int32{nullptr};
    SetAttrStringFn     set_attr_string{nullptr};
    GetAttrStringFn     get_attr_string{nullptr};

    Result<void> load(const std::string& dll_path = "");
    void unload() noexcept;
    [[nodiscard]] bool is_loaded() const noexcept;
    [[nodiscard]] std::string format_error(PxiSession session, PxiStatus status) const;
};

// Typed C function table for NI-RFSA (niRFSA_64.dll)
struct NiRfsaApi {
    using InitFn               = PxiStatus(RFLAB_IVI_FUNC*)(const char*, PxiBool, PxiBool, PxiSession*);
    using CloseFn              = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using ResetFn              = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using SelfTestFn           = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int16_t*, char*);
    using ErrorMessageFn       = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiStatus, char*);
    using ConfigureRefClockFn  = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double);
    using ConfigureRefLevelFn  = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double);
    using ConfigureIqFreqFn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double);
    using ConfigureIqRateFn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double);
    using ConfigureSamplesFn   = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiBool, int64_t);
    using ConfigureAcqTypeFn   = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int32_t);
    using InitiateFn           = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using AbortFn              = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using FetchIqFn            = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, int64_t, int64_t, double, PxiComplexF64*, void*);
    using ReadPowerSpectrumFn  = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double, double*, int32_t, void*);
    using SetAttrReal64Fn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double);
    using GetAttrReal64Fn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double*);
    using SetAttrInt32Fn       = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, int32_t);
    using GetAttrStringFn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, int32_t, char*);

    DynamicLibrary dll;

    InitFn              init{nullptr};
    CloseFn             close{nullptr};
    ResetFn             reset{nullptr};
    SelfTestFn          self_test{nullptr};
    ErrorMessageFn      error_message_fn{nullptr};
    ConfigureRefClockFn configure_ref_clock{nullptr};
    ConfigureRefLevelFn configure_reference_level{nullptr};
    ConfigureIqFreqFn   configure_iq_carrier_frequency{nullptr};
    ConfigureIqRateFn   configure_iq_rate{nullptr};
    ConfigureSamplesFn  configure_number_of_samples{nullptr};
    ConfigureAcqTypeFn  configure_acquisition_type{nullptr};
    InitiateFn          initiate{nullptr};
    AbortFn             abort{nullptr};
    FetchIqFn           fetch_iq_single_record_complex_f64{nullptr};
    ReadPowerSpectrumFn read_power_spectrum_f64{nullptr};
    SetAttrReal64Fn     set_attr_real64{nullptr};
    GetAttrReal64Fn     get_attr_real64{nullptr};
    SetAttrInt32Fn      set_attr_int32{nullptr};
    GetAttrStringFn     get_attr_string{nullptr};

    Result<void> load(const std::string& dll_path = "");
    void unload() noexcept;
    [[nodiscard]] bool is_loaded() const noexcept;
    [[nodiscard]] std::string format_error(PxiSession session, PxiStatus status) const;
};

// Typed C function table for NI-DCPower (nidcpower_64.dll)
struct NiDcPowerApi {
    using InitWithChannelsFn   = PxiStatus(RFLAB_IVI_FUNC*)(const char*, const char*, PxiBool, const char*, PxiSession*);
    using CloseFn              = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using ResetFn              = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using SelfTestFn           = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int16_t*, char*);
    using ErrorMessageFn       = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiStatus, char*);
    using ConfigureSourceModeFn= PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int32_t);
    using ConfigureOutFuncFn   = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, int32_t);
    using ConfigureLevelFn     = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double);
    using ConfigureCurrLimitFn = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, int32_t, double);
    using ConfigureOutEnableFn = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiBool);
    using InitiateFn           = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using AbortFn              = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using MeasureFn            = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, int32_t, double*);
    using MeasureMultipleFn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, double*, double*);
    using SetAttrReal64Fn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double);
    using GetAttrReal64Fn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double*);
    using GetAttrStringFn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, int32_t, char*);

    DynamicLibrary dll;

    InitWithChannelsFn    initialize_with_channels{nullptr};
    CloseFn               close{nullptr};
    ResetFn               reset{nullptr};
    SelfTestFn            self_test{nullptr};
    ErrorMessageFn        error_message_fn{nullptr};
    ConfigureSourceModeFn configure_source_mode{nullptr};
    ConfigureOutFuncFn    configure_output_function{nullptr};
    ConfigureLevelFn      configure_voltage_level{nullptr};
    ConfigureCurrLimitFn  configure_current_limit{nullptr};
    ConfigureLevelFn      configure_current_level{nullptr};
    ConfigureLevelFn      configure_voltage_limit{nullptr};
    ConfigureOutEnableFn  configure_output_enabled{nullptr};
    InitiateFn            initiate{nullptr};
    AbortFn               abort{nullptr};
    MeasureFn             measure{nullptr};
    MeasureMultipleFn     measure_multiple{nullptr};
    SetAttrReal64Fn       set_attr_real64{nullptr};
    GetAttrReal64Fn       get_attr_real64{nullptr};
    GetAttrStringFn       get_attr_string{nullptr};

    Result<void> load(const std::string& dll_path = "");
    void unload() noexcept;
    [[nodiscard]] bool is_loaded() const noexcept;
    [[nodiscard]] std::string format_error(PxiSession session, PxiStatus status) const;
};

// Typed C function table for IVI-C RF Signal Generator drivers (e.g., Keysight M938x / IviRFSigGen_64.dll)
struct IviRfSigGenApi {
    using InitFn             = PxiStatus(RFLAB_IVI_FUNC*)(const char*, PxiBool, PxiBool, PxiSession*);
    using CloseFn            = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using ResetFn            = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession);
    using SelfTestFn         = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int16_t*, char*);
    using ErrorMessageFn     = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiStatus, char*);
    using ConfigureRfFn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, double, double);
    using ConfigureOutputFn  = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, PxiBool);
    using ConfigureRefOscFn  = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int32_t, double);
    using SetAttrReal64Fn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double);
    using GetAttrReal64Fn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, double*);
    using SetAttrBoolFn      = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, PxiBool);
    using GetAttrStringFn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*, PxiAttr, int32_t, char*);
    // Optional soft-SCPI bridge exposed by some IVI-C modular drivers
    using WriteInstrDataFn   = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, const char*);
    using ReadInstrDataFn    = PxiStatus(RFLAB_IVI_FUNC*)(PxiSession, int32_t, char*, int32_t*);

    DynamicLibrary dll;
    std::string symbol_prefix;

    InitFn            init{nullptr};
    CloseFn           close{nullptr};
    ResetFn           reset{nullptr};
    SelfTestFn        self_test{nullptr};
    ErrorMessageFn    error_message_fn{nullptr};
    ConfigureRfFn     configure_rf{nullptr};
    ConfigureOutputFn configure_output_enabled{nullptr};
    ConfigureRefOscFn configure_ref_oscillator{nullptr};
    SetAttrReal64Fn   set_attr_real64{nullptr};
    GetAttrReal64Fn   get_attr_real64{nullptr};
    SetAttrBoolFn     set_attr_boolean{nullptr};
    GetAttrStringFn   get_attr_string{nullptr};
    WriteInstrDataFn  write_instr_data{nullptr};
    ReadInstrDataFn   read_instr_data{nullptr};

    Result<void> load(const std::string& dll_path = "", const std::string& prefix = "");
    void unload() noexcept;
    [[nodiscard]] bool is_loaded() const noexcept;
    [[nodiscard]] bool has_scpi_bridge() const noexcept;
    [[nodiscard]] std::string format_error(PxiSession session, PxiStatus status) const;
};

enum class PxiDriverFamily {
    Auto,
    NiRfsg,
    NiRfsa,
    NiDcPower,
    IviRfSigGen
};

struct PxiTransportConfig {
    PxiDriverFamily family{PxiDriverFamily::Auto};
    std::string dll_path;
    std::string symbol_prefix;
    std::string channels{"0"}; // Used by NI-DCPower InitializeWithChannels
    uint32_t timeout_ms{3000};
};

// ITransport implementation wrapping PXI/IVI-C vendor DLL sessions and optional soft-SCPI bridges.
class PxiDllTransport final : public ITransport {
public:
    explicit PxiDllTransport(std::string resource_address, PxiTransportConfig config = {});
    ~PxiDllTransport() override;

    PxiDllTransport(const PxiDllTransport&) = delete;
    PxiDllTransport& operator=(const PxiDllTransport&) = delete;

    [[nodiscard]] TransportKind kind() const noexcept override { return TransportKind::PxiDll; }
    [[nodiscard]] std::string address() const override;

    Result<void> connect() override;
    void disconnect() override;
    [[nodiscard]] bool is_connected() const noexcept override;

    void set_timeout_ms(uint32_t timeout_ms) override;

    Result<void> write(std::string_view cmd) override;
    Result<std::string> read_line() override;
    Result<std::vector<uint8_t>> read_bytes(size_t max_bytes) override;

    Result<std::string> query(std::string_view cmd) override;
    Result<std::vector<uint8_t>> query_binary_block(std::string_view cmd) override;

    Result<void> wait_opc(uint32_t timeout_ms = 5000) override;
    Result<uint8_t> read_stb() override;
    Result<void> clear() override;

    void set_trace_callback(WireTraceCallback cb) override;

    // Direct native driver accessors for Wave 2 modular PXI instrument drivers
    [[nodiscard]] PxiDriverFamily active_family() const noexcept { return active_family_; }
    [[nodiscard]] PxiSession native_session() const noexcept { return session_; }
    [[nodiscard]] const NiRfsgApi* ni_rfsg() const noexcept;
    [[nodiscard]] const NiRfsaApi* ni_rfsa() const noexcept;
    [[nodiscard]] const NiDcPowerApi* ni_dcpower() const noexcept;
    [[nodiscard]] const IviRfSigGenApi* ivi_rfsiggen() const noexcept;

private:
    Result<std::string> synthesize_idn_locked() const;
    Result<std::string> handle_local_command_locked(std::string_view cmd);
    void emit_trace(bool is_tx, std::string payload) const;
    void close_locked() noexcept;

    std::string address_;
    PxiTransportConfig config_;
    uint32_t timeout_ms_{3000};

    mutable std::mutex io_mutex_;
    mutable std::mutex trace_mutex_;
    WireTraceCallback trace_cb_;

    PxiDriverFamily active_family_{PxiDriverFamily::Auto};
    PxiSession session_{0};
    bool connected_{false};
    std::string pending_response_;

    NiRfsgApi ni_rfsg_;
    NiRfsaApi ni_rfsa_;
    NiDcPowerApi ni_dcpower_;
    IviRfSigGenApi ivi_rfsiggen_;
};

} // namespace rflab::transport
