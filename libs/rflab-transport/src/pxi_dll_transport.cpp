#include "rflab/transport/pxi_dll_host.hpp"
#include "transport_internal.hpp"

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace rflab::transport {

namespace {

#if defined(_WIN32)
std::string win32_error_text(DWORD err) {
    char buf[256]{};
    const DWORD n = ::FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        buf,
        static_cast<DWORD>(sizeof(buf)),
        nullptr);
    if (n > 0) {
        return internal::strip_trailing_crlf(std::string(buf, n));
    }
    return "Win32 error " + std::to_string(err);
}
#endif

std::string format_pxi_status_fallback(PxiStatus status) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "IVI/PXI status 0x%08X", static_cast<unsigned int>(status));
    return std::string(buf);
}

std::string query_ivi_string_attr(
    PxiStatus(RFLAB_IVI_FUNC* fn)(PxiSession, const char*, PxiAttr, int32_t, char*),
    PxiSession session,
    PxiAttr attr) {
    if (fn == nullptr || session == 0) {
        return {};
    }
    std::array<char, 256> buf{};
    if (fn(session, "", attr, static_cast<int32_t>(buf.size()), buf.data()) >= kPxiSuccess) {
        buf.back() = '\0';
        return std::string(internal::trim_ascii(buf.data()));
    }
    return {};
}

} // namespace

// -----------------------------------------------------------------------------
// DynamicLibrary
// -----------------------------------------------------------------------------

