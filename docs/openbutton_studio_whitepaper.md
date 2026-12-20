---
title: "OpenButton & OpenButton Studio: Architectural White Paper & System Specification"
project: "OpenButton"
addon: "OpenButton Studio"
version: "1.2.0"
status: "Verified V2 Hardware Pinout + Typography + Media Player Spec"
target_hardware:
  - "OpenButton V1 (ESP32-S3, No PSRAM, SPI CLK=36/MOSI=35/DC=37, MCP I2C=47/48)"
  - "OpenButton V2 (ESP32-S3, Octal PSRAM, SPI CLK=6/MOSI=5/DC=7, MCP I2C=1/2)"
target_platform: "Home Assistant OS / Supervised Add-on (Proxmox VM or Standalone Docker)"
---

# OpenButton & OpenButton Studio: Architectural White Paper & System Specification

## 1. Executive Problem Statement & Design Goals

ESPHome provides rapid initial bring-up for ESP32 hardware, but using it as a rich multi-display UI framework introduces severe operational friction: every layout adjustment, font tweak, icon addition, or graph threshold change requires recompiling C++ firmware and reflashing the microcontroller.

**OpenButton** eliminates compile-and-flash iteration cycles by splitting the system into two decoupled tiers:

1. **Static Hardware-Driver Firmware (ESP32-S3):** Flashed once per board revision (`openbutton-v1.bin` or `openbutton-v2.bin`). It auto-discovers attached bar modules at boot, manages shared SPI/I2C bus arbitration, renders hardware-accelerated LVGL 9 primitives, caches assets in LittleFS flash, and handles local tactile feedback.
2. **Dynamic UI Orchestrator & Visual Configurator (`OpenButton Studio` Home Assistant Add-on):** Runs inside Home Assistant. It mirrors Home Assistant entity states in RAM, executes sandboxed Python scripts for complex graphs and custom canvas drawings, rasterizes icons and **live media player album art** on demand, bridges native entities via MQTT Discovery, and hosts a browser-based visual editor via Home Assistant Ingress.

---

## 2. Verified Hardware Reference & V1 vs. V2 Revision Matrix

### Critical V1 vs. V2 Pin Mapping (Verified from Working V2 Config)

| Subsystem | OpenButton V1 (`sdkconfig.defaults.v1`) | OpenButton V2 (`sdkconfig.defaults.v2`) | Engineering Rationale |
| :--- | :--- | :--- | :--- |
| **PSRAM** | None (`512 KB` internal SRAM only) | **Octal PSRAM (`8 MB`)** | `GPIO35–37` are reserved internally for Octal PSRAM on V2 modules. |
| **SPI `CLK` / `MOSI` / `DC`** | `CLK=36`, `MOSI=35`, `DC=37` | **`CLK=6`, `MOSI=5`, `DC=7`** | **Critical:** Using `GPIO35/36` on V2 prevents SPI signals from reaching the LCDs. |
| **SPI Dummy `CS`** | `GPIO38` (unconnected) | `GPIO38` (unconnected) | Real display chip-selects are toggled via MCP23008 `OLAT`. |
| **MCP23008 I2C Bus (Buttons & CS)** | `SDA=GPIO47`, `SCL=GPIO48` (`400 kHz`) | **`SDA=GPIO1`, `SCL=GPIO2` (`400 kHz`)** | Swapped between V1 and V2 PCB revisions. |
| **STS35 Temp I2C Bus (`0x4A`)** | `SDA=GPIO1`, `SCL=GPIO2` | **`SDA=GPIO47`, `SCL=GPIO48`** | Swapped between V1 and V2 PCB revisions. |
| **Main Display (`320×240` ILI9341)** | RGB, `rotation=180°` | RGB, **`rotation=180°`**, `invert=false` | Mounted inverted in the top housing. |
| **Bar Displays (`160×80` ST7735S)** | BGR, `offset_width=24` | BGR, **`offset_width=24`**, `invert=false` | Left screen: **`rotation=270°`**; Right screen: **`rotation=90°`**. |
| **Backlights (LEDC PWM, `500 Hz`)** | `GPIO3` (Main), `GPIO46` (Bars) | `GPIO3` (Main, `max=1.0`), `GPIO46` (Bars, **`max=0.6`**) | **Inverted PWM (`inverted: true`)** on both channels. |
| **WS2812 NeoPixels** | `GPIO4`, `13` LEDs (`RGB`) | `GPIO4`, `13` LEDs (`RGB`) | Driven via ESP32 RMT peripheral (`0–11` for 3 bars front/back + `12` status). |

