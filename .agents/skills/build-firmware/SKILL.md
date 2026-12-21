---
name: build-firmware
description: Compile and merge HomeButton ESP32-S3 firmware binaries for both V1 (no PSRAM, GPIO37) and V2 (Octal PSRAM, GPIO7) hardware variants and bundle them into the HomeButton Studio Home Assistant add-on.
---

# Build HomeButton Firmware Variants (V1 & V2)

Use this skill whenever the user asks to compile, verify, merge, or package the ESP32-S3 firmware for HomeButton V1 or V2.

## Prerequisites
- Ensure ESP-IDF v5.x environment variables are active (`IDF_PATH` set, `idf.py` in `PATH`). If not active in the current shell, source `$HOME/esp/esp-idf/export.sh` (or the local ESP-IDF installation path) first.
- Firmware source directory: `firmware/`
- Add-on firmware bundle directory: `addon/firmware/` (served by Studio on both `:8099/firmware/*` for USB Web Serial flashing and `:8098/firmware/*` for LAN OTA)

## Step 1: Compile Both Hardware Profiles
Run separate out-of-tree builds for V2 (Octal PSRAM, SPI `CLK=6/MOSI=5/DC=7`, MCP I2C `1/2`, STS35 I2C `47/48`) and V1 (Internal SRAM only, SPI `CLK=36/MOSI=35/DC=37`, MCP I2C `47/48`, STS35 I2C `1/2`) from `firmware/`, isolating each variant's generated `sdkconfig` inside its own build directory so no stray `firmware/sdkconfig` is created:

```bash
cd firmware

# 1. Build HomeButton V2 (Octal PSRAM, SPI CLK=6/MOSI=5/DC=7, MCP I2C=1/2, STS35 I2C=47/48)
idf.py -B build_v2 \
  -D SDKCONFIG="build_v2/sdkconfig" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v2" \
  set-target esp32s3 build

# 2. Build HomeButton V1 (No PSRAM, SPI CLK=36/MOSI=35/DC=37, MCP I2C=47/48, STS35 I2C=1/2)
idf.py -B build_v1 \
  -D SDKCONFIG="build_v1/sdkconfig" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.v1" \
  set-target esp32s3 build
```

## Step 2: Merge Bootloader, Partition Table & App into Single Images
Generate merged flashable binaries starting at offset `0x0` for ESP Web Tools and OTA distribution:

```bash
idf.py -B build_v2 -D SDKCONFIG="build_v2/sdkconfig" merge-bin -o homebutton-v2.bin
idf.py -B build_v1 -D SDKCONFIG="build_v1/sdkconfig" merge-bin -o homebutton-v1.bin
```

## Step 3: Copy Binaries & Update SHA-256 Checksums in Add-on
Copy both merged binaries and split partition images into `addon/firmware/` and print their SHA-256 hashes (used by `device.ota` verification and `manifest.json`):

```bash
mkdir -p ../addon/firmware
cp build_v2/homebutton-v2.bin ../addon/firmware/
cp build_v1/homebutton-v1.bin ../addon/firmware/

# Copy split partition images (preserves 0x9000 NVS when flashing via Web Serial manifests)
cp build_v1/bootloader/bootloader.bin ../addon/firmware/v1-bootloader.bin
cp build_v1/partition_table/partition-table.bin ../addon/firmware/v1-partition-table.bin
cp build_v1/ota_data_initial.bin ../addon/firmware/v1-ota_data_initial.bin
cp build_v1/homebutton.bin ../addon/firmware/v1-homebutton.bin
cp build_v2/bootloader/bootloader.bin ../addon/firmware/v2-bootloader.bin
cp build_v2/partition_table/partition-table.bin ../addon/firmware/v2-partition-table.bin
cp build_v2/ota_data_initial.bin ../addon/firmware/v2-ota_data_initial.bin
cp build_v2/homebutton.bin ../addon/firmware/v2-homebutton.bin

shasum -a 256 \
  ../addon/firmware/homebutton-v1.bin \
  ../addon/firmware/homebutton-v2.bin
```

## Troubleshooting
- **GPIO37 / PSRAM conflict or blank displays on V2:** Verify `sdkconfig.defaults.v2` sets `CONFIG_SPIRAM=y`, `CONFIG_OB_PIN_SPI_CLK=6`, `CONFIG_OB_PIN_SPI_MOSI=5`, `CONFIG_OB_PIN_DC=7`, `CONFIG_OB_PIN_I2C_SDA=1`, `CONFIG_OB_PIN_I2C_SCL=2`, `CONFIG_OB_PIN_STS35_SDA=47`, and `CONFIG_OB_PIN_STS35_SCL=48`, while `sdkconfig.defaults.v1` keeps `CONFIG_SPIRAM=n` and `CONFIG_OB_PIN_DC=37` (with V1 defaults `CLK=36/MOSI=35`, MCP I2C `47/48`, STS35 `1/2`). Ensure `Kconfig.projbuild` lives inside `firmware/main/` and no stray `firmware/sdkconfig` exists at the root.
- **IRAM / DRAM overflow on V1:** Check `idf.py -B build_v1 -D SDKCONFIG="build_v1/sdkconfig" size-components` and ensure LVGL draw buffers use a single shared DMA buffer (`15360` bytes) and `cJSON` uses standard heap on V1.
