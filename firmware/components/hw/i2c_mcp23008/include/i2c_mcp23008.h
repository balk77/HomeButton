#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OB_MCP_MAX_SLOTS    4
#define OB_MCP_ADDR_MIN     0x20
#define OB_MCP_ADDR_MAX     0x23

/* MCP23008 Pin Masks (Section 2) */
#define OB_MCP_CS_LEFT_MAIN 0x20  /* Pin 5: Left / Main display CS (active low) */
#define OB_MCP_CS_RIGHT     0x02  /* Pin 1: Right display CS (active low) */
#define OB_MCP_BTN_LEFT     0x40  /* Pin 6: Left button (active low) */
#define OB_MCP_BTN_RIGHT    0x04  /* Pin 2: Right button (active low) */

typedef enum {
    OB_BTN_SIDE_LEFT = 0,
    OB_BTN_SIDE_RIGHT = 1,
} ob_btn_side_t;

typedef enum {
    OB_BTN_GESTURE_SHORT = 0,
    OB_BTN_GESTURE_LONG,
    OB_BTN_GESTURE_DOUBLE,
} ob_btn_gesture_t;

typedef void (*ob_btn_event_cb_t)(uint8_t slot_idx, ob_btn_side_t side, ob_btn_gesture_t gesture, void *ctx);
typedef bool (*ob_btn_has_double_cb_t)(uint8_t slot_idx, ob_btn_side_t side, void *ctx);
typedef bool (*ob_btn_wake_guard_cb_t)(void *ctx);

typedef enum {
    OB_MCP_MOD_NONE = 0,
    OB_MCP_MOD_BAR,
    OB_MCP_MOD_DISPLAY_V1,
    OB_MCP_MOD_DISPLAY_V2,
} ob_mcp_module_type_t;

typedef struct {
    uint8_t mcp_count;                          /* Total detected MCP23008s (0..4) */
    uint8_t bar_count;                          /* Number of detected BAR modules (0..3) */
    uint8_t addrs[OB_MCP_MAX_SLOTS];            /* Detected I2C addresses (0x20..0x23) */
    uint8_t signatures[OB_MCP_MAX_SLOTS];       /* Raw 8-bit hardware signature per slot */
    ob_mcp_module_type_t modules[OB_MCP_MAX_SLOTS];
    int8_t display_slot;                        /* Slot index of main 320x240 display, or -1 if none */
    uint8_t bar_slots[OB_MCP_MAX_SLOTS];        /* Slot indices of detected bars (0..bar_count-1) */
    bool display_v2;                            /* True if Display V2 (INVON + 8 display LEDs) */
    bool led_v2;                                /* True if V2 LEDs (GRB order); false if V1 LEDs (RGB) */
} ob_mcp_topology_t;

typedef struct {
    ob_btn_event_cb_t on_event;
    ob_btn_has_double_cb_t has_double_binding;
    ob_btn_wake_guard_cb_t on_wake_guard;
    void *user_ctx;
} ob_mcp_button_hooks_t;

/**
 * @brief Initialize MCP23008 I2C master (400 kHz; V1: GPIO47/48, V2: GPIO1/2), scan 0x20-0x23
 *        bottom-up, probe hardware signatures, configure IODIR/GPPU/OLAT, and init olat_shadow.
 */
esp_err_t i2c_mcp23008_init(ob_mcp_topology_t *out_topology);

/**
 * @brief Initialize MCP23008 I2C master on explicit runtime-detected SDA/SCL GPIOs.
 */
esp_err_t i2c_mcp23008_init_pins(int sda_gpio, int scl_gpio, ob_mcp_topology_t *out_topology);

/**
 * @brief Return the discovered MCP23008 slot topology.
 */
ob_mcp_topology_t i2c_mcp23008_get_topology(void);

/**
 * @brief Map a physical MCP23008 slot index to logical slot (0=main display, 1..3=bar1..bar3).
 */
uint8_t i2c_mcp23008_slot_to_logical(uint8_t slot_idx);

/**
 * @brief Access the shared I2C bus mutex guarding button polling and SPI CS toggling.
 */
SemaphoreHandle_t i2c_mcp23008_get_mutex(void);
bool i2c_mcp23008_acquire_bus(TickType_t timeout_ticks);
void i2c_mcp23008_release_bus(void);

/**
 * @brief Update OLAT shadow and write MCP23008 OLAT (caller must hold i2c_bus_mutex).
 */
esp_err_t i2c_mcp23008_set_cs_unlocked(uint8_t slot_idx, uint8_t cs_mask, bool active_selected);

/**
 * @brief Return the current OLAT shadow byte for a detected MCP23008 slot.
 */
uint8_t i2c_mcp23008_get_olat_shadow(uint8_t slot_idx);

/**
 * @brief Start the Core 0 10 ms button polling task with debounce and gesture detection.
 */
esp_err_t i2c_mcp23008_start_button_poller(const ob_mcp_button_hooks_t *hooks);

#ifdef __cplusplus
}
#endif