DynamicLibrary::~DynamicLibrary() noexcept {
    unload();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept
    : handle_(other.handle_), path_(std::move(other.path_)) {
    other.handle_ = nullptr;
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept {
    if (this != &other) {
        unload();
        handle_ = other.handle_;
        path_ = std::move(other.path_);
        other.handle_ = nullptr;
    }
    return *this;
}

Result<void> DynamicLibrary::load(const std::string& library_name_or_path) {
    unload();
    if (library_name_or_path.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty DLL name or path");
    }
#if defined(_WIN32)
    const bool has_dir =
        library_name_or_path.find_first_of("\\/") != std::string::npos ||
        (library_name_or_path.size() >= 2 && library_name_or_path[1] == ':');
    HMODULE mod = nullptr;
    if (has_dir) {
        std::error_code ec;
        const std::filesystem::path abs_path = std::filesystem::absolute(library_name_or_path, ec);
        const std::string load_str = ec ? library_name_or_path : abs_path.string();
        mod = ::LoadLibraryExA(
            load_str.c_str(),
            nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    } else {
        mod = ::LoadLibraryExA(library_name_or_path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    if (mod == nullptr) {
        const DWORD err = ::GetLastError();
        return Error::make(ErrorCode::DllLoadFailed,
                           "Failed to load DLL '" + library_name_or_path + "': " + win32_error_text(err),
                           library_name_or_path);
    }
    handle_ = static_cast<void*>(mod);
    path_ = library_name_or_path;
    return Result<void>::success();
#else
    return Error::make(ErrorCode::DllLoadFailed,
                       "Dynamic PXI DLL loading is only implemented on Windows",
                       library_name_or_path);
#endif
}

Result<void> DynamicLibrary::load_first(std::initializer_list<const char*> candidates) {
    std::string tried;
    for (const char* name : candidates) {
        if (!tried.empty()) tried += ", ";
        tried += name;
        auto r = load(name);
        if (r) return r;
    }
    return Error::make(ErrorCode::DllLoadFailed,
                       "None of the candidate DLLs could be loaded: " + tried);
}

void DynamicLibrary::unload() noexcept {
#if defined(_WIN32)
    if (handle_ != nullptr) {
        ::FreeLibrary(static_cast<HMODULE>(handle_));
    }
#endif
    handle_ = nullptr;
    path_.clear();
}

void* DynamicLibrary::raw_symbol(const char* name) const noexcept {
    if (handle_ == nullptr || name == nullptr) {
        return nullptr;
    }
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle_), name));
#else
    return nullptr;
#endif
}

Result<void*> DynamicLibrary::require_symbol(const char* name) const {
    void* sym = raw_symbol(name);
    if (sym == nullptr) {
        return Error::make(ErrorCode::DllLoadFailed,
                           std::string("Missing exported symbol '") + (name ? name : "") +
                               "' in " + path_,
                           path_);
    }
    return sym;
}

// -----------------------------------------------------------------------------
// NiRfsgApi
// -----------------------------------------------------------------------------

Result<void> NiRfsgApi::load(const std::string& dll_path) {
    unload();
    Result<void> loaded = dll_path.empty()
        ? dll.load_first({"niRFSG_64.dll", "niRFSG.dll"})
        : dll.load(dll_path);
    if (!loaded) return loaded;

    init                    = dll.resolve<InitFn>("niRFSG_init");
    close                   = dll.resolve<CloseFn>("niRFSG_close");
    reset                   = dll.resolve<ResetFn>("niRFSG_reset");
    self_test               = dll.resolve<SelfTestFn>("niRFSG_self_test");
    error_message_fn        = dll.resolve<ErrorMessageFn>("niRFSG_error_message");
    configure_rf            = dll.resolve<ConfigureRfFn>("niRFSG_ConfigureRF");
    configure_output_enabled= dll.resolve<ConfigureOutputFn>("niRFSG_ConfigureOutputEnabled");
    configure_ref_clock     = dll.resolve<ConfigureRefClockFn>("niRFSG_ConfigureRefClock");
    initiate                = dll.resolve<InitiateFn>("niRFSG_Initiate");
    abort                   = dll.resolve<AbortFn>("niRFSG_Abort");
    check_generation_status = dll.resolve<CheckGenStatusFn>("niRFSG_CheckGenerationStatus");
    set_attr_real64         = dll.resolve<SetAttrReal64Fn>("niRFSG_SetAttributeViReal64");
    get_attr_real64         = dll.resolve<GetAttrReal64Fn>("niRFSG_GetAttributeViReal64");
    set_attr_int32          = dll.resolve<SetAttrInt32Fn>("niRFSG_SetAttributeViInt32");
    set_attr_string         = dll.resolve<SetAttrStringFn>("niRFSG_SetAttributeViString");
    get_attr_string         = dll.resolve<GetAttrStringFn>("niRFSG_GetAttributeViString");

    if (!is_loaded()) {
        const std::string failed_path = dll.path();
        unload();
        return Error::make(ErrorCode::DllLoadFailed,
                           "NI-RFSG DLL missing required entry points (niRFSG_init / niRFSG_close)",
                           failed_path);
    }
    return Result<void>::success();
}

void NiRfsgApi::unload() noexcept {
    dll.unload();
    init = nullptr;
    close = nullptr;
    reset = nullptr;
    self_test = nullptr;
    error_message_fn = nullptr;
    configure_rf = nullptr;
    configure_output_enabled = nullptr;
    configure_ref_clock = nullptr;
    initiate = nullptr;
    abort = nullptr;
    check_generation_status = nullptr;
    set_attr_real64 = nullptr;
    get_attr_real64 = nullptr;
    set_attr_int32 = nullptr;
    set_attr_string = nullptr;
    get_attr_string = nullptr;
}

bool NiRfsgApi::is_loaded() const noexcept {
    return dll.is_loaded() && init != nullptr && close != nullptr;
}

std::string NiRfsgApi::format_error(PxiSession session, PxiStatus status) const {
    std::array<char, 1024> buf{};
    if (error_message_fn != nullptr && error_message_fn(session, status, buf.data()) >= kPxiSuccess) {
        buf.back() = '\0';
        return std::string(buf.data());
    }
    return format_pxi_status_fallback(status);
}

// -----------------------------------------------------------------------------
// NiRfsaApi
// -----------------------------------------------------------------------------

Result<void> NiRfsaApi::load(const std::string& dll_path) {
    unload();
    Result<void> loaded = dll_path.empty()
        ? dll.load_first({"niRFSA_64.dll", "niRFSA.dll"})
        : dll.load(dll_path);
    if (!loaded) return loaded;

    init                           = dll.resolve<InitFn>("niRFSA_init");
    close                          = dll.resolve<CloseFn>("niRFSA_close");
    reset                          = dll.resolve<ResetFn>("niRFSA_reset");
    self_test                      = dll.resolve<SelfTestFn>("niRFSA_self_test");
    error_message_fn               = dll.resolve<ErrorMessageFn>("niRFSA_error_message");
    configure_ref_clock            = dll.resolve<ConfigureRefClockFn>("niRFSA_ConfigureRefClock");
    configure_reference_level      = dll.resolve<ConfigureRefLevelFn>("niRFSA_ConfigureReferenceLevel");
    configure_iq_carrier_frequency = dll.resolve<ConfigureIqFreqFn>("niRFSA_ConfigureIQCarrierFrequency");
    configure_iq_rate              = dll.resolve<ConfigureIqRateFn>("niRFSA_ConfigureIQRate");
    configure_number_of_samples    = dll.resolve<ConfigureSamplesFn>("niRFSA_ConfigureNumberOfSamples");
    configure_acquisition_type     = dll.resolve<ConfigureAcqTypeFn>("niRFSA_ConfigureAcquisitionType");
    initiate                       = dll.resolve<InitiateFn>("niRFSA_Initiate");
    abort                          = dll.resolve<AbortFn>("niRFSA_Abort");
    fetch_iq_single_record_complex_f64 = dll.resolve<FetchIqFn>("niRFSA_FetchIQSingleRecordComplexF64");
    read_power_spectrum_f64        = dll.resolve<ReadPowerSpectrumFn>("niRFSA_ReadPowerSpectrumF64");
    set_attr_real64                = dll.resolve<SetAttrReal64Fn>("niRFSA_SetAttributeViReal64");
    get_attr_real64                = dll.resolve<GetAttrReal64Fn>("niRFSA_GetAttributeViReal64");
    set_attr_int32                 = dll.resolve<SetAttrInt32Fn>("niRFSA_SetAttributeViInt32");
    get_attr_string                = dll.resolve<GetAttrStringFn>("niRFSA_GetAttributeViString");

    if (!is_loaded()) {
        const std::string failed_path = dll.path();
        unload();
        return Error::make(ErrorCode::DllLoadFailed,
                           "NI-RFSA DLL missing required entry points (niRFSA_init / niRFSA_close)",
                           failed_path);
    }
    return Result<void>::success();
}

void NiRfsaApi::unload() noexcept {
    dll.unload();
    init = nullptr;
    close = nullptr;
    reset = nullptr;
    self_test = nullptr;
    error_message_fn = nullptr;
    configure_ref_clock = nullptr;
    configure_reference_level = nullptr;
    configure_iq_carrier_frequency = nullptr;
    configure_iq_rate = nullptr;
    configure_number_of_samples = nullptr;
    configure_acquisition_type = nullptr;
    initiate = nullptr;
    abort = nullptr;
    fetch_iq_single_record_complex_f64 = nullptr;
    read_power_spectrum_f64 = nullptr;
    set_attr_real64 = nullptr;
    get_attr_real64 = nullptr;
    set_attr_int32 = nullptr;
    get_attr_string = nullptr;
}

bool NiRfsaApi::is_loaded() const noexcept {
    return dll.is_loaded() && init != nullptr && close != nullptr;
}

std::string NiRfsaApi::format_error(PxiSession session, PxiStatus status) const {
    std::array<char, 1024> buf{};
    if (error_message_fn != nullptr && error_message_fn(session, status, buf.data()) >= kPxiSuccess) {
        buf.back() = '\0';
        return std::string(buf.data());
    }
    return format_pxi_status_fallback(status);
}

// -----------------------------------------------------------------------------
// NiDcPowerApi
// -----------------------------------------------------------------------------

Result<void> NiDcPowerApi::load(const std::string& dll_path) {
    unload();
    Result<void> loaded = dll_path.empty()
        ? dll.load_first({"nidcpower_64.dll", "nidcpower.dll"})
        : dll.load(dll_path);
    if (!loaded) return loaded;

    initialize_with_channels  = dll.resolve<InitWithChannelsFn>("niDCPower_InitializeWithChannels");
    close                     = dll.resolve<CloseFn>("niDCPower_close");
    reset                     = dll.resolve<ResetFn>("niDCPower_reset");
    self_test                 = dll.resolve<SelfTestFn>("niDCPower_self_test");
    error_message_fn          = dll.resolve<ErrorMessageFn>("niDCPower_error_message");
    configure_source_mode     = dll.resolve<ConfigureSourceModeFn>("niDCPower_ConfigureSourceMode");
    configure_output_function = dll.resolve<ConfigureOutFuncFn>("niDCPower_ConfigureOutputFunction");
    configure_voltage_level   = dll.resolve<ConfigureLevelFn>("niDCPower_ConfigureVoltageLevel");
    configure_current_limit   = dll.resolve<ConfigureCurrLimitFn>("niDCPower_ConfigureCurrentLimit");
    configure_current_level   = dll.resolve<ConfigureLevelFn>("niDCPower_ConfigureCurrentLevel");
    configure_voltage_limit   = dll.resolve<ConfigureLevelFn>("niDCPower_ConfigureVoltageLimit");
    configure_output_enabled  = dll.resolve<ConfigureOutEnableFn>("niDCPower_ConfigureOutputEnabled");
    initiate                  = dll.resolve<InitiateFn>("niDCPower_Initiate");
    abort                     = dll.resolve<AbortFn>("niDCPower_Abort");
    measure                   = dll.resolve<MeasureFn>("niDCPower_Measure");
    measure_multiple          = dll.resolve<MeasureMultipleFn>("niDCPower_MeasureMultiple");
    set_attr_real64           = dll.resolve<SetAttrReal64Fn>("niDCPower_SetAttributeViReal64");
    get_attr_real64           = dll.resolve<GetAttrReal64Fn>("niDCPower_GetAttributeViReal64");
    get_attr_string           = dll.resolve<GetAttrStringFn>("niDCPower_GetAttributeViString");

    if (!is_loaded()) {
        const std::string failed_path = dll.path();
        unload();
        return Error::make(
            ErrorCode::DllLoadFailed,
            "NI-DCPower DLL missing required entry points (niDCPower_InitializeWithChannels / niDCPower_close)",
            failed_path);
    }
    return Result<void>::success();
}

void NiDcPowerApi::unload() noexcept {
    dll.unload();
    initialize_with_channels = nullptr;
    close = nullptr;
    reset = nullptr;
    self_test = nullptr;
    error_message_fn = nullptr;
    configure_source_mode = nullptr;
    configure_output_function = nullptr;
    configure_voltage_level = nullptr;
    configure_current_limit = nullptr;
    configure_current_level = nullptr;
    configure_voltage_limit = nullptr;
    configure_output_enabled = nullptr;
    initiate = nullptr;
    abort = nullptr;
    measure = nullptr;
    measure_multiple = nullptr;
    set_attr_real64 = nullptr;
    get_attr_real64 = nullptr;
    get_attr_string = nullptr;
}

bool NiDcPowerApi::is_loaded() const noexcept {
    return dll.is_loaded() && initialize_with_channels != nullptr && close != nullptr;
}

std::string NiDcPowerApi::format_error(PxiSession session, PxiStatus status) const {
    std::array<char, 1024> buf{};
    if (error_message_fn != nullptr && error_message_fn(session, status, buf.data()) >= kPxiSuccess) {
        buf.back() = '\0';
        return std::string(buf.data());
    }
    return format_pxi_status_fallback(status);
}

// -----------------------------------------------------------------------------
// IviRfSigGenApi
// -----------------------------------------------------------------------------

Result<void> IviRfSigGenApi::load(const std::string& dll_path, const std::string& prefix) {
    unload();
    struct Candidate {
        const char* dll_name;
        const char* default_prefix;
    };
    static constexpr Candidate kDefaults[] = {
        {"IviRFSigGen_64.dll", "IviRFSigGen"},
        {"KtM9384B_64.dll",    "KtM9384B"},
        {"KtM938x_64.dll",     "KtM938x"},
        {"AgM938x_64.dll",     "AgM938x"}
    };

    std::string chosen_prefix = prefix;
    if (!dll_path.empty()) {
        auto r = dll.load(dll_path);
        if (!r) return r;
        if (chosen_prefix.empty()) {
            const std::string lower = internal::to_lower_ascii(dll_path);
            if (lower.find("ktm9384b") != std::string::npos) {
                chosen_prefix = "KtM9384B";
            } else if (lower.find("ktm938x") != std::string::npos) {
                chosen_prefix = "KtM938x";
            } else if (lower.find("agm938x") != std::string::npos) {
                chosen_prefix = "AgM938x";
            } else {
                chosen_prefix = "IviRFSigGen";
            }
        }
    } else {
        std::string tried;
        bool ok = false;
        for (const auto& c : kDefaults) {
            if (!tried.empty()) tried += ", ";
            tried += c.dll_name;
            if (dll.load(c.dll_name)) {
                if (chosen_prefix.empty()) {
                    chosen_prefix = c.default_prefix;
                }
                ok = true;
                break;
            }
        }
        if (!ok) {
            return Error::make(ErrorCode::DllLoadFailed,
                               "No IVI-C RF signal generator DLL found (tried " + tried + ")");
        }
    }

    auto sym = [&](const char* suffix) {
        return chosen_prefix + "_" + suffix;
    };

    symbol_prefix            = chosen_prefix;
    init                     = dll.resolve<InitFn>(sym("init").c_str());
    close                    = dll.resolve<CloseFn>(sym("close").c_str());
    reset                    = dll.resolve<ResetFn>(sym("reset").c_str());
    self_test                = dll.resolve<SelfTestFn>(sym("self_test").c_str());
    error_message_fn         = dll.resolve<ErrorMessageFn>(sym("error_message").c_str());
    configure_rf             = dll.resolve<ConfigureRfFn>(sym("ConfigureRF").c_str());
    configure_output_enabled = dll.resolve<ConfigureOutputFn>(sym("ConfigureOutputEnabled").c_str());
    configure_ref_oscillator = dll.resolve<ConfigureRefOscFn>(sym("ConfigureRefOscillator").c_str());
    set_attr_real64          = dll.resolve<SetAttrReal64Fn>(sym("SetAttributeViReal64").c_str());
    get_attr_real64          = dll.resolve<GetAttrReal64Fn>(sym("GetAttributeViReal64").c_str());
    set_attr_boolean         = dll.resolve<SetAttrBoolFn>(sym("SetAttributeViBoolean").c_str());
    get_attr_string          = dll.resolve<GetAttrStringFn>(sym("GetAttributeViString").c_str());
    write_instr_data         = dll.resolve<WriteInstrDataFn>(sym("WriteInstrData").c_str());
    read_instr_data          = dll.resolve<ReadInstrDataFn>(sym("ReadInstrData").c_str());

    if (!is_loaded()) {
        const std::string failed_path = dll.path();
        const std::string failed_prefix = symbol_prefix;
        unload();
        return Error::make(ErrorCode::DllLoadFailed,
                           "IVI-C DLL missing required entry points (" +
                               failed_prefix + "_init / " + failed_prefix + "_close)",
                           failed_path);
    }
    return Result<void>::success();
}

void IviRfSigGenApi::unload() noexcept {
    dll.unload();
    symbol_prefix.clear();
    init = nullptr;
    close = nullptr;
    reset = nullptr;
    self_test = nullptr;
    error_message_fn = nullptr;
    configure_rf = nullptr;
    configure_output_enabled = nullptr;
    configure_ref_oscillator = nullptr;
    set_attr_real64 = nullptr;
    get_attr_real64 = nullptr;
    set_attr_boolean = nullptr;
    get_attr_string = nullptr;
    write_instr_data = nullptr;
    read_instr_data = nullptr;
}

bool IviRfSigGenApi::is_loaded() const noexcept {
    return dll.is_loaded() && init != nullptr && close != nullptr;
}

bool IviRfSigGenApi::has_scpi_bridge() const noexcept {
    return write_instr_data != nullptr && read_instr_data != nullptr;
}

std::string IviRfSigGenApi::format_error(PxiSession session, PxiStatus status) const {
    std::array<char, 1024> buf{};
    if (error_message_fn != nullptr && error_message_fn(session, status, buf.data()) >= kPxiSuccess) {
        buf.back() = '\0';
        return std::string(buf.data());
    }
    return format_pxi_status_fallback(status);
}

// -----------------------------------------------------------------------------
// PxiDllTransport
// -----------------------------------------------------------------------------

PxiDllTransport::PxiDllTransport(std::string resource_address, PxiTransportConfig config)
    : address_(std::move(resource_address)),
      config_(std::move(config)),
      timeout_ms_(config_.timeout_ms) {}

PxiDllTransport::~PxiDllTransport() {
    disconnect();
}

std::string PxiDllTransport::address() const {
    std::lock_guard<std::mutex> lock(io_mutex_);
    return address_;
}

Result<void> PxiDllTransport::connect() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (connected_) {
        return Result<void>::success();
    }

    std::string diagnostics;
    auto append_diag = [&](const std::string& msg) {
        if (!diagnostics.empty()) diagnostics += "; ";
        diagnostics += msg;
    };

    auto try_ni_rfsg = [&]() -> bool {
        auto lres = ni_rfsg_.load(config_.family == PxiDriverFamily::NiRfsg ? config_.dll_path : "");
        if (!lres) {
            append_diag(lres.error().message);
            return false;
        }
        PxiSession sesn = 0;
        const PxiStatus st = ni_rfsg_.init(address_.c_str(), kPxiFalse, kPxiFalse, &sesn);
        if (st < kPxiSuccess || sesn == 0) {
            append_diag("niRFSG_init: " + ni_rfsg_.format_error(sesn, st));
            ni_rfsg_.unload();
            return false;
        }
        session_ = sesn;
        active_family_ = PxiDriverFamily::NiRfsg;
        connected_ = true;
        return true;
    };

    auto try_ni_rfsa = [&]() -> bool {
        auto lres = ni_rfsa_.load(config_.family == PxiDriverFamily::NiRfsa ? config_.dll_path : "");
        if (!lres) {
            append_diag(lres.error().message);
            return false;
        }
        PxiSession sesn = 0;
        const PxiStatus st = ni_rfsa_.init(address_.c_str(), kPxiFalse, kPxiFalse, &sesn);
        if (st < kPxiSuccess || sesn == 0) {
            append_diag("niRFSA_init: " + ni_rfsa_.format_error(sesn, st));
            ni_rfsa_.unload();
            return false;
        }
        session_ = sesn;
        active_family_ = PxiDriverFamily::NiRfsa;
        connected_ = true;
        return true;
    };

    auto try_ni_dcpower = [&]() -> bool {
        auto lres = ni_dcpower_.load(config_.family == PxiDriverFamily::NiDcPower ? config_.dll_path : "");
        if (!lres) {
            append_diag(lres.error().message);
            return false;
        }
        PxiSession sesn = 0;
        const char* ch = config_.channels.empty() ? "0" : config_.channels.c_str();
        const PxiStatus st = ni_dcpower_.initialize_with_channels(
            address_.c_str(), ch, kPxiFalse, "", &sesn);
        if (st < kPxiSuccess || sesn == 0) {
            append_diag("niDCPower_InitializeWithChannels: " + ni_dcpower_.format_error(sesn, st));
            ni_dcpower_.unload();
            return false;
        }
        session_ = sesn;
        active_family_ = PxiDriverFamily::NiDcPower;
        connected_ = true;
        return true;
    };

    auto try_ivi_rfsiggen = [&]() -> bool {
        auto lres = ivi_rfsiggen_.load(
            config_.family == PxiDriverFamily::IviRfSigGen ? config_.dll_path : "",
            config_.symbol_prefix);
        if (!lres) {
            append_diag(lres.error().message);
            return false;
        }
        PxiSession sesn = 0;
        const PxiStatus st = ivi_rfsiggen_.init(address_.c_str(), kPxiFalse, kPxiFalse, &sesn);
        if (st < kPxiSuccess || sesn == 0) {
            append_diag(ivi_rfsiggen_.symbol_prefix + "_init: " + ivi_rfsiggen_.format_error(sesn, st));
            ivi_rfsiggen_.unload();
            return false;
        }
        session_ = sesn;
        active_family_ = PxiDriverFamily::IviRfSigGen;
        connected_ = true;
        return true;
    };

    bool ok = false;
    switch (config_.family) {
        case PxiDriverFamily::NiRfsg:      ok = try_ni_rfsg(); break;
        case PxiDriverFamily::NiRfsa:      ok = try_ni_rfsa(); break;
        case PxiDriverFamily::NiDcPower:   ok = try_ni_dcpower(); break;
        case PxiDriverFamily::IviRfSigGen: ok = try_ivi_rfsiggen(); break;
        case PxiDriverFamily::Auto:
            ok = try_ivi_rfsiggen() || try_ni_rfsg() || try_ni_rfsa() || try_ni_dcpower();
            break;
    }

    if (!ok) {
        return Error::make(
            ErrorCode::DllLoadFailed,
            "Unable to open PXI DLL session for '" + address_ + "': " + diagnostics,
            address_);
    }

    pending_response_.clear();
    return Result<void>::success();
}

void PxiDllTransport::disconnect() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    close_locked();
}

