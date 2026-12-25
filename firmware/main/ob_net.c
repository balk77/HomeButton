#include "ob_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "cJSON.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "mdns.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "display_spi.h"
#include "ob_config.h"
#include "ob_ota.h"
#include "ob_storage.h"
#include "ob_ui.h"
#include "sts35.h"
#include "ws2812.h"

static const char *TAG = "ob_net";

#define WIFI_CONNECTED_BIT BIT0
#define NVS_MQTT_NAMESPACE "ob_mqtt"
#define WS_MAX_RX_FRAME    (256 * 1024)

#define OB_ETH_MOSI_GPIO   11
#define OB_ETH_MISO_GPIO   12
#define OB_ETH_SCLK_GPIO   13
#define OB_ETH_CS_GPIO     14
#define OB_ETH_INT_GPIO    45
#define OB_ETH_RST_GPIO    (-1)

static EventGroupHandle_t s_wifi_eg = NULL;
static ob_provision_cfg_t s_prov;
static ob_mcp_topology_t s_topology;
static char s_mac_str[13] = {0};
static bool s_using_eth = false;
static char s_ip_str[20] = "0.0.0.0";
#if CONFIG_ETH_SPI_ETHERNET_W5500
static esp_eth_handle_t s_eth_handle = NULL;
#endif

static esp_websocket_client_handle_t s_ws = NULL;
static esp_mqtt_client_handle_t s_mqtt = NULL;
static bool s_mqtt_connected = false;
static char s_mqtt_status_topic[64] = {0};
static char s_light_main_set_topic[64] = {0};
static char s_light_bars_set_topic[64] = {0};
static char s_light_main_state_topic[64] = {0};
static char s_light_bars_state_topic[64] = {0};
static char s_led_set_wildcard_topic[64] = {0};
static char s_led_topic_prefix[48] = {0};

typedef struct {
    bool initialized;
    bool on;
    uint8_t brightness;
    ob_rgb_t rgb;
} ha_led_state_t;

static ha_led_state_t s_ha_leds[OB_WS2812_LED_COUNT];

static uint8_t *s_ws_rx_buf = NULL;
static size_t s_ws_rx_len = 0;
static uint8_t s_ws_rx_op = 0;
static FILE *s_ws_obic_fp = NULL;
static uint8_t s_ws_obic_hdr[OB_OBIC_HDR_LEN];
static size_t s_ws_obic_expected = 0;
static const char s_ws_obic_tmp_path[] = OB_FS_ICONS_DIR "/.ws_rx.tmp";

static void reset_ws_rx_state(void)
{
    free(s_ws_rx_buf);
    s_ws_rx_buf = NULL;
    if (s_ws_obic_fp != NULL) {
        fclose(s_ws_obic_fp);
        s_ws_obic_fp = NULL;
        remove(s_ws_obic_tmp_path);
    }
    s_ws_rx_len = 0;
    s_ws_obic_expected = 0;
}

static void save_mqtt_creds_nvs(const char *host, int port, const char *user, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_MQTT_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_str(h, "host", host ? host : "");
    nvs_set_i32(h, "port", (int32_t)port);
    nvs_set_str(h, "user", user ? user : "");
    nvs_set_str(h, "pass", pass ? pass : "");
    nvs_commit(h);
    nvs_close(h);
}

