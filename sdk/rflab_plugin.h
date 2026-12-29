#ifndef RFLAB_PLUGIN_H
#define RFLAB_PLUGIN_H

/*
 * RF Lab Pure-C11 External Driver Plugin ABI
 *
 * External plugin shared libraries implement and export:
 *   RFLAB_PLUGIN_EXPORT int32_t rflab_plugin_init(
 *       rflab_plugin_info_t* out_info,
 *       rflab_driver_vtable_t* out_vtable);
 *
 * Returning 0 indicates success; any non-zero value indicates initialization failure.
 * Status-returning vtable callbacks follow the same convention (0 = OK, non-zero = error).
 */

#include <stddef.h>
#include <stdint.h>

#define RFLAB_PLUGIN_ABI_VERSION     1U
#define RFLAB_PLUGIN_ENTRYPOINT_NAME "rflab_plugin_init"

/* Bitmask flags matching rflab::Role ordinals (1u << role). */
#define RFLAB_ROLE_MASK_SOURCE            (1U << 0)
#define RFLAB_ROLE_MASK_PIN_SENSOR        (1U << 1)
#define RFLAB_ROLE_MASK_POUT_SENSOR       (1U << 2)
#define RFLAB_ROLE_MASK_BIAS_SUPPLY       (1U << 3)
#define RFLAB_ROLE_MASK_PULSE_TIMING      (1U << 4)
#define RFLAB_ROLE_MASK_VNA               (1U << 5)
#define RFLAB_ROLE_MASK_SPECTRUM_ANALYZER (1U << 6)
#define RFLAB_ROLE_MASK_SWITCH_MATRIX     (1U << 7)

#if defined(_WIN32) || defined(__CYGWIN__)
    #define RFLAB_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
    #define RFLAB_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
    #define RFLAB_PLUGIN_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Static plugin metadata populated by rflab_plugin_init. */
typedef struct rflab_plugin_info {
    uint32_t    abi_version;        /* Must equal RFLAB_PLUGIN_ABI_VERSION. */
    const char* name;               /* Human-readable plugin name (UTF-8). */
    const char* version;            /* Semantic version string (UTF-8). */
    const char* vendor;             /* Vendor or author name (UTF-8). */
    uint32_t    role_mask;          /* Bitwise OR of RFLAB_ROLE_MASK_* constants. */
    const char* profile_id;         /* Unique driver profile ID (UTF-8). */
    const char* capabilities_json;  /* Optional JSON string describing InstrumentCapabilities (may be NULL). */
} rflab_plugin_info_t;

/*
 * Driver dispatch table populated by rflab_plugin_init.
 *
 * Lifecycle functions (create, destroy, connect, disconnect, identify, emergency_off)
 * must be non-NULL. Role-specific functions not supported by the instrument may be NULL.
 * The host stores the pointer returned by create() in handle (or manages it separately)
 * and passes it as the first argument to subsequent calls.
 */
typedef struct rflab_driver_vtable {
    void*   handle;

    void*   (*create)(const char* resource_addr, const char* config_json);
    void    (*destroy)(void* handle);
    int32_t (*connect)(void* handle);
    int32_t (*disconnect)(void* handle);
    int32_t (*identify)(void* handle, char* buf, size_t cap);

    int32_t (*set_freq_hz)(void* handle, double freq_hz);
    int32_t (*set_power_dbm)(void* handle, double power_dbm);
    int32_t (*set_rf_enable)(void* handle, int32_t enabled);

    int32_t (*measure_power_dbm)(void* handle, double* out_dbm);

    int32_t (*set_bias)(void* handle, int32_t ch, double v, double ilim);
    int32_t (*set_bias_enable)(void* handle, int32_t ch, int32_t en);
    int32_t (*read_bias)(void* handle, int32_t ch, double* out_v, double* out_i);

    int32_t (*configure_pulse)(void* handle, double period_s, double width_s, double delay_s, int32_t enabled);

    int32_t (*emergency_off)(void* handle);
} rflab_driver_vtable_t;

/* Entrypoint function pointer type resolved via GetProcAddress / dlsym. */
typedef int32_t (*rflab_plugin_init_fn)(
    rflab_plugin_info_t* out_info,
    rflab_driver_vtable_t* out_vtable);

#ifdef __cplusplus
}
#endif

#endif /* RFLAB_PLUGIN_H */