void PxiDllTransport::close_locked() noexcept {
    if (connected_ && session_ != 0) {
        switch (active_family_) {
            case PxiDriverFamily::NiRfsg:
                if (ni_rfsg_.close != nullptr) (void)ni_rfsg_.close(session_);
                break;
            case PxiDriverFamily::NiRfsa:
                if (ni_rfsa_.close != nullptr) (void)ni_rfsa_.close(session_);
                break;
            case PxiDriverFamily::NiDcPower:
                if (ni_dcpower_.close != nullptr) (void)ni_dcpower_.close(session_);
                break;
            case PxiDriverFamily::IviRfSigGen:
                if (ivi_rfsiggen_.close != nullptr) (void)ivi_rfsiggen_.close(session_);
                break;
            case PxiDriverFamily::Auto:
                break;
        }
    }
    ni_rfsg_.unload();
    ni_rfsa_.unload();
    ni_dcpower_.unload();
    ivi_rfsiggen_.unload();
    session_ = 0;
    active_family_ = PxiDriverFamily::Auto;
    connected_ = false;
    pending_response_.clear();
}

bool PxiDllTransport::is_connected() const noexcept {
    std::lock_guard<std::mutex> lock(io_mutex_);
    return connected_;
}

void PxiDllTransport::set_timeout_ms(uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    timeout_ms_ = timeout_ms;
}