static bool load_mqtt_creds_nvs(char *host, size_t host_sz, int *port, char *user, size_t user_sz, char *pass, size_t pass_sz)
{
    nvs_handle_t h;
    if (nvs_open(NVS_MQTT_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t l1 = host_sz, l2 = user_sz, l3 = pass_sz;
    int32_t p = 1883;
    esp_err_t e1 = nvs_get_str(h, "host", host, &l1);
    nvs_get_i32(h, "port", &p);
    if (nvs_get_str(h, "user", user, &l2) != ESP_OK) user[0] = '\0';
    if (nvs_get_str(h, "pass", pass, &l3) != ESP_OK) pass[0] = '\0';
    nvs_close(h);
    *port = (int)p;
    return (e1 == ESP_OK && host[0] != '\0');
}

static void publish_light_state(bool is_main)
{
    if (s_mqtt == NULL || !s_mqtt_connected) {
        return;
    }
    bool on = true;
    uint8_t pct = 100;
    if (is_main) {
        display_spi_get_main_light(&on, &pct);
    } else {
        display_spi_get_bars_light(&on, &pct);
    }
    char payload[64];
    snprintf(payload, sizeof(payload), "{\"state\":\"%s\",\"brightness\":%u}",
             on ? "ON" : "OFF", (unsigned)pct);
    const char *topic = is_main ? s_light_main_state_topic : s_light_bars_state_topic;
    esp_mqtt_client_publish(s_mqtt, topic, payload, 0, 1, 1);
}

static void handle_light_command(bool is_main, const char *data, int len)
{
    if (data == NULL || len <= 0) {
        return;
    }
    cJSON *root = cJSON_ParseWithLength(data, (size_t)len);
    if (root == NULL) {
        return;
    }

    bool cur_on = true;
    uint8_t cur_pct = 100;
    if (is_main) {
        display_spi_get_main_light(&cur_on, &cur_pct);
    } else {
        display_spi_get_bars_light(&cur_on, &cur_pct);
    }

    bool next_on = cur_on;
    int next_brightness = -1;

    const cJSON *st_j = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (cJSON_IsString(st_j) && st_j->valuestring != NULL) {
        next_on = (strcmp(st_j->valuestring, "ON") == 0 || strcmp(st_j->valuestring, "on") == 0);
    }
    const cJSON *br_j = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (cJSON_IsNumber(br_j)) {
        next_brightness = br_j->valueint;
        if (!cJSON_IsString(st_j)) {
            next_on = (next_brightness > 0);
        }
    }
    cJSON_Delete(root);

    if (is_main) {
        display_spi_set_main_light(next_on, next_brightness);
    } else {
        display_spi_set_bars_light(next_on, next_brightness);
    }
    publish_light_state(is_main);
}

static void sync_ha_led_from_hw(uint8_t idx)
{
    if (idx >= OB_WS2812_LED_COUNT) return;
    ob_rgb_t cur = {0, 0, 0};
    ws2812_get_led(idx, &cur);
    if (!s_ha_leds[idx].initialized || cur.r != 0 || cur.g != 0 || cur.b != 0) {
        s_ha_leds[idx].initialized = true;
        if (cur.r == 0 && cur.g == 0 && cur.b == 0) {
            s_ha_leds[idx].on = false;
            if (s_ha_leds[idx].brightness == 0) s_ha_leds[idx].brightness = 255;
            if (s_ha_leds[idx].rgb.r == 0 && s_ha_leds[idx].rgb.g == 0 && s_ha_leds[idx].rgb.b == 0) {
                s_ha_leds[idx].rgb = (ob_rgb_t){255, 255, 255};
            }
        } else {
            s_ha_leds[idx].on = true;
            s_ha_leds[idx].brightness = 255;
            s_ha_leds[idx].rgb = cur;
        }
    }
}

static void publish_led_state(uint8_t idx)
{
    if (s_mqtt == NULL || !s_mqtt_connected || idx >= OB_WS2812_LED_COUNT) {
        return;
    }
    const ha_led_state_t *st = &s_ha_leds[idx];
    char topic[64];
    char payload[128];
    snprintf(topic, sizeof(topic), "%s%u/state", s_led_topic_prefix, (unsigned)idx);
    snprintf(payload, sizeof(payload),
             "{\"state\":\"%s\",\"brightness\":%u,\"color\":{\"r\":%u,\"g\":%u,\"b\":%u}}",
             st->on ? "ON" : "OFF",
             (unsigned)st->brightness,
             (unsigned)st->rgb.r,
             (unsigned)st->rgb.g,
             (unsigned)st->rgb.b);
    esp_mqtt_client_publish(s_mqtt, topic, payload, 0, 1, 1);
}

static void handle_led_command(uint8_t idx, const char *data, int len)
{
    if (idx >= OB_WS2812_LED_COUNT || data == NULL || len <= 0) {
        return;
    }
    cJSON *root = cJSON_ParseWithLength(data, (size_t)len);
    if (root == NULL) {
        return;
    }
    sync_ha_led_from_hw(idx);
    ha_led_state_t *st = &s_ha_leds[idx];

    const cJSON *st_j = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (cJSON_IsString(st_j) && st_j->valuestring != NULL) {
        st->on = (strcmp(st_j->valuestring, "ON") == 0 || strcmp(st_j->valuestring, "on") == 0);
    }
    const cJSON *br_j = cJSON_GetObjectItemCaseSensitive(root, "brightness");
    if (cJSON_IsNumber(br_j)) {
        int b = br_j->valueint;
        if (b < 0) b = 0;
        if (b > 255) b = 255;
        st->brightness = (uint8_t)b;
        if (!cJSON_IsString(st_j)) {
            st->on = (b > 0);
        }
    }
    const cJSON *col_j = cJSON_GetObjectItemCaseSensitive(root, "color");
    if (cJSON_IsObject(col_j)) {
        const cJSON *rj = cJSON_GetObjectItemCaseSensitive(col_j, "r");
        const cJSON *gj = cJSON_GetObjectItemCaseSensitive(col_j, "g");
        const cJSON *bj = cJSON_GetObjectItemCaseSensitive(col_j, "b");
        if (cJSON_IsNumber(rj)) st->rgb.r = (uint8_t)(rj->valueint < 0 ? 0 : (rj->valueint > 255 ? 255 : rj->valueint));
        if (cJSON_IsNumber(gj)) st->rgb.g = (uint8_t)(gj->valueint < 0 ? 0 : (gj->valueint > 255 ? 255 : gj->valueint));
        if (cJSON_IsNumber(bj)) st->rgb.b = (uint8_t)(bj->valueint < 0 ? 0 : (bj->valueint > 255 ? 255 : bj->valueint));
        if (!cJSON_IsString(st_j)) {
            st->on = true;
        }
    }
    cJSON_Delete(root);

    ob_rgb_t out = {0, 0, 0};
    if (st->on && st->brightness > 0) {
        out.r = (uint8_t)(((uint16_t)st->rgb.r * st->brightness + 127U) / 255U);
        out.g = (uint8_t)(((uint16_t)st->rgb.g * st->brightness + 127U) / 255U);
        out.b = (uint8_t)(((uint16_t)st->rgb.b * st->brightness + 127U) / 255U);
    }
    ws2812_set_led(idx, out);
    publish_led_state(idx);
}

static void mqtt_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    if ((esp_mqtt_event_id_t)event_id == MQTT_EVENT_CONNECTED) {
        s_mqtt_connected = true;
        esp_mqtt_client_publish(s_mqtt, s_mqtt_status_topic, "online", 0, 1, 1);
        esp_mqtt_client_subscribe(s_mqtt, s_light_main_set_topic, 1);
        esp_mqtt_client_subscribe(s_mqtt, s_light_bars_set_topic, 1);
        esp_mqtt_client_subscribe(s_mqtt, s_led_set_wildcard_topic, 1);
        publish_light_state(true);
        publish_light_state(false);
        uint8_t bar_led_n = (uint8_t)(s_topology.bar_count * 4U);
        if (bar_led_n > 12U) bar_led_n = 12U;
        for (uint8_t i = 0; i < bar_led_n; i++) {
            sync_ha_led_from_hw(i);
            publish_led_state(i);
        }
        uint8_t total_pub = bar_led_n;
        if (s_topology.display_v2) {
            for (uint8_t i = 12U; i < OB_WS2812_LED_COUNT; i++) {
                sync_ha_led_from_hw(i);
                publish_led_state(i);
                total_pub++;
            }
        }
        ESP_LOGI(TAG, "MQTT connected (published online LWT + backlight + %u RGB LED states)", (unsigned)total_pub);
    } else if ((esp_mqtt_event_id_t)event_id == MQTT_EVENT_DISCONNECTED) {
        s_mqtt_connected = false;
    } else if ((esp_mqtt_event_id_t)event_id == MQTT_EVENT_DATA && event != NULL && event->topic != NULL) {
        size_t tlen = (size_t)event->topic_len;
        size_t pfx_len = strlen(s_led_topic_prefix);
        if (tlen == strlen(s_light_main_set_topic) &&
            strncmp(event->topic, s_light_main_set_topic, tlen) == 0) {
            handle_light_command(true, event->data, event->data_len);
        } else if (tlen == strlen(s_light_bars_set_topic) &&
                   strncmp(event->topic, s_light_bars_set_topic, tlen) == 0) {
            handle_light_command(false, event->data, event->data_len);
        } else if (tlen > pfx_len + 4 && strncmp(event->topic, s_led_topic_prefix, pfx_len) == 0) {
            char sub[24];
            size_t copy_len = tlen - pfx_len;
            if (copy_len < sizeof(sub)) {
                memcpy(sub, event->topic + pfx_len, copy_len);
                sub[copy_len] = '\0';
                char *slash = strchr(sub, '/');
                if (slash != NULL && strcmp(slash, "/set") == 0) {
                    *slash = '\0';
                    int idx = atoi(sub);
                    if (idx >= 0 && idx < OB_WS2812_LED_COUNT) {
                        handle_led_command((uint8_t)idx, event->data, event->data_len);
                    }
                }
            }
        }
    }
}

static void start_or_update_mqtt(const char *host, int port, const char *user, const char *pass)
{
    if (host == NULL || host[0] == '\0') {
        return;
    }
    if (s_mqtt != NULL) {
        esp_mqtt_client_stop(s_mqtt);
        esp_mqtt_client_destroy(s_mqtt);
        s_mqtt = NULL;
        s_mqtt_connected = false;
    }

    char broker_uri[160];
    snprintf(broker_uri, sizeof(broker_uri), "mqtt://%s:%d", host, port > 0 ? port : 1883);
    snprintf(s_mqtt_status_topic, sizeof(s_mqtt_status_topic), "homebutton/%s/status", s_mac_str);
    snprintf(s_light_main_set_topic, sizeof(s_light_main_set_topic), "homebutton/%s/light/main/set", s_mac_str);
    snprintf(s_light_bars_set_topic, sizeof(s_light_bars_set_topic), "homebutton/%s/light/bars/set", s_mac_str);
    snprintf(s_light_main_state_topic, sizeof(s_light_main_state_topic), "homebutton/%s/light/main/state", s_mac_str);
    snprintf(s_light_bars_state_topic, sizeof(s_light_bars_state_topic), "homebutton/%s/light/bars/state", s_mac_str);
    snprintf(s_led_topic_prefix, sizeof(s_led_topic_prefix), "homebutton/%s/led/", s_mac_str);
    snprintf(s_led_set_wildcard_topic, sizeof(s_led_set_wildcard_topic), "homebutton/%s/led/+/set", s_mac_str);

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = broker_uri,
        .credentials.username = (user && user[0]) ? user : NULL,
        .credentials.authentication.password = (pass && pass[0]) ? pass : NULL,
        .session.last_will = {
            .topic = s_mqtt_status_topic,
            .msg = "offline",
            .msg_len = 7,
            .qos = 1,
            .retain = 1,
        },
    };
    s_mqtt = esp_mqtt_client_init(&cfg);
    if (s_mqtt != NULL) {
        esp_mqtt_client_register_event(s_mqtt, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
        esp_mqtt_client_start(s_mqtt);
    }
}

static void send_device_hello(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "v", 1);
    cJSON_AddStringToObject(root, "type", "device.hello");

    cJSON *payload = cJSON_AddObjectToObject(root, "payload");
    cJSON_AddStringToObject(payload, "mac", s_mac_str);
    cJSON_AddStringToObject(payload, "token", s_prov.ws_token);
    cJSON_AddStringToObject(payload, "firmware_version", OB_FW_VERSION);
#if CONFIG_SPIRAM
    const char *board_str = "v2";
    cJSON_AddStringToObject(payload, "board", board_str);
    cJSON_AddNumberToObject(payload, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#else
    const char *board_str = "v1";
    cJSON_AddStringToObject(payload, "board", board_str);
    cJSON_AddNumberToObject(payload, "psram_free", 0);
#endif
    cJSON_AddNumberToObject(payload, "bar_count", s_topology.bar_count);
    cJSON_AddBoolToObject(payload, "display_v2", s_topology.display_v2);
    cJSON_AddBoolToObject(payload, "led_v2", s_topology.led_v2);

    cJSON *addrs = cJSON_AddArrayToObject(payload, "mcp_addrs");
    for (uint8_t i = 0; i < s_topology.mcp_count; i++) {
        cJSON_AddItemToArray(addrs, cJSON_CreateNumber(s_topology.addrs[i]));
    }
    int config_rev = ob_config_get_rev();
    cJSON_AddNumberToObject(payload, "config_rev", config_rev);

    char (*cached_ids)[33] = calloc(64, sizeof(*cached_ids));
    size_t cached_n = 0;
    if (cached_ids != NULL) {
        cached_n = ob_storage_list_cached_icons(cached_ids, 64);
    } else {
        ESP_LOGW(TAG, "Failed to heap-allocate cached_ids for device.hello");
    }
    cJSON *icons_arr = cJSON_AddArrayToObject(payload, "cached_icons");
    for (size_t i = 0; i < cached_n; i++) {
        cJSON_AddItemToArray(icons_arr, cJSON_CreateString(cached_ids[i]));
    }
    free(cached_ids);

    ESP_LOGI(TAG, "Sending device.hello: mac=%s board=%s bar_count=%u config_rev=%d cached_n=%zu token_len=%zu",
             s_mac_str, board_str, (unsigned)s_topology.bar_count, config_rev,
             cached_n, strlen(s_prov.ws_token));

    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text != NULL) {
        esp_websocket_client_send_text(s_ws, text, (int)strlen(text), portMAX_DELAY);
        free(text);
    }
}

