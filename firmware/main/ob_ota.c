#include "ob_ota.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "ob_ui.h"

#define OTA_READ_BUF_BYTES 4096

static const char *TAG = "ob_ota";

typedef struct {
    char url[256];
    char sha256[65];
} ota_job_t;

static volatile bool s_ota_running = false;

static bool hex_equal_ci(const char *a, const char *b)
{
    if (strlen(a) != 64 || strlen(b) != 64) {
        return false;
    }
    int diff = 0;
    for (size_t i = 0; i < 64; i++) {
        diff |= (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]));
    }
    return diff == 0;
}

static void ota_worker_task(void *arg)
{
    ota_job_t *job = (ota_job_t *)arg;
    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (update_part == NULL) {
        ESP_LOGE(TAG, "No inactive OTA partition available");
        free(job);
        s_ota_running = false;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Starting OTA download from %s into %s", job->url, update_part->label);
    ob_ui_post_ota_status(true, 0, "Connecting...");

    esp_http_client_config_t http_cfg = {
        .url = job->url,
        .timeout_ms = 15000,
        .buffer_size = OTA_READ_BUF_BYTES,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (client == NULL) {
        ob_ui_post_ota_status(true, 0, "HTTP init failed");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ob_ui_post_ota_status(false, 0, "");
        free(job);
        s_ota_running = false;
        vTaskDelete(NULL);
        return;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA HTTP open failed: %s", esp_err_to_name(err));
        ob_ui_post_ota_status(true, 0, "Download connect failed");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ob_ui_post_ota_status(false, 0, "");
        esp_http_client_cleanup(client);
        free(job);
        s_ota_running = false;
        vTaskDelete(NULL);
        return;
    }
    int64_t content_len = esp_http_client_fetch_headers(client);
    ob_ui_post_ota_status(true, 0, "Downloading... 0%");

    esp_ota_handle_t ota_handle = 0;
    err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        ob_ui_post_ota_status(true, 0, "Flash begin failed");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ob_ui_post_ota_status(false, 0, "");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        free(job);
        s_ota_running = false;
        vTaskDelete(NULL);
        return;
    }

    uint8_t *buf = malloc(OTA_READ_BUF_BYTES);
    if (buf == NULL) {
        ESP_LOGE(TAG, "Failed allocating %u-byte OTA read buffer", (unsigned)OTA_READ_BUF_BYTES);
        esp_ota_abort(ota_handle);
        ob_ui_post_ota_status(true, 0, "Out of memory");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ob_ui_post_ota_status(false, 0, "");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        free(job);
        s_ota_running = false;
        vTaskDelete(NULL);
        return;
    }

    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    bool write_ok = true;
    int64_t total_read = 0;
    uint8_t last_pct = 0;
    while (1) {
        int read_len = esp_http_client_read(client, (char *)buf, OTA_READ_BUF_BYTES);
        if (read_len < 0) {
            ESP_LOGE(TAG, "OTA HTTP read error");
            write_ok = false;
            break;
        }
        if (read_len == 0) {
            break;
        }
        mbedtls_sha256_update(&sha_ctx, buf, (size_t)read_len);
        err = esp_ota_write(ota_handle, buf, (size_t)read_len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            write_ok = false;
            break;
        }
        total_read += read_len;
        if (content_len > 0) {
            uint8_t pct = (uint8_t)((total_read * 100LL) / content_len);
            if (pct > 100U) pct = 100U;
            if (pct >= (uint8_t)(last_pct + 5U) || pct == 100U) {
                last_pct = pct;
                char msg[40];
                snprintf(msg, sizeof(msg), "Downloading... %u%%", (unsigned)pct);
                ob_ui_post_ota_status(true, pct, msg);
            }
        }
    }

    free(buf);

    uint8_t digest[32];
    mbedtls_sha256_finish(&sha_ctx, digest);
    mbedtls_sha256_free(&sha_ctx);

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    ob_ui_post_ota_status(true, 100, "Verifying SHA-256...");

    char actual_hex[65];
    for (size_t i = 0; i < 32; i++) {
        snprintf(&actual_hex[i * 2], 3, "%02x", digest[i]);
    }
    actual_hex[64] = '\0';

    if (!write_ok || !hex_equal_ci(actual_hex, job->sha256)) {
        ESP_LOGE(TAG, "OTA verification failed (expected=%s actual=%s)", job->sha256, actual_hex);
        esp_ota_abort(ota_handle);
        ob_ui_post_ota_status(true, 0, write_ok ? "SHA-256 mismatch!" : "Download error!");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ob_ui_post_ota_status(false, 0, "");
        free(job);
        s_ota_running = false;
        vTaskDelete(NULL);
        return;
    }

    err = esp_ota_end(ota_handle);
    if (err == ESP_OK) {
        err = esp_ota_set_boot_partition(update_part);
    }
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "OTA SHA-256 verified (%s); rebooting into %s", actual_hex, update_part->label);
        ob_ui_post_ota_status(true, 100, "Complete! Rebooting...");
        free(job);
        vTaskDelay(pdMS_TO_TICKS(800));
        esp_restart();
    } else {
        ESP_LOGE(TAG, "OTA finalize failed: %s", esp_err_to_name(err));
        ob_ui_post_ota_status(true, 0, "OTA finalize failed");
        vTaskDelay(pdMS_TO_TICKS(3000));
        ob_ui_post_ota_status(false, 0, "");
    }

    free(job);
    s_ota_running = false;
    vTaskDelete(NULL);
}

esp_err_t ob_ota_start(const char *url, const char *expected_sha256_hex)
{
    if (url == NULL || expected_sha256_hex == NULL || strlen(expected_sha256_hex) != 64) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ota_running) {
        return ESP_ERR_INVALID_STATE;
    }

    ota_job_t *job = calloc(1, sizeof(ota_job_t));
    if (job == NULL) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(job->url, sizeof(job->url), "%s", url);
    snprintf(job->sha256, sizeof(job->sha256), "%s", expected_sha256_hex);

    s_ota_running = true;
    BaseType_t ok = xTaskCreatePinnedToCore(ota_worker_task, "ob_ota", 6144, job, 4, NULL, 0);
    if (ok != pdPASS) {
        free(job);
        s_ota_running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void ob_ota_confirm_valid_image(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Confirming OTA image valid (canceling rollback)");
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_ota_mark_app_valid_cancel_rollback());
    }
}
