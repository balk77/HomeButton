#include "i2c_mcp23008.h"

#include <string.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

static const char *TAG = "i2c_mcp23008";

#define MCP_REG_IODIR  0x00
#define MCP_REG_GPPU   0x06
#define MCP_REG_GPIO   0x09
#define MCP_REG_OLAT   0x0A

#define MCP_IODIR_BAR_VAL      0xDD /* Pin 5 (L CS) & Pin 1 (R CS) output; buttons/others input */
#define MCP_IODIR_DISPLAY_VAL  0xDF /* Pin 5 (Main CS) output only; Pin 1 is PCB GND signature strap */
#define MCP_GPPU_VAL           0x44 /* Pull-ups on active-low tactile switches (Pin 6 & Pin 2) */

/* Hardware signature bits (read with IODIR=0xFF, GPPU=0xFF before output setup):
 *   Bit 1 (0x02): 1 = Bar module, 0 = Main 320x240 Display module
 *   Bit 0 (0x01): On Display module: 1 = Display V2 (INVON + 8 LEDs + GRB), 0 = Display V1
 *   Bit 7 (0x80): On Bar module:     1 = V1 LEDs (RGB), 0 = V2 LEDs (GRB)
 */
#define MCP_SIG_IS_BAR_BIT     (1U << 1)
#define MCP_SIG_DISP_V2_BIT    (1U << 0)
#define MCP_SIG_BAR_LED_V1_BIT (1U << 7)

#define POLL_PERIOD_MS       10
#define DEBOUNCE_SAMPLES     2   /* 2 * 10 ms = 20 ms */
#define LONG_PRESS_MS        500
#define DOUBLE_TAP_WINDOW_MS 250

typedef struct {
    uint8_t raw_sample;
    uint8_t stable_count;
    bool debounced_pressed;
    bool consumed_on_wake;
    bool long_fired;
    bool waiting_double;
    int64_t press_start_ms;
    int64_t first_release_ms;
} btn_fsm_t;

static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_devs[OB_MCP_MAX_SLOTS] = {NULL};
static uint8_t s_olat_shadow[OB_MCP_MAX_SLOTS] = {0xFF, 0xFF, 0xFF, 0xFF};
static ob_mcp_topology_t s_topology;
static SemaphoreHandle_t s_bus_mutex = NULL;
static ob_mcp_button_hooks_t s_hooks;
static btn_fsm_t s_btn_fsm[OB_MCP_MAX_SLOTS][2];

static esp_err_t mcp_write_reg(uint8_t slot_idx, uint8_t reg, uint8_t val)
{
    if (slot_idx >= s_topology.mcp_count || s_devs[slot_idx] == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_devs[slot_idx], buf, sizeof(buf), 20);
}