### Physical Slot Addressing (`0x20`–`0x23`)
The modular backplate assigns MCP23008 addresses bottom-up:
* **1-Bar:** `main @ 0x22`, `bar1 @ 0x23` (2 MCPs)
* **2-Bar:** `main @ 0x21`, `bar1 @ 0x22`, `bar2 @ 0x23` (3 MCPs)
* **3-Bar:** `main @ 0x20`, `bar1 @ 0x21`, `bar2 @ 0x22`, `bar3 @ 0x23` (4 MCPs)

Each MCP23008 uses `Pin 5` (`0x20`) = Main/Left CS, `Pin 1` (`0x02`) = Right CS, `Pin 6` (`0x40`) = Left Button, `Pin 2` (`0x04`) = Right Button (`IODIR=0xDD`, `GPPU=0x44`, `OLAT=0x0A`).

---

## 3. System Topology & Asymmetric Communication

```text
┌──────────────────┐   MQTT (QoS 1, LWT, Button Events, STS35)   ┌───────────────────────┐
│                  │ ──────────────────────────────────────────▶ │   Mosquitto Broker    │
│ OpenButton ESP32 │                                             │  (HA MQTT Discovery)  │
│   (V1 or V2)     │ ◀───────── LAN WebSocket (:28098) ────────┐ └───────────┬───────────┘
│                  │   (ui.config, ui.patch, OBIC icons/cover) │             │
└──────────────────┘                                           │     Supervisor WS &     │
                                                               │     MQTT Subscription   │
                                                               │             ▼           │
                                                               │ ┌───────────────────────┐
                                                               └─│ OpenButton Studio     │
                                                                 │ (Ingress UI :28099)   │
                                                                 └───────────────────────┘
```

---

## 4. ESP32-S3 Firmware Architecture (ESP-IDF v5.x + LVGL 9)

### Dual-Core FreeRTOS Task Allocation
* **Core 0:** `10 ms` MCP23008 button poller, Wi-Fi/LwIP, `esp_websocket_client` (`:28098`), `esp-mqtt`, STS35 (`60 s`), WS2812 RMT animations.
* **Core 1:** `lv_timer_handler()`, 1-second RTC clock timer, FreeRTOS UI Patch Queue consumer, LittleFS (`/fs/config.json`, `/fs/icons/*.bin`).

### Embedded Typography (`font`, `size`, `color`)
Every text-bearing element (`stat_block` label/value/unit, `clock`, `bar` label/sub, `media_player`) supports independent **`font`**, **`size`**, and **`color`** (hex string `"#FFFFFF"`):
* **`montserrat`** (bpp 8): sizes `14`, `16`, `18`, `24`, `28` (range `0x20-0x7E, 0xB0, 0x20AC` for `°` and `€`).
* **`7segment`** (bpp 4): sizes `24`, `64` (optional clock/date styling).

### Shared SPI & MCP23008 Chip-Select Arbitration
* Guard all I2C expander transactions with `i2c_bus_mutex` and an in-memory `olat_shadow[4]` initialized to `0xFF`.
* Pull target CS bit LOW (`0`), set `DC` (`GPIO37` on V1, `GPIO7` on V2), run SPI DMA transfer, return CS bit HIGH (`1`), and release mutex.
* **Software Reset Sequence:** No hardware `RST` pin exists; issue `SWRESET` (`0x01` + `150 ms` delay), `SLPOUT` (`0x11` + `120 ms` delay), and `DISPON` (`0x29`) individually per display CS at boot.

---

## 5. Protocol & JSON Widget Schemas

