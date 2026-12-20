#include "serial_provision.h"

#include <stdio.h>
#include <string.h>
#include "sdkconfig.h"
#include "cJSON.h"
#include "display_spi.h"
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#else
#include "driver/uart.h"
#endif
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "serial_provision";

/* Implemented in main/ob_ui.c; weak reference avoids circular component dependency. */
extern esp_err_t ob_ui_show_test_text(const char *text) __attribute__((weak));

#if !CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
#define PROV_UART_NUM   UART_NUM_0
#define PROV_BAUD_RATE  115200
#endif
#define PROV_LINE_MAX   512

static void prov_write_reply(const char *msg)
{
    if (msg == NULL) {
        return;
    }
    size_t len = strlen(msg);
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
    usb_serial_jtag_write_bytes(msg, len, pdMS_TO_TICKS(100));
#else
    uart_write_bytes(PROV_UART_NUM, msg, len);
#endif
}

static void copy_json_str(const cJSON *obj, const char *key, char *dst, size_t dst_sz)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        snprintf(dst, dst_sz, "%s", item->valuestring);
    }
}

static void read_nvs_str(nvs_handle_t handle, const char *key, char *dst, size_t dst_sz)
{
    size_t len = dst_sz;
    if (nvs_get_str(handle, key, dst, &len) != ESP_OK) {
        dst[0] = '\0';
    }
}

esp_err_t serial_provision_load_nvs(ob_provision_cfg_t *out_cfg)
{
    if (out_cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_cfg, 0, sizeof(*out_cfg));

    nvs_handle_t handle;
    esp_err_t err = nvs_open(OB_PROV_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }

    read_nvs_str(handle, "ssid", out_cfg->ssid, sizeof(out_cfg->ssid));
    read_nvs_str(handle, "pass", out_cfg->pass, sizeof(out_cfg->pass));
    read_nvs_str(handle, "name", out_cfg->name, sizeof(out_cfg->name));
    read_nvs_str(handle, "ws_url", out_cfg->ws_url, sizeof(out_cfg->ws_url));
    read_nvs_str(handle, "ws_token", out_cfg->ws_token, sizeof(out_cfg->ws_token));
    nvs_close(handle);

    out_cfg->provisioned = (out_cfg->ssid[0] != '\0' && out_cfg->ws_token[0] != '\0');
    return ESP_OK;
}

esp_err_t serial_provision_save_nvs(const ob_provision_cfg_t *cfg)
{
    if (cfg == NULL || cfg->ssid[0] == '\0' || cfg->ws_token[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(OB_PROV_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(handle, "ssid", cfg->ssid));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(handle, "pass", cfg->pass));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(handle, "name", cfg->name));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(handle, "ws_url", cfg->ws_url));
    ESP_ERROR_CHECK_WITHOUT_ABORT(nvs_set_str(handle, "ws_token", cfg->ws_token));
    err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

esp_err_t serial_provision_clear_nvs(void)
{
    static const char *const namespaces[2] = {OB_PROV_NVS_NAMESPACE, "ob_mqtt"};
    esp_err_t last_err = ESP_OK;
    for (int i = 0; i < 2; i++) {
        nvs_handle_t handle;
        esp_err_t err = nvs_open(namespaces[i], NVS_READWRITE, &handle);
        if (err == ESP_OK) {
            esp_err_t e1 = nvs_erase_all(handle);
            esp_err_t e2 = nvs_commit(handle);
            nvs_close(handle);
            if (e1 != ESP_OK) last_err = e1;
            if (e2 != ESP_OK) last_err = e2;
        } else if (err != ESP_ERR_NVS_NOT_FOUND) {
            last_err = err;
        }
    }
    ESP_LOGW(TAG, "Cleared provisioning & MQTT NVS namespaces (err=%s)", esp_err_to_name(last_err));
    return last_err;
}