static esp_err_t mcp_read_reg(uint8_t slot_idx, uint8_t reg, uint8_t *out_val)
{
    if (slot_idx >= s_topology.mcp_count || s_devs[slot_idx] == NULL || out_val == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return i2c_master_transmit_receive(s_devs[slot_idx], &reg, 1, out_val, 1, 20);
}

esp_err_t i2c_mcp23008_init(ob_mcp_topology_t *out_topology)
{
    return i2c_mcp23008_init_pins(CONFIG_OB_PIN_I2C_SDA, CONFIG_OB_PIN_I2C_SCL, out_topology);
}

esp_err_t i2c_mcp23008_init_pins(int sda_gpio, int scl_gpio, ob_mcp_topology_t *out_topology)
{
    if (s_bus_mutex == NULL) {
        s_bus_mutex = xSemaphoreCreateMutex();
        if (s_bus_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    if (s_i2c_bus == NULL) {
        i2c_master_bus_config_t bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = sda_gpio,
            .scl_io_num = scl_gpio,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_i2c_bus);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to init MCP23008 I2C bus: %s", esp_err_to_name(err));
            return err;
        }
    }

    memset(&s_topology, 0, sizeof(s_topology));
    s_topology.display_slot = -1;
    memset(s_olat_shadow, 0xFF, sizeof(s_olat_shadow));

    for (uint8_t addr = OB_MCP_ADDR_MIN; addr <= OB_MCP_ADDR_MAX; addr++) {
        esp_err_t probe = i2c_master_probe(s_i2c_bus, addr, 20);
        if (probe == ESP_OK && s_topology.mcp_count < OB_MCP_MAX_SLOTS) {
            uint8_t idx = s_topology.mcp_count;
            i2c_device_config_t dev_cfg = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = addr,
                .scl_speed_hz = 400000,
            };
            esp_err_t add_err = i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_devs[idx]);
            if (add_err != ESP_OK) {
                ESP_LOGW(TAG, "Failed adding MCP23008 at 0x%02X: %s", addr, esp_err_to_name(add_err));
                continue;
            }
            s_topology.addrs[idx] = addr;
            s_topology.mcp_count++;

            /* 1. Probe 8-bit module hardware signature with all pins as pull-up inputs. */
            uint8_t sig = 0xFF;
            ESP_ERROR_CHECK_WITHOUT_ABORT(mcp_write_reg(idx, MCP_REG_IODIR, 0xFF));
            ESP_ERROR_CHECK_WITHOUT_ABORT(mcp_write_reg(idx, MCP_REG_GPPU, 0xFF));
            vTaskDelay(pdMS_TO_TICKS(2));
            ESP_ERROR_CHECK_WITHOUT_ABORT(mcp_read_reg(idx, MCP_REG_GPIO, &sig));
            s_topology.signatures[idx] = sig;

            /* 2. Decode module type, LED revision, and configure CS output direction safely. */
            uint8_t iodir = MCP_IODIR_BAR_VAL;
            const char *mod_label = "BAR";
            if ((sig & MCP_SIG_IS_BAR_BIT) != 0) {
                s_topology.modules[idx] = OB_MCP_MOD_BAR;
                if (s_topology.bar_count < OB_MCP_MAX_SLOTS) {
                    s_topology.bar_slots[s_topology.bar_count++] = idx;
                }
                if ((sig & MCP_SIG_BAR_LED_V1_BIT) == 0) {
                    s_topology.led_v2 = true;
                    mod_label = "BAR (V2 LEDs/GRB)";
                } else {
                    mod_label = "BAR (V1 LEDs/RGB)";
                }
                iodir = MCP_IODIR_BAR_VAL;
            } else {
                s_topology.display_slot = (int8_t)idx;
                if ((sig & MCP_SIG_DISP_V2_BIT) != 0) {
                    s_topology.modules[idx] = OB_MCP_MOD_DISPLAY_V2;
                    s_topology.display_v2 = true;
                    s_topology.led_v2 = true;
                    mod_label = "DISPLAY V2 (INVON, 8 LEDs, GRB)";
                } else {
                    s_topology.modules[idx] = OB_MCP_MOD_DISPLAY_V1;
                    mod_label = "DISPLAY V1";
                }
                iodir = MCP_IODIR_DISPLAY_VAL;
            }

            /* 3. Set OLAT=0xFF first so CS lines deselect cleanly when IODIR switches to output. */
            ESP_ERROR_CHECK_WITHOUT_ABORT(mcp_write_reg(idx, MCP_REG_OLAT, s_olat_shadow[idx]));
            ESP_ERROR_CHECK_WITHOUT_ABORT(mcp_write_reg(idx, MCP_REG_IODIR, iodir));
            ESP_ERROR_CHECK_WITHOUT_ABORT(mcp_write_reg(idx, MCP_REG_GPPU, MCP_GPPU_VAL));

            ESP_LOGI(TAG, "Detected MCP23008 slot %u at 0x%02X sig=0x%02X -> %s",
                     idx, addr, sig, mod_label);
        }
    }

    ESP_LOGI(TAG, "MCP23008 topology: mcp_count=%u display_slot=%d bar_count=%u display_v2=%d led_v2=%d (%s)",
             s_topology.mcp_count, (int)s_topology.display_slot, s_topology.bar_count,
             s_topology.display_v2 ? 1 : 0, s_topology.led_v2 ? 1 : 0,
             s_topology.led_v2 ? "GRB" : "RGB");

    if (out_topology != NULL) {
        *out_topology = s_topology;
    }
    return ESP_OK;
}

