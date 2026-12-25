#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "i2c_mcp23008.h"
#include "serial_provision.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OB_FW_VERSION "0.3.0"

/**
 * @brief Start Core 0 W5500 Ethernet (if detected) or Wi-Fi STA, mDNS (_homebutton._tcp.local
 *        with NVS ws_url fallback), esp_websocket_client, and esp-mqtt tasks.
 */
esp_err_t ob_net_start(const ob_provision_cfg_t *prov_cfg, const ob_mcp_topology_t *topology);

/**
 * @brief Snapshot current network status for the GPIO9 info modal.
 */
void ob_net_get_status(char *ip_out, size_t ip_sz, int *rssi_out, bool *is_eth_out, bool *ws_connected_out);

/**
 * @brief Publish a QoS 1 button event to homebutton/{mac}/btn/{slot}/event.
 */
esp_err_t ob_net_publish_button_event(
    const char *slot_name,
    const char *event_type,
    const char *active_page_id
);

/**
 * @brief Publish periodic telemetry to homebutton/{mac}/telemetry.
 */
esp_err_t ob_net_publish_telemetry(float temp_c, const char *active_page_id);

#ifdef __cplusplus
}
#endif
