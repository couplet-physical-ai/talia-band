/*
 * hal.h - the only way the Signal Key core touches hardware.
 *
 * Three implementations exist:
 *   firmware/esp32s3/main/hal_esp32s3.c   ESP-IDF v5.5 drivers (the real board)
 *   firmware/host/hal_host.c              simulated board for unit tests and the PhiView twin
 * The core (firmware/core/ sources) is portable C11 and includes no vendor header.
 *
 * Conventions: every call returns HAL_OK (0) or a negative hal_err_t. GPIO numbers are ESP32-S3 GPIO
 * numbers (sk_pins.h). Nothing here blocks for long: reads are non-blocking where noted.
 */
#ifndef SK_HAL_H
#define SK_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    HAL_OK = 0,
    HAL_ERR = -1,         /* unspecified failure */
    HAL_ERR_TIMEOUT = -2,
    HAL_ERR_NODEV = -3,   /* peripheral or device absent (no card, no NACK-free I2C target, no ADC) */
    HAL_ERR_ARG = -4,
    HAL_ERR_IO = -5,      /* transfer failed, or a readback disagreed */
    HAL_ERR_STATE = -6,   /* not started / already started */
    HAL_ERR_FULL = -7,    /* storage full */
} hal_err_t;

/* ---------------------------------------------------------------- GPIO */
/* Output pins are configured so their pad level can be read back (input+output on the ESP32-S3). */
int hal_gpio_config_output(int gpio, int initial_level);
int hal_gpio_config_input(int gpio);
int hal_gpio_set(int gpio, int level);
int hal_gpio_get(int gpio, int *level);

/* ---------------------------------------------------------------- ADC */
/* Calibrated pin voltage in mV. The HAL owns the attenuation per pin (sk_pins.h documents the ranges):
 * BAT_ADC and HALL_ADC at 12 dB (0..2900 mV); CC1_SENSE, CC2_SENSE and BAT_NTC_ADC autorange (6 dB, +-10 mV
 * up to ~1.6 V, else 12 dB). All five sit behind RC filters (100k/10 nF or R20/C15): read at most once per tick
 * per pin. The r2 hal_bat_temp_read() / hal_usb_host_active() are gone: r3 reads the TS node itself and selects
 * USB500 from PGOOD timing and the CC advertisement (sk_power.h). */
int hal_adc_read_mv(int gpio, int *mv);

/* ---------------------------------------------------------------- I2C master (7-bit addresses) */
int hal_i2c_write(uint8_t addr, const uint8_t *data, size_t len);
int hal_i2c_read(uint8_t addr, uint8_t *data, size_t len);

/* ---------------------------------------------------------------- I2S RX (microphone) */
/* One raw 32-bit slot word per frame, exactly as the peripheral shifted it in (mono, left slot).
 * The ICS-43434 data format is decoded in the core (sk_mic.c), not in the HAL. */
int hal_i2s_rx_start(uint32_t sample_rate_hz);
int hal_i2s_rx_stop(void);
/* 1 = the RX channel is enabled (clocks running, capture possible), 0 = disabled, <0 = unknown. */
int hal_i2s_rx_running(void);
/* Non-blocking: copies up to max_frames already-received frames. */
int hal_i2s_rx_read(int32_t *slots, size_t max_frames, size_t *got);
/* Cumulative frames the HAL had to drop (DMA overrun). */
uint32_t hal_i2s_rx_dropped(void);

/* ---------------------------------------------------------------- I2S TX (amplifier) */
int hal_i2s_tx_start(uint32_t sample_rate_hz);
int hal_i2s_tx_stop(void);
/* Non-blocking: mono 16-bit samples; the HAL places them in the slot(s) the amplifier plays. */
int hal_i2s_tx_write(const int16_t *mono, size_t frames, size_t *written);

/* ---------------------------------------------------------------- SD block device */
typedef struct {
    uint32_t block_count;   /* blocks the core may use */
    uint32_t block_size;    /* bytes, 512 */
} hal_sd_info_t;
/* No card-detect switch on r2: present = initialisation succeeds. HAL_ERR_NODEV when no card. */
int hal_sd_probe(hal_sd_info_t *info);
int hal_sd_read(uint32_t lba, void *buf, uint32_t nblocks);
int hal_sd_write(uint32_t lba, const void *buf, uint32_t nblocks);
/* Cheap presence check of the card hal_sd_probe() initialised: one SEND_STATUS (CMD13) on ESP-IDF, no
 * re-initialisation, no filesystem work, so the core may call it while capturing. HAL_OK = the card answered
 * ready; HAL_ERR_NODEV = no card initialised, or no answer (pulled); HAL_ERR_IO = answered with an error. */
int hal_sd_status(void);
/* Forget the card (close files, unmount). The core calls this when it decides the card is gone; the next
 * hal_sd_probe() initialises from scratch, so a swapped card is never written through stale state. */
void hal_sd_release(void);

/* ---------------------------------------------------------------- sleep (D2) */
/* A pad level that ends a sleep. USB_PGOOD_N low (USB power arrived) is the one the core always passes. */
typedef struct {
    int gpio;
    int level;
} hal_wake_gpio_t;
#define HAL_WAKE_TIMER 0x1u
#define HAL_WAKE_GPIO  0x2u
/* Light sleep: CPU halted, RAM, GPIO output levels (held) and peripheral configuration kept; ends after max_ms or as
 * soon as any listed pad reads its level, whichever first. hal_time_ms() keeps counting through it. Blocks on the
 * device; the host model only schedules it (hal_host_asleep()). *cause gets HAL_WAKE_* bits when known (0 if not).
 * HAL_ERR_STATE: sleep not possible here (QEMU build, or a wake level already present); the core stays awake. */
int hal_sleep_light(uint32_t max_ms, const hal_wake_gpio_t *wake, size_t n, uint32_t *cause);
/* Soft-off: deep sleep with only the listed pads as wake sources (no timer); a wake is a reset into a fresh boot.
 * The Hall supply enable is held inactive (strap-safe low) through it. Does not return on the device; returns HAL_OK
 * on the host (hal_host_off()) and an error when refused (then the core stays awake and retries later). */
int hal_sleep_off(const hal_wake_gpio_t *wake, size_t n);
/* Busy-wait (the Hall sensor power-on settle time, SK_HALL_EN_SETTLE_US). Keep it short: it runs inside the tick. */
void hal_delay_us(uint32_t us);

/* ---------------------------------------------------------------- time and log */
uint32_t hal_time_ms(void);   /* monotonic, wraps after ~49 days; compare with unsigned subtraction */

enum { HAL_LOG_ERROR = 0, HAL_LOG_WARN = 1, HAL_LOG_INFO = 2, HAL_LOG_DEBUG = 3 };
void hal_log(int level, const char *tag, const char *fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

#endif /* SK_HAL_H */