esp_err_t serial_provision_process_line(const char *json_line)
{
    if (json_line == NULL || json_line[0] == '\0') {
        prov_write_reply("{\"status\":\"error\",\"reason\":\"invalid_json\"}\n");
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_Parse(json_line);
    if (root == NULL) {
        prov_write_reply("{\"status\":\"error\",\"reason\":\"invalid_json\"}\n");
        return ESP_ERR_INVALID_ARG;
    }

    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (!cJSON_IsString(cmd) || cmd->valuestring == NULL) {
        cJSON_Delete(root);
        prov_write_reply("{\"status\":\"error\",\"reason\":\"unsupported_cmd\"}\n");
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (strcmp(cmd->valuestring, "test_raw") == 0) {
        cJSON_Delete(root);
        ESP_LOGI(TAG, "Serial command test_raw: running display_spi_run_test_pattern()");
        esp_err_t err = display_spi_run_test_pattern();
        if (err == ESP_OK) {
            prov_write_reply("{\"status\":\"ok\",\"cmd\":\"test_raw\"}\n");
        } else {
            prov_write_reply("{\"status\":\"error\",\"cmd\":\"test_raw\",\"reason\":\"test_failed\"}\n");
        }
        return err;
    }

    if (strcmp(cmd->valuestring, "test_text") == 0) {
        char text_buf[64] = "HELLO";
        copy_json_str(root, "text", text_buf, sizeof(text_buf));
        if (text_buf[0] == '\0') {
            snprintf(text_buf, sizeof(text_buf), "HELLO");
        }
        cJSON_Delete(root);
        ESP_LOGI(TAG, "Serial command test_text: running ob_ui_show_test_text(\"%s\")", text_buf);
        if (ob_ui_show_test_text == NULL) {
            prov_write_reply("{\"status\":\"error\",\"cmd\":\"test_text\",\"reason\":\"ui_unavailable\"}\n");
            return ESP_ERR_NOT_SUPPORTED;
        }
        esp_err_t err = ob_ui_show_test_text(text_buf);
        if (err == ESP_OK) {
            prov_write_reply("{\"status\":\"ok\",\"cmd\":\"test_text\"}\n");
        } else {
            prov_write_reply("{\"status\":\"error\",\"cmd\":\"test_text\",\"reason\":\"ui_failed\"}\n");
        }
        return err;
    }

    if (strcmp(cmd->valuestring, "provision") != 0) {
        cJSON_Delete(root);
        prov_write_reply("{\"status\":\"error\",\"reason\":\"unsupported_cmd\"}\n");
        return ESP_ERR_NOT_SUPPORTED;
    }

    ob_provision_cfg_t cfg = {0};
    copy_json_str(root, "ssid", cfg.ssid, sizeof(cfg.ssid));
    copy_json_str(root, "pass", cfg.pass, sizeof(cfg.pass));
    copy_json_str(root, "name", cfg.name, sizeof(cfg.name));
    copy_json_str(root, "ws_url", cfg.ws_url, sizeof(cfg.ws_url));
    copy_json_str(root, "ws_token", cfg.ws_token, sizeof(cfg.ws_token));
    cJSON_Delete(root);

    if (cfg.ssid[0] == '\0' || cfg.ws_token[0] == '\0') {
        prov_write_reply("{\"status\":\"error\",\"reason\":\"missing_ssid_or_ws_token\"}\n");
        return ESP_ERR_INVALID_ARG;
    }

    cfg.provisioned = true;
    esp_err_t err = serial_provision_save_nvs(&cfg);
    if (err == ESP_OK) {
        uint8_t sta_mac[6] = {0};
        char mac_hex[13] = {0};
        if (esp_read_mac(sta_mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            snprintf(mac_hex, sizeof(mac_hex), "%02x%02x%02x%02x%02x%02x",
                     sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5]);
        }
        ESP_LOGI(TAG, "Saved provisioning config to NVS (mac=%s, ssid=%s, name=%s); rebooting to apply",
                 mac_hex, cfg.ssid, cfg.name);
        char reply_buf[96];
        if (mac_hex[0] != '\0') {
            snprintf(reply_buf, sizeof(reply_buf),
                     "{\"status\":\"ok\",\"saved\":true,\"mac\":\"%s\"}\n", mac_hex);
        } else {
            snprintf(reply_buf, sizeof(reply_buf), "{\"status\":\"ok\",\"saved\":true}\n");
        }
        prov_write_reply(reply_buf);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
    } else {
        prov_write_reply("{\"status\":\"error\",\"reason\":\"nvs_save_failed\"}\n");
    }
    return err;
}

static void serial_listener_task(void *arg)
{
    (void)arg;
    char line_buf[PROV_LINE_MAX];
    size_t pos = 0;

    while (1) {
        uint8_t ch = 0;
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
        int n = usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(100));
#else
        int n = uart_read_bytes(PROV_UART_NUM, &ch, 1, pdMS_TO_TICKS(100));
#endif
        if (n <= 0) {
            continue;
        }
        if (ch == '\r' || ch == '\n') {
            if (pos > 0) {
                line_buf[pos] = '\0';
                if (line_buf[0] == '{') {
                    serial_provision_process_line(line_buf);
                }
                pos = 0;
            }
        } else if (pos < sizeof(line_buf) - 1U) {
            line_buf[pos++] = (char)ch;
        }
    }
}

esp_err_t serial_provision_start_listener(void)
{
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
    usb_serial_jtag_driver_config_t usb_cfg = {
        .tx_buffer_size = 1024,
        .rx_buffer_size = 1024,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&usb_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    ESP_LOGI(TAG, "Listening for JSON provisioning on USB-Serial/JTAG");
#else
    const uart_config_t uart_cfg = {
        .baud_rate = PROV_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    if (!uart_is_driver_installed(PROV_UART_NUM)) {
        esp_err_t err = uart_driver_install(PROV_UART_NUM, 1024, 0, 0, NULL, 0);
        if (err != ESP_OK) {
            return err;
        }
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(uart_param_config(PROV_UART_NUM, &uart_cfg));
    ESP_LOGI(TAG, "Listening for JSON provisioning on UART0");
#endif

    BaseType_t ok = xTaskCreatePinnedToCore(
        serial_listener_task,
        "ob_serial_prov",
        4096,
        NULL,
        4,
        NULL,
        0 /* Core 0: I/O */
    );
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