Result<void> PxiDllTransport::write(std::string_view cmd) {
    if (cmd.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty command", address_);
    }
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
        }
        if (active_family_ == PxiDriverFamily::IviRfSigGen && ivi_rfsiggen_.has_scpi_bridge()) {
            const std::string wire(cmd);
            const PxiStatus st = ivi_rfsiggen_.write_instr_data(session_, wire.c_str());
            if (st < kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError,
                                   "WriteInstrData failed: " + ivi_rfsiggen_.format_error(session_, st),
                                   address_);
            }
        } else {
            auto local_res = handle_local_command_locked(cmd);
            if (!local_res) return local_res.error();
            pending_response_ = std::move(local_res.value());
        }
    }
    emit_trace(true, internal::strip_trailing_crlf(std::string(cmd)));
    return Result<void>::success();
}

Result<std::string> PxiDllTransport::read_line() {
    Result<std::string> res(Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_));
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
        }
        if (active_family_ == PxiDriverFamily::IviRfSigGen && ivi_rfsiggen_.has_scpi_bridge()) {
            std::vector<char> buf(65536, '\0');
            int32_t actual = 0;
            const PxiStatus st = ivi_rfsiggen_.read_instr_data(
                session_, static_cast<int32_t>(buf.size() - 1), buf.data(), &actual);
            if (st < kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError,
                                   "ReadInstrData failed: " + ivi_rfsiggen_.format_error(session_, st),
                                   address_);
            }
            const size_t n = actual > 0
                ? std::min<size_t>(static_cast<size_t>(actual), buf.size() - 1)
                : 0;
            res = internal::strip_trailing_crlf(std::string(buf.data(), n));
        } else if (!pending_response_.empty()) {
            res = std::move(pending_response_);
            pending_response_.clear();
        } else {
            return Error::make(ErrorCode::ProtocolError,
                               "No pending response from native PXI driver",
                               address_);
        }
    }
    if (res) emit_trace(false, res.value());
    return res;
}

