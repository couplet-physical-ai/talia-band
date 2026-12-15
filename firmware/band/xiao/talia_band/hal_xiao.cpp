/*
 * hal_xiao.cpp - band_hal.h for the Seeed XIAO nRF52840 Sense.
 *
 * GPIO: direct nRF52840 port registers. Outputs keep the input buffer connected so hal_gpio_get() reads the
 * real pad (NRF_Px->IN), which is what the capture gate's LED readback relies on. BAND_PIN_REC_LED (onboard
 * red LED, P0.26) is active low: logical 1 drives the pad low; readback is inverted back.
 * PDM: the Adafruit PDM library at 16 kHz mono; "running" is the peripheral's own ENABLE register.
 * BLE: Bluefruit. TALIA control service (RX write / TX notify, JSON lines), Omi audio service (Opus, codec 20,
 * one packet per 20 ms chunk; or PCM16, codec 0, with BAND_CODEC=0 build.sh), Battery and Device Information services. Characteristics and their CCCDs (and the DIS serial)
 * need an encrypted link; the host link counts as up only when the link is encrypted and TX notifications
 * are enabled on it. Pairing is LE Secure Connections only and new bonds are accepted only while the core's
 * pairing window is open (docs/protocol.md section 1).
 * Callbacks run in the Bluefruit tasks; they only update the band_link mailbox. The core runs in loop() alone.
 *
 * TODO(hardware): everything in the BLE section is compiled but has never run on a Band (none exists yet).
 * Bench-check before relying on it: pairing refused outside the window and with a legacy-only or <16-byte-key
 * central; no bond file left after a refused pairing; a bond made in the window survives reboot and
 * reconnects (iOS/macOS, restored CCCD); an unencrypted peer dropped after 15 s; audio throughput with the
 * own HVN credit accounting (XIAO_HVN_QSIZE) and no stall on disconnect mid-stream; the assumption that
 * Bluefruit restarts advertising only from its BLE task (the basis of the vTaskSuspendAll guards).
 */
#include <Arduino.h>
#include <InternalFileSystem.h>
#include <PDM.h>
#include <bluefruit.h>

#include "flash/flash_nrf5x.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hal_xiao.h"

extern "C" {
#include "band_audio.h"
#include "band_battery.h"
#include "band_codec.h"
#include "band_config.h"
#include "band_hal.h"
#include "band_link.h"
#include "band_pins.h"
}

/* REG1 DC/DC state: set and read back by xiao_dcdc_enable(), cleared if the SoftDevice refuses to keep it. */
static bool g_dcdc_on;

/* ====================================================================== GPIO */

static NRF_GPIO_Type *port_of(int pin) { return pin >= 32 ? NRF_P1 : NRF_P0; }

static bool active_low(int pin) { return BAND_REC_LED_ACTIVE_LOW && pin == BAND_PIN_REC_LED; }

static void pad_write(int pin, int physical)
{
    if (physical) port_of(pin)->OUTSET = 1u << (pin & 31);
    else port_of(pin)->OUTCLR = 1u << (pin & 31);
}

static int pad_read(int pin) { return (int)((port_of(pin)->IN >> (pin & 31)) & 1u); }

static void cfg_input(int pin, uint32_t pull, uint32_t sense)
{
    port_of(pin)->PIN_CNF[pin & 31] = (GPIO_PIN_CNF_DIR_Input << GPIO_PIN_CNF_DIR_Pos) |
                                      (GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos) |
                                      (pull << GPIO_PIN_CNF_PULL_Pos) |
                                      (GPIO_PIN_CNF_DRIVE_S0S1 << GPIO_PIN_CNF_DRIVE_Pos) |
                                      (sense << GPIO_PIN_CNF_SENSE_Pos);
}

extern "C" int hal_gpio_config_output(int gpio, int initial_level)
{
    if (gpio < 0 || gpio > 47) return HAL_ERR_ARG;
    int phys = active_low(gpio) ? !initial_level : (initial_level ? 1 : 0);
    pad_write(gpio, phys);   /* level first, then direction: no glitch */
    port_of(gpio)->PIN_CNF[gpio & 31] = (GPIO_PIN_CNF_DIR_Output << GPIO_PIN_CNF_DIR_Pos) |
                                        (GPIO_PIN_CNF_INPUT_Connect << GPIO_PIN_CNF_INPUT_Pos) |
                                        (GPIO_PIN_CNF_PULL_Disabled << GPIO_PIN_CNF_PULL_Pos) |
                                        (GPIO_PIN_CNF_DRIVE_S0S1 << GPIO_PIN_CNF_DRIVE_Pos) |
                                        (GPIO_PIN_CNF_SENSE_Disabled << GPIO_PIN_CNF_SENSE_Pos);
    return HAL_OK;
}

extern "C" int hal_gpio_config_input(int gpio)
{
    if (gpio < 0 || gpio > 47) return HAL_ERR_ARG;
    cfg_input(gpio, GPIO_PIN_CNF_PULL_Pullup, GPIO_PIN_CNF_SENSE_Disabled);
    return HAL_OK;
}

extern "C" int hal_gpio_set(int gpio, int level)
{
    if (gpio < 0 || gpio > 47) return HAL_ERR_ARG;
    pad_write(gpio, active_low(gpio) ? !level : (level ? 1 : 0));
    return HAL_OK;
}

extern "C" int hal_gpio_get(int gpio, int *level)
{
    if (gpio < 0 || gpio > 47) return HAL_ERR_ARG;
    int phys = pad_read(gpio);
    *level = active_low(gpio) ? !phys : phys;
    return HAL_OK;
}

/* ====================================================================== ADC / battery */

extern "C" int hal_adc_read_mv(int gpio, int *mv)
{
    if (gpio != BAND_PIN_VBAT_ADC) return HAL_ERR_ARG;
    pad_write(BAND_PIN_VBAT_EN, 0);   /* divider enabled, and P0.31 protected while charging */
    int raw = analogRead(PIN_VBAT);   /* 12-bit, 3.6 V full scale (0.6 V reference, 1/6 gain) */
    *mv = (int)((int32_t)raw * 3600 / 4095);
    return HAL_OK;
}