static void handle_ws_text_frame(const char *text, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(text, len);
    if (root == NULL) {
        size_t preview_len = (len < 120U) ? len : 120U;
        ESP_LOGE(TAG, "Failed to parse WS JSON frame (len=%zu): %.*s",
                 len, (int)preview_len, text != NULL ? text : "");
        return;
    }
    const cJSON *type_j = cJSON_GetObjectItemCaseSensitive(root, "type");
    const char *msg_type = cJSON_IsString(type_j) ? type_j->valuestring : "";
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload");
    if (strcmp(msg_type, "ui.patch") == 0) {
        ESP_LOGD(TAG, "Handling WS text frame: type=%s len=%zu", msg_type, len);
    } else {
        ESP_LOGI(TAG, "Handling WS text frame: type=%s len=%zu", msg_type, len);
    }

    if (strcmp(msg_type, "server.welcome") == 0 && cJSON_IsObject(payload)) {
        const cJSON *ts_j = cJSON_GetObjectItemCaseSensitive(payload, "ts");
        if (cJSON_IsNumber(ts_j)) {
            struct timeval tv = {.tv_sec = (time_t)ts_j->valuedouble, .tv_usec = 0};
            settimeofday(&tv, NULL);
        }
        const cJSON *tz_j = cJSON_GetObjectItemCaseSensitive(payload, "tz");
        if (cJSON_IsString(tz_j) && tz_j->valuestring != NULL) {
            setenv("TZ", tz_j->valuestring, 1);
            tzset();
        }
        const cJSON *mqtt_j = cJSON_GetObjectItemCaseSensitive(payload, "mqtt");
        if (cJSON_IsObject(mqtt_j)) {
            const cJSON *h = cJSON_GetObjectItemCaseSensitive(mqtt_j, "host");
            const cJSON *p = cJSON_GetObjectItemCaseSensitive(mqtt_j, "port");
            const cJSON *u = cJSON_GetObjectItemCaseSensitive(mqtt_j, "username");
            const cJSON *pw = cJSON_GetObjectItemCaseSensitive(mqtt_j, "password");
            if (cJSON_IsString(h) && h->valuestring && h->valuestring[0]) {
                int port = cJSON_IsNumber(p) ? p->valueint : 1883;
                const char *user = cJSON_IsString(u) ? u->valuestring : "";
                const char *pass = cJSON_IsString(pw) ? pw->valuestring : "";
                save_mqtt_creds_nvs(h->valuestring, port, user, pass);
                start_or_update_mqtt(h->valuestring, port, user, pass);
            }
        }
        ob_ota_confirm_valid_image();
        ob_ui_post_link_status(true);
        cJSON_Delete(root);
        return;
    }

    if (strcmp(msg_type, "ui.sync_start") == 0) {
        ob_ui_post_sync_receiving();
        cJSON_Delete(root);
        return;
    }

    if (strcmp(msg_type, "ui.config") == 0) {
        ob_ui_post_sync_receiving();
        cJSON_Delete(root);
        esp_err_t save_err = ob_storage_save_config_json(text, len);
        if (save_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed saving ui.config to storage (%s); applying in-memory config anyway",
                     esp_err_to_name(save_err));
        }
        esp_err_t cfg_err = ob_config_set_json(text, len);
        if (cfg_err != ESP_OK) {
            ESP_LOGE(TAG, "Failed applying ui.config in memory (%s)", esp_err_to_name(cfg_err));
        } else {
            ob_ui_post_reload_config();
        }
        return;
    }

    if (strcmp(msg_type, "ui.patch") == 0) {
        /* Transfer cJSON ownership to Core 1 UI task */
        ob_ui_post_patch(root);
        return;
    }

    if (strcmp(msg_type, "ui.page") == 0 && cJSON_IsObject(payload)) {
        const cJSON *page_j = cJSON_GetObjectItemCaseSensitive(payload, "page");
        const cJSON *wake_j = cJSON_GetObjectItemCaseSensitive(payload, "wake");
        ob_ui_post_page_switch(
            cJSON_IsString(page_j) ? page_j->valuestring : NULL,
            0,
            cJSON_IsBool(wake_j) ? cJSON_IsTrue(wake_j) : true
        );
        cJSON_Delete(root);
        return;
    }

    if (strcmp(msg_type, "device.ota") == 0 && cJSON_IsObject(payload)) {
        const cJSON *url_j = cJSON_GetObjectItemCaseSensitive(payload, "url");
        const cJSON *sha_j = cJSON_GetObjectItemCaseSensitive(payload, "sha256");
        if (cJSON_IsString(url_j) && cJSON_IsString(sha_j)) {
            ESP_ERROR_CHECK_WITHOUT_ABORT(ob_ota_start(url_j->valuestring, sha_j->valuestring));
        }
        cJSON_Delete(root);
        return;
    }

    cJSON_Delete(root);
}

