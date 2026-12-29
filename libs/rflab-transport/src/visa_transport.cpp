#include "rflab/transport/visa_abi.h"
#include "transport_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#endif

namespace rflab::transport {

namespace {

template <typename FnPtr>
void load_visa_sym(void* mod, const char* name, FnPtr& out) noexcept {
#if defined(_WIN32)
    auto proc = ::GetProcAddress(static_cast<HMODULE>(mod), name);
    out = reinterpret_cast<FnPtr>(proc);
#else
    (void)mod;
    (void)name;
    out = nullptr;
#endif
}

struct VisaApiHolder {
    VisaApi api;
    VisaApiHolder() { (void)api.load_default(); }
    ~VisaApiHolder() { api.unload(); }
};

std::string format_visa_status(const VisaApi& api, ViSession session, ViStatus status) {
    std::array<char, 512> desc{};
    if (api.viStatusDesc != nullptr && session != VI_NULL) {
        if (api.viStatusDesc(session, status, desc.data()) >= VI_SUCCESS) {
            desc.back() = '\0';
            return std::string(desc.data());
        }
    }
    char hex_buf[32]{};
    std::snprintf(hex_buf, sizeof(hex_buf), "VI_STATUS 0x%08X", static_cast<unsigned int>(status));
    return std::string(hex_buf);
}

ErrorCode map_visa_error_code(ViStatus status) noexcept {
    switch (status) {
        case VI_ERROR_TMO:           return ErrorCode::Timeout;
        case VI_ERROR_ABORT:         return ErrorCode::Aborted;
        case VI_ERROR_RSRC_NFOUND:   return ErrorCode::NotFound;
        case VI_ERROR_INV_RSRC_NAME: return ErrorCode::InvalidArgument;
        case VI_ERROR_CONN_LOST:     return ErrorCode::NotConnected;
        case VI_ERROR_INV_OBJECT:    return ErrorCode::NotConnected;
        default:                     return ErrorCode::TransportIo;
    }
}

class VisaTransport final : public ITransport {
public:
    VisaTransport(std::string resource_address, uint32_t timeout_ms)
        : address_(std::move(resource_address)), timeout_ms_(timeout_ms) {}

    ~VisaTransport() override { disconnect(); }

    VisaTransport(const VisaTransport&) = delete;
    VisaTransport& operator=(const VisaTransport&) = delete;

    [[nodiscard]] TransportKind kind() const noexcept override { return TransportKind::Visa; }

    [[nodiscard]] std::string address() const override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        return address_;
    }

    Result<void> connect() override {
        const VisaApi& api = VisaApi::instance();
        if (!api.is_loaded()) {
            return Error::make(
                ErrorCode::DllLoadFailed,
                "No VISA runtime DLL found (tried visa64.dll, ktvisa64.dll, niVisa64.dll, agvisa32.dll)",
                address_);
        }

        std::lock_guard<std::mutex> lock(io_mutex_);
        if (connected_) {
            return Result<void>::success();
        }

        ViSession rm = VI_NULL;
        ViStatus st = api.viOpenDefaultRM(&rm);
        if (st < VI_SUCCESS || rm == VI_NULL) {
            return Error::make(ErrorCode::TransportIo,
                               "viOpenDefaultRM failed: " + format_visa_status(api, VI_NULL, st),
                               address_);
        }

        ViSession sesn = VI_NULL;
        st = api.viOpen(rm, address_.c_str(), VI_NO_LOCK, timeout_ms_, &sesn);
        if (st < VI_SUCCESS || sesn == VI_NULL) {
            std::string msg = "viOpen failed: " + format_visa_status(api, rm, st);
            api.viClose(rm);
            return Error::make(map_visa_error_code(st), std::move(msg), address_);
        }

        rm_ = rm;
        session_ = sesn;
        connected_ = true;

        (void)api.viSetAttribute(session_, VI_ATTR_TMO_VALUE, static_cast<ViAttrState>(timeout_ms_));
        (void)api.viSetAttribute(session_, VI_ATTR_TERMCHAR, static_cast<ViAttrState>('\n'));
        (void)api.viSetAttribute(session_, VI_ATTR_TERMCHAR_EN, static_cast<ViAttrState>(VI_TRUE));
        (void)api.viSetAttribute(session_, VI_ATTR_SEND_END_EN, static_cast<ViAttrState>(VI_TRUE));

        if (internal::starts_with_ci(address_, "tcpip")) {
            (void)api.viSetAttribute(session_, VI_ATTR_TCPIP_NODELAY, static_cast<ViAttrState>(VI_TRUE));
        }

        return Result<void>::success();
    }