Result<std::vector<uint8_t>> PxiDllTransport::read_bytes(size_t max_bytes) {
    auto line_res = read_line();
    if (!line_res) return line_res.error();
    const std::string& s = line_res.value();
    const size_t n = std::min(max_bytes, s.size());
    return std::vector<uint8_t>(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
}

Result<std::string> PxiDllTransport::query(std::string_view cmd) {
    if (cmd.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty command", address_);
    }
    Result<std::string> res(Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_));
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
        }
        if (active_family_ == PxiDriverFamily::IviRfSigGen && ivi_rfsiggen_.has_scpi_bridge()) {
            const std::string wire(cmd);
            const PxiStatus ws = ivi_rfsiggen_.write_instr_data(session_, wire.c_str());
            if (ws < kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError,
                                   "WriteInstrData failed: " + ivi_rfsiggen_.format_error(session_, ws),
                                   address_);
            }
            std::vector<char> buf(65536, '\0');
            int32_t actual = 0;
            const PxiStatus rs = ivi_rfsiggen_.read_instr_data(
                session_, static_cast<int32_t>(buf.size() - 1), buf.data(), &actual);
            if (rs < kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError,
                                   "ReadInstrData failed: " + ivi_rfsiggen_.format_error(session_, rs),
                                   address_);
            }
            const size_t n = actual > 0
                ? std::min<size_t>(static_cast<size_t>(actual), buf.size() - 1)
                : 0;
            res = internal::strip_trailing_crlf(std::string(buf.data(), n));
        } else {
            auto local_res = handle_local_command_locked(cmd);
            if (!local_res) return local_res.error();
            if (local_res.value().empty()) {
                return Error::make(ErrorCode::ProtocolError,
                                   "No pending response from native PXI driver",
                                   address_);
            }
            res = std::move(local_res.value());
        }
    }
    emit_trace(true, internal::strip_trailing_crlf(std::string(cmd)));
    if (res) emit_trace(false, res.value());
    return res;
}