static void ws_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;

    switch ((esp_websocket_event_id_t)event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "Connected to HomeButton Studio WS");
        send_device_hello();
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_FINISH:
        if (event_id == WEBSOCKET_EVENT_DISCONNECTED && data != NULL) {
            ESP_LOGW(TAG, "WebSocket disconnected: error_type=%d esp_tls_last_esp_err=0x%x (%s) sock_errno=%d",
                     (int)data->error_handle.error_type,
                     (unsigned)data->error_handle.esp_tls_last_esp_err,
                     esp_err_to_name(data->error_handle.esp_tls_last_esp_err),
                     data->error_handle.esp_transport_sock_errno);
        } else {
            ESP_LOGW(TAG, "WebSocket closed/disconnected (event_id=%d)", (int)event_id);
        }
        ob_ui_post_link_status(false);
        reset_ws_rx_state();
        break;

    case WEBSOCKET_EVENT_DATA:
        if (data == NULL) {
            break;
        }
        if (data->op_code != 0x00 && data->op_code != 0x01 && data->op_code != 0x02) {
            ESP_LOGD(TAG, "Ignoring WS control frame: op_code=0x%02x payload_len=%d data_len=%d",
                     data->op_code, data->payload_len, data->data_len);
            break;
        }
        ESP_LOGD(TAG, "WS data: op_code=0x%02x payload_len=%d data_len=%d payload_offset=%d",
                 data->op_code, data->payload_len, data->data_len, data->payload_offset);
        if (data->data_len <= 0 || data->payload_len <= 0) {
            break;
        }
        if (data->payload_len > WS_MAX_RX_FRAME) {
            ESP_LOGW(TAG, "WS frame too large: payload_len=%d > WS_MAX_RX_FRAME=%d",
                     data->payload_len, WS_MAX_RX_FRAME);
            reset_ws_rx_state();
            break;
        }
        if (data->payload_offset == 0) {
            reset_ws_rx_state();
            s_ws_rx_op = (uint8_t)data->op_code;
            if (s_ws_rx_op == 0x02) {
                if ((size_t)data->payload_len <= OB_OBIC_HDR_LEN) {
                    ESP_LOGW(TAG, "OBIC WS frame too short: %d", data->payload_len);
                    break;
                }
#if CONFIG_SPIRAM
                if (data->data_ptr != NULL &&
                    (size_t)data->data_len >= OB_OBIC_HDR_LEN &&
                    memcmp(data->data_ptr, OB_OBIC_MAGIC, 4) == 0 &&
                    strncmp((const char *)data->data_ptr + 4, "media_cover", 11) == 0) {
                    s_ws_rx_buf = heap_caps_malloc((size_t)data->payload_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (s_ws_rx_buf != NULL) {
                        s_ws_obic_expected = (size_t)data->payload_len;
                    }
                }
#endif
                if (s_ws_rx_buf == NULL) {
                    s_ws_obic_fp = fopen(s_ws_obic_tmp_path, "wb");
                    if (s_ws_obic_fp == NULL) {
                        ESP_LOGW(TAG, "Failed opening LittleFS temp file for streamed OBIC (%d bytes)", data->payload_len);
                        break;
                    }
                    s_ws_obic_expected = (size_t)data->payload_len;
                }
            } else {
#if CONFIG_SPIRAM
                s_ws_rx_buf = heap_caps_malloc((size_t)data->payload_len + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (s_ws_rx_buf == NULL) s_ws_rx_buf = malloc((size_t)data->payload_len + 1U);
#else
                s_ws_rx_buf = malloc((size_t)data->payload_len + 1U);
#endif
                if (s_ws_rx_buf == NULL) {
                    ESP_LOGW(TAG, "Failed allocating %d bytes for WS RX frame", data->payload_len + 1);
                    break;
                }
                if (s_ws_rx_op == 0x01 && data->data_ptr != NULL && data->data_len > 0) {
                    size_t peek_len = ((size_t)data->data_len < 96U) ? (size_t)data->data_len : 96U;
                    char peek[97];
                    memcpy(peek, data->data_ptr, peek_len);
                    peek[peek_len] = '\0';
                    if (strstr(peek, "\"ui.config\"") != NULL ||
                        strstr(peek, "\"ui.sync_start\"") != NULL) {
                        ob_ui_post_sync_receiving();
                    }
                }
            }
        }
        if (s_ws_rx_op == 0x02) {
            if (s_ws_rx_buf != NULL) {
                if (data->payload_offset < 0 ||
                    (size_t)data->payload_offset != s_ws_rx_len ||
                    (size_t)(data->payload_offset + data->data_len) > s_ws_obic_expected) {
                    ESP_LOGW(TAG, "Binary WS RAM chunk offset mismatch: offset=%d expected=%zu len=%d total=%zu",
                             data->payload_offset, s_ws_rx_len, data->data_len, s_ws_obic_expected);
                    reset_ws_rx_state();
                    break;
                }
                memcpy(s_ws_rx_buf + s_ws_rx_len, data->data_ptr, (size_t)data->data_len);
                s_ws_rx_len += (size_t)data->data_len;
                if (s_ws_rx_len == s_ws_obic_expected) {
                    char asset_id[33] = {0};
                    if (ob_storage_stage_ram_icon(
                            s_ws_rx_buf, s_ws_obic_expected, asset_id, sizeof(asset_id)) == ESP_OK) {
                        ob_ui_post_icon_ready(asset_id);
                    }
                    reset_ws_rx_state();
                }
                break;
            }
            if (s_ws_obic_fp == NULL) {
                ESP_LOGW(TAG, "Dropping binary WS chunk without active stream (offset=%d data_len=%d payload_len=%d)",
                         data->payload_offset, data->data_len, data->payload_len);
                break;
            }
            if (data->payload_offset < 0 ||
                (size_t)data->payload_offset != s_ws_rx_len ||
                (size_t)(data->payload_offset + data->data_len) > s_ws_obic_expected) {
                ESP_LOGW(TAG, "Binary WS chunk offset mismatch: offset=%d expected=%zu len=%d total=%zu",
                         data->payload_offset, s_ws_rx_len, data->data_len, s_ws_obic_expected);
                reset_ws_rx_state();
                break;
            }
            size_t prev_len = s_ws_rx_len;
            if (prev_len < OB_OBIC_HDR_LEN) {
                size_t hdr_rem = OB_OBIC_HDR_LEN - prev_len;
                size_t hdr_copy = ((size_t)data->data_len < hdr_rem) ? (size_t)data->data_len : hdr_rem;
                memcpy(s_ws_obic_hdr + prev_len, data->data_ptr, hdr_copy);
                if (prev_len + hdr_copy == OB_OBIC_HDR_LEN &&
                    memcmp(s_ws_obic_hdr, "OBIC", 4) == 0 &&
                    strncmp((const char *)(s_ws_obic_hdr + 4), "media_cover", 11) != 0) {
                    ob_ui_post_sync_receiving();
                }
            }
            size_t written = fwrite(data->data_ptr, 1, (size_t)data->data_len, s_ws_obic_fp);
            if (written != (size_t)data->data_len) {
                ESP_LOGW(TAG, "LittleFS write failed for streamed OBIC chunk (%zu != %d)",
                         written, data->data_len);
                reset_ws_rx_state();
                break;
            }
            s_ws_rx_len += (size_t)data->data_len;
            if (s_ws_rx_len == s_ws_obic_expected) {
                fclose(s_ws_obic_fp);
                s_ws_obic_fp = NULL;
                char asset_id[33] = {0};
                if (ob_storage_commit_obic_file(
                        s_ws_obic_tmp_path, s_ws_obic_hdr, s_ws_obic_expected, asset_id, sizeof(asset_id)) == ESP_OK) {
                    ob_ui_post_icon_ready(asset_id);
                }
                s_ws_rx_len = 0;
                s_ws_obic_expected = 0;
            }
            break;
        }
        if (s_ws_rx_buf == NULL) {
            ESP_LOGW(TAG, "Dropping WS chunk with no active RX buffer (offset=%d data_len=%d payload_len=%d)",
                     data->payload_offset, data->data_len, data->payload_len);
            break;
        }
        if (data->payload_offset < 0 ||
            (size_t)(data->payload_offset + data->data_len) > (size_t)data->payload_len) {
            ESP_LOGW(TAG, "WS chunk out of bounds: payload_offset=%d + data_len=%d > payload_len=%d",
                     data->payload_offset, data->data_len, data->payload_len);
            break;
        }
        memcpy(s_ws_rx_buf + data->payload_offset, data->data_ptr, (size_t)data->data_len);
        s_ws_rx_len = (size_t)(data->payload_offset + data->data_len);
        if (s_ws_rx_len == (size_t)data->payload_len) {
            if (s_ws_rx_op == 0x01) {
                s_ws_rx_buf[s_ws_rx_len] = '\0';
                handle_ws_text_frame((const char *)s_ws_rx_buf, s_ws_rx_len);
            }
            reset_ws_rx_state();
        }
        break;

    default:
        break;
    }
}