    void disconnect() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        disconnect_locked();
    }

    [[nodiscard]] bool is_connected() const noexcept override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        return connected_;
    }

    void set_timeout_ms(uint32_t timeout_ms) override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        set_timeout_locked(timeout_ms);
    }

    Result<void> write(std::string_view cmd) override {
        if (cmd.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty SCPI command", address_);
        }
        std::string wire = internal::ensure_lf_terminated(cmd);
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            auto res = write_raw_locked(wire);
            if (!res) return res;
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        return Result<void>::success();
    }

    Result<std::string> read_line() override {
        Result<std::string> res(Error::make(ErrorCode::NotConnected, "VISA session not connected", address_));
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            res = read_line_locked();
        }
        if (res) {
            emit_trace(false, res.value());
        }
        return res;
    }

    Result<std::vector<uint8_t>> read_bytes(size_t max_bytes) override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "VISA session not connected", address_);
        }
        if (max_bytes == 0) {
            return std::vector<uint8_t>{};
        }
        const VisaApi& api = VisaApi::instance();
        (void)api.viSetAttribute(session_, VI_ATTR_TERMCHAR_EN, static_cast<ViAttrState>(VI_FALSE));
        struct TermRestore {
            const VisaApi& api;
            ViSession sesn;
            ~TermRestore() {
                (void)api.viSetAttribute(sesn, VI_ATTR_TERMCHAR_EN, static_cast<ViAttrState>(VI_TRUE));
            }
        } restore{api, session_};

        return read_raw_locked(max_bytes, nullptr);
    }

    Result<std::string> query(std::string_view cmd) override {
        if (cmd.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty SCPI query", address_);
        }
        std::string wire = internal::ensure_lf_terminated(cmd);
        std::string line;
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            auto qres = query_locked(wire);
            if (!qres) return qres.error();
            line = std::move(qres.value());
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        emit_trace(false, line);
        return line;
    }

    Result<std::vector<uint8_t>> query_binary_block(std::string_view cmd) override {
        if (cmd.empty()) {
            return Error::make(ErrorCode::InvalidArgument, "Empty SCPI binary query", address_);
        }
        std::string wire = internal::ensure_lf_terminated(cmd);
        std::vector<uint8_t> block;
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            auto wres = write_raw_locked(wire);
            if (!wres) return wres.error();

            const VisaApi& api = VisaApi::instance();
            (void)api.viSetAttribute(session_, VI_ATTR_TERMCHAR_EN, static_cast<ViAttrState>(VI_FALSE));
            struct TermRestore {
                const VisaApi& api;
                ViSession sesn;
                ~TermRestore() {
                    (void)api.viSetAttribute(sesn, VI_ATTR_TERMCHAR_EN, static_cast<ViAttrState>(VI_TRUE));
                }
            } restore{api, session_};

            ViStatus last_status = VI_SUCCESS;
            auto bres = internal::parse_ieee4882_block(
                [this, &last_status](size_t n) { return read_raw_locked(n, &last_status); },
                [this, &api, &last_status]() {
                    // Only drain trailing LF when the final payload read hit max count (EOI not yet seen).
                    if (last_status == VI_SUCCESS_MAX_CNT) {
                        (void)api.viSetAttribute(session_, VI_ATTR_TMO_VALUE, static_cast<ViAttrState>(50));
                        (void)api.viSetAttribute(session_, VI_ATTR_TERMCHAR_EN, static_cast<ViAttrState>(VI_TRUE));
                        ViByte eol[2]{};
                        ViUInt32 ret = 0;
                        (void)api.viRead(session_, eol, sizeof(eol), &ret);
                        (void)api.viSetAttribute(session_, VI_ATTR_TMO_VALUE, static_cast<ViAttrState>(timeout_ms_));
                    }
                },
                address_);
            if (!bres) return bres.error();
            block = std::move(bres.value());
        }
        emit_trace(true, internal::strip_trailing_crlf(wire));
        emit_trace(false, "[binary block: " + std::to_string(block.size()) + " bytes]");
        return block;
    }

    Result<void> wait_opc(uint32_t timeout_ms) override {
        const std::string wire = "*OPC?\n";
        Result<std::string> res(Error::make(ErrorCode::NotConnected, "VISA session not connected", address_));
        {
            std::lock_guard<std::mutex> lock(io_mutex_);
            if (!connected_) {
                return Error::make(ErrorCode::NotConnected, "VISA session not connected", address_);
            }
            const uint32_t prev_timeout = timeout_ms_;
            set_timeout_locked(timeout_ms);
            struct TimeoutRestore {
                VisaTransport* self;
                uint32_t prev;
                ~TimeoutRestore() { self->set_timeout_locked(prev); }
            } restore{this, prev_timeout};

            res = query_locked(wire);
        }
        if (!res) return res.error();
        emit_trace(true, "*OPC?");
        emit_trace(false, res.value());
        const std::string_view trimmed = internal::trim_ascii(res.value());
        if (trimmed == "1" || trimmed == "+1") {
            return Result<void>::success();
        }
        return Error::make(ErrorCode::InstrumentError,
                           "Unexpected *OPC? response: " + std::string(trimmed),
                           address_);
    }

    Result<uint8_t> read_stb() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "VISA session not connected", address_);
        }
        const VisaApi& api = VisaApi::instance();
        ViUInt16 stb = 0;
        ViStatus st = api.viReadSTB(session_, &stb);
        if (st < VI_SUCCESS) {
            return Error::make(map_visa_error_code(st),
                               "viReadSTB failed: " + format_visa_status(api, session_, st),
                               address_);
        }
        return static_cast<uint8_t>(stb & 0xFFU);
    }

    Result<void> clear() override {
        std::lock_guard<std::mutex> lock(io_mutex_);
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "VISA session not connected", address_);
        }
        const VisaApi& api = VisaApi::instance();
        ViStatus st = api.viClear(session_);
        if (st < VI_SUCCESS) {
            return Error::make(map_visa_error_code(st),
                               "viClear failed: " + format_visa_status(api, session_, st),
                               address_);
        }
        return Result<void>::success();
    }

    void set_trace_callback(WireTraceCallback cb) override {
        std::lock_guard<std::mutex> lock(trace_mutex_);
        trace_cb_ = std::move(cb);
    }

