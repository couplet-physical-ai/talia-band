/*
 * band_config.h - compile-time constants for the TALIA Band core (talia-band/0.1).
 *
 * Protocol numbers (timeouts, history sizes, rate limits) come from docs/protocol.md and must match
 * tools/band-emulator/band_model.py. Numbers marked PROVISIONAL are placeholders that need bench data.
 */
#ifndef BAND_CONFIG_H
#define BAND_CONFIG_H

#define BAND_CONTRACT          "talia-band/0.1"
#define BAND_MODEL             "TALIA Band"
#define BAND_FW_VERSION        "0.1.0"
#define BAND_HW_REVISION       "xiao-nrf52840-sense"
#define BAND_UPSTREAM          "transcription-backend-device-routes"
#define BAND_CODEC_PCM16       0         /* codec characteristic / hello.codec: PCM16 LE, 16 kHz mono */
#define BAND_CODEC_OPUS        20        /* Opus 16 kHz mono, 10 ms frames (docs/protocol.md section 5) */

#define BAND_TICK_MS           10        /* band_device_tick() period */

/* ---------------------------------------------------------------- protocol */
#define BAND_MAX_LINE          1024      /* host line bytes, excluding the newline */
#define BAND_MAX_JSON_DEPTH    32
#define BAND_ID_MAX            64        /* [a-z][a-z0-9-]{0,63} */
#define BAND_RECORDING_ID_MAX  128       /* [A-Za-z0-9._:-]{1,128} */
#define BAND_MAX_REQUESTS      1024      /* replay history per boot; one slot reserved for stop */
#define BAND_MAX_SESSIONS      128       /* single-use session ids per boot */
#define BAND_MAX_UNIX_MS       9007199254740991LL   /* 2^53 - 1 */
#define BAND_ARM_TIMEOUT_MS    30000u
#define BAND_BATTERY_MIN_INTERVAL_MS 60000u
#define BAND_STOP_RETRY_LIMIT  50        /* unconfirmed stop attempts before fault (LED stays on) */

/* ---------------------------------------------------------------- audio */
#define BAND_MIC_RATE_HZ       16000u
#define BAND_CHUNK_SAMPLES     320       /* 20 ms at 16 kHz = 640 bytes PCM16 LE */
#define BAND_MIC_STARTUP_MS    100u      /* PROVISIONAL: PDM settle before dead-mic detection */
#define BAND_MIC_DEAD_MS       250u      /* no PDM frames this long while capturing = mic dead */

/* ---------------------------------------------------------------- key (one side button) */
#define BAND_KEY_DEBOUNCE_MS   20u       /* raw level stable this long */
#define BAND_KEY_DOUBLE_MS     350u      /* second press must begin within this of the first release */
#define BAND_KEY_HOLD_MS       600u      /* hold_start */
#define BAND_KEY_HOLD3_MS      3000u     /* hold_3s: capture off, system off */

/* ---------------------------------------------------------------- BLE pairing (docs/protocol.md section 1) */
#define BAND_PAIR_BOOT_HOLD_MS 2000u     /* button held from boot this long opens the pairing window */
#define BAND_PAIR_WINDOW_MS    90000u    /* new bonds are accepted only this long after the gesture */
#define BAND_UNSECURED_LINK_MS 15000u    /* XIAO: a connection still unencrypted after this is dropped (window closed) */
#define BAND_LINK_QUEUE        8         /* host lines buffered between the radio task and the main loop */

/* ---------------------------------------------------------------- haptics (4x10 mm pager motor via AO3400A) */
#define BAND_HAPTIC_MAX_ON_MS  500u      /* the motor is never driven longer than this in one pulse */
#define BAND_HAPTIC_GAP_MS     60u       /* off gap before a pattern that starts while the motor is on */

/* ---------------------------------------------------------------- BLE connection parameters (bench notes, unpublished)
 * Units: intervals 1.25 ms, supervision timeout 10 ms. Every set satisfies the Bluetooth Core spec and Apple's
 * Accessory Design Guidelines: interval min >= 15 ms, min + 15 ms <= max, max x (latency + 1) <= 2 s, latency <= 30,
 * timeout 2..6 s and > 3 x max x (latency + 1). band_conn_params_valid() checks them and the host tests run it.
 * Idle: the Band wakes for the link only every 1.8 s when it has nothing to send (power-budget rule 1, "1-2 s
 * interval + latency"). Streaming: one Opus packet (two 10 ms frames, 79 bytes at 32 kbit/s) every 20 ms is 1.5
 * notifications per 30 ms event against 3 SoftDevice notification slots (2.25 at 45 ms). PCM16 needs 3 per 20 ms,
 * so it asks for exactly 15 ms (Apple allows min = max = 15 ms): 2.25 per event. */
#define BAND_CONN_IDLE_MIN       468     /* 585 ms */
#define BAND_CONN_IDLE_MAX       480     /* 600 ms */
#define BAND_CONN_IDLE_LATENCY   2       /* peripheral latency: up to 2 skipped events -> 1.8 s */
#define BAND_CONN_IDLE_TIMEOUT   600     /* 6 s */
#define BAND_CONN_OPUS_MIN       24      /* 30 ms */
#define BAND_CONN_OPUS_MAX       36      /* 45 ms */
#define BAND_CONN_PCM_MIN        12      /* 15 ms */
#define BAND_CONN_PCM_MAX        12      /* 15 ms */
#define BAND_CONN_STREAM_LATENCY 0       /* audio goes out every event anyway; latency would only slow a stop */
#define BAND_CONN_STREAM_TIMEOUT 400     /* 4 s: a lost link faults (capture off) within 4 s */
#define BAND_CONN_SETTLE_MS      5000u   /* after a host link comes up, keep the central's fast interval this long */
#define BAND_CONN_RETRY_MS       5000u   /* a refused parameter request is retried after this */

/* ---------------------------------------------------------------- battery (150 mAh LiPo) */
#define BAND_BAT_DIV_NUM       1510      /* XIAO divider 1M / 510k: VBAT = Vpin x 1510 / 510 */
#define BAND_BAT_DIV_DEN       510
#define BAND_BAT_SAMPLE_MS     1000u     /* the HAL refreshes its cached reading this often */

/* ---------------------------------------------------------------- low battery (bench notes, unpublished, "Low battery")
 * Thresholds apply to the HAL's filtered VBAT under the present load (1 Hz samples, 1/8 exponential filter), never
 * while charging. The ASR00003 cell is rated to 2.75 V and its DW01 protection trips at 2.4 V +-0.1 V; the
 * firmware stops well above both. PROVISIONAL until the cell's discharge curve is measured. */
#define BAND_BAT_WARN_MV       3500      /* below this for BAND_BAT_HOLD_MS: low-battery haptic + battery event */
#define BAND_BAT_WARN_CLEAR_MV 3600      /* the warning re-arms only above this (100 mV hysteresis) */
#define BAND_BAT_CUTOFF_MV     3300      /* below this for BAND_BAT_HOLD_MS: capture off (confirmed), then System OFF */
#define BAND_BAT_BOOT_MIN_MV   3450      /* after a cut-off the rested cell recovers; a boot below this goes straight
                                          * back to System OFF unless charging (150 mV hysteresis, no boot loop) */
#define BAND_BAT_HOLD_MS       5000u     /* a threshold must hold this long (haptic pulses and radio bursts sag VBAT) */

#endif /* BAND_CONFIG_H */