static volatile int g_bat_pct = 0;
static volatile bool g_bat_chg = false;
static int g_bat_filtered_mv = 0;
static uint32_t g_bat_last_ms = 0;
static bool g_bat_valid = false;
static int g_bas_reported = -1;
static void bas_report(uint8_t pct);   /* BLE section */

void xiao_battery_service(uint32_t now_ms)
{
    if (g_bat_valid && now_ms - g_bat_last_ms < BAND_BAT_SAMPLE_MS) return;
    g_bat_last_ms = now_ms;
    int pin_mv = 0;
    if (hal_adc_read_mv(BAND_PIN_VBAT_ADC, &pin_mv) != HAL_OK) return;
    g_bat_filtered_mv = band_battery_filter(g_bat_filtered_mv, band_battery_vbat_mv(pin_mv));
    g_bat_pct = band_battery_pct(g_bat_filtered_mv);
    g_bat_chg = pad_read(BAND_PIN_CHG_N) == 0;
    g_bat_valid = true;
    if (g_bat_pct != g_bas_reported) {
        g_bas_reported = g_bat_pct;
        bas_report((uint8_t)g_bat_pct);
    }
}

extern "C" int hal_battery_read_mv(int *vbat_mv)
{
    if (!g_bat_valid) return HAL_ERR_STATE;
    *vbat_mv = g_bat_filtered_mv;   /* filtered, under whatever load the Band has right now */
    return HAL_OK;
}

extern "C" int hal_battery_read(int *pct, bool *charging)
{
    if (!g_bat_valid) return HAL_ERR_STATE;
    *pct = g_bat_pct;
    *charging = g_bat_chg;
    return HAL_OK;
}

bool xiao_button_pressed(void) { return pad_read(BAND_PIN_BUTTON) == 0; }

/* ====================================================================== PDM microphone */

#define PCM_RING 4096   /* samples (256 ms): the core drains every 10 ms */
static volatile int16_t g_ring[PCM_RING];
static volatile uint32_t g_ring_w, g_ring_r;
static volatile uint32_t g_pcm_dropped;

static void pdm_on_receive(void)
{
    int16_t buf[256];
    int bytes = PDM.read(buf, sizeof buf);
    for (int i = 0; i < bytes / 2; i++) {
        if (g_ring_w - g_ring_r >= PCM_RING) {
            g_pcm_dropped++;
            continue;
        }
        g_ring[g_ring_w % PCM_RING] = buf[i];
        g_ring_w++;
    }
}

extern "C" int hal_pdm_start(uint32_t sample_rate_hz)
{
    if (sample_rate_hz != BAND_MIC_RATE_HZ) return HAL_ERR_ARG;
    if (NRF_PDM->ENABLE) return HAL_ERR_STATE;
    g_ring_r = g_ring_w = 0;
    PDM.onReceive(pdm_on_receive);
    return PDM.begin(1, (long)sample_rate_hz) == 1 ? HAL_OK : HAL_ERR_IO;
}

extern "C" int hal_pdm_stop(void)
{
    PDM.end();
    return NRF_PDM->ENABLE ? HAL_ERR_STATE : HAL_OK;
}

extern "C" int hal_pdm_running(void)
{
    return NRF_PDM->ENABLE ? 1 : 0;   /* the peripheral's state, not a cached intention */
}

extern "C" int hal_pdm_read(int16_t *pcm, size_t max, size_t *got)
{
    size_t n = 0;
    while (n < max) {
        __disable_irq();
        bool empty = g_ring_r == g_ring_w;
        int16_t v = empty ? 0 : g_ring[g_ring_r % PCM_RING];
        if (!empty) g_ring_r++;
        __enable_irq();
        if (empty) break;
        pcm[n++] = v;
    }
    *got = n;
    return HAL_OK;
}

/* ====================================================================== BLE */

/* LE Secure Connections needs the nRF52840 CryptoCell (Bluefruit sets LESC_SUPPORTED from it). */
#ifndef NRF_CRYPTOCELL
#error "LESC-only pairing needs NRF_CRYPTOCELL (nRF52840)"
#endif

/*
 * Threads. Bluefruit runs SoftDevice events in its BLE task (ble_event_cb below runs there, in event order) and
 * runs most callbacks later in its callback task (connect_cb, secured_cb, CCCD/RX writes, pair_complete_cb,
 * FIFO). loop() runs the core. The BLE task deletes a BLEConnection on disconnect, so loop() never uses
 * Bluefruit's per-connection helpers (BLECharacteristic::notify / notifyEnabled take that object's
 * semaphore): it talks to the SoftDevice directly with sd_ble_gatts_hvx / sd_ble_gatts_value_get, keeps its
 * own TX credits, and checks the connection generation with the scheduler suspended (vTaskSuspendAll), so
 * the BLE task cannot process a disconnect in between. A new connection needs that task (advertising
 * restarts only from it), so a check made with the scheduler suspended cannot be overtaken by a new
 * connection on the same handle. No SoftDevice call is made inside taskENTER_CRITICAL (BASEPRI masking).
 */
#define XIAO_MTU_MAX    247
#define XIAO_HVN_QSIZE  3    /* SoftDevice notification queue per connection (configPrphConn below) */