private:
    void set_timeout_locked(uint32_t timeout_ms) noexcept {
        timeout_ms_ = timeout_ms;
        if (connected_) {
            const VisaApi& api = VisaApi::instance();
            if (api.is_loaded()) {
                (void)api.viSetAttribute(session_, VI_ATTR_TMO_VALUE,
                                         static_cast<ViAttrState>(timeout_ms_));
            }
        }
    }

    Result<std::string> query_locked(const std::string& wire) {
        auto wres = write_raw_locked(wire);
        if (!wres) return wres.error();
        return read_line_locked();
    }

    void disconnect_locked() noexcept {
        const VisaApi& api = VisaApi::instance();
        if (api.is_loaded()) {
            if (session_ != VI_NULL) {
                (void)api.viClose(session_);
            }
            if (rm_ != VI_NULL) {
                (void)api.viClose(rm_);
            }
        }
        session_ = VI_NULL;
        rm_ = VI_NULL;
        connected_ = false;
    }

    Result<void> write_raw_locked(const std::string& wire) {
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "VISA session not connected", address_);
        }
        const VisaApi& api = VisaApi::instance();
        size_t sent_total = 0;
        while (sent_total < wire.size()) {
            const size_t remaining = wire.size() - sent_total;
            const ViUInt32 chunk = remaining > 0x100000U ? 0x100000U : static_cast<ViUInt32>(remaining);
            ViUInt32 ret = 0;
            ViStatus st = api.viWrite(
                session_,
                reinterpret_cast<ViConstBuf>(wire.data() + sent_total),
                chunk,
                &ret);
            if (st < VI_SUCCESS) {
                return Error::make(map_visa_error_code(st),
                                   "viWrite failed: " + format_visa_status(api, session_, st),
                                   address_);
            }
            if (ret == 0) {
                return Error::make(ErrorCode::TransportIo, "viWrite transferred 0 bytes", address_);
            }
            if (ret > chunk) {
                return Error::make(ErrorCode::TransportIo, "viWrite returned invalid byte count", address_);
            }
            sent_total += ret;
        }
        if (api.viFlush != nullptr) {
            (void)api.viFlush(session_, VI_WRITE_BUF);
        }
        return Result<void>::success();
    }

    Result<std::vector<uint8_t>> read_raw_locked(size_t max_bytes, ViStatus* out_status) {
        const VisaApi& api = VisaApi::instance();
        const size_t clamped = max_bytes > 0x1000000U ? 0x1000000U : max_bytes;
        std::vector<uint8_t> buf(clamped);
        ViUInt32 ret = 0;
        ViStatus st = api.viRead(
            session_,
            reinterpret_cast<ViPBuf>(buf.data()),
            static_cast<ViUInt32>(clamped),
            &ret);
        if (out_status != nullptr) {
            *out_status = st;
        }
        if (st < VI_SUCCESS) {
            return Error::make(map_visa_error_code(st),
                               "viRead failed: " + format_visa_status(api, session_, st),
                               address_);
        }
        if (ret > clamped) {
            return Error::make(ErrorCode::TransportIo, "viRead returned invalid byte count", address_);
        }
        buf.resize(ret);
        return buf;
    }

    Result<std::string> read_line_locked() {
        if (!connected_) {
            return Error::make(ErrorCode::NotConnected, "VISA session not connected", address_);
        }
        const VisaApi& api = VisaApi::instance();
        std::string line;
        std::vector<uint8_t> chunk(4096);
        constexpr size_t kMaxLineBytes = 16U * 1024U * 1024U;

        bool complete = false;
        while (line.size() < kMaxLineBytes) {
            ViUInt32 ret = 0;
            ViStatus st = api.viRead(
                session_,
                reinterpret_cast<ViPBuf>(chunk.data()),
                static_cast<ViUInt32>(chunk.size()),
                &ret);
            if (st < VI_SUCCESS) {
                return Error::make(map_visa_error_code(st),
                                   "viRead failed: " + format_visa_status(api, session_, st),
                                   address_);
            }
            if (ret == 0) {
                return Error::make(ErrorCode::TransportIo, "viRead returned 0 bytes", address_);
            }
            if (ret > chunk.size()) {
                return Error::make(ErrorCode::TransportIo, "viRead returned invalid byte count", address_);
            }
            line.append(reinterpret_cast<const char*>(chunk.data()), ret);
            if (st != VI_SUCCESS_MAX_CNT) {
                complete = true;
                break;
            }
            if (!line.empty() && line.back() == '\n') {
                complete = true;
                break;
            }
        }
        if (!complete) {
            return Error::make(ErrorCode::ProtocolError,
                               "VISA SCPI response exceeded 16 MiB line limit",
                               address_);
        }
        return internal::strip_trailing_crlf(std::move(line));
    }

    void emit_trace(bool is_tx, std::string payload) const {
        WireTraceCallback cb;
        {
            std::lock_guard<std::mutex> lock(trace_mutex_);
            cb = trace_cb_;
        }
        if (cb) {
            cb(WireTraceEntry{internal::now_epoch_ms(), is_tx, address_, std::move(payload)});
        }
    }

    std::string address_;
    uint32_t timeout_ms_{3000};
    mutable std::mutex io_mutex_;
    mutable std::mutex trace_mutex_;
    WireTraceCallback trace_cb_;
    ViSession rm_{VI_NULL};
    ViSession session_{VI_NULL};
    bool connected_{false};
};

} // namespace

