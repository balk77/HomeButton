# OpenButton Studio

Visual UI orchestrator, MQTT Discovery bridge, USB firmware flasher, and LAN WebSocket/OTA server for **OpenButton** ESP32-S3 smart wall-switch panels.

## Prerequisites

- A running **Mosquitto broker** add-on (auto-detected) or an external MQTT broker configured in Studio **Settings**.
- Port **`28098/tcp`** reachable from your LAN so OpenButton devices can connect over WebSocket and download OTA firmware updates.

## Getting Started

1. Start **OpenButton Studio** and open it from the Home Assistant sidebar (**OpenButton Studio**).
2. Open the **USB Flash & Provision** tab in a Chromium-based browser (Chrome or Edge, required for Web Serial over HTTPS).
3. Select your exact hardware revision:
   - **OpenButton V1** — No PSRAM (`DC=GPIO37`)
   - **OpenButton V2** — Octal PSRAM (`DC=GPIO7`)

   > **Important:** Always match the firmware image to your board revision. Flashing a V1 image onto a V2 board toggles `GPIO37` and interferes with the Octal PSRAM bus.
4. Click **Flash via USB** (prebuilt V1 and V2 binaries are bundled inside the add-on—no local compilation required).
5. Enter your Wi-Fi credentials and verify the auto-detected Studio WebSocket URL (`ws://<HA-LAN-IP>:28098/ws`), then click **Send Provision** over USB.
6. Once the device connects to Studio, click **Adopt** (if not auto-registered) and start designing pages on the visual canvas.

## Flashing Without HTTPS (Fallback for Local HTTP-Only Home Assistant)

Chrome and Edge require HTTPS (`window.isSecureContext`) for the in-app Web Serial flasher. If you access Home Assistant over plain `http://`, flash the prebuilt merged binary from [GitHub Releases](https://github.com/balk77/OpenButton/releases/latest) using either option below:

### Option A: Browser Flasher via [web.esphome.io](https://web.esphome.io)

1. Download **`openbutton-v2.bin`** (for V2 Octal-PSRAM boards) or **`openbutton-v1.bin`** (for V1 no-PSRAM boards) from the latest [GitHub Release](https://github.com/balk77/OpenButton/releases/latest).
2. Open [https://web.esphome.io](https://web.esphome.io) in Chrome or Edge, click **Connect**, choose **Install**, select your downloaded `.bin` file, and flash to offset **`0x0`**.

### Option B: 2-Command CLI Flash (`esptool`)

```bash
pip install esptool
esptool.py --chip esp32s3 write_flash 0x0 openbutton-v2.bin   # or openbutton-v1.bin for V1
```

After flashing, send your Wi-Fi and Studio credentials as a single JSON line at `115200` baud over USB serial (copy the exact JSON payload with your `ws_token` directly from the **USB Flash & Provision** tab in Studio).

## Ports

- **`28099/tcp`** — Home Assistant Ingress UI and REST API (internal, Supervisor-only).
- **`28098/tcp`** — Authenticated LAN WebSocket (`/ws`) and OTA firmware endpoint (`/firmware/*.bin`). Always configure the Home Assistant host's LAN IP (`ws://<HA-LAN-IP>:28098/ws`) when provisioning devices.

## Updating Device Firmware (OTA)

Once a device is online in Studio, trigger wireless updates directly from the Studio UI—the add-on serves the matching V1 or V2 firmware binary over LAN port `28098` with SHA-256 verification.