static BLEService g_audio_svc("19b10000-e8f2-537e-4f6c-d104768a1214");
static BLECharacteristic g_audio_chr("19b10001-e8f2-537e-4f6c-d104768a1214");
static BLECharacteristic g_codec_chr("19b10002-e8f2-537e-4f6c-d104768a1214");
static BLEService g_ctl_svc("7a11a000-0b1d-4e5a-9c3f-5e1d2c3b4a00");
static BLECharacteristic g_rx_chr("7a11a001-0b1d-4e5a-9c3f-5e1d2c3b4a00");
static BLECharacteristic g_tx_chr("7a11a002-0b1d-4e5a-9c3f-5e1d2c3b4a00");
/* Device Information, built here instead of BLEDis so the serial (= device_id) needs an encrypted link. */
static BLEService g_dis_svc(UUID16_SVC_DEVICE_INFORMATION);
static BLECharacteristic g_dis_mfr(UUID16_CHR_MANUFACTURER_NAME_STRING);
static BLECharacteristic g_dis_model(UUID16_CHR_MODEL_NUMBER_STRING);
static BLECharacteristic g_dis_serial(UUID16_CHR_SERIAL_NUMBER_STRING);
static BLECharacteristic g_dis_hw(UUID16_CHR_HARDWARE_REVISION_STRING);
static BLECharacteristic g_dis_fw(UUID16_CHR_FIRMWARE_REVISION_STRING);
/* Battery, built here instead of BLEBas so its notification goes through notify_packet() too. */
static BLEService g_bas_svc(UUID16_SVC_BATTERY);
static BLECharacteristic g_bas_chr(UUID16_CHR_BATTERY_LEVEL);

static uint16_t g_tx_value, g_tx_cccd, g_audio_value, g_audio_cccd, g_bas_value, g_bas_cccd;   /* attribute handles */

/* Radio task(s) -> loop(): latched link state + host lines (core/band_link.c). Link up/down are derived from
 * state on every poll, never queued, so they cannot be dropped. */
static band_link_t g_link;

extern "C" void hal_critical_enter(void) { taskENTER_CRITICAL(); }
extern "C" void hal_critical_exit(void) { taskEXIT_CRITICAL(); }

/* Pairing window, owned by the core (band_device_pairing_*). While closed, every new pairing is refused, so
 * only already-bonded hosts can encrypt a link, and only encrypted links reach the core. */
static volatile bool g_pairing_open = false;
static volatile uint32_t g_pairings_refused = 0;

extern "C" int hal_link_set_pairing(bool open)
{
    g_pairing_open = open;
    return HAL_OK;
}

/* Written in the BLE task (ble_event_cb), in event order. */
static volatile uint16_t g_hw_conn = BLE_CONN_HANDLE_INVALID;   /* the SoftDevice connection, as of the last event */
static volatile uint32_t g_hw_gen;                             /* +1 on every CONNECTED */
static volatile uint32_t g_hw_conn_ms;
static volatile int32_t  g_hvn_credits;                        /* free SoftDevice notification slots */
static volatile uint16_t g_granted_interval, g_granted_latency, g_granted_timeout;   /* as of the last update */
static volatile uint32_t g_granted_seq;                        /* +1 per connect / parameter update */
static ble_gap_addr_t    g_peer_addr;                          /* connection address of g_hw_gen's peer */
/* Pairing admission, latched once per connection at SEC_PARAMS_REQUEST (window open, LESC, 128-bit key). */
static volatile bool     g_pair_seen, g_pair_admitted;
/* A pairing that completed although it was not admitted (should be unreachable: it is disconnected at
 * SEC_PARAMS_REQUEST). Its bond is removed by address once the library's deferred bond write is done. */
static volatile bool     g_late_bond;
static volatile uint32_t g_late_gen;
static ble_gap_addr_t    g_late_addr;

/* Callback-task view (deferred callbacks run in order after the matching event). */
static volatile uint16_t g_conn = BLE_CONN_HANDLE_INVALID;
/* loop() view */
static uint32_t g_core_gen;        /* the connection generation the core's link was brought up on */
static uint32_t g_kicked_gen;
static uint16_t g_audio_packet_index;