Result<std::vector<uint8_t>> PxiDllTransport::query_binary_block(std::string_view cmd) {
    if (cmd.empty()) {
        return Error::make(ErrorCode::InvalidArgument, "Empty command", address_);
    }
    Result<std::vector<uint8_t>> block_res(
        Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_));
    {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
        }
        if (active_family_ != PxiDriverFamily::IviRfSigGen || !ivi_rfsiggen_.has_scpi_bridge()) {
            return Error::make(ErrorCode::CapabilityBlocked,
                               "Raw IEEE 488.2 binary blocks require a soft-SCPI bridge on PXI DLL drivers; "
                               "use the typed native NI/IVI API accessors instead",
                               address_);
        }

        const std::string wire(cmd);
        const PxiStatus ws = ivi_rfsiggen_.write_instr_data(session_, wire.c_str());
        if (ws < kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError,
                               "WriteInstrData failed: " + ivi_rfsiggen_.format_error(session_, ws),
                               address_);
        }

        // Pull buffered response from soft-SCPI bridge and parse IEEE 488.2 header.
        std::vector<uint8_t> raw(1024U * 1024U);
        int32_t actual = 0;
        const PxiStatus st = ivi_rfsiggen_.read_instr_data(
            session_,
            static_cast<int32_t>(raw.size()),
            reinterpret_cast<char*>(raw.data()),
            &actual);
        if (st < kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError,
                               "ReadInstrData failed: " + ivi_rfsiggen_.format_error(session_, st),
                               address_);
        }
        raw.resize(actual > 0 ? std::min<size_t>(static_cast<size_t>(actual), raw.size()) : 0);
        size_t pos = 0;
        block_res = internal::parse_ieee4882_block(
            [&raw, &pos](size_t n) -> Result<std::vector<uint8_t>> {
                const size_t avail = raw.size() - pos;
                const size_t take = std::min(avail, n);
                std::vector<uint8_t> out(
                    raw.begin() + static_cast<std::ptrdiff_t>(pos),
                    raw.begin() + static_cast<std::ptrdiff_t>(pos + take));
                pos += take;
                return out;
            },
            []() {},
            address_);
    }
    if (!block_res) return block_res.error();
    emit_trace(true, internal::strip_trailing_crlf(std::string(cmd)));
    emit_trace(false, "[binary block: " + std::to_string(block_res.value().size()) + " bytes]");
    return block_res;
}

