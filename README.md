# OpenButton & OpenButton Studio

Open-source alternative firmware (`OpenButton`) and **Home Assistant Add-on** (`OpenButton Studio`) for [Button+™](https://button.plus) devices.

## Features

- **Visual Layout Studio (Home Assistant Ingress):** Drag-and-drop canvas with live Home Assistant entity and Jinja2 template previews.
- **Unified Layer System:** Global and per-page screens, short/long/double button bindings and LED rules.
- **Zero-Lag Gestures:** Emits `short` button press immediately on release unless `double` is actually bound on that button.
- **Rich Widgets & Typography:** Several widgets available, including `media player` with server-side album art resizing
- **Turnkey USB Flashing & LAN OTA:** Prebuilt V1 and V2 firmware binaries are bundled.
- **Home Assistant Native Integration:** Automatic MQTT Discovery entities (temperature, brightness/dimming controls, active page select, button events) plus direct WebSocket action execution.
- **Instant Cold-Boot via LittleFS Cache:** OpenButton Studio is the single source of truth for layouts, entity subscriptions, and media/icon rendering, pushing compiled updates over LAN WebSocket. The device caches the active `config.json` and rendered icons in LittleFS flash so screens render immediately on boot before Wi-Fi reconnects, while keeping all heavy logic in the Home Assistant App.

## Screenshots

### Visual Layout Studio
![OpenButton Studio Visual Designer](docs/ob-designer.png)

### USB Flasher & OTA Provisioning
![OpenButton Studio USB Flash & Provision](docs/ob-flasher.png)

## Disclaimer
This software is fully written with AI but extensively tested by a human on a V1 device and V1 PCB and on a V2 PCB with V1 display and buttons (3 bars). It is not tested on the V2 display hence may lack some functionality.

## Hardware Revisions (V1 vs V2)

OpenButton supports two compile-time hardware profiles—**always flash the image matching your board**:

| Revision | PSRAM | Shared SPI (`CLK / MOSI / DC`) | MCP23008 I2C (`SDA / SCL`) | STS35 I2C (`SDA / SCL`) |
| --- | --- | --- | --- | --- |
| **OpenButton V1** | None (Internal SRAM) | `GPIO36 / GPIO35 / GPIO37` | `GPIO47 / GPIO48` | `GPIO1 / GPIO2` |
| **OpenButton V2** | Octal PSRAM | `GPIO6 / GPIO5 / GPIO7` | `GPIO1 / GPIO2` | `GPIO47 / GPIO48` |

> **Warning:** Never flash a V1 binary onto a V2 board. `GPIO37` is used by the Octal PSRAM bus on V2 hardware.

## Installation (Home Assistant Add-on)

[![Open your Home Assistant instance and show the add add-on repository dialog with a specific repository URL pre-filled.](https://my.home-assistant.io/badges/supervisor_add_addon_repository.svg)](https://my.home-assistant.io/redirect/supervisor_add_addon_repository/?repository_url=https%3A%2F%2Fgithub.com%2Fbalk77%2FOpenButton)

1. Click the badge above, or in Home Assistant navigate to **Settings → Add-ons → Add-on Store → ⋮ → Repositories** and add:
   ```text
   https://github.com/balk77/OpenButton
   ```
2. Install **OpenButton Studio**, ensure your **Mosquitto broker** add-on is running, and start the add-on.
3. Open **OpenButton Studio** from the Home Assistant sidebar.
4. Connect your OpenButton over USB in Chrome or Edge, open **USB Flash & Provision**, choose **V1** or **V2**, flash the bundled firmware, and send your Wi-Fi and Studio host (`<HA-IP>:28098`) settings.

## Repository Structure

```text
OpenButton/
├── addon/                  # OpenButton Studio Home Assistant Add-on
│   ├── app/                # FastAPI dual-port server (:28099 Ingress, :28098 LAN WS/OTA)
│   ├── firmware/           # Bundled prebuilt V1 & V2 firmware binaries and Web Serial manifests
│   ├── frontend/           # React + Vite + Tailwind visual Studio UI
│   ├── tests/              # Pytest suite
│   ├── config.yaml         # Home Assistant add-on manifest
│   ├── build.yaml          # Multi-arch base image definitions
│   └── Dockerfile          # Multi-stage frontend + Python add-on container
├── firmware/               # ESP-IDF v5.x + LVGL 9 ESP32-S3 firmware source
│   ├── components/hw/      # Hardware drivers (MCP23008, shared SPI displays, STS35, WS2812, serial provisioning)
│   ├── main/               # Dual-core FreeRTOS app, LVGL UI engine, networking, OTA, fonts
│   ├── sdkconfig.defaults.v1
│   └── sdkconfig.defaults.v2
├── docs/
│   └── openbutton_studio_whitepaper.md
├── repository.yaml         # Home Assistant Add-on Repository metadata
└── LICENSE                 # MIT License
```

## Development

### Running Studio Locally

```bash
# Backend (:28099 Ingress with OPENBUTTON_INGRESS_ALLOW_ALL=1, :28098 Device WS/OTA)
cd addon
cp .env.example .env   # edit HA_BASE_URL, HA_TOKEN, MQTT_HOST
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements-dev.txt
python run_local_server.py

# Frontend dev server (proxies /api and /firmware to :28099)
cd addon/frontend
npm ci
npm run dev
```

Run backend tests:

```bash
cd addon && pytest
```

### Building Firmware from Source (ESP-IDF v5.x)

Prebuilt binaries are already included in `addon/firmware/`. If you modify the ESP32-S3 firmware, build each hardware profile with an isolated `SDKCONFIG`:

```bash
cd firmware

# OpenButton V2 (Octal PSRAM, DC=GPIO7)
idf.py -B build_v2 -D SDKCONFIG=build_v2/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v2" set-target esp32s3 build
idf.py -B build_v2 -D SDKCONFIG=build_v2/sdkconfig merge-bin -o openbutton-v2.bin

# OpenButton V1 (No PSRAM, DC=GPIO37)
idf.py -B build_v1 -D SDKCONFIG=build_v1/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v1" set-target esp32s3 build
idf.py -B build_v1 -D SDKCONFIG=build_v1/sdkconfig merge-bin -o openbutton-v1.bin
```

For full hardware pinouts, `OBIC` binary frame format, and JSON widget schemas, see [docs/openbutton_studio_whitepaper.md](docs/openbutton_studio_whitepaper.md).

## License

Released under the [MIT License](LICENSE).
