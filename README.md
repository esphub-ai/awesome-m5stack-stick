# awesome-m5stack-stick

EspHub projects and firmware examples for the **M5Stack Stick** series (`m5stack/stickc-plus2`, `m5stack/sticks3`).

## Supported Boards

| Board ID | Model | SoC | Flash / PSRAM | `m5_board_id` |
|---|---|---|---|---|
| `m5stack/stickc-plus2` | M5Stack StickC-Plus2 | `esp32` | 8 MB (Quad) | `5` |
| `m5stack/sticks3` | M5Stack StickS3 | `esp32s3` | 8 MB (Quad) / 8 MB PSRAM (Octal) | `26` |

## Projects

| Slug | Name | Boards | EspHub Project ID |
|---|---|---|---|
| `ble-page-turner` | BLE Page Turner | `m5stack/sticks3` | `6f16df23-91b5-4a38-863f-3a31c79052af` |
| `candy-bricks` | Candy Bricks | `m5stack/sticks3` | `7c3f5f3d-543e-413b-add3-825bc2e973c7` |
| `hourglass-liquid` | Hourglass Liquid | `m5stack/sticks3` | `c1a8ddb6-2858-4b4c-99de-1e7532ec7e9c` |
| `k85os` | k85OS | `m5stack/sticks3` | `2f3fce8f-41d8-445d-9d16-6ecdb3bceb74` |
| `nostalgic-fruit-machine` | Nostalgic Fruit Machine | `m5stack/sticks3` | `84d4c5fa-e25a-4825-8365-f42adc5c4772` |
| `xiaozhi` | XiaoZhi AI Assistant | `m5stack/sticks3` | `4114acdb-5fe5-4511-8bdd-0416f8328742` |

## Local Validation & Build

```bash
npm run validate
npm test
python3 scripts/build.py --all --out dist
```