Result<void> PxiDllTransport::wait_opc(uint32_t timeout_ms) {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!connected_) {
        return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
    }
    if (active_family_ == PxiDriverFamily::NiRfsg && ni_rfsg_.check_generation_status != nullptr) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (true) {
            PxiBool is_done = kPxiFalse;
            const PxiStatus st = ni_rfsg_.check_generation_status(session_, &is_done);
            if (st < kPxiSuccess) {
                return Error::make(ErrorCode::InstrumentError,
                                   ni_rfsg_.format_error(session_, st),
                                   address_);
            }
            if (is_done != kPxiFalse) {
                return Result<void>::success();
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return Error::make(ErrorCode::Timeout,
                                   "Timed out waiting for NI-RFSG generation completion",
                                   address_);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    if (active_family_ == PxiDriverFamily::IviRfSigGen && ivi_rfsiggen_.has_scpi_bridge()) {
        const PxiStatus ws = ivi_rfsiggen_.write_instr_data(session_, "*OPC?");
        if (ws < kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError,
                               ivi_rfsiggen_.format_error(session_, ws),
                               address_);
        }
        std::array<char, 64> buf{};
        int32_t actual = 0;
        const PxiStatus rs = ivi_rfsiggen_.read_instr_data(
            session_, static_cast<int32_t>(buf.size() - 1), buf.data(), &actual);
        if (rs < kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError,
                               ivi_rfsiggen_.format_error(session_, rs),
                               address_);
        }
        const size_t n = actual > 0
            ? std::min<size_t>(static_cast<size_t>(actual), buf.size() - 1)
            : 0;
        const std::string_view trimmed = internal::trim_ascii(std::string_view(buf.data(), n));
        if (trimmed == "1" || trimmed == "+1") {
            return Result<void>::success();
        }
        return Error::make(ErrorCode::InstrumentError,
                           "Unexpected *OPC? response: " + std::string(trimmed),
                           address_);
    }
    return Result<void>::success();
}

Result<uint8_t> PxiDllTransport::read_stb() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!connected_) {
        return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
    }
    return static_cast<uint8_t>(0);
}

Result<void> PxiDllTransport::clear() {
    std::lock_guard<std::mutex> lock(io_mutex_);
    if (!connected_) {
        return Error::make(ErrorCode::NotConnected, "PXI DLL session not connected", address_);
    }
    pending_response_.clear();
    if (active_family_ == PxiDriverFamily::NiRfsg && ni_rfsg_.abort != nullptr) {
        (void)ni_rfsg_.abort(session_);
    } else if (active_family_ == PxiDriverFamily::NiRfsa && ni_rfsa_.abort != nullptr) {
        (void)ni_rfsa_.abort(session_);
    } else if (active_family_ == PxiDriverFamily::NiDcPower && ni_dcpower_.abort != nullptr) {
        (void)ni_dcpower_.abort(session_);
    }
    return Result<void>::success();
}

void PxiDllTransport::set_trace_callback(WireTraceCallback cb) {
    std::lock_guard<std::mutex> lock(trace_mutex_);
    trace_cb_ = std::move(cb);
}

const NiRfsgApi* PxiDllTransport::ni_rfsg() const noexcept {
    return active_family_ == PxiDriverFamily::NiRfsg && ni_rfsg_.is_loaded() ? &ni_rfsg_ : nullptr;
}

const NiRfsaApi* PxiDllTransport::ni_rfsa() const noexcept {
    return active_family_ == PxiDriverFamily::NiRfsa && ni_rfsa_.is_loaded() ? &ni_rfsa_ : nullptr;
}

const NiDcPowerApi* PxiDllTransport::ni_dcpower() const noexcept {
    return active_family_ == PxiDriverFamily::NiDcPower && ni_dcpower_.is_loaded() ? &ni_dcpower_ : nullptr;
}

const IviRfSigGenApi* PxiDllTransport::ivi_rfsiggen() const noexcept {
    return active_family_ == PxiDriverFamily::IviRfSigGen && ivi_rfsiggen_.is_loaded() ? &ivi_rfsiggen_ : nullptr;
}

