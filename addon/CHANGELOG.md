# Changelog

## 0.3.0

- **Near-instant Save & Push + visual sync indicator:** HomeButton Studio now tracks per-device cached icons and skips unchanged media covers on push, sends a lightweight `ui.sync_start` notification, and the ESP32-S3 displays a `6×6` status dot at the bottom-left (25% width) — orange while receiving/applying config, turning green for 3 seconds on completion without waking the display.
- **Display throughput & near-instant cold boot:** Parallelized `SWRESET` / `SLPOUT` display initialization across main and bar panels (~1.6 s faster boot on 3-bar units), upgraded main ILI9341 SPI clock to `40 MHz` (keeping ST7735S bars at `26 MHz`), released the MCP23008 I2C mutex during SPI DMA transfers, enabled double-buffered async DMA on V2, and skipped redundant clock/bar/widget redraws on unchanged values.
- **Firmware efficiency, storage & size optimizations:** Enabled `-O2` compiler optimization (`CONFIG_COMPILER_OPTIMIZATION_PERF`), eliminated 10 Hz idle polling in `serial_provision` and GPIO9 config button tasks, downgraded noisy per-chunk WebSocket logs to `DEBUG`, staged transient `media_cover_*` frames in PSRAM on V2 (skipping LittleFS writes and off-page redraws), switched LittleFS saves to atomic `rename()`, upgraded OTA HTTP downloads to a 4 KB heap buffer, and pruned unused LVGL widgets, examples, color formats, and duplicate fonts (~228 KB smaller firmware).
- **Sharper Battery Card arrows:** Updated the built-in Home Assistant Battery script generator with crisp color-coded `fill_rect` charging/discharging arrows.

## 0.2.0

- Rename project, Home Assistant add-on, MQTT topics, mDNS service (`_homebutton._tcp`), GHCR images, and firmware binaries to **HomeButton** and **HomeButton Studio**.
- Preserve ESP32 NVS provisioning namespace (`"openbutton"`) for seamless OTA credential continuity from earlier firmware releases.
- Add `active` visibility/enable toggles for main widgets, bar slots, and button actions, plus in-RAM widget patch persistence across page switches.

## 0.1.1

- Publish prebuilt multi-arch (`amd64` and `aarch64`) Docker images on GHCR via GitHub Actions and auto-attach V1/V2 firmware binaries to GitHub Releases.
- Switch Home Assistant MQTT service requirement from `mqtt:need` to `mqtt:want` so external MQTT brokers are supported without installing the Mosquitto add-on.
- Auto-detect the Home Assistant host's LAN IPv4 address via Supervisor `/network/info` to pre-fill the WebSocket URL during USB provisioning.
- Migrate s6-overlay user bundle to `/etc/s6-overlay/user-bundles.d` to eliminate startup deprecation warnings.
- Add `addon/icon.png`, `addon/logo.png`, README screenshots, updated LittleFS caching docs, and HTTP-only fallback flashing instructions (`web.esphome.io` / `esptool`) in `DOCS.md`.

## 0.1.0

- Initial public release of HomeButton Studio and HomeButton ESP32-S3 firmware (V1 and V2).
- Dual-port add-on architecture (`:28099` Ingress UI, `:28098` authenticated LAN WebSocket/OTA + mDNS).
- Visual hardware canvas with Global + per-page layer resolution, live Home Assistant entity/template previews, per-element typography (`montserrat`, `7segment`), and media player album art streaming (`OBIC`).
- Bundled prebuilt ESP32-S3 V1 and V2 firmware binaries for USB Web Serial flashing and LAN OTA updates.
- Home Assistant MQTT Discovery bridge and direct WebSocket button event actions.