static bool resolve_mdns_ws_url(char *out_url, size_t out_sz)
{
    if (mdns_init() != ESP_OK) {
        return false;
    }
    mdns_result_t *results = NULL;
    esp_err_t err = mdns_query_ptr("_homebutton", "_tcp", 3000, 4, &results);
    if (err != ESP_OK || results == NULL) {
        mdns_free();
        return false;
    }

    bool found = false;
    for (mdns_result_t *r = results; r != NULL && !found; r = r->next) {
        for (mdns_ip_addr_t *a = r->addr; a != NULL; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                char ip_buf[16];
                esp_ip4addr_ntoa(&a->addr.u_addr.ip4, ip_buf, sizeof(ip_buf));
                snprintf(out_url, out_sz, "ws://%s:%u/ws", ip_buf, r->port ? r->port : 28098);
                found = true;
                break;
            }
        }
    }
    mdns_query_results_free(results);
    mdns_free();
    return found;
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        snprintf(s_ip_str, sizeof(s_ip_str), "0.0.0.0");
        xEventGroupClearBits(s_wifi_eg, WIFI_CONNECTED_BIT);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        if (ev != NULL) {
            esp_ip4addr_ntoa(&ev->ip_info.ip, s_ip_str, sizeof(s_ip_str));
        }
        xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
}

