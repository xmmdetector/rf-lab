#ifndef RFLAB_CAPI_H
#define RFLAB_CAPI_H

/*
 * RF Lab C11 Public FFI Header
 *
 * Compatible with C11 and C++20. All string inputs and JSON outputs use
 * NUL-terminated UTF-8 encoding. All status-returning functions return 0
 * (RFLAB_OK) on success or a positive rflab_status_t code matching
 * rflab::ErrorCode on failure.
 */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) || defined(__CYGWIN__)
    #if defined(RFLAB_FFI_EXPORTS)
        #define RFLAB_API __declspec(dllexport)
    #elif defined(RFLAB_FFI_SHARED)
        #define RFLAB_API __declspec(dllimport)
    #else
        #define RFLAB_API
    #endif
#else
    #if defined(RFLAB_FFI_EXPORTS) && (defined(__GNUC__) || defined(__clang__))
        #define RFLAB_API __attribute__((visibility("default")))
    #else
        #define RFLAB_API
    #endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque RF Lab session handle. */
typedef struct rflab_session rflab_session_t;

/* Status codes matching rflab::ErrorCode (libs/rflab-core/include/rflab/core/result.hpp). */
typedef enum rflab_status {
    RFLAB_OK                   = 0,
    RFLAB_ERR_INVALID_ARGUMENT = 1,
    RFLAB_ERR_NOT_FOUND        = 2,
    RFLAB_ERR_NOT_CONNECTED    = 3,
    RFLAB_ERR_TIMEOUT          = 4,
    RFLAB_ERR_TRANSPORT_IO     = 5,
    RFLAB_ERR_PROTOCOL         = 6,
    RFLAB_ERR_INSTRUMENT       = 7,
    RFLAB_ERR_CAPABILITY       = 8,
    RFLAB_ERR_CAL_REQUIRED     = 9,
    RFLAB_ERR_CAL_ERROR        = 10,
    RFLAB_ERR_TIMING_VIOLATION = 11,
    RFLAB_ERR_SAFETY_INTERLOCK = 12,
    RFLAB_ERR_ABORTED          = 13,
    RFLAB_ERR_DLL_LOAD_FAILED  = 14,
    RFLAB_ERR_PARSE            = 15,
    RFLAB_ERR_INTERNAL         = 16
} rflab_status_t;

/* Instrument role identifiers matching rflab::Role. */
typedef enum rflab_role {
    RFLAB_ROLE_SOURCE            = 0,
    RFLAB_ROLE_PIN_SENSOR        = 1,
    RFLAB_ROLE_POUT_SENSOR       = 2,
    RFLAB_ROLE_BIAS_SUPPLY       = 3,
    RFLAB_ROLE_PULSE_TIMING      = 4,
    RFLAB_ROLE_VNA               = 5,
    RFLAB_ROLE_SPECTRUM_ANALYZER = 6,
    RFLAB_ROLE_SWITCH_MATRIX     = 7
} rflab_role_t;

/* Returns a static NUL-terminated RF Lab version string (e.g. "1.0.0"). */
RFLAB_API const char* rflab_version_string(void);

/*
 * Creates a new RF Lab session.
 * profiles_dir may be NULL or empty to skip loading external profile files on creation.
 * Returns NULL on allocation or initialization failure.
 */
RFLAB_API rflab_session_t* rflab_session_create(const char* profiles_dir);

/* Destroys a session created by rflab_session_create. Safe to call with NULL. */
RFLAB_API void rflab_session_destroy(rflab_session_t* session);

/*
 * Copies the last error message recorded on the session into buf (NUL-terminated,
 * up to cap bytes). Returns RFLAB_OK on success or RFLAB_ERR_INVALID_ARGUMENT if
 * session or buf is NULL or cap is 0.
 */
RFLAB_API int32_t rflab_last_error(rflab_session_t* session, char* buf, size_t cap);

/* Starts the built-in virtual bench TCP/SCPI simulator starting at base_port. */
RFLAB_API int32_t rflab_start_virtual_bench(rflab_session_t* session, uint16_t base_port);

/* Stops the built-in virtual bench simulator if running. */
RFLAB_API int32_t rflab_stop_virtual_bench(rflab_session_t* session);

/*
 * Discovers reachable VISA/TCP/virtual instrument resources and writes a JSON array
 * into out_json (up to cap bytes). extra_endpoints_json may be NULL.
 */
RFLAB_API int32_t rflab_discover_resources(
    rflab_session_t* session,
    const char* extra_endpoints_json,
    char* out_json,
    size_t cap);

/* Lists loaded instrument driver profiles as a JSON array into out_json. */
RFLAB_API int32_t rflab_list_profiles(
    rflab_session_t* session,
    char* out_json,
    size_t cap);

/* Dynamically loads an external C-ABI instrument driver plugin DLL. */
RFLAB_API int32_t rflab_load_plugin(
    rflab_session_t* session,
    const char* dll_path);

/* Assigns and connects a resource address + driver profile to a bench role (rflab_role_t). */
RFLAB_API int32_t rflab_assign_role(
    rflab_session_t* session,
    int32_t role,
    const char* resource_addr,
    const char* profile_id);

/* Disconnects and clears an assigned bench role (rflab_role_t). */
RFLAB_API int32_t rflab_clear_role(
    rflab_session_t* session,
    int32_t role);

/* Scans connected bench instruments and writes a ScanReport JSON object into out_json. */
RFLAB_API int32_t rflab_scan_capabilities(
    rflab_session_t* session,
    char* out_json,
    size_t cap);

/*
 * Validates a PulseTimingPlan JSON payload against chronograph/bench constraints
 * and writes a TimingValidationResult JSON object into out_json.
 */
RFLAB_API int32_t rflab_validate_chronograph(
    rflab_session_t* session,
    const char* timing_json,
    char* out_json,
    size_t cap);

/*
 * Loads a Touchstone .s2p fixture de-embedding file for the input path
 * (is_output_path == 0) or output path (is_output_path != 0).
 */
RFLAB_API int32_t rflab_load_calibration_s2p(
    rflab_session_t* session,
    int32_t is_output_path,
    const char* s2p_path);

/*
 * Executes a measurement sweep described by plan_json and writes the serialized
 * measurement result JSON into out_json.
 */
RFLAB_API int32_t rflab_run_sweep_json(
    rflab_session_t* session,
    const char* plan_json,
    char* out_json,
    size_t cap);

/* Triggers an immediate emergency abort and safe RF/bias shutdown across the bench. */
RFLAB_API int32_t rflab_emergency_abort(rflab_session_t* session);

#ifdef __cplusplus
}
#endif

#endif /* RFLAB_CAPI_H */