ob_mcp_topology_t i2c_mcp23008_get_topology(void)
{
    return s_topology;
}

uint8_t i2c_mcp23008_slot_to_logical(uint8_t slot_idx)
{
    if (s_topology.display_slot >= 0 && slot_idx == (uint8_t)s_topology.display_slot) {
        return 0;
    }
    for (uint8_t i = 0; i < s_topology.bar_count; i++) {
        if (s_topology.bar_slots[i] == slot_idx) {
            return (uint8_t)(i + 1U);
        }
    }
    return slot_idx;
}

SemaphoreHandle_t i2c_mcp23008_get_mutex(void)
{
    return s_bus_mutex;
}

bool i2c_mcp23008_acquire_bus(TickType_t timeout_ticks)
{
    if (s_bus_mutex == NULL) {
        return false;
    }
    return xSemaphoreTake(s_bus_mutex, timeout_ticks) == pdTRUE;
}

void i2c_mcp23008_release_bus(void)
{
    if (s_bus_mutex != NULL) {
        xSemaphoreGive(s_bus_mutex);
    }
}

esp_err_t i2c_mcp23008_set_cs_unlocked(uint8_t slot_idx, uint8_t cs_mask, bool active_selected)
{
    if (slot_idx >= s_topology.mcp_count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (active_selected) {
        s_olat_shadow[slot_idx] &= (uint8_t)(~cs_mask);
    } else {
        s_olat_shadow[slot_idx] |= cs_mask;
    }
    return mcp_write_reg(slot_idx, MCP_REG_OLAT, s_olat_shadow[slot_idx]);
}

uint8_t i2c_mcp23008_get_olat_shadow(uint8_t slot_idx)
{
    if (slot_idx >= OB_MCP_MAX_SLOTS) {
        return 0xFF;
    }
    return s_olat_shadow[slot_idx];
}

static void emit_gesture(uint8_t slot_idx, ob_btn_side_t side, ob_btn_gesture_t gesture)
{
    if (s_hooks.on_event != NULL) {
        s_hooks.on_event(slot_idx, side, gesture, s_hooks.user_ctx);
    }
}

static void step_button_fsm(uint8_t slot_idx, ob_btn_side_t side, bool raw_pressed, int64_t now_ms)
{
    btn_fsm_t *fsm = &s_btn_fsm[slot_idx][side];
    uint8_t sample = raw_pressed ? 1 : 0;

    if (sample == fsm->raw_sample) {
        if (fsm->stable_count < DEBOUNCE_SAMPLES) {
            fsm->stable_count++;
        }
    } else {
        fsm->raw_sample = sample;
        fsm->stable_count = 1;
    }

    if (fsm->stable_count >= DEBOUNCE_SAMPLES) {
        bool next_pressed = (fsm->raw_sample == 1);
        if (next_pressed && !fsm->debounced_pressed) {
            /* Press edge */
            fsm->debounced_pressed = true;
            fsm->long_fired = false;
            fsm->press_start_ms = now_ms;
            fsm->consumed_on_wake = (s_hooks.on_wake_guard != NULL)
                                    && s_hooks.on_wake_guard(s_hooks.user_ctx);
        } else if (!next_pressed && fsm->debounced_pressed) {
            /* Release edge */
            fsm->debounced_pressed = false;
            if (fsm->consumed_on_wake || fsm->long_fired) {
                fsm->consumed_on_wake = false;
                fsm->long_fired = false;
                fsm->waiting_double = false;
            } else {
                bool double_bound = (s_hooks.has_double_binding != NULL)
                                    && s_hooks.has_double_binding(slot_idx, side, s_hooks.user_ctx);
                if (!double_bound) {
                    /* Zero-lag short press: skip 250 ms double-tap wait when double is unbound. */
                    emit_gesture(slot_idx, side, OB_BTN_GESTURE_SHORT);
                } else if (fsm->waiting_double && (now_ms - fsm->first_release_ms) <= DOUBLE_TAP_WINDOW_MS) {
                    fsm->waiting_double = false;
                    emit_gesture(slot_idx, side, OB_BTN_GESTURE_DOUBLE);
                } else {
                    fsm->waiting_double = true;
                    fsm->first_release_ms = now_ms;
                }
            }
        }
    }

    if (fsm->debounced_pressed && !fsm->consumed_on_wake && !fsm->long_fired) {
        if ((now_ms - fsm->press_start_ms) >= LONG_PRESS_MS) {
            fsm->long_fired = true;
            fsm->waiting_double = false;
            emit_gesture(slot_idx, side, OB_BTN_GESTURE_LONG);
        }
    }

    if (fsm->waiting_double && !fsm->debounced_pressed) {
        if ((now_ms - fsm->first_release_ms) > DOUBLE_TAP_WINDOW_MS) {
            fsm->waiting_double = false;
            emit_gesture(slot_idx, side, OB_BTN_GESTURE_SHORT);
        }
    }
}

static void button_poller_task(void *arg)
{
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(POLL_PERIOD_MS);
    uint8_t prev_gpio[OB_MCP_MAX_SLOTS] = {0};
    bool has_prev[OB_MCP_MAX_SLOTS] = {false};
    int64_t last_err_log_ms[OB_MCP_MAX_SLOTS] = {0};
    uint32_t err_suppressed[OB_MCP_MAX_SLOTS] = {0};

    while (1) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        for (uint8_t slot = 0; slot < s_topology.mcp_count; slot++) {
            uint8_t gpio_val = 0xFF;
            if (i2c_mcp23008_acquire_bus(pdMS_TO_TICKS(10))) {
                esp_err_t err = mcp_read_reg(slot, MCP_REG_GPIO, &gpio_val);
                i2c_mcp23008_release_bus();
                if (err != ESP_OK) {
                    if (last_err_log_ms[slot] == 0 || (now_ms - last_err_log_ms[slot]) >= 2000) {
                        ESP_LOGW(TAG, "MCP23008 slot %u (0x%02X) GPIO read failed: %s (suppressed=%lu)",
                                 slot, s_topology.addrs[slot], esp_err_to_name(err),
                                 (unsigned long)err_suppressed[slot]);
                        last_err_log_ms[slot] = now_ms;
                        err_suppressed[slot] = 0;
                    } else {
                        err_suppressed[slot]++;
                    }
                    continue;
                }
            } else {
                continue;
            }

            /* Active-low buttons on Pin 6 (0x40) and Pin 2 (0x04) */
            bool left_pressed = (gpio_val & OB_MCP_BTN_LEFT) == 0;
            bool right_pressed = (gpio_val & OB_MCP_BTN_RIGHT) == 0;
            if (!has_prev[slot]) {
                prev_gpio[slot] = gpio_val;
                has_prev[slot] = true;
                ESP_LOGI(TAG, "MCP23008 slot %u (0x%02X) initial GPIO=0x%02X (L=%d R=%d)",
                         slot, s_topology.addrs[slot], gpio_val, left_pressed ? 1 : 0, right_pressed ? 1 : 0);
            } else if (gpio_val != prev_gpio[slot]) {
                ESP_LOGI(TAG, "MCP23008 slot %u (0x%02X) GPIO changed: 0x%02X -> 0x%02X (L=%d R=%d)",
                         slot, s_topology.addrs[slot], prev_gpio[slot], gpio_val,
                         left_pressed ? 1 : 0, right_pressed ? 1 : 0);
                prev_gpio[slot] = gpio_val;
            }
            step_button_fsm(slot, OB_BTN_SIDE_LEFT, left_pressed, now_ms);
            step_button_fsm(slot, OB_BTN_SIDE_RIGHT, right_pressed, now_ms);
        }
        vTaskDelayUntil(&last_wake, period);
    }
}

esp_err_t i2c_mcp23008_start_button_poller(const ob_mcp_button_hooks_t *hooks)
{
    if (hooks != NULL) {
        s_hooks = *hooks;
    }
    memset(s_btn_fsm, 0, sizeof(s_btn_fsm));
    BaseType_t ok = xTaskCreatePinnedToCore(
        button_poller_task,
        "ob_btn_poll",
        4096,
        NULL,
        6,
        NULL,
        0 /* Core 0: Real-time I/O */
    );
    return (ok == pdPASS) ? ESP_OK : ESP_ERR_NO_MEM;
}