#if CONFIG_ETH_SPI_ETHERNET_W5500
static void eth_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == ETH_EVENT && id == ETHERNET_EVENT_CONNECTED) {
        ESP_LOGI(TAG, "W5500 Ethernet link up");
    } else if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "W5500 Ethernet link down");
        snprintf(s_ip_str, sizeof(s_ip_str), "0.0.0.0");
        xEventGroupClearBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
        if (ev != NULL) {
            esp_ip4addr_ntoa(&ev->ip_info.ip, s_ip_str, sizeof(s_ip_str));
            ESP_LOGI(TAG, "W5500 Ethernet got IP: %s", s_ip_str);
        }
        xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
}

static bool probe_w5500(void)
{
    spi_bus_config_t buscfg = {
        .mosi_io_num = OB_ETH_MOSI_GPIO,
        .miso_io_num = OB_ETH_MISO_GPIO,
        .sclk_io_num = OB_ETH_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 16,
    };
    esp_err_t ret = spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        return false;
    }
    bool we_init_bus = (ret == ESP_OK);

    spi_device_interface_config_t devcfg = {
        .mode = 0,
        .clock_speed_hz = 1 * 1000 * 1000,
        .spics_io_num = OB_ETH_CS_GPIO,
        .queue_size = 1,
    };
    spi_device_handle_t dev = NULL;
    if (spi_bus_add_device(SPI3_HOST, &devcfg, &dev) != ESP_OK) {
        if (we_init_bus) {
            spi_bus_free(SPI3_HOST);
        }
        return false;
    }

    /* Read W5500 VERSIONR (0x0039, common block, read, VDM) -> expects 0x04 */
    uint8_t tx[4] = {0x00, 0x39, 0x00, 0x00};
    uint8_t rx[4] = {0};
    spi_transaction_t t = {
        .length = sizeof(tx) * 8,
        .tx_buffer = tx,
        .rx_buffer = rx,
    };
    esp_err_t xret = spi_device_transmit(dev, &t);
    spi_bus_remove_device(dev);
    if (we_init_bus) {
        spi_bus_free(SPI3_HOST);
    }

    if (xret != ESP_OK) {
        return false;
    }
    ESP_LOGI(TAG, "W5500 SPI3 probe VERSIONR=0x%02X (expect 0x04)", rx[3]);
    return (rx[3] == 0x04);
}

