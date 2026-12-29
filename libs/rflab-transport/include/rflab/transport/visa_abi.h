#pragma once

/*
 * Self-contained IVI Foundation VISA C ABI declarations and dynamic loader table.
 * Avoids hard dependency on visa64.lib / NI-VISA SDK headers at build time.
 */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN64)
  #define RFLAB_VI_FUNC
#elif defined(_WIN32)
  #define RFLAB_VI_FUNC __stdcall
#else
  #define RFLAB_VI_FUNC
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Core IVI VISA scalar and handle typedefs */
typedef char                 ViChar;
typedef ViChar*              ViPChar;
typedef char*                ViString;
typedef const char*          ViConstString;
typedef ViString             ViRsrc;
typedef ViConstString        ViConstRsrc;

typedef unsigned char        ViByte;
typedef ViByte*              ViPByte;
typedef ViPByte              ViBuf;
typedef ViPByte              ViPBuf;
typedef const ViByte*        ViConstBuf;

typedef int8_t               ViInt8;
typedef uint8_t              ViUInt8;
typedef ViUInt8*             ViPUInt8;

typedef int16_t              ViInt16;
typedef uint16_t             ViUInt16;
typedef ViInt16*             ViPInt16;
typedef ViUInt16*            ViPUInt16;

typedef int32_t              ViInt32;
typedef uint32_t             ViUInt32;
typedef ViInt32*             ViPInt32;
typedef ViUInt32*            ViPUInt32;

typedef int64_t              ViInt64;
typedef uint64_t             ViUInt64;
typedef ViInt64*             ViPInt64;
typedef ViUInt64*            ViPUInt64;

typedef double               ViReal64;
typedef ViReal64*            ViPReal64;

typedef ViUInt16             ViBoolean;
typedef ViBoolean*           ViPBoolean;

typedef ViInt32              ViStatus;
typedef ViUInt32             ViObject;
typedef ViObject             ViSession;
typedef ViSession*           ViPSession;
typedef ViObject             ViFindList;
typedef ViFindList*          ViPFindList;

typedef ViUInt32             ViAttr;
typedef uintptr_t            ViAttrState;
typedef ViUInt32             ViAccessMode;
typedef ViUInt32             ViJobId;
typedef ViUInt32             ViEventType;
typedef ViUInt32             ViEventFilter;

/* Common constants */
#ifndef VI_NULL
  #define VI_NULL 0
#endif
#ifndef VI_TRUE
  #define VI_TRUE ((ViBoolean)1)
#endif
#ifndef VI_FALSE
  #define VI_FALSE ((ViBoolean)0)
#endif
#ifndef VI_NO_LOCK
  #define VI_NO_LOCK ((ViAccessMode)0)
#endif
#ifndef VI_FIND_BUFLEN
  #define VI_FIND_BUFLEN 256
#endif

/* Status codes */
#ifndef VI_SUCCESS
  #define VI_SUCCESS               ((ViStatus)0)
#endif
#ifndef VI_SUCCESS_EVENT_EN
  #define VI_SUCCESS_EVENT_EN      ((ViStatus)0x3FFF0002L)
#endif
#ifndef VI_SUCCESS_TERM_CHAR
  #define VI_SUCCESS_TERM_CHAR     ((ViStatus)0x3FFF0005L)
#endif
#ifndef VI_SUCCESS_MAX_CNT
  #define VI_SUCCESS_MAX_CNT       ((ViStatus)0x3FFF0006L)
#endif
#ifndef VI_SUCCESS_NLISTEN
  #define VI_SUCCESS_NLISTEN       ((ViStatus)0x3FFF0008L)
#endif

#ifndef VI_ERROR_SYSTEM_ERROR
  #define VI_ERROR_SYSTEM_ERROR    ((ViStatus)0xBFFF0000L)
#endif
#ifndef VI_ERROR_INV_OBJECT
  #define VI_ERROR_INV_OBJECT      ((ViStatus)0xBFFF000EL)
#endif
#ifndef VI_ERROR_RSRC_LOCKED
  #define VI_ERROR_RSRC_LOCKED     ((ViStatus)0xBFFF000FL)
#endif
#ifndef VI_ERROR_INV_EXPR
  #define VI_ERROR_INV_EXPR        ((ViStatus)0xBFFF0010L)
#endif
#ifndef VI_ERROR_RSRC_NFOUND
  #define VI_ERROR_RSRC_NFOUND     ((ViStatus)0xBFFF0011L)
#endif
#ifndef VI_ERROR_INV_RSRC_NAME
  #define VI_ERROR_INV_RSRC_NAME   ((ViStatus)0xBFFF0012L)
#endif
#ifndef VI_ERROR_TMO
  #define VI_ERROR_TMO             ((ViStatus)0xBFFF0015L)
#endif
#ifndef VI_ERROR_ABORT
  #define VI_ERROR_ABORT           ((ViStatus)0xBFFF0030L)
#endif
#ifndef VI_ERROR_IO
  #define VI_ERROR_IO              ((ViStatus)0xBFFF003EL)
#endif
#ifndef VI_ERROR_CONN_LOST
  #define VI_ERROR_CONN_LOST       ((ViStatus)0xBFFF00A6L)
#endif

/* Attribute IDs */
#ifndef VI_ATTR_SEND_END_EN
  #define VI_ATTR_SEND_END_EN      ((ViAttr)0x3FFF0016U)
