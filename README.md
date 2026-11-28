# awesome-m5stack-stick

EspHub projects and firmware examples for the **M5Stack Stick** series (`m5stack/stickc-plus2`, `m5stack/sticks3`).

## Supported Boards

| Board ID | Model | SoC | Flash | `m5_board_id` |
|---|---|---|---|---|
| `m5stack/stickc-plus2` | M5Stack StickC-Plus2 | `esp32` | 8 MB (Quad) | `5` |
| `m5stack/sticks3` | M5Stack StickS3 | `esp32s3` | 8 MB (Quad) | `26` |

## Projects

| Slug | Name | Boards | EspHub Project ID |
|---|---|---|---|
| `buttons` | StickC-Plus2 Buttons | `m5stack/stickc-plus2` | `0750dfcb-1c57-49b2-95b1-32ddca406fb7` |
| `display-shapes` | StickC-Plus2 Display Shapes | `m5stack/stickc-plus2` | `fe57e93e-7c5a-428a-9dba-6d093ec27524` |
| `scroll-graph` | StickS3 Scroll Graph | `m5stack/sticks3` | `efa54ebc-e8ce-40c9-9399-aab0f46f6881` |

## Local Validation & Build

```bash
npm run validate
npm test
python3 scripts/build.py --all --out dist
```
