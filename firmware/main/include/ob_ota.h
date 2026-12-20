#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start asynchronous HTTP OTA download into ota_1 with SHA-256 verification.
 */
esp_err_t ob_ota_start(const char *url, const char *expected_sha256_hex);

/**
 * @brief Mark the currently running OTA partition valid (canceling rollback)
 *        after Wi-Fi + server.welcome succeed.
 */
void ob_ota_confirm_valid_image(void);

#ifdef __cplusplus
}
#endif
