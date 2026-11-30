#ifndef OS_PAL_ESP32_H
#define OS_PAL_ESP32_H

#include "os_pal.h"

int os_pal_esp32_mount(bool format_if_mount_failed);
int os_pal_esp32_unmount(void);
/* Select an ADC1 GPIO, or -1 to disable. Does not sample or drive the pin.
   The default reader temporarily owns ADC1 during each read. */
int os_pal_esp32_configure_adc(int gpio);

#endif
