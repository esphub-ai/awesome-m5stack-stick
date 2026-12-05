# Notice

StickS3 LED Web is an EspHub project. The StickS3 board details in `led_web/led_board.h`, `led_web/led_board.c` and the backlight curve in `led_web/led_logic.c` come from M5Stack's documentation and libraries. No upstream source file is copied.

- Pins: the [StickS3 documentation](https://docs.m5stack.com/en/core/StickS3) (PinMap) and [m5stack/M5GFX](https://github.com/m5stack/M5GFX/tree/504242a08f9f0518455596316cd83e92c66aeb10) at commit `504242a08f9f0518455596316cd83e92c66aeb10`, `src/board_detect/m5/generated/esp32s3_board_data.hpp` (namespace `sticks3`): LCD and I2C pins, panel offsets 52/40, color inversion, backlight on GPIO 38 at 256 Hz with offset 16.
- LCD power: the M5PM1 register writes of `sticks3_power_on` in M5GFX `src/board_detect/m5/pmic_ops.hpp` (same commit), and the StickS3 speaker amplifier pin set-up in [m5stack/M5Unified](https://github.com/m5stack/M5Unified/tree/fb20bf98cf73416bf15e004cd4b2237972900f7d) at commit `fb20bf98cf73416bf15e004cd4b2237972900f7d`, `src/M5Unified.inl`. Register names from [m5stack/M5PM1](https://github.com/m5stack/M5PM1/tree/315d2899c863ae34b59197392b9f4c59490751ef) at commit `315d2899c863ae34b59197392b9f4c59490751ef`, `src/M5PM1.h`.
- Buttons: KEY1 on GPIO 11 and KEY2 on GPIO 12, from the StickS3 documentation and M5Unified `src/M5Unified.inl`.

M5GFX, M5Unified and M5PM1 are MIT licensed, Copyright (c) 2021 M5Stack and Copyright (c) 2026 M5Stack Technology CO LTD.

The backlight duty formula in `led_backlight_duty()` follows `Light_PWM::setBrightness()` in M5GFX `src/lgfx/v1/platforms/esp32/Light_PWM.inl`, which is part of [LovyanGFX](https://github.com/lovyan03/LovyanGFX): FreeBSD License, Copyright (c) 2020 lovyan03 (https://github.com/lovyan03).
