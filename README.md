# awesome-m5stack-stick

EspHub projects and firmware examples for the **M5Stack Stick** series (`m5stack/stickc-plus`, `m5stack/stickc-plus2`, `m5stack/sticks3`).

## On EspHub

[EspHub](https://esphub.ai) gives coding agents such as Claude Code, Codex, and Cursor MCP tools to build, wirelessly OTA-flash, roll back, and remotely access ESP32 boards. The projects in this repository are published to the EspHub catalog and can be installed over the air.

- **Board pages:** [M5Stack StickC-Plus2](https://esphub.ai/boards/m5stack/stickc-plus2) · [M5Stack StickS3](https://esphub.ai/boards/m5stack/sticks3) · [M5Stack StickC-Plus](https://esphub.ai/boards/m5stack/stickc-plus)
- **Project pages:** [BLE Page Turner](https://esphub.ai/projects/ble-page-turner) · [Candy Bricks](https://esphub.ai/projects/candy-bricks) · [Crank Chop](https://esphub.ai/projects/crank-chop) · [Hourglass Liquid](https://esphub.ai/projects/hourglass-liquid) · [k85OS](https://esphub.ai/projects/k85os) · [Nostalgic Fruit Machine](https://esphub.ai/projects/nostalgic-fruit-machine) · [StackChan Stick Remote](https://esphub.ai/projects/stackchan-stick-remote) · [StickS3 LED Web](https://esphub.ai/projects/sticks3-led-web) · [Xiaozhi AI Voice Assistant](https://esphub.ai/projects/xiaozhi-ai-voice-assistant)
- **Compare:** [ESP32-S3 boards with display](https://esphub.ai/boards/best/esp32-s3-display) · [ESP32 boards for voice & AI assistants](https://esphub.ai/boards/best/esp32-voice-ai) · [Battery-powered ESP32 boards](https://esphub.ai/boards/best/esp32-battery)
- **Browse:** [All M5Stack boards](https://esphub.ai/boards/m5stack) · [All ESP32 boards](https://esphub.ai/boards) · [All projects](https://esphub.ai/projects)

## Supported Boards

| Board ID | Model | SoC | Flash / PSRAM | `m5_board_id` |
|---|---|---|---|---|
| `m5stack/stickc-plus` | M5Stack StickC-Plus | `esp32` | 4 MB (Quad) | `4` |
| `m5stack/stickc-plus2` | M5Stack StickC-Plus2 | `esp32` | 8 MB (Quad) | `5` |
| `m5stack/sticks3` | M5Stack StickS3 | `esp32s3` | 8 MB (Quad) / 8 MB PSRAM (Octal) | `26` |

## Projects

| Slug | Name | Boards | EspHub Project ID |
|---|---|---|---|
| `ble-page-turner` | BLE Page Turner | `m5stack/sticks3` | `6f16df23-91b5-4a38-863f-3a31c79052af` |
| `candy-bricks` | Candy Bricks | `m5stack/sticks3` | `7c3f5f3d-543e-413b-add3-825bc2e973c7` |
| `crank-chop` | Crank Chop | `m5stack/sticks3` | `ef495be4-e728-426b-b0af-971eca5f279b` |
| `hourglass-liquid` | Hourglass Liquid | `m5stack/sticks3` | `c1a8ddb6-2858-4b4c-99de-1e7532ec7e9c` |
| `k85os` | k85OS | `m5stack/sticks3` | `2f3fce8f-41d8-445d-9d16-6ecdb3bceb74` |
| `nostalgic-fruit-machine` | Nostalgic Fruit Machine | `m5stack/sticks3` | `84d4c5fa-e25a-4825-8365-f42adc5c4772` |
| `stackchan-stick-remote` | StackChan Stick Remote | `m5stack/stickc-plus`, `m5stack/stickc-plus2`, `m5stack/sticks3` | `ef2e3359-1dc2-4fc6-8df5-c9fb1b6ed6d9` |
| `sticks3-led-web` | StickS3 LED Web | `m5stack/sticks3` | `3b9d2694-71b0-4943-9230-a66ba77b8064` |
| `xiaozhi` | XiaoZhi AI Assistant | `m5stack/sticks3` | `a75642a4-3cf4-4cd9-aace-cf740ed79418` |

**ESP Probe** (`847fb112-f69c-477e-be74-241b775988c9`) moved to its own multi-board repository, [esphub-ai/tanzhen](https://github.com/esphub-ai/tanzhen), as **Tanzhen (探针)**. It is the same EspHub project and supports StickS3, Cardputer-Adv and XIAO ESP32-S3.

## Manually Entering EspHub Bootloader

Normally, an online device switches into **EspHub Bootloader** mode wirelessly via EspHub (`bootloader_enter`). If the device is offline—for example, running an offline low-power BLE-only app like `ble-page-turner`, moved to a new Wi-Fi environment, or unable to reach EspHub—every project in this repository supports a **physical boot-key trigger** (`common/app/main/stick_bootloader.h` calling `eh_enter_bootloader()`):

### M5Stack StickS3
1. Press and **hold `KEY2` (the right-side user button, GPIO 12)**.
2. While holding `KEY2`, **short-click the left-side Power/Reset button** (or power on the device).
3. Keep holding `KEY2` for **~1.5 seconds**, then release.

At the very start of `app_main()` (before Wi-Fi, BLE, or UI initialization), the firmware samples `KEY2` for ~50 ms; if held low, it initializes NVS and calls `eh_enter_bootloader()` to reboot straight into **EspHub Bootloader** mode, where the device reconnects to your saved Wi-Fi (or opens the `EspHub-XXXX` setup hotspot if offline) ready for wireless OTA.

| Board | Recovery button |
|---|---|
| `m5stack/stickc-plus` | Hold BtnB (side button, GPIO 39) while powering on. |
| `m5stack/stickc-plus2` | Hold BtnB (side button, GPIO 39) while powering on. |

### EspHub Bootloader vs. ROM Boot Mode (Download Mode)

Do not confuse **EspHub Bootloader** with the ESP32-S3 hardware **Boot Mode (ROM Download Mode)**:

| Aspect | **EspHub Bootloader (Launcher Mode)** | **ROM Boot Mode (Download Mode)** |
|---|---|---|
| **What runs** | EspHub Launcher firmware (`launcher_a` / `launcher_b` in flash) | ESP32-S3 built-in mask ROM (`waiting for download`) |
| **How to enter on StickS3** | **Wireless:** EspHub `bootloader_enter`<br>**Physical:** Hold **right `KEY2`** + short-click **left Power button** (~1.5 s) | **Long-press the left Power button** (M5PM1 hardware download latch) while connected over USB |
| **Primary use** | **Wireless OTA** app/bootloader updates, remote partition layout changes, and local Wi-Fi recovery (`EH-WIFI` over USB serial or `EspHub-XXXX` hotspot) | **USB flashing with `esptool`** — only needed for first-time EspHub initialization or recovering a corrupted/non-booting flash |
| **Data & Wi-Fi preserved** | **Yes** — keeps device identity and saved Wi-Fi credentials in NVS | Depends on `esptool` flags (`--erase-all` wipes all flash and NVS) |
| **How to exit** | Install or start an app via EspHub (`ota_install` / `bootloader_exit`) | Short-click the left Power button or power-cycle to release the hardware download latch |

## Local Validation & Build

```bash
npm run validate
npm test
python3 scripts/build.py --all --out dist
```