Result<std::string> PxiDllTransport::synthesize_idn_locked() const {
    std::string mfr;
    std::string model;
    std::string fw;
    switch (active_family_) {
        case PxiDriverFamily::NiRfsg:
            mfr   = query_ivi_string_attr(ni_rfsg_.get_attr_string, session_, kIviAttrInstrumentManufacturer);
            model = query_ivi_string_attr(ni_rfsg_.get_attr_string, session_, kIviAttrInstrumentModel);
            fw    = query_ivi_string_attr(ni_rfsg_.get_attr_string, session_, kIviAttrInstrumentFirmwareRevision);
            if (mfr.empty()) mfr = "National Instruments";
            if (model.empty()) model = "NI-RFSG";
            break;
        case PxiDriverFamily::NiRfsa:
            mfr   = query_ivi_string_attr(ni_rfsa_.get_attr_string, session_, kIviAttrInstrumentManufacturer);
            model = query_ivi_string_attr(ni_rfsa_.get_attr_string, session_, kIviAttrInstrumentModel);
            fw    = query_ivi_string_attr(ni_rfsa_.get_attr_string, session_, kIviAttrInstrumentFirmwareRevision);
            if (mfr.empty()) mfr = "National Instruments";
            if (model.empty()) model = "NI-RFSA";
            break;
        case PxiDriverFamily::NiDcPower:
            mfr   = query_ivi_string_attr(ni_dcpower_.get_attr_string, session_, kIviAttrInstrumentManufacturer);
            model = query_ivi_string_attr(ni_dcpower_.get_attr_string, session_, kIviAttrInstrumentModel);
            fw    = query_ivi_string_attr(ni_dcpower_.get_attr_string, session_, kIviAttrInstrumentFirmwareRevision);
            if (mfr.empty()) mfr = "National Instruments";
            if (model.empty()) model = "NI-DCPower";
            break;
        case PxiDriverFamily::IviRfSigGen:
            mfr   = query_ivi_string_attr(ivi_rfsiggen_.get_attr_string, session_, kIviAttrInstrumentManufacturer);
            model = query_ivi_string_attr(ivi_rfsiggen_.get_attr_string, session_, kIviAttrInstrumentModel);
            fw    = query_ivi_string_attr(ivi_rfsiggen_.get_attr_string, session_, kIviAttrInstrumentFirmwareRevision);
            if (mfr.empty()) mfr = "IVI";
            if (model.empty()) model = ivi_rfsiggen_.symbol_prefix;
            break;
        case PxiDriverFamily::Auto:
            return Error::make(ErrorCode::NotConnected, "No active PXI driver family", address_);
    }
    if (fw.empty()) fw = "0.0";
    return mfr + "," + model + "," + address_ + "," + fw;
}

Result<std::string> PxiDllTransport::handle_local_command_locked(std::string_view cmd) {
    const std::string_view trimmed = internal::trim_ascii(cmd);
    if (internal::equals_ci(trimmed, "*IDN?")) {
        return synthesize_idn_locked();
    }
    if (internal::equals_ci(trimmed, "*OPC?")) {
        return std::string("1");
    }
    if (internal::equals_ci(trimmed, "*RST")) {
        PxiStatus st = kPxiSuccess;
        std::string err_msg;
        switch (active_family_) {
            case PxiDriverFamily::NiRfsg:
                if (ni_rfsg_.reset != nullptr) {
                    st = ni_rfsg_.reset(session_);
                    if (st < kPxiSuccess) err_msg = ni_rfsg_.format_error(session_, st);
                }
                break;
            case PxiDriverFamily::NiRfsa:
                if (ni_rfsa_.reset != nullptr) {
                    st = ni_rfsa_.reset(session_);
                    if (st < kPxiSuccess) err_msg = ni_rfsa_.format_error(session_, st);
                }
                break;
            case PxiDriverFamily::NiDcPower:
                if (ni_dcpower_.reset != nullptr) {
                    st = ni_dcpower_.reset(session_);
                    if (st < kPxiSuccess) err_msg = ni_dcpower_.format_error(session_, st);
                }
                break;
            case PxiDriverFamily::IviRfSigGen:
                if (ivi_rfsiggen_.reset != nullptr) {
                    st = ivi_rfsiggen_.reset(session_);
                    if (st < kPxiSuccess) err_msg = ivi_rfsiggen_.format_error(session_, st);
                }
                break;
            case PxiDriverFamily::Auto:
                break;
        }
        if (st < kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError, "PXI reset failed: " + err_msg, address_);
        }
        return std::string{};
    }
    if (internal::equals_ci(trimmed, "*TST?")) {
        int16_t result_code = 0;
        std::array<char, 1024> msg_buf{};
        PxiStatus st = kPxiSuccess;
        switch (active_family_) {
            case PxiDriverFamily::NiRfsg:
                if (ni_rfsg_.self_test != nullptr) st = ni_rfsg_.self_test(session_, &result_code, msg_buf.data());
                break;
            case PxiDriverFamily::NiRfsa:
                if (ni_rfsa_.self_test != nullptr) st = ni_rfsa_.self_test(session_, &result_code, msg_buf.data());
                break;
            case PxiDriverFamily::NiDcPower:
                if (ni_dcpower_.self_test != nullptr) st = ni_dcpower_.self_test(session_, &result_code, msg_buf.data());
                break;
            case PxiDriverFamily::IviRfSigGen:
                if (ivi_rfsiggen_.self_test != nullptr) st = ivi_rfsiggen_.self_test(session_, &result_code, msg_buf.data());
                break;
            case PxiDriverFamily::Auto:
                break;
        }
        if (st < kPxiSuccess) {
            return Error::make(ErrorCode::InstrumentError, "PXI self-test failed", address_);
        }
        return std::to_string(result_code);
    }

    return Error::make(
        ErrorCode::CapabilityBlocked,
        "Raw SCPI command '" + std::string(trimmed) +
            "' is not supported by this native PXI DLL driver without a soft-SCPI bridge; "
            "use the typed ni_rfsg()/ni_rfsa()/ni_dcpower()/ivi_rfsiggen() APIs",
        address_);
}

void PxiDllTransport::emit_trace(bool is_tx, std::string payload) const {
    WireTraceCallback cb;
    {
        std::lock_guard<std::mutex> lock(trace_mutex_);
        cb = trace_cb_;
    }
    if (cb) {
        cb(WireTraceEntry{internal::now_epoch_ms(), is_tx, address_, std::move(payload)});
    }
}

} // namespace rflab::transport
