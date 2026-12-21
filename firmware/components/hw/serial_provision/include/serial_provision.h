#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OB_PROV_NVS_NAMESPACE "openbutton"

typedef struct {
    char ssid[64];
    char pass[64];
    char name[64];
    char ws_url[192];
    char ws_token[64];
    bool provisioned;
} ob_provision_cfg_t;

/**
 * @brief Load saved Wi-Fi and HomeButton Studio credentials from NVS flash.
 */
esp_err_t serial_provision_load_nvs(ob_provision_cfg_t *out_cfg);

/**
 * @brief Persist provisioning settings into NVS namespace "openbutton".
 */
esp_err_t serial_provision_save_nvs(const ob_provision_cfg_t *cfg);

/**
 * @brief Erase provisioning ("openbutton") and cached MQTT ("ob_mqtt") NVS namespaces.
 */
esp_err_t serial_provision_clear_nvs(void);

/**
 * @brief Parse a single JSON line:
 *        {"cmd":"provision","ssid":"...","pass":"...","name":"...","ws_url":"...","ws_token":"..."}
 *        and persist valid credentials to NVS.
 */
esp_err_t serial_provision_process_line(const char *json_line);

/**
 * @brief Start 115200 baud UART0 serial provisioning listener task on Core 0.
 */
esp_err_t serial_provision_start_listener(void);

#ifdef __cplusplus
}
#endif
