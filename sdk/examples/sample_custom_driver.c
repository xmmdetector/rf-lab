/*
 * RF Lab Pure-C11 External Driver Plugin Example
 *
 * Demonstrates implementing sdk/rflab_plugin.h in strict ISO C11 as an
 * in-memory RF Source + Power Sensor combo instrument ("custom_c_rf_combo").
 */

#include <rflab_plugin.h>

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SAMPLE_MIN_FREQ_HZ   100.0e6
#define SAMPLE_MAX_FREQ_HZ   20.0e9
#define SAMPLE_MIN_POWER_DBM (-120.0)
#define SAMPLE_MAX_POWER_DBM 20.0
#define SAMPLE_PATH_LOSS_DB  2.0
#define SAMPLE_NOISE_DBM     (-120.0)

static const char* const kCapabilitiesJson =
    "{"
    "\"manufacturer\":\"RF Lab SDK Example\","
    "\"model\":\"CustomC11Combo\","
    "\"profile_id\":\"custom_c_rf_combo\","
    "\"supported_roles\":[\"Source\",\"Pin\",\"Pout\"],"
    "\"freq_range\":{\"min_hz\":100000000.0,\"max_hz\":20000000000.0},"
    "\"power_range\":{\"min_dbm\":-120.0,\"max_dbm\":20.0},"
    "\"supports_pulse\":true,"
    "\"min_pulse_width_s\":1.0e-7,"
    "\"max_prf_hz\":100000.0,"
    "\"supports_ext_trigger\":true,"
    "\"supports_10mhz_ref\":true,"
    "\"num_channels\":1,"
    "\"num_ports\":1,"
    "\"max_voltage_v\":0.0,"
    "\"max_current_a\":0.0,"
    "\"min_rbw_hz\":0.0,"
    "\"settling_time_s\":0.001"
    "}";

typedef struct sample_rf_state {
    char    resource_addr[256];
    int32_t connected;
    double  freq_hz;
    double  power_dbm;
    int32_t rf_enabled;
    int32_t pulse_enabled;
    double  pulse_period_s;
    double  pulse_width_s;
    double  pulse_delay_s;
} sample_rf_state_t;

static int32_t copy_cstr_safe(const char* src, char* dst, size_t cap) {
    size_t len;
    if (src == NULL || dst == NULL || cap == 0U) {
        return -1;
    }
    len = strlen(src);
    if (len >= cap) {
        len = cap - 1U;
    }
    if (len > 0U) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
    return 0;
}

static void* sample_create(const char* resource_addr, const char* config_json) {
    sample_rf_state_t* st;
    (void)config_json;

    st = (sample_rf_state_t*)calloc(1U, sizeof(sample_rf_state_t));
    if (st == NULL) {
        return NULL;
    }

    if (resource_addr != NULL) {
        (void)copy_cstr_safe(resource_addr, st->resource_addr, sizeof(st->resource_addr));
    }
    st->connected = 0;
    st->freq_hz = 2.4e9;
    st->power_dbm = -20.0;
    st->rf_enabled = 0;
    st->pulse_enabled = 0;
    st->pulse_period_s = 100.0e-6;
    st->pulse_width_s = 15.0e-6;
    st->pulse_delay_s = 5.0e-6;
    return st;
}

static void sample_destroy(void* handle) {
    free(handle);
}

static int32_t sample_connect(void* handle) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    st->connected = 1;
    return 0;
}

static int32_t sample_disconnect(void* handle) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    st->rf_enabled = 0;
    st->pulse_enabled = 0;
    st->connected = 0;
    return 0;
}

static int32_t sample_identify(void* handle, char* buf, size_t cap) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    static const char* const kIdn = "RF Lab SDK Example,CustomC11Combo,SN-0001,1.0.0";
    if (st == NULL || buf == NULL || cap == 0U) {
        return -1;
    }
    if (!st->connected) {
        return -2;
    }
    if (strlen(kIdn) + 1U > cap) {
        (void)copy_cstr_safe(kIdn, buf, cap);
        return -4;
    }
    return copy_cstr_safe(kIdn, buf, cap);
}