bool VisaApi::load_default() noexcept {
    unload();
#if defined(_WIN32)
    static constexpr const char* kCandidates[] = {
        "visa64.dll",
        "ktvisa64.dll",
        "niVisa64.dll",
#if !defined(_WIN64)
        "agvisa32.dll",
#endif
    };
    for (const char* name : kCandidates) {
        HMODULE mod = ::LoadLibraryExA(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (mod == nullptr) {
            continue;
        }
        module_handle = static_cast<void*>(mod);
        loaded_dll_name = name;

        load_visa_sym(module_handle, "viOpenDefaultRM", viOpenDefaultRM);
        load_visa_sym(module_handle, "viFindRsrc",      viFindRsrc);
        load_visa_sym(module_handle, "viFindNext",      viFindNext);
        load_visa_sym(module_handle, "viOpen",          viOpen);
        load_visa_sym(module_handle, "viClose",         viClose);
        load_visa_sym(module_handle, "viSetAttribute",  viSetAttribute);
        load_visa_sym(module_handle, "viGetAttribute",  viGetAttribute);
        load_visa_sym(module_handle, "viWrite",         viWrite);
        load_visa_sym(module_handle, "viRead",          viRead);
        load_visa_sym(module_handle, "viReadSTB",       viReadSTB);
        load_visa_sym(module_handle, "viClear",         viClear);
        load_visa_sym(module_handle, "viStatusDesc",    viStatusDesc);
        load_visa_sym(module_handle, "viFlush",         viFlush);
        load_visa_sym(module_handle, "viAssertTrigger", viAssertTrigger);

        if (is_loaded()) {
            return true;
        }
        unload();
    }
#endif
    return false;
}

void VisaApi::unload() noexcept {
#if defined(_WIN32)
    if (module_handle != nullptr) {
        ::FreeLibrary(static_cast<HMODULE>(module_handle));
    }
#endif
    module_handle = nullptr;
    loaded_dll_name.clear();
    viOpenDefaultRM = nullptr;
    viFindRsrc = nullptr;
    viFindNext = nullptr;
    viOpen = nullptr;
    viClose = nullptr;
    viSetAttribute = nullptr;
    viGetAttribute = nullptr;
    viWrite = nullptr;
    viRead = nullptr;
    viReadSTB = nullptr;
    viClear = nullptr;
    viStatusDesc = nullptr;
    viFlush = nullptr;
    viAssertTrigger = nullptr;
}

const VisaApi& VisaApi::instance() {
    static VisaApiHolder holder;
    return holder.api;
}

namespace internal {

std::unique_ptr<ITransport> make_visa_transport(std::string resource_address, uint32_t timeout_ms) {
    return std::make_unique<VisaTransport>(std::move(resource_address), timeout_ms);
}

std::vector<std::string> visa_find_resources() {
    std::vector<std::string> results;
    const VisaApi& api = VisaApi::instance();
    if (!api.is_loaded()) {
        return results;
    }

    ViSession rm = VI_NULL;
    if (api.viOpenDefaultRM(&rm) < VI_SUCCESS || rm == VI_NULL) {
        return results;
    }

    ViFindList find_list = VI_NULL;
    ViUInt32 count = 0;
    std::array<ViChar, VI_FIND_BUFLEN> desc{};
    ViStatus st = api.viFindRsrc(rm, "?*", &find_list, &count, desc.data());
    if (st >= VI_SUCCESS && count > 0) {
        const ViUInt32 capped = std::min<ViUInt32>(count, 4096U);
        desc.back() = '\0';
        results.emplace_back(desc.data());
        for (ViUInt32 i = 1; i < capped; ++i) {
            desc.fill('\0');
            if (api.viFindNext(find_list, desc.data()) < VI_SUCCESS) {
                break;
            }
            desc.back() = '\0';
            results.emplace_back(desc.data());
        }
    }
    if (find_list != VI_NULL) {
        (void)api.viClose(find_list);
    }

    (void)api.viClose(rm);
    return results;
}

} // namespace internal

} // namespace rflab::transport