#endif
#ifndef VI_ATTR_TERMCHAR
  #define VI_ATTR_TERMCHAR         ((ViAttr)0x3FFF0018U)
#endif
#ifndef VI_ATTR_TMO_VALUE
  #define VI_ATTR_TMO_VALUE        ((ViAttr)0x3FFF001AU)
#endif
#ifndef VI_ATTR_RD_BUF_OPER_MODE
  #define VI_ATTR_RD_BUF_OPER_MODE ((ViAttr)0x3FFF002AU)
#endif
#ifndef VI_ATTR_WR_BUF_OPER_MODE
  #define VI_ATTR_WR_BUF_OPER_MODE ((ViAttr)0x3FFF002DU)
#endif
#ifndef VI_ATTR_SUPPRESS_END_EN
  #define VI_ATTR_SUPPRESS_END_EN  ((ViAttr)0x3FFF0036U)
#endif
#ifndef VI_ATTR_TERMCHAR_EN
  #define VI_ATTR_TERMCHAR_EN      ((ViAttr)0x3FFF0038U)
#endif
#ifndef VI_ATTR_TCPIP_PORT
  #define VI_ATTR_TCPIP_PORT       ((ViAttr)0x3FFF0197U)
#endif
#ifndef VI_ATTR_TCPIP_NODELAY
  #define VI_ATTR_TCPIP_NODELAY    ((ViAttr)0x3FFF019AU)
#endif
#ifndef VI_ATTR_TCPIP_KEEPALIVE
  #define VI_ATTR_TCPIP_KEEPALIVE  ((ViAttr)0x3FFF019BU)
#endif

#ifndef VI_FLUSH_ON_ACCESS
  #define VI_FLUSH_ON_ACCESS       ((ViUInt16)1U)
#endif
#ifndef VI_READ_BUF
  #define VI_READ_BUF              ((ViUInt16)1U)
#endif
#ifndef VI_WRITE_BUF
  #define VI_WRITE_BUF             ((ViUInt16)2U)
#endif
#ifndef VI_TRIG_PROT_DEFAULT
  #define VI_TRIG_PROT_DEFAULT     ((ViUInt16)0U)
#endif

/* Function pointer typedefs */
typedef ViStatus (RFLAB_VI_FUNC *pfn_viOpenDefaultRM)(ViPSession vi);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viFindRsrc)(
    ViSession sesn, ViConstString expr, ViPFindList vi, ViPUInt32 retCnt, ViChar desc[]);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viFindNext)(ViFindList vi, ViChar desc[]);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viOpen)(
    ViSession sesn, ViConstString name, ViAccessMode mode, ViUInt32 timeout, ViPSession vi);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viClose)(ViObject vi);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viSetAttribute)(
    ViObject vi, ViAttr attrName, ViAttrState attrValue);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viGetAttribute)(
    ViObject vi, ViAttr attrName, void* attrValue);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viWrite)(
    ViSession vi, ViConstBuf buf, ViUInt32 cnt, ViPUInt32 retCnt);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viRead)(
    ViSession vi, ViPBuf buf, ViUInt32 cnt, ViPUInt32 retCnt);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viReadSTB)(ViSession vi, ViPUInt16 status);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viClear)(ViSession vi);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viStatusDesc)(
    ViSession vi, ViStatus status, ViChar desc[]);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viFlush)(ViSession vi, ViUInt16 mask);
typedef ViStatus (RFLAB_VI_FUNC *pfn_viAssertTrigger)(ViSession vi, ViUInt16 protocol);

#ifdef __cplusplus
} // extern "C"

#include <string>

namespace rflab::transport {

struct VisaApi {
    void* module_handle{nullptr};
    std::string loaded_dll_name;

    pfn_viOpenDefaultRM viOpenDefaultRM{nullptr};
    pfn_viFindRsrc      viFindRsrc{nullptr};
    pfn_viFindNext      viFindNext{nullptr};
    pfn_viOpen          viOpen{nullptr};
    pfn_viClose         viClose{nullptr};
    pfn_viSetAttribute  viSetAttribute{nullptr};
    pfn_viGetAttribute  viGetAttribute{nullptr};
    pfn_viWrite         viWrite{nullptr};
    pfn_viRead          viRead{nullptr};
    pfn_viReadSTB       viReadSTB{nullptr};
    pfn_viClear         viClear{nullptr};
    pfn_viStatusDesc    viStatusDesc{nullptr};
    pfn_viFlush         viFlush{nullptr};
    pfn_viAssertTrigger viAssertTrigger{nullptr};

    [[nodiscard]] bool is_loaded() const noexcept {
        return module_handle != nullptr &&
               viOpenDefaultRM != nullptr &&
               viFindRsrc != nullptr &&
               viFindNext != nullptr &&
               viOpen != nullptr &&
               viClose != nullptr &&
               viSetAttribute != nullptr &&
               viGetAttribute != nullptr &&
               viWrite != nullptr &&
               viRead != nullptr &&
               viReadSTB != nullptr &&
               viClear != nullptr &&
               viStatusDesc != nullptr;
    }

    // Attempts to load visa64.dll, ktvisa64.dll, niVisa64.dll, agvisa32.dll in order.
    bool load_default() noexcept;
    void unload() noexcept;

    // Thread-safe process-wide lazily initialized instance.
    [[nodiscard]] static const VisaApi& instance();
};

} // namespace rflab::transport
#endif