### Binary Asset Frames (`OBIC` — Icons & Live Album Art)
Binary WebSocket frames (`opcode 0x02`) use a fixed 41-byte header:
* `4B` Magic: `"OBIC"`
* `32B` Null-padded `asset_id` (e.g., `"mdi_solar_power_48"` or `"media_cover_active"`)
* `uint16` `width`, `uint16` `height`
* `uint8` `format`: `0x01` = LVGL `A8` alpha mask (tintable with hex `color`), `0x02` = LVGL `RGB565` (full-color album art).

For **Media Player album art**, the Add-on fetches the `entity_picture` URL (handling HTTPS Spotify URLs and local HA paths), resizes it via Pillow to `120×120` `RGB565`, and streams it as an `OBIC` frame with `asset_id: "media_cover_active"`—eliminating HTTPS/TLS overhead on the ESP32.

### Typography-Enabled `stat_block` Schema
```json
{
  "id": "w_outside_temp",
  "type": "stat_block",
  "align": "top_mid",
  "x": 0,
  "y": 2,
  "label": { "text": "Outside", "font": "montserrat", "size": 16, "color": "#FF7F00" },
  "value": { "text": "12.4", "font": "montserrat", "size": 28, "color": "#FFFFFF" },
  "unit":  { "text": "°C",   "font": "montserrat", "size": 16, "color": "#A6A6A6" }
}
```

### `media_player` Widget Schema
Supports state icon mapping (`playing`, `paused`, `idle`, `off`, `buffering`), live album art (`OBIC`), album/artist/title lines with custom `font`/`size`/`color`, and matching bar button bindings (`playpause`, `prev`, `next`, `volume_down`, `volume_up`, `power`):

```json
{
  "id": "media_livingroom",
  "type": "media_player",
  "entity_id": "media_player.living_room_speaker",
  "align": "top_left",
  "x": 20,
  "y": 125,
  "show_cover": true,
  "cover_size": 120,
  "icon_color": "#FF7F00",
  "text_font": "montserrat",
  "text_size": 18,
  "text_color": "#FFFFFF"
}
```

*(Matching Add-on bar button action types: `"media_play_pause"`, `"media_next"`, `"media_prev"`, `"media_vol_up"`, `"media_vol_down"`, `"media_toggle"`.)*

### Canonical `ui.config` Envelope & Bar Rotation
Both `global` and `pages[]` share `main`, `bars`, `buttons`, and `leds`:
* `global.main.widgets` render on `lv_layer_top()`.
* `bars`: `page.bars[slot] ?? global.bars[slot]` (`null` blanks a global slot).
* `buttons`: `page.buttons[btn][action] ?? global.buttons[btn][action]`.
* `leds`: `page.leds[n] ?? global.leds[n]`.

---

## 6. Home Assistant Add-on ("OpenButton Studio")

* **Port `28099`:** Ingress UI & REST API (restricted to `172.30.32.2`, Vite `base: "./"`).
* **Port `28098`:** Authenticated LAN WebSocket (`/ws` with `ws_token`), HTTP OTA binaries (`/firmware/*.bin`), and mDNS (`_openbutton._tcp.local`).
* **Media Cover Pipeline (`app/icons.py`):** Subscribes to `entity_picture` changes for configured `media_player` widgets, downloads the image asynchronously with `httpx`, center-crops/resizes to `cover_size × cover_size` (`120×120` max), converts to byte-swapped `RGB565`, and pushes an `OBIC` frame to any device viewing that page.
* **Sandboxed Python Runner (`app/runner.py`):** Executes custom widget scripts (`elecgraph`, `battery`, `regen15min`, `pollen`) using `RestrictedPython` (`500 ms` timeout) and emits hash-diffed `ui.patch` frames.

---

## 7. Build & Verification Checklist

```bash
cd firmware

# OpenButton V2 (Octal PSRAM, SPI CLK=6/MOSI=5/DC=7, MCP I2C=1/2)
idf.py -B build_v2 -D SDKCONFIG="build_v2/sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v2" set-target esp32s3 build
idf.py -B build_v2 merge-bin -o openbutton-v2.bin

# OpenButton V1 (No PSRAM, SPI CLK=36/MOSI=35/DC=37, MCP I2C=47/48)
idf.py -B build_v1 -D SDKCONFIG="build_v1/sdkconfig" -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v1" set-target esp32s3 build
idf.py -B build_v1 merge-bin -o openbutton-v1.bin
```