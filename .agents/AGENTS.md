# OpenButton & OpenButton Studio — Workspace Rules

Follow the full system specification in @docs/openbutton_studio_whitepaper.md (v1.2) as the single source of truth for hardware pins, protocols, schemas, and architecture.

## 1. Non-Negotiable Hardware & Naming Invariants
- **Project Naming:** Never reference "Button+" or "buttonplus" anywhere in code, comments, MQTT topics, mDNS services, or UI text. Always use `OpenButton`, `openbutton`, and `OpenButton Studio`.
- **No Runtime GPIO37 Probing:** Never probe or toggle `GPIO37` at runtime. Toggling `GPIO37` on an Octal-PSRAM V2 board corrupts the PSRAM bus. Board variants (`V1` vs `V2`) must be selected strictly via compile-time Kconfig profiles (`sdkconfig.defaults.v1` and `sdkconfig.defaults.v2`).
- **Verified Revision-Specific Pin & Bus Mapping:**
  - **OpenButton V1 (No PSRAM):**
    - Shared SPI: `CLK=GPIO36`, `MOSI=GPIO35`, `DC=GPIO37`, Dummy `CS=GPIO38`.
    - MCP23008 I2C (`0x20`–`0x23`, `400 kHz`): `SDA=GPIO47`, `SCL=GPIO48`.
    - STS35 Temp I2C (`0x4A`): `SDA=GPIO1`, `SCL=GPIO2`.
  - **OpenButton V2 (Octal PSRAM):**
    - Shared SPI: `CLK=GPIO6`, `MOSI=GPIO5`, `DC=GPIO7`, Dummy `CS=GPIO38`.
    - MCP23008 I2C (`0x20`–`0x23`, `400 kHz`): `SDA=GPIO1`, `SCL=GPIO2`.
    - STS35 Temp I2C (`0x4A`): `SDA=GPIO47`, `SCL=GPIO48`.
  - **Shared Across V1 & V2:**
    - **MCP23008 Addressing:** Bottom-up `0x20`–`0x23` (`main` is the lowest responding address; `bar_count = detected_mcps - 1`). Guard all transactions with `i2c_bus_mutex` and `olat_shadow[4]` initialized to `0xFF`.
    - **WS2812 LEDs:** 13 NeoPixels (`RGB`) on `GPIO4` via RMT (`0–11` bars front/back + `12` status).
    - **Backlights (LEDC PWM, `500 Hz`, `inverted: true`):** `GPIO3` (Main `320x240` ILI9341, `max_power=1.0`), `GPIO46` (Bars `160x80` ST7735S, `max_power=0.6`).
- **Display Initialization & Orientation:**
  - Displays have no hardware `RST` pin. Always issue `SWRESET` (`0x01` + `150 ms` delay) per display CS before `SLPOUT` (`0x11` + `120 ms` delay) and `DISPON` (`0x29`).
  - **Main Display (`320x240` ILI9341):** RGB, `invert_colors=false`, `rotation=180°`.
  - **Bar Displays (`160x80` ST7735S):** BGR, `offset_width=24`, `invert_colors=false`; Left bar `rotation=270°`, Right bar `rotation=90°`.
- **V1 SRAM Budget:** Keep active per-page icon + canvas SRAM usage under `80 KB` on V1. Load only the active page's icons from LittleFS on V1; preload all cached icons into PSRAM on V2.

## 2. Architecture, Typography & Protocol Standards
- **Dual-Core FreeRTOS Split (ESP32-S3):** Pin I2C polling (`10 ms`), Wi-Fi, WebSocket (`:28098`), and `esp-mqtt` to **Core 0**. Pin LVGL 9 rendering, shared DMA SPI flushing, and LittleFS access to **Core 1**. Never invoke LVGL APIs directly from Core 0 network tasks—use a FreeRTOS UI queue.
- **Zero-Lag Gesture State Machine:** Only wait for a `250 ms` double-tap window on button release if `"double"` is bound on that button in either `active_page.buttons` or `global.buttons`; otherwise emit `"short"` immediately on release.
- **Unified Layer Resolution:** `global` and `pages[]` must share identical schema keys (`main`, `bars`, `buttons`, `leds`):
  - `main.widgets`: Additive (`global` renders on `lv_layer_top()`).
  - `bars`: Slot override (`page.bars[slot] ?? global.bars[slot]`, `null` explicitly blanks a global slot).
  - `buttons`: Per-action fallback (`page.buttons[btn][action] ?? global.buttons[btn][action]`).
  - `leds`: Index merge (`page.leds[n] ?? global.leds[n]`).
- **Per-Element Typography (`font`, `size`, `color`):** Support explicit `font` family, `size`, and hex `color` on all text widgets (`stat_block` label/value/unit, `clock`, `bar`, `media_player`):
  - `montserrat` (bpp 8): sizes `14`, `16`, `18`, `24`, `28` (glyph range `0x20-0x7E,0xB0,0x20AC` for `°` and `€`).
  - `7segment` (bpp 4): sizes `24`, `64`.
- **Binary Asset Frames (`OBIC`):** Pack binary WebSocket frames (`opcode 0x02`) with the 41-byte `OBIC` header (`4B` `"OBIC"`, `32B` null-padded `asset_id`, `uint16` width, `uint16` height, `uint8` format `0x01=A8` / `0x02=RGB565`).
- **Media Player Widget:** Stream album art server-side from the Add-on (`entity_picture` resized via Pillow to `120x120` byte-swapped `RGB565`) as `OBIC` frames (`asset_id: "media_cover_active"`) over `:28098/ws`—never perform direct HTTPS image fetches on the ESP32.
- **Add-on Dual-Port Split:** Port `28099` serves Ingress UI/API exclusively to `172.30.32.2` (built with `base: "./"`). Port `28098` serves authenticated (`ws_token`) device WebSockets and OTA firmware binaries over LAN.

## 3. Build & Verification Workflow
- **Isolated Kconfig Builds:** Keep `Kconfig.projbuild` inside `firmware/main/` (never at `firmware/` root) and always pass `-D SDKCONFIG="build_v1/sdkconfig"` or `-D SDKCONFIG="build_v2/sdkconfig"` to `idf.py` so V1 and V2 configs never overwrite each other.
- **Edit-First Discipline:** Do not run `idf.py`, `npm`, or `pytest` loops unless explicitly requested; when asked to verify, run only the relevant command.
- **No Unprompted SSH to `blue`:** Never connect to host `blue` over SSH, `scp`, or `rsync` without explicitly asking the user for permission first.