static int32_t sample_set_freq_hz(void* handle, double freq_hz) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    if (!st->connected) {
        return -2;
    }
    if (!isfinite(freq_hz) || freq_hz < SAMPLE_MIN_FREQ_HZ || freq_hz > SAMPLE_MAX_FREQ_HZ) {
        return -3;
    }
    st->freq_hz = freq_hz;
    return 0;
}

static int32_t sample_set_power_dbm(void* handle, double power_dbm) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    if (!st->connected) {
        return -2;
    }
    if (!isfinite(power_dbm) || power_dbm < SAMPLE_MIN_POWER_DBM || power_dbm > SAMPLE_MAX_POWER_DBM) {
        return -3;
    }
    st->power_dbm = power_dbm;
    return 0;
}

static int32_t sample_set_rf_enable(void* handle, int32_t enabled) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    if (!st->connected) {
        return -2;
    }
    st->rf_enabled = (enabled != 0) ? 1 : 0;
    return 0;
}

static int32_t sample_measure_power_dbm(void* handle, double* out_dbm) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL || out_dbm == NULL) {
        return -1;
    }
    if (!st->connected) {
        return -2;
    }
    if (st->rf_enabled != 0) {
        *out_dbm = st->power_dbm - SAMPLE_PATH_LOSS_DB;
    } else {
        *out_dbm = SAMPLE_NOISE_DBM;
    }
    return 0;
}

static int32_t sample_configure_pulse(void* handle,
                                      double period_s,
                                      double width_s,
                                      double delay_s,
                                      int32_t enabled) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    if (!st->connected) {
        return -2;
    }
    if (!isfinite(period_s) || !isfinite(width_s) || !isfinite(delay_s)) {
        return -3;
    }
    if (period_s < 0.0 || width_s < 0.0 || delay_s < 0.0) {
        return -3;
    }
    if (period_s > 0.0) {
        st->pulse_period_s = period_s;
    }
    st->pulse_width_s = width_s;
    st->pulse_delay_s = delay_s;
    st->pulse_enabled = (enabled != 0) ? 1 : 0;
    return 0;
}

static int32_t sample_emergency_off(void* handle) {
    sample_rf_state_t* st = (sample_rf_state_t*)handle;
    if (st == NULL) {
        return -1;
    }
    st->rf_enabled = 0;
    st->pulse_enabled = 0;
    return 0;
}

RFLAB_PLUGIN_EXPORT int32_t rflab_plugin_init(
    rflab_plugin_info_t* out_info,
    rflab_driver_vtable_t* out_vtable) {
    if (out_info == NULL || out_vtable == NULL) {
        return -1;
    }

    memset(out_info, 0, sizeof(*out_info));
    memset(out_vtable, 0, sizeof(*out_vtable));

    out_info->abi_version = RFLAB_PLUGIN_ABI_VERSION;
    out_info->name = "Sample C11 RF Source & Power Sensor";
    out_info->version = "1.0.0";
    out_info->vendor = "RF Lab SDK Example";
    out_info->role_mask = RFLAB_ROLE_MASK_SOURCE |
                          RFLAB_ROLE_MASK_PIN_SENSOR |
                          RFLAB_ROLE_MASK_POUT_SENSOR;
    out_info->profile_id = "custom_c_rf_combo";
    out_info->capabilities_json = kCapabilitiesJson;

    out_vtable->handle = NULL;
    out_vtable->create = sample_create;
    out_vtable->destroy = sample_destroy;
    out_vtable->connect = sample_connect;
    out_vtable->disconnect = sample_disconnect;
    out_vtable->identify = sample_identify;
    out_vtable->set_freq_hz = sample_set_freq_hz;
    out_vtable->set_power_dbm = sample_set_power_dbm;
    out_vtable->set_rf_enable = sample_set_rf_enable;
    out_vtable->measure_power_dbm = sample_measure_power_dbm;
    out_vtable->set_bias = NULL;
    out_vtable->set_bias_enable = NULL;
    out_vtable->read_bias = NULL;
    out_vtable->configure_pulse = sample_configure_pulse;
    out_vtable->emergency_off = sample_emergency_off;

    return 0;
}
