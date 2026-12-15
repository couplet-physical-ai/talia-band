#include "sk_led.h"

#include <string.h>

#include "hal.h"
#include "sk_pins.h"

static const char *TAG = "led";

int sk_led_init(sk_led_t *led)
{
    memset(led, 0, sizeof *led);
    int rc = hal_gpio_config_output(SK_GPIO_REC_LED_DRV, 0);
    if (rc != HAL_OK) {
        led->fault = true;
        led->write_errors++;
        hal_log(HAL_LOG_ERROR, TAG, "REC LED pin config failed (%d)", rc);
    }
    return rc;
}

int sk_led_set(sk_led_t *led, bool on)
{
    int level = -1;
    int rc = hal_gpio_set(SK_GPIO_REC_LED_DRV, on ? 1 : 0);
    if (rc == HAL_OK) rc = hal_gpio_get(SK_GPIO_REC_LED_DRV, &level);
    if (rc == HAL_OK && level != (on ? 1 : 0)) rc = HAL_ERR_IO;
    if (rc != HAL_OK) {
        led->fault = true;
        led->write_errors++;
        /* What is known for sure: the pad is high only if it read back high. */
        led->on = (level == 1);
        hal_log(HAL_LOG_ERROR, TAG, "REC LED write %s failed (rc %d, readback %d)", on ? "on" : "off", rc, level);
        return rc;
    }
    led->fault = false;
    led->on = on;
    return HAL_OK;
}

bool sk_led_confirmed_on(sk_led_t *led)
{
    int level = -1;
    if (hal_gpio_get(SK_GPIO_REC_LED_DRV, &level) != HAL_OK) {
        led->fault = true;
        return false;
    }
    led->on = (level == 1);
    return led->on;
}