/* Disconnect connection generation `gen` if it is still the current one (any task). */
static void kick(uint32_t gen)
{
    vTaskSuspendAll();
    uint16_t conn = g_hw_conn;
    if (conn != BLE_CONN_HANDLE_INVALID && g_hw_gen == gen) sd_ble_gap_disconnect(conn, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    xTaskResumeAll();
}

/* CCCD notification bit of an attribute on connection generation `gen`, read from the SoftDevice. */
static bool cccd_notify_on(uint32_t gen, uint16_t cccd_handle)
{
    uint16_t v = 0;
    ble_gatts_value_t val;
    memset(&val, 0, sizeof val);
    val.len = 2;
    val.p_value = (uint8_t *)&v;
    vTaskSuspendAll();
    uint16_t conn = g_hw_conn;
    uint32_t err = NRF_ERROR_INVALID_STATE;
    if (conn != BLE_CONN_HANDLE_INVALID && g_hw_gen == gen) err = sd_ble_gatts_value_get(conn, cccd_handle, &val);
    xTaskResumeAll();
    return err == NRF_SUCCESS && (v & BLE_GATT_HVX_NOTIFICATION);
}

/* -1 = no connection, 0 = connected but not encrypted, 1 = encrypted; *gen = its generation. */
static int conn_security(uint32_t *gen)
{
    vTaskSuspendAll();   /* the BLE task cannot delete the BLEConnection meanwhile */
    uint16_t conn = g_hw_conn;
    *gen = g_hw_gen;
    BLEConnection *c = conn != BLE_CONN_HANDLE_INVALID ? Bluefruit.Connection(conn) : NULL;
    int s = (c && c->connected()) ? (c->secured() ? 1 : 0) : -1;
    xTaskResumeAll();
    return s;
}

static size_t att_payload(uint32_t gen)
{
    uint16_t mtu = 23;
    vTaskSuspendAll();
    uint16_t conn = g_hw_conn;
    BLEConnection *c = (conn != BLE_CONN_HANDLE_INVALID && g_hw_gen == gen) ? Bluefruit.Connection(conn) : NULL;
    if (c) mtu = c->getMtu();
    xTaskResumeAll();
    return mtu > 3 ? (size_t)mtu - 3 : 20;
}

static bool take_credit(void)
{
    taskENTER_CRITICAL();
    bool ok = g_hvn_credits > 0;
    if (ok) g_hvn_credits--;
    taskEXIT_CRITICAL();
    return ok;
}

static void give_credit(int32_t n)
{
    taskENTER_CRITICAL();
    g_hvn_credits += n;
    if (g_hvn_credits > XIAO_HVN_QSIZE) g_hvn_credits = XIAO_HVN_QSIZE;
    taskEXIT_CRITICAL();
}

/* One notification on connection generation `gen`. Waits up to 100 ms for a free slot (the SoftDevice frees
 * them as packets go out: BLE_GATTS_EVT_HVN_TX_COMPLETE); false if the connection changed or it timed out. */
static bool notify_packet(uint32_t gen, uint16_t value_handle, const uint8_t *data, uint16_t len)
{
    for (uint32_t t0 = millis();;) {
        if (take_credit()) {
            ble_gatts_hvx_params_t p;
            memset(&p, 0, sizeof p);
            uint16_t n = len;
            p.handle = value_handle;
            p.type = BLE_GATT_HVX_NOTIFICATION;
            p.p_len = &n;
            p.p_data = data;
            uint32_t err = NRF_ERROR_INVALID_STATE;
            vTaskSuspendAll();
            uint16_t conn = g_hw_conn;
            if (conn != BLE_CONN_HANDLE_INVALID && g_hw_gen == gen) err = sd_ble_gatts_hvx(conn, &p);
            xTaskResumeAll();
            if (err == NRF_SUCCESS) return true;
            give_credit(1);
            if (err != NRF_ERROR_RESOURCES) return false;
        }
        if (g_hw_gen != gen || millis() - t0 >= 100) return false;
        delay(1);
    }
}

/* ---------------------------------------------------------------- events (BLE task, in order) */

/* Raw SoftDevice events, after Bluefruit's own handling. The library has already answered a pairing request
 * with our parameters when we see it, so a pairing that is not admitted is stopped by disconnecting at once:
 * LE Secure Connections needs several more round trips before any key exists, so no bond is created. */
static void ble_event_cb(ble_evt_t *evt)
{
    uint16_t conn = evt->evt.common_evt.conn_handle;
    switch (evt->header.evt_id) {
    case BLE_GAP_EVT_CONNECTED:
        taskENTER_CRITICAL();
        g_pair_seen = g_pair_admitted = false;
        g_peer_addr = evt->evt.gap_evt.params.connected.peer_addr;
        g_hw_conn_ms = millis();
        g_hvn_credits = XIAO_HVN_QSIZE;
        g_hw_gen++;
        g_hw_conn = conn;
        g_granted_interval = evt->evt.gap_evt.params.connected.conn_params.max_conn_interval;
        g_granted_latency = evt->evt.gap_evt.params.connected.conn_params.slave_latency;
        g_granted_timeout = evt->evt.gap_evt.params.connected.conn_params.conn_sup_timeout;
        g_granted_seq++;
        taskEXIT_CRITICAL();
        break;
    case BLE_GAP_EVT_CONN_PARAM_UPDATE:
        if (conn == g_hw_conn) {
            const ble_gap_conn_params_t *cp = &evt->evt.gap_evt.params.conn_param_update.conn_params;
            g_granted_interval = cp->max_conn_interval;   /* min == max once the central has decided */
            g_granted_latency = cp->slave_latency;
            g_granted_timeout = cp->conn_sup_timeout;
            g_granted_seq++;
        }
        break;
    case BLE_GAP_EVT_DISCONNECTED:
        if (conn == g_hw_conn) {
            taskENTER_CRITICAL();
            g_hw_conn = BLE_CONN_HANDLE_INVALID;
            g_hvn_credits = 0;
            taskEXIT_CRITICAL();
        }
        break;
    case BLE_GATTS_EVT_HVN_TX_COMPLETE:
        if (conn == g_hw_conn) give_credit(evt->evt.gatts_evt.params.hvn_tx_complete.count);
        break;
    case BLE_GAP_EVT_SEC_PARAMS_REQUEST: {
        const ble_gap_sec_params_t *peer = &evt->evt.gap_evt.params.sec_params_request.peer_params;
        /* the decision for this connection, made once: window open, LE Secure Connections, 128-bit key */
        bool admit = g_pairing_open && peer->lesc && peer->max_key_size >= 16;
        g_pair_admitted = admit;
        g_pair_seen = true;
        if (!admit) {
            g_pairings_refused++;
            sd_ble_gap_disconnect(conn, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
        }
        break;
    }
    case BLE_GAP_EVT_AUTH_STATUS: {
        const ble_gap_evt_auth_status_t *st = &evt->evt.gap_evt.params.auth_status;
        /* the latched admission decides, not the window now (it may have closed during an admitted pairing) */
        if (st->auth_status == BLE_GAP_SEC_STATUS_SUCCESS && (!g_pair_seen || !g_pair_admitted || !st->lesc)) {
            g_late_addr = g_peer_addr;
            g_late_gen = g_hw_gen;
            g_late_bond = true;   /* handled in pair_complete_cb, after the bond write */
        }
        break;
    }
    default:
        break;
    }
}

/* ---------------------------------------------------------------- callbacks (callback task, in order) */

static void remove_bond_of(ble_gap_addr_t addr)
{
    bond_keys_t k;
    if (bond_load_keys(BLE_GAP_ROLE_PERIPH, &addr, &k)) bond_remove_key(BLE_GAP_ROLE_PERIPH, &k.peer_id.id_addr_info);
}

static void rx_write_cb(uint16_t conn, BLECharacteristic *chr, uint8_t *data, uint16_t len)
{
    (void)chr;
    if (conn != g_conn) return;
    band_link_radio_rx(&g_link, data, len);
}

static void tx_cccd_cb(uint16_t conn, BLECharacteristic *chr, uint16_t value)
{
    (void)chr;
    /* The CCCD needs an encrypted link (its write permission follows the characteristic's). */
    if (conn != g_conn) return;
    band_link_radio_notify(&g_link, (value & BLE_GATT_HVX_NOTIFICATION) != 0);
}

/* Encrypted: with a stored bond (reconnect) or a pairing admitted inside the window. A bonded host's CCCD
 * state is restored without a CCCD write, so pass it on here. */
static void secured_cb(uint16_t conn)
{
    uint32_t gen = g_hw_gen;
    if (conn != g_conn || conn != g_hw_conn) return;
    if (g_pair_seen) {
        if (!g_pair_admitted) return;   /* refused pairing: never a host link (it is being disconnected) */
    } else {
        /* Re-encryption with a stored bond: only LE Secure Connections bonds are honoured. */
        ble_gap_addr_t addr = g_peer_addr;
        bond_keys_t k;
        if (bond_load_keys(BLE_GAP_ROLE_PERIPH, &addr, &k) && !k.own_enc.enc_info.lesc) {
            bond_remove_key(BLE_GAP_ROLE_PERIPH, &k.peer_id.id_addr_info);
            kick(gen);
            return;
        }
    }
    band_link_radio_secured(&g_link, cccd_notify_on(gen, g_tx_cccd));
}

static void connect_cb(uint16_t conn)
{
    g_conn = conn;
    band_link_radio_connected(&g_link);
    vTaskSuspendAll();   /* the BLE task may delete the BLEConnection: not while we use it */
    BLEConnection *c = conn == g_hw_conn ? Bluefruit.Connection(conn) : NULL;
    if (c) {
        c->requestMtuExchange(XIAO_MTU_MAX);
        /* 2M PHY halves the airtime of every packet (power-budget rule 3). Best effort: the central may refuse,
         * or answer BUSY while another link-layer procedure runs; the link works on 1M either way. */
        c->requestPHY(BLE_GAP_PHY_2MBPS);
    }
    xTaskResumeAll();
}

static void disconnect_cb(uint16_t conn, uint8_t reason)
{
    (void)reason;
    if (conn == g_conn) g_conn = BLE_CONN_HANDLE_INVALID;
    band_link_radio_disconnected(&g_link);
}

/* Queued by the library after its own deferred bond write, so the bond is on flash when this runs. */
static void pair_complete_cb(uint16_t conn, uint8_t auth_status)
{
    (void)conn;
    if (auth_status != BLE_GAP_SEC_STATUS_SUCCESS) return;
    if (g_late_bond) {
        g_late_bond = false;
        remove_bond_of(g_late_addr);   /* by peer address: no BLEConnection needed */
        kick(g_late_gen);
        return;
    }
    band_link_radio_bonded(&g_link);   /* the core closes the pairing window */
}

/* ---------------------------------------------------------------- setup */

static void dis_string(BLECharacteristic &c, const char *s, SecureMode_t read_perm)
{
    uint16_t n = (uint16_t)strlen(s);
    c.setProperties(CHR_PROPS_READ);
    c.setPermission(read_perm, SECMODE_NO_ACCESS);
    c.setFixedLen(n);
    c.begin();
    c.write(s, n);
}

static void ble_init(const char *device_id)
{
    band_link_init(&g_link);
    /* MTU 247, long connection events, 3 queued notifications (XIAO_HVN_QSIZE) */
    Bluefruit.configPrphConn(XIAO_MTU_MAX, 100, XIAO_HVN_QSIZE, BLE_GATTC_WRITE_CMD_TX_QUEUE_SIZE_DEFAULT);
    Bluefruit.begin(1, 0);
    /* The SoftDevice now owns POWER: keep REG1 in DC/DC mode through it (xiao_dcdc_enable set it before). */
    if (sd_power_dcdc_mode_set(NRF_POWER_DCDC_ENABLE) != NRF_SUCCESS) g_dcdc_on = false;
    Bluefruit.setName("TALIA Band");
    Bluefruit.setTxPower(0);
    /* LE Secure Connections only, bonding. No display and no keyboard: IO capability NoInputNoOutput, so the
     * association model is Just Works (no MITM protection). New bonds only inside the pairing window (see
     * ble_event_cb and docs/protocol.md section 1). */
    Bluefruit.Security.setIOCaps(false, false, false);
    Bluefruit.Security.setMITM(false);
    Bluefruit.Security.setSecuredCallback(secured_cb);
    Bluefruit.Security.setPairCompleteCallback(pair_complete_cb);
    Bluefruit.setEventCallback(ble_event_cb);
    Bluefruit.Periph.setConnectCallback(connect_cb);
    Bluefruit.Periph.setDisconnectCallback(disconnect_cb);

    g_dis_svc.begin();
    dis_string(g_dis_mfr, "TALIA", SECMODE_OPEN);
    dis_string(g_dis_model, BAND_MODEL, SECMODE_OPEN);
    dis_string(g_dis_serial, device_id, SECMODE_ENC_NO_MITM);
    dis_string(g_dis_hw, BAND_HW_REVISION, SECMODE_OPEN);
    dis_string(g_dis_fw, BAND_FW_VERSION, SECMODE_OPEN);

    g_bas_svc.begin();
    g_bas_chr.setProperties(CHR_PROPS_READ | CHR_PROPS_NOTIFY);
    g_bas_chr.setPermission(SECMODE_OPEN, SECMODE_NO_ACCESS);
    g_bas_chr.setFixedLen(1);
    g_bas_chr.begin();
    g_bas_chr.write8(0);

    g_ctl_svc.begin();
    g_rx_chr.setProperties(CHR_PROPS_WRITE | CHR_PROPS_WRITE_WO_RESP);
    g_rx_chr.setPermission(SECMODE_NO_ACCESS, SECMODE_ENC_NO_MITM);
    g_rx_chr.setMaxLen(244);
    g_rx_chr.setWriteCallback(rx_write_cb);
    g_rx_chr.begin();
    g_tx_chr.setProperties(CHR_PROPS_NOTIFY);
    g_tx_chr.setPermission(SECMODE_ENC_NO_MITM, SECMODE_NO_ACCESS);
    g_tx_chr.setMaxLen(244);
    g_tx_chr.setCccdWriteCallback(tx_cccd_cb);
    g_tx_chr.begin();

    g_audio_svc.begin();
    g_audio_chr.setProperties(CHR_PROPS_NOTIFY);
    g_audio_chr.setPermission(SECMODE_ENC_NO_MITM, SECMODE_NO_ACCESS);
    g_audio_chr.setMaxLen(244);
    g_audio_chr.begin();
    g_codec_chr.setProperties(CHR_PROPS_READ);
    g_codec_chr.setPermission(SECMODE_ENC_NO_MITM, SECMODE_NO_ACCESS);
    g_codec_chr.setFixedLen(1);
    g_codec_chr.begin();
    g_codec_chr.write8((uint8_t)hal_audio_codec());

    ble_gatts_char_handles_t h = g_tx_chr.handles();
    g_tx_value = h.value_handle;
    g_tx_cccd = h.cccd_handle;
    h = g_audio_chr.handles();
    g_audio_value = h.value_handle;
    g_audio_cccd = h.cccd_handle;
    h = g_bas_chr.handles();
    g_bas_value = h.value_handle;
    g_bas_cccd = h.cccd_handle;

    /* Advertising stays on while no host is connected, so bonded hosts can reconnect; strangers can connect
     * but cannot pair outside the window, and an unencrypted connection is dropped (xiao_poll). */
    Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
    Bluefruit.Advertising.addService(g_ctl_svc);
    Bluefruit.ScanResponse.addName();
    Bluefruit.Advertising.restartOnDisconnect(true);
    Bluefruit.Advertising.setInterval(160, 800);   /* 100 ms fast, 500 ms slow (0.625 ms units) */
    Bluefruit.Advertising.setFastTimeout(30);
    Bluefruit.Advertising.start(0);
}

/* ---------------------------------------------------------------- loop() side */

static void bas_report(uint8_t pct)
{
    g_bas_chr.write8(pct);   /* sd_ble_gatts_value_set on the attribute: no connection involved */
    uint32_t gen = g_hw_gen;
    if (cccd_notify_on(gen, g_bas_cccd)) notify_packet(gen, g_bas_value, &pct, 1);
}

/* Output only while the core's link is still the radio's current link (epoch and connection generation). */
static bool link_out_ok(void)
{
    return g_link.core_up && g_hw_gen == g_core_gen && band_link_current(&g_link);
}

extern "C" int hal_link_send_line(const char *line, size_t len)
{
    uint32_t gen = g_core_gen;
    if (!link_out_ok() || !cccd_notify_on(gen, g_tx_cccd)) return HAL_ERR_STATE;
    size_t room = att_payload(gen);
    for (size_t off = 0; off < len; off += room) {
        size_t n = len - off < room ? len - off : room;
        if (!notify_packet(gen, g_tx_value, (const uint8_t *)line + off, (uint16_t)n)) return HAL_ERR_IO;
    }
    return HAL_OK;
}

static int audio_notify(void *ctx, const uint8_t *data, size_t len)
{
    uint32_t gen = *(uint32_t *)ctx;
    return notify_packet(gen, g_audio_value, data, (uint16_t)len) ? 0 : HAL_ERR_IO;
}

/* ---------------------------------------------------------------- codec 20 (Opus) */

#ifndef BAND_XIAO_CODEC
#define BAND_XIAO_CODEC BAND_CODEC_OPUS   /* build.sh passes BAND_CODEC (default 20) */
#endif
static int g_codec = BAND_CODEC_PCM16;   /* decided once in xiao_init(): Opus only if the encoder came up */
extern "C" int hal_audio_codec(void) { return g_codec; }

/* Encoded packets wait here for notification credits, so a start that arrives while the link is still on the
 * idle interval (a parameter update takes effect only after several connection events) loses nothing for
 * 2.5 s, and the core's tick never blocks on the radio. Only while capture is running: when the PDM stops, or
 * the link changes, whatever is still queued is discarded (no audio after capture off, no buffering across
 * links). Full: the oldest packet is dropped and counted, and its packet_index numbers are skipped so the host
 * sees the loss as a gap (docs/protocol.md section 5); a packet whose notification fails is a gap the same way
 * (band_audio_ble_packetize). */
#define OPUS_FIFO 128                     /* 128 x 20 ms = 2.56 s */
#define OPUS_SLOT 96                      /* CBR packets are BAND_OPUS_PACKET_BYTES (79) */
static struct { uint8_t len; uint8_t data[OPUS_SLOT]; } g_ofifo[OPUS_FIFO];
static uint32_t g_of_r, g_of_w, g_of_gen, g_of_dropped, g_of_drop_logged;

static void ofifo_clear(void) { g_of_r = g_of_w = 0; }

static void ofifo_drain(void)
{
    uint32_t gen = g_core_gen;
    if (g_of_r == g_of_w) return;
    if (!link_out_ok() || g_of_gen != gen || hal_pdm_running() != 1 || !cccd_notify_on(gen, g_audio_cccd)) {
        ofifo_clear();
        return;
    }
    size_t room = att_payload(gen);
    while (g_of_r != g_of_w && g_hvn_credits > 0) {
        const uint8_t *pkt = g_ofifo[g_of_r % OPUS_FIFO].data;
        size_t len = g_ofifo[g_of_r % OPUS_FIFO].len;
        g_of_r++;
        /* one notification per packet once the MTU is exchanged (79 + 3 bytes); split by frame_index before that */
        if (band_audio_ble_packetize(pkt, len, room, &g_audio_packet_index, audio_notify, &gen) < 0) break;
    }
}

static int send_opus(const band_audio_chunk_t *chunk)
{
    uint8_t pkt[BAND_OPUS_MAX_PACKET];
    uint32_t gen = g_core_gen;
    if (!link_out_ok()) {
        ofifo_clear();
        return HAL_ERR_STATE;
    }
    if (chunk->chunk_seq == 1 || g_of_gen != gen) {   /* a new session or a new link: fresh encoder, empty queue */
        band_opus_reset();
        ofifo_clear();
        g_of_gen = gen;
    }
    int n = band_opus_encode(chunk->pcm, chunk->samples, pkt, sizeof pkt);
    if (n < 0 || n > OPUS_SLOT) return HAL_ERR_IO;
    if (g_of_w - g_of_r >= OPUS_FIFO) {
        band_audio_ble_skip(g_ofifo[g_of_r % OPUS_FIFO].len, att_payload(gen), &g_audio_packet_index);
        g_of_r++;
        if (g_of_dropped++ - g_of_drop_logged >= 50 || g_of_drop_logged == 0) {
            g_of_drop_logged = g_of_dropped;
            hal_log(HAL_LOG_WARN, "opus", "link too slow: %lu packets dropped so far", (unsigned long)g_of_dropped);
        }
    }
    g_ofifo[g_of_w % OPUS_FIFO].len = (uint8_t)n;
    memcpy(g_ofifo[g_of_w % OPUS_FIFO].data, pkt, (size_t)n);
    g_of_w++;
    ofifo_drain();
    return HAL_OK;
}

extern "C" int hal_link_send_audio(const band_audio_chunk_t *chunk)
{
    static uint8_t bytes[BAND_CHUNK_SAMPLES * 2];
    if (g_codec == BAND_CODEC_OPUS) return send_opus(chunk);
    uint32_t gen = g_core_gen;
    if (!link_out_ok() || !cccd_notify_on(gen, g_audio_cccd)) return HAL_ERR_STATE;
    size_t n = chunk->samples > BAND_CHUNK_SAMPLES ? BAND_CHUNK_SAMPLES : chunk->samples;
    band_audio_pcm16le(chunk->pcm, n, bytes);
    int rc = band_audio_ble_packetize(bytes, n * 2, att_payload(gen), &g_audio_packet_index, audio_notify, &gen);
    return rc < 0 ? HAL_ERR_IO : HAL_OK;
}

/* Connection parameters the core picked (band_power.c), asked of the central for the core's own connection. */
extern "C" int hal_link_set_conn_params(const band_conn_params_t *p)
{
    uint32_t gen = g_core_gen;
    if (!link_out_ok()) return HAL_ERR_STATE;
    ble_gap_conn_params_t cp;
    cp.min_conn_interval = p->min_interval;
    cp.max_conn_interval = p->max_interval;
    cp.slave_latency = p->latency;
    cp.conn_sup_timeout = p->timeout;
    uint32_t err = NRF_ERROR_INVALID_STATE;
    vTaskSuspendAll();
    uint16_t conn = g_hw_conn;
    if (conn != BLE_CONN_HANDLE_INVALID && g_hw_gen == gen) err = sd_ble_gap_conn_param_update(conn, &cp);
    xTaskResumeAll();
    if (err == NRF_SUCCESS) return HAL_OK;
    hal_log(HAL_LOG_WARN, "ble", "connection parameter request refused (0x%lx)", (unsigned long)err);
    return err == NRF_ERROR_BUSY ? HAL_ERR_STATE : HAL_ERR_IO;
}

static uint32_t g_granted_logged;

void xiao_poll(band_device_t *dev, uint32_t now_ms)
{
    if (g_codec == BAND_CODEC_OPUS) ofifo_drain();
    if (g_granted_seq != g_granted_logged) {
        g_granted_logged = g_granted_seq;
        hal_log(HAL_LOG_INFO, "ble", "connection: interval %u x 1.25 ms, latency %u, timeout %u0 ms", g_granted_interval,
                g_granted_latency, g_granted_timeout);
    }
    /* The radio's live view, independent of the callbacks: a connection exists, is encrypted and has TX
     * notifications on, and (once the core is up) is the same connection the core's link was made on.
     * band_link_poll forces link_down if this disagrees with the latched state. */
    uint32_t gen = 0;
    int sec = conn_security(&gen);
    bool alive = sec == 1 && cccd_notify_on(gen, g_tx_cccd) && (!g_link.core_up || gen == g_core_gen);
    bool was_up = g_link.core_up;
    band_link_poll(&g_link, dev, alive, now_ms);
    if (!was_up && g_link.core_up) {
        g_core_gen = gen;
        g_audio_packet_index = 0;
    }

    /* A connection still not encrypted (an unknown peer: pairing refused, no bond) is dropped after
     * BAND_UNSECURED_LINK_MS while the window is closed, so it cannot hold the only connection slot. kick()
     * only disconnects that same connection generation. */
    if (sec == 0 && gen != g_kicked_gen && !g_pairing_open && now_ms - g_hw_conn_ms >= BAND_UNSECURED_LINK_MS) {
        g_kicked_gen = gen;
        kick(gen);
        hal_log(HAL_LOG_WARN, "ble", "unencrypted connection dropped (no bond, pairing window closed)");
    }
}

/* ====================================================================== power, time, log */

extern "C" int hal_sleep_off(const hal_wake_gpio_t *wake, size_t n)
{
    PDM.end();
    hal_gpio_set(BAND_PIN_REC_LED, 0);
    hal_gpio_set(BAND_PIN_MOTOR, 0);
    Bluefruit.Advertising.restartOnDisconnect(false);
    Bluefruit.Advertising.stop();
    kick(g_hw_gen);
    /* Let the disconnect land (up to 2 s): Bluefruit then saves a bonded host's CCCDs to flash from its
     * callback task, which the FS lock below waits for if it has started. */
    for (uint32_t t0 = millis(); g_hw_conn != BLE_CONN_HANDLE_INVALID && millis() - t0 < 2000;) delay(10);
    /* A wake pad already at its level would wake us at once: wait for the button release (hold_3s). */
    for (uint32_t t0 = millis(); millis() - t0 < 10000;) {
        bool any = false;
        for (size_t i = 0; i < n; i++)
            if (pad_read(wake[i].gpio) == wake[i].level) any = true;
        if (!any) break;
        delay(10);
    }
    delay(100);
    /* Never power off mid-write. Bonds and CCCDs live in LittleFS on the internal flash (InternalFS), written
     * through a 4 kB RAM page cache: a flush erases a whole flash page and rewrites it, so power lost in between
     * would destroy other bonds. Taking the FS mutex waits for any file operation in progress (and its flush)
     * to finish and blocks new ones for good; the flush then commits anything still cached, synchronously. */
    InternalFS._lockFS();
    flash_nrf5x_flush();
    for (size_t i = 0; i < n; i++)
        cfg_input(wake[i].gpio, GPIO_PIN_CNF_PULL_Pullup, wake[i].level ? GPIO_PIN_CNF_SENSE_High : GPIO_PIN_CNF_SENSE_Low);
    /* P0.14 stays an output driven low through System OFF (GPIO configuration is retained). */
    sd_power_system_off();
    return HAL_ERR_STATE;   /* not reached on hardware */
}

extern "C" void hal_delay_us(uint32_t us) { delayMicroseconds(us); }
extern "C" uint32_t hal_time_ms(void) { return millis(); }

extern "C" void hal_log(int level, const char *tag, const char *fmt, ...)
{
    if (!Serial || level > HAL_LOG_INFO) return;
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    Serial.printf("[%lu %s] %s\r\n", (unsigned long)millis(), tag, buf);
}

/* ====================================================================== init */

void xiao_power_pins_init(void)
{
    /* P0.14 low (READ_BAT): enables the 1M/510k divider and keeps P0.31 below VDD while charging. */
    hal_gpio_config_output(BAND_PIN_VBAT_EN, 0);
    /* P0.13 high-Z = 50 mA. It reaches BQ25101 ISET through 2.7k (2.7k to GND sets 50 mA); driving it high
     * would push current into ISET and stop the charge, driving it low selects 100 mA (0.67C). Input buffer
     * disconnected, no pull: nothing loads the ISET node. */
    NRF_P0->PIN_CNF[BAND_PIN_HICHG] = (GPIO_PIN_CNF_DIR_Input << GPIO_PIN_CNF_DIR_Pos) |
                                     (GPIO_PIN_CNF_INPUT_Disconnect << GPIO_PIN_CNF_INPUT_Pos) |
                                     (GPIO_PIN_CNF_PULL_Disabled << GPIO_PIN_CNF_PULL_Pos) |
                                     (GPIO_PIN_CNF_DRIVE_S0S1 << GPIO_PIN_CNF_DRIVE_Pos) |
                                     (GPIO_PIN_CNF_SENSE_Disabled << GPIO_PIN_CNF_SENSE_Pos);
}

/*
 * REG1 DC/DC (bench notes, unpublished). The XIAO nRF52840 (Sense) v1.1 schematic has the DC/DC inductor: L3 10 uH
 * from DCC (U1 ball B3) to the DEC4 net (ball B5). DCCH (AB2) and VDDH (Y2) are tied to VDD, so the
 * chip runs in normal-voltage mode from the 3V3 LDO and REG0 is not used: never set DCDCEN0. Zephyr's xiao_ble
 * board enables the same regulator (reg1 regulator-initial-mode = NRF5X_REG_MODE_DCDC). The register write
 * happens before the SoftDevice is enabled (POWER is restricted afterwards); ble_init() asks the SoftDevice to
 * keep it on with sd_power_dcdc_mode_set().
 */
static void xiao_dcdc_enable(void)
{
    NRF_POWER->DCDCEN = POWER_DCDCEN_DCDCEN_Enabled << POWER_DCDCEN_DCDCEN_Pos;
    g_dcdc_on = (NRF_POWER->DCDCEN & POWER_DCDCEN_DCDCEN_Msk) != 0;   /* read back before the SoftDevice owns POWER */
}

void xiao_init(char *device_id, size_t id_cap, char *boot_id, size_t boot_cap)
{
    /* Battery pins first (again; setup() already called this before Serial.begin). */
    xiao_power_pins_init();
    xiao_dcdc_enable();
    cfg_input(BAND_PIN_CHG_N, GPIO_PIN_CNF_PULL_Pullup, GPIO_PIN_CNF_SENSE_Disabled);
    hal_gpio_config_input(BAND_PIN_BUTTON);
    analogReadResolution(12);
    /* The VBAT divider is 1M/510k (338k source, no capacitor on P0.31). The core's default 3 us acquisition
     * is specified for <= 10k; the nRF52840 SAADC needs 40 us for <= 800k (20 us covers <= 400k). */
    analogSampleTime(40);

    snprintf(device_id, id_cap, "band-%06lx", (unsigned long)(NRF_FICR->DEVICEID[0] & 0xFFFFFFu));
    /* The codec is fixed for this boot before the codec characteristic and the core read it. */
    g_codec = BAND_CODEC_PCM16;
    if (BAND_XIAO_CODEC == BAND_CODEC_OPUS) {
        if (band_opus_init() == HAL_OK) g_codec = BAND_CODEC_OPUS;
        else hal_log(HAL_LOG_ERROR, "opus", "encoder unavailable: streaming PCM16 (codec 0) this boot");
    }
    ble_init(device_id);
    uint8_t rnd[4] = {0};
    for (int tries = 0; tries < 100 && sd_rand_application_vector_get(rnd, sizeof rnd) != NRF_SUCCESS; tries++) delay(1);
    snprintf(boot_id, boot_cap, "boot-%02x%02x%02x%02x", rnd[0], rnd[1], rnd[2], rnd[3]);
    xiao_battery_service(0);
    hal_log(HAL_LOG_INFO, "power", "REG1 DC/DC %s", g_dcdc_on ? "on" : "NOT on (LDO mode)");
}
