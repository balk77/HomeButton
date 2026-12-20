# OpenButton Studio

Visual UI orchestrator, MQTT Discovery bridge, USB firmware flasher, and LAN WebSocket/OTA server for **OpenButton** ESP32-S3 smart wall-switch panels.

## Prerequisites

- A running **Mosquitto broker** add-on (or external MQTT broker configured in Studio Settings).
- Port **`28098/tcp`** reachable from your LAN so OpenButton devices can connect over WebSocket and download OTA firmware updates.

## Getting Started

1. Start **OpenButton Studio** and open it from the Home Assistant sidebar (**OpenButton Studio**).
2. Open the **USB Flash & Provision** tab in a Chromium-based browser (Chrome or Edge, required for Web Serial).
3. Select your exact hardware revision:
   - **OpenButton V1** — No PSRAM (`DC=GPIO37`)
   - **OpenButton V2** — Octal PSRAM (`DC=GPIO7`)

   > **Important:** Always match the firmware image to your board revision. Flashing a V1 image onto a V2 board toggles `GPIO37` and interferes with the Octal PSRAM bus.
4. Click **Flash Firmware** (prebuilt V1 and V2 binaries are bundled inside the add-on—no local compilation required).
5. Enter your Wi-Fi credentials and Studio host/port (`<HA-IP>:28098`), then click **Send Provisioning** over USB.
6. Once the device connects to Studio, click **Adopt** (if not auto-registered) and start designing pages on the visual canvas.

## Ports

- **`28099/tcp`** — Home Assistant Ingress UI and REST API (internal, Supervisor-only).
- **`28098/tcp`** — Authenticated LAN WebSocket (`/ws`) and OTA firmware endpoint (`/firmware/*.bin`), advertised via mDNS (`_openbutton._tcp.local`).

## Updating Device Firmware (OTA)

Once a device is online in Studio, trigger wireless updates directly from the Studio UI—the add-on serves the matching V1 or V2 firmware binary over LAN port `28098` with SHA-256 verification.
