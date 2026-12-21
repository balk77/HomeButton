# Changelog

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
