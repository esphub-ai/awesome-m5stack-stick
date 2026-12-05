# StickS3 LED Web

Light effects on an M5Stack StickS3, controlled from its buttons, a web page or EspHub.

The StickS3 has no LED the ESP32-S3 can drive: the PinMap lists none, the green LED is the one the M5PM1 power manager blinks when entering download mode, and the only M5PM1 pin that can drive a NeoPixel (G0) is the charger status input. So the 1.14" screen is the light. The top of the screen is a virtual lamp that shows the effect, and the brightness setting drives the LCD backlight.

## Buttons

| Button | Action | Result |
|---|---|---|
| KEY1 (front, under the screen) | Click | Next effect: Rainbow, Breathe, Solid, Blink, Candle, Off |
| KEY1 | Hold for 0.7 s | Next palette color. Rainbow, Candle and Off switch to Solid so the color shows. |
| KEY2 (side) | Click | Next brightness step: 10, 30, 60, 100 % |
| KEY2 | Hold while powering on | Reboot into EspHub Bootloader (all projects in this repository) |

The screen shows the lamp, the effect, the color, the brightness and the web address. Settings are saved 2 s after the last change and restored at boot.

Brightness is the backlight level on M5GFX's StickS3 curve (256 Hz PWM, offset 16/255). With the Off effect, or at 0 %, the lamp is black and the backlight stays at 5 % so the screen can still be read.

## Web page

- LAN: `http://<device-ip>/`, shown on the screen once Wi-Fi is up.
- Anywhere: `https://<device-slug>.esphub.sh` through the EspHub tunnel, signed in with the EspHub account that owns the StickS3. The tunnel buffers live in PSRAM.

The page polls the StickS3 every 2 s, so button presses show up in the browser.

### API

| Method | Path | Body | Response |
|---|---|---|---|
| `GET` | `/api/state` | | Status JSON |
| `POST` | `/api/state` | `{"effect":"solid","color":"#00ff88","brightness":50}` or `{"next":"effect"}` / `{"next":"color"}` / `{"next":"brightness"}`. Absent fields are kept. | Status JSON, or `400` with `{"ok":false,"error":...}` |

Status JSON: `{"board":"StickS3","effect":"solid","effects":[...],"palette":[...],"color":"#00ff88","brightness":50,"ip":"192.168.1.42","hub":true}`.

## EspHub

- `devices_send` payloads: `"status"`, `"next"`, or the same object as `POST /api/state`. A message with an ID gets the status JSON as its reply (read it with `logs_read`).
- Console command: `led [status|next|effect <name>|color <#rrggbb|next>|brightness <0..100|next>]`.
- Every change is logged with `ESP_LOGI` and sent as an `led_state` event with its source (`button`, `web`, `esphub` or `command`).

## Hardware

All pins and panel settings follow M5Stack's sources (see `NOTICE.md`):

| Function | GPIO | Source |
|---|---|---|
| LCD MOSI / SCK / DC (RS) / CS / RST | 39 / 40 / 45 / 41 / 21 | [StickS3 docs](https://docs.m5stack.com/en/core/StickS3) PinMap, M5GFX `esp32s3_board_data.hpp` |
| LCD backlight (PWM) | 38 | Same |
| Internal I2C SDA / SCL (M5PM1 `0x6E`) | 47 / 48 | Same |
| KEY1 / KEY2 (active low) | 11 / 12 | StickS3 docs PinMap, M5Unified |

The ST7789P3 panel is 135x240 with RAM offsets 52/40 and inverted colors (M5GFX `panel_st7789v2`). Its power rail L3B is switched by M5PM1 G2; at start-up the app sets M5PM1 G2 high and G3 (speaker amplifier) low, as M5GFX and M5Unified do. Power key, shutdown and reset settings are not touched.