static bool try_start_w5500_eth(void)
{
    if (!probe_w5500()) {
        return false;
    }

    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "W5500 gpio_install_isr_service failed: %s", esp_err_to_name(isr_err));
        return false;
    }

    spi_bus_config_t buscfg = {
        .mosi_io_num = OB_ETH_MOSI_GPIO,
        .miso_io_num = OB_ETH_MISO_GPIO,
        .sclk_io_num = OB_ETH_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    esp_err_t err = spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "W5500 spi_bus_initialize failed: %s", esp_err_to_name(err));
        return false;
    }

    spi_device_interface_config_t devcfg = {
        .mode = 0,
        .clock_speed_hz = 20 * 1000 * 1000,
        .spics_io_num = OB_ETH_CS_GPIO,
        .queue_size = 20,
        .cs_ena_posttrans = 2,
    };
    eth_w5500_config_t w5500_cfg = ETH_W5500_DEFAULT_CONFIG(SPI3_HOST, &devcfg);
    w5500_cfg.int_gpio_num = OB_ETH_INT_GPIO;

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = 1;
    phy_cfg.reset_gpio_num = OB_ETH_RST_GPIO;

    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phy_cfg);
    if (mac == NULL || phy == NULL) {
        ESP_LOGE(TAG, "Failed creating W5500 MAC/PHY");
        return false;
    }

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    err = esp_eth_driver_install(&eth_cfg, &s_eth_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_eth_driver_install failed: %s", esp_err_to_name(err));
        return false;
    }

    uint8_t eth_mac[6] = {0};
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_read_mac(eth_mac, ESP_MAC_ETH));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_eth_ioctl(s_eth_handle, ETH_CMD_S_MAC_ADDR, eth_mac));

    /* Match board hardware profile: force 10 Mbps half-duplex to avoid switch duplex mismatch */
    bool autonego = false;
    eth_speed_t speed = ETH_SPEED_10M;
    eth_duplex_t duplex = ETH_DUPLEX_HALF;
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_eth_ioctl(s_eth_handle, ETH_CMD_S_AUTONEGO, &autonego));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_eth_ioctl(s_eth_handle, ETH_CMD_S_SPEED, &speed));
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_eth_ioctl(s_eth_handle, ETH_CMD_S_DUPLEX_MODE, &duplex));

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *eth_netif = esp_netif_new(&netif_cfg);
    if (eth_netif == NULL) {
        ESP_LOGE(TAG, "esp_netif_new(ETH) failed");
        return false;
    }
    ESP_ERROR_CHECK(esp_netif_attach(eth_netif, esp_eth_new_netif_glue(s_eth_handle)));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &eth_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_eth_start(s_eth_handle));

    ESP_LOGI(TAG, "W5500 Ethernet started (10 Mbps half-duplex); Wi-Fi skipped");
    return true;
}
#endif

