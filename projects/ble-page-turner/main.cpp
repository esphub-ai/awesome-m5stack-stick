// SPDX-License-Identifier: MIT
#include "stick_bootloader.h"

extern "C" void ble_page_turner_main(void);

extern "C" void app_main(void)
{
    stick_check_bootloader_button();
    ble_page_turner_main();
}
