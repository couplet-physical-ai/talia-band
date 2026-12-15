/*
 * hal_xiao.h - platform glue between the Arduino sketch and the portable Band core on the
 * Seeed XIAO nRF52840 Sense (Seeed nRF52 Boards core, Adafruit Bluefruit + PDM).
 */
#ifndef HAL_XIAO_H
#define HAL_XIAO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include "band_device.h"
}

/* Battery-safety pins only: P0.14 output low (divider on, P0.31 protected while charging) and P0.13 high-Z
 * input (50 mA charge). The Seeed core's initVariant() drives P0.14 high before setup(), so call this first.
 * Idempotent; xiao_init() calls it again. */
void xiao_power_pins_init(void);
/* Pins, ADC, PDM, BLE services and advertising. Fills device_id ("band-xxxxxx" from FICR) and boot_id
 * ("boot-xxxxxxxx" from the SoftDevice RNG; not persistent). */
void xiao_init(char *device_id, size_t id_cap, char *boot_id, size_t boot_cap);
/* Delivers queued BLE events (link up/down, complete host lines) to the core, in order. Main loop only. */
void xiao_poll(band_device_t *dev, uint32_t now_ms);
/* Raw button level, true = pressed (D1 to GND, internal pull-up). */
bool xiao_button_pressed(void);
/* Refresh the cached battery reading (call every tick; samples every BAND_BAT_SAMPLE_MS). */
void xiao_battery_service(uint32_t now_ms);

#endif