static void net_core0_task(void *arg)
{
    (void)arg;
    xEventGroupWaitBits(s_wifi_eg, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

    char ws_url[256] = {0};
    if (s_prov.ws_url[0] != '\0') {
        snprintf(ws_url, sizeof(ws_url), "%s", s_prov.ws_url);
        ESP_LOGI(TAG, "Using provisioned NVS ws_url: %s", ws_url);
    } else if (resolve_mdns_ws_url(ws_url, sizeof(ws_url))) {
        ESP_LOGI(TAG, "Discovered Studio via mDNS: %s", ws_url);
    }

    if (ws_url[0] != '\0') {
        ESP_LOGI(TAG, "Starting Studio WS client (free_internal=%u)",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        esp_websocket_client_config_t ws_cfg = {
            .uri = ws_url,
            .enable_close_reconnect = true,
            .reconnect_timeout_ms = 5000,
            .network_timeout_ms = 10000,
            .task_stack = 6144,
            .buffer_size = 4096,
        };
        s_ws = esp_websocket_client_init(&ws_cfg);
        if (s_ws != NULL) {
            esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL);
            esp_err_t ws_err = esp_websocket_client_start(s_ws);
            if (ws_err != ESP_OK) {
                ESP_LOGE(TAG, "Failed to start WS client: %s (free_internal=%u)",
                         esp_err_to_name(ws_err),
                         (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            }
        }
    }

    char m_host[128] = {0}, m_user[64] = {0}, m_pass[64] = {0};
    int m_port = 1883;
    if (load_mqtt_creds_nvs(m_host, sizeof(m_host), &m_port, m_user, sizeof(m_user), m_pass, sizeof(m_pass))) {
        start_or_update_mqtt(m_host, m_port, m_user, m_pass);
    }

    vTaskDelete(NULL);
}

esp_err_t ob_net_start(const ob_provision_cfg_t *prov_cfg, const ob_mcp_topology_t *topology)
{
    if (prov_cfg == NULL || !prov_cfg->provisioned) {
        ESP_LOGW(TAG, "Device unprovisioned; skipping Wi-Fi/WS/MQTT startup");
        return ESP_OK;
    }

    s_prov = *prov_cfg;
    if (topology != NULL) {
        s_topology = *topology;
    }

    uint8_t mac[6] = {0};
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(s_mac_str, sizeof(s_mac_str), "%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    s_wifi_eg = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

#if CONFIG_ETH_SPI_ETHERNET_W5500
    s_using_eth = try_start_w5500_eth();
#else
    s_using_eth = false;
#endif

    if (!s_using_eth) {
        esp_netif_create_default_wifi_sta();

        wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
        ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
        ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

        wifi_config_t wifi_cfg = {0};
        size_t ssid_len = strnlen(s_prov.ssid, sizeof(wifi_cfg.sta.ssid));
        size_t pass_len = strnlen(s_prov.pass, sizeof(wifi_cfg.sta.password));
        memcpy(wifi_cfg.sta.ssid, s_prov.ssid, ssid_len);
        memcpy(wifi_cfg.sta.password, s_prov.pass, pass_len);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
        ESP_ERROR_CHECK(esp_wifi_start());
    }

    BaseType_t ok = xTaskCreatePinnedToCore(net_core0_task, "ob_net_c0", 4096, NULL, 4, NULL, 0);
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}

void ob_net_get_status(char *ip_out, size_t ip_sz, int *rssi_out, bool *is_eth_out, bool *ws_connected_out)
{
    if (ip_out != NULL && ip_sz > 0) {
        snprintf(ip_out, ip_sz, "%s", s_ip_str);
    }
    if (is_eth_out != NULL) {
        *is_eth_out = s_using_eth;
    }
    if (ws_connected_out != NULL) {
        *ws_connected_out = (s_ws != NULL && esp_websocket_client_is_connected(s_ws));
    }
    if (rssi_out != NULL) {
        if (s_using_eth) {
            *rssi_out = 0;
        } else {
            wifi_ap_record_t ap = {0};
            *rssi_out = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0;
        }
    }
}

esp_err_t ob_net_publish_button_event(
    const char *slot_name,
    const char *event_type,
    const char *active_page_id)
{
    if (slot_name == NULL || event_type == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    static uint32_t s_btn_seq = 0;
    uint32_t seq = ++s_btn_seq;
    const char *page_str = active_page_id ? active_page_id : "";

    /* 1. Send directly over :28098/ws to Studio so HA/media actions run even without MQTT. */
    bool ws_sent = false;
    if (s_ws != NULL && esp_websocket_client_is_connected(s_ws)) {
        cJSON *root = cJSON_CreateObject();
        cJSON *payload = cJSON_CreateObject();
        if (root != NULL && payload != NULL) {
            cJSON_AddNumberToObject(root, "v", 1);
            cJSON_AddStringToObject(root, "type", "btn.event");
            cJSON_AddItemToObject(root, "payload", payload);
            cJSON_AddStringToObject(payload, "slot", slot_name);
            cJSON_AddStringToObject(payload, "event_type", event_type);
            cJSON_AddStringToObject(payload, "page", page_str);
            cJSON_AddNumberToObject(payload, "seq", (double)seq);
            char *text = cJSON_PrintUnformatted(root);
            if (text != NULL) {
                int sent = esp_websocket_client_send_text(
                    s_ws, text, (int)strlen(text), pdMS_TO_TICKS(500));
                if (sent >= 0) {
                    ws_sent = true;
                    ESP_LOGI(TAG, "Sent WS btn.event: slot=%s event=%s page=%s seq=%lu",
                             slot_name, event_type, page_str, (unsigned long)seq);
                } else {
                    ESP_LOGW(TAG, "Failed sending WS btn.event: slot=%s event=%s",
                             slot_name, event_type);
                }
                free(text);
            }
        } else {
            cJSON_Delete(payload);
        }
        cJSON_Delete(root);
    }

    /* 2. Also publish to MQTT when connected (HA triggers & fallback if WS dropped). */
    bool mqtt_sent = false;
    if (s_mqtt != NULL && s_mqtt_connected) {
        char topic[96];
        char payload_buf[160];
        snprintf(topic, sizeof(topic), "homebutton/%s/btn/%s/event", s_mac_str, slot_name);
        snprintf(payload_buf, sizeof(payload_buf),
                 "{\"event_type\":\"%s\",\"page\":\"%s\",\"seq\":%lu,\"ws_sent\":%s}",
                 event_type, page_str, (unsigned long)seq, ws_sent ? "true" : "false");
        int msg_id = esp_mqtt_client_publish(s_mqtt, topic, payload_buf, 0, 1, 0);
        if (msg_id >= 0) {
            mqtt_sent = true;
            ESP_LOGI(TAG, "Published MQTT button event: topic=%s payload=%s (msg_id=%d)",
                     topic, payload_buf, msg_id);
        } else {
            ESP_LOGW(TAG, "Failed to publish MQTT button event: topic=%s", topic);
        }
    }

    if (!ws_sent && !mqtt_sent) {
        ESP_LOGW(TAG, "Button event dropped (slot=%s, event=%s): neither WS nor MQTT connected",
                 slot_name, event_type);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t ob_net_publish_telemetry(float temp_c, const char *active_page_id)
{
    if (s_mqtt == NULL || !s_mqtt_connected) {
        return ESP_ERR_INVALID_STATE;
    }
    int rssi = 0;
    if (!s_using_eth) {
        wifi_ap_record_t ap = {0};
        rssi = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0;
    }
    uint32_t uptime_s = (uint32_t)(esp_timer_get_time() / 1000000LL);

    char page_name[48] = {0};
    ob_config_get_page_name(ob_ui_get_active_page_index(), page_name, sizeof(page_name));

    ob_sensors_snapshot_t snap = {0};
    ob_sensors_get_snapshot(&snap);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject(root, "temp_c", ((double)((int)(temp_c * 100.0f))) / 100.0);
    if (snap.has_temp2) {
        cJSON_AddNumberToObject(root, "temp2_c", ((double)((int)(snap.temp2_c * 100.0f))) / 100.0);
    }
    if (snap.has_lux) {
        cJSON_AddNumberToObject(root, "lux", (double)snap.lux);
    }
    if (snap.has_bme280) {
        cJSON_AddNumberToObject(root, "pressure_hpa", ((double)((int)(snap.pressure_hpa * 10.0f))) / 10.0);
        cJSON_AddNumberToObject(root, "humidity_pct", ((double)((int)(snap.humidity_pct * 10.0f))) / 10.0);
    }
    if (snap.has_chip_temp) {
        cJSON_AddNumberToObject(root, "chip_temp_c", ((double)((int)(snap.chip_temp_c * 10.0f))) / 10.0);
    }
    cJSON_AddNumberToObject(root, "rssi", rssi);
    cJSON_AddStringToObject(root, "net", s_using_eth ? "eth" : "wifi");
    cJSON_AddStringToObject(root, "page", active_page_id ? active_page_id : "");
    cJSON_AddStringToObject(root, "page_name", page_name[0] ? page_name : (active_page_id ? active_page_id : ""));
    cJSON_AddNumberToObject(root, "uptime_s", (double)uptime_s);

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (payload == NULL) {
        return ESP_ERR_NO_MEM;
    }

    char topic[96];
    snprintf(topic, sizeof(topic), "homebutton/%s/telemetry", s_mac_str);
    int msg_id = esp_mqtt_client_publish(s_mqtt, topic, payload, 0, 0, 0);
    free(payload);
    return (msg_id >= 0) ? ESP_OK : ESP_FAIL;
}
