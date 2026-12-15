/*
 * talia_band.ino - TALIA Band firmware v0 for the Seeed XIAO nRF52840 Sense.
 *
 * The portable core (firmware/band/core, vendored Signal Key capture gate) does all protocol and safety work;
 * this sketch only runs the 10 ms tick, feeds the button into band_key and BLE events into band_device.
 * The core runs in its own FreeRTOS task with a 16 kB stack: the Arduino loop task has 4 kB, and the Opus
 * encoder (band_codec.c, called from the tick) needs about 5.5 kB of call stack on top of the core's own (host
 * measurement). setup() still runs in the loop task, which then suspends itself.
 * Build with firmware/band/xiao/build.sh (stages core + sketch, then arduino-cli). Do not flash without the
 * owner's go-ahead.
 */
#include <Arduino.h>

#include "hal_xiao.h"

extern "C" {
#include "band_config.h"
#include "band_device.h"
#include "band_key.h"
}

#define BAND_TASK_STACK_WORDS 4096   /* 16 kB */

static band_device_t g_dev;
static band_key_t g_key;
static uint32_t g_next_tick;
static void band_loop(void);

void setup()
{
    char device_id[BAND_ID_MAX + 1];
    char boot_id[BAND_ID_MAX + 1];
    xiao_power_pins_init();   /* first: the core's initVariant() left P0.14 driven high */
    Serial.begin(115200);   /* logs only (USB CDC); never audio */
    xiao_init(device_id, sizeof device_id, boot_id, sizeof boot_id);
    band_key_init(&g_key);
    band_device_init(&g_dev, device_id, boot_id, millis());
    g_next_tick = millis();
    Scheduler.startLoop(band_loop, BAND_TASK_STACK_WORDS, TASK_PRIO_LOW, "band");
}

void loop()
{
    suspendLoop();   /* the core runs in band_loop() */
}

static void band_loop(void)
{
    uint32_t now = millis();
    xiao_poll(&g_dev, now);
    if ((int32_t)(now - g_next_tick) >= 0) {
        g_next_tick += BAND_TICK_MS;
        if ((int32_t)(now - g_next_tick) > 100) g_next_tick = now + BAND_TICK_MS;   /* fell behind: resync */
        band_gesture_t g[4];
        int n = band_key_update(&g_key, xiao_button_pressed(), now, g, 4);
        for (int i = 0; i < n; i++) band_device_gesture(&g_dev, g[i], now);
        if (band_key_boot_hold(&g_key, now)) band_device_pairing_open(&g_dev, now);   /* held through boot */
        xiao_battery_service(now);
        band_device_tick(&g_dev, now);
    }
    /* Sleep until the next tick instead of waking every millisecond (100 instead of 1000 wake-ups a second while
     * idle; FreeRTOS tickless idle sleeps in between). BLE callbacks run in their own tasks meanwhile and only
     * fill the band_link mailbox, which the next xiao_poll drains. */
    int32_t wait = (int32_t)(g_next_tick - millis());
    delay(wait > 0 && wait <= (int32_t)BAND_TICK_MS ? (uint32_t)wait : 1u);
}
