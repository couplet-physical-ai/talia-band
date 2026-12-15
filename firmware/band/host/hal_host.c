#include "hal_host.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "band_config.h"
#include "band_pins.h"

#define NPINS 48

static struct {
    uint32_t now;
    int      level[NPINS];
    bool     output[NPINS];
    bool     led_stuck_low;
    /* PDM */
    bool     pdm_running, pdm_start_fail, pdm_stop_fail, pdm_unknown, pdm_silent;
    uint32_t pdm_start_ms;
    uint64_t pdm_produced;
    uint32_t pdm_starts;
    double   phase;
    /* link */
    char     lines[HAL_HOST_MAX_LINES][1100];
    size_t   nlines;
    uint32_t chunks, audio_violations;
    band_audio_chunk_t last_chunk;
    char     last_stream[16], last_session[BAND_ID_MAX + 1];
    int16_t  last_pcm[BAND_CHUNK_SAMPLES];
    /* battery / power / log */
    int      bat_pct, bat_mv, codec;
    bool     charging, bat_fail;
    band_conn_params_t conn_last;
    bool     conn_have, conn_fail;
    uint32_t conn_calls;
    bool     off_called, refuse_off;
    bool     pairing_open, pairing_fail;
    uint32_t pairing_calls;
    int      crit_depth;
    uint32_t crit_violations;
    bool     log_on;
    uint32_t log_errors;
} H;

void hal_host_reset(void)
{
    int codec = H.codec;   /* a test sets the codec before boot(), which resets */
    memset(&H, 0, sizeof H);
    H.bat_pct = 82;
    H.bat_mv = 3900;
    H.codec = codec;
}

void hal_host_set_time(uint32_t now_ms) { H.now = now_ms; }
void hal_host_set_battery(int pct, bool charging) { H.bat_pct = pct; H.charging = charging; }
void hal_host_set_battery_fails(bool fail) { H.bat_fail = fail; }
void hal_host_set_battery_mv(int mv) { H.bat_mv = mv; }
void hal_host_set_codec(int codec) { H.codec = codec; }
uint32_t hal_host_conn_calls(void) { return H.conn_calls; }
const band_conn_params_t *hal_host_conn_last(void) { return H.conn_have ? &H.conn_last : NULL; }
void hal_host_conn_fails(bool fail) { H.conn_fail = fail; }
void hal_host_set_log(bool on) { H.log_on = on; }

void hal_host_led_stuck_low(bool stuck)
{
    H.led_stuck_low = stuck;
    if (stuck) H.level[BAND_PIN_REC_LED] = 0;
}

void hal_host_pdm_start_fails(bool fail) { H.pdm_start_fail = fail; }
void hal_host_pdm_stop_fails(bool fail) { H.pdm_stop_fail = fail; }
void hal_host_pdm_running_unknown(bool unknown) { H.pdm_unknown = unknown; }
void hal_host_pdm_silent(bool silent) { H.pdm_silent = silent; }

int hal_host_pad(int gpio) { return (gpio >= 0 && gpio < NPINS) ? H.level[gpio] : -1; }
bool hal_host_pdm_is_running(void) { return H.pdm_running; }
uint32_t hal_host_pdm_starts(void) { return H.pdm_starts; }
size_t hal_host_nlines(void) { return H.nlines; }
const char *hal_host_line(size_t i) { return i < H.nlines ? H.lines[i] : NULL; }
void hal_host_clear_lines(void) { H.nlines = 0; }
uint32_t hal_host_audio_chunks(void) { return H.chunks; }
const band_audio_chunk_t *hal_host_last_chunk(void) { return H.chunks ? &H.last_chunk : NULL; }
const char *hal_host_last_stream(void) { return H.last_stream; }
const char *hal_host_last_session(void) { return H.last_session; }
uint32_t hal_host_audio_violations(void) { return H.audio_violations; }
bool hal_host_off_called(void) { return H.off_called; }
void hal_host_refuse_off(bool refuse) { H.refuse_off = refuse; }
bool hal_host_pairing_open(void) { return H.pairing_open; }
uint32_t hal_host_pairing_calls(void) { return H.pairing_calls; }
void hal_host_pairing_fails(bool fail) { H.pairing_fail = fail; }
uint32_t hal_host_critical_violations(void) { return H.crit_violations; }
int hal_host_critical_depth(void) { return H.crit_depth; }

void hal_critical_enter(void)
{
    if (H.crit_depth != 0) H.crit_violations++;
    H.crit_depth++;
}

void hal_critical_exit(void)
{
    if (H.crit_depth != 1) H.crit_violations++;
    H.crit_depth--;
}
uint32_t hal_host_log_errors(void) { return H.log_errors; }

/* ---------------------------------------------------------------- vendored hal.h subset */

int hal_gpio_config_output(int gpio, int initial_level)
{
    if (gpio < 0 || gpio >= NPINS) return HAL_ERR_ARG;
    H.output[gpio] = true;
    return hal_gpio_set(gpio, initial_level);
}

int hal_gpio_config_input(int gpio)
{
    if (gpio < 0 || gpio >= NPINS) return HAL_ERR_ARG;
    H.output[gpio] = false;
    return HAL_OK;
}

int hal_gpio_set(int gpio, int level)
{
    if (gpio < 0 || gpio >= NPINS || !H.output[gpio]) return HAL_ERR_ARG;
    if (gpio == BAND_PIN_REC_LED && H.led_stuck_low) {
        H.level[gpio] = 0;   /* the write "succeeds" but the pad does not follow: only readback can tell */
        return HAL_OK;
    }
    H.level[gpio] = level ? 1 : 0;
    return HAL_OK;
}

int hal_gpio_get(int gpio, int *level)
{
    if (gpio < 0 || gpio >= NPINS) return HAL_ERR_ARG;
    *level = H.level[gpio];
    return HAL_OK;
}

int hal_adc_read_mv(int gpio, int *mv)
{
    (void)gpio;
    *mv = 0;
    return HAL_ERR_NODEV;
}

int hal_sleep_off(const hal_wake_gpio_t *wake, size_t n)
{
    (void)wake;
    (void)n;
    if (H.refuse_off) return HAL_ERR_STATE;
    H.off_called = true;
    return HAL_OK;
}

void hal_delay_us(uint32_t us) { (void)us; }
uint32_t hal_time_ms(void) { return H.now; }

void hal_log(int level, const char *tag, const char *fmt, ...)
{
    if (level == HAL_LOG_ERROR) H.log_errors++;
    if (!H.log_on) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[%6u %s] ", (unsigned)H.now, tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

/* ---------------------------------------------------------------- band_hal.h */

int hal_pdm_start(uint32_t sample_rate_hz)
{
    if (sample_rate_hz != BAND_MIC_RATE_HZ) return HAL_ERR_ARG;
    if (H.pdm_start_fail) return HAL_ERR_IO;
    if (H.pdm_running) return HAL_ERR_STATE;
    H.pdm_running = true;
    H.pdm_start_ms = H.now;
    H.pdm_produced = 0;
    H.pdm_starts++;
    return HAL_OK;
}

int hal_pdm_stop(void)
{
    if (H.pdm_stop_fail) return HAL_ERR_TIMEOUT;
    H.pdm_running = false;
    return HAL_OK;
}

int hal_pdm_running(void)
{
    if (H.pdm_unknown) return -1;
    return H.pdm_running ? 1 : 0;
}

int hal_pdm_read(int16_t *pcm, size_t max, size_t *got)
{
    *got = 0;
    if (!H.pdm_running) return HAL_ERR_STATE;
    if (H.pdm_silent) return HAL_OK;
    uint64_t due = (uint64_t)(H.now - H.pdm_start_ms) * (BAND_MIC_RATE_HZ / 1000u);
    size_t n = (size_t)(due - H.pdm_produced);
    if (n > max) n = max;
    for (size_t i = 0; i < n; i++) {
        /* synthetic 220 Hz tone at -20 dBFS: never real audio */
        pcm[i] = (int16_t)(3277.0 * sin(H.phase));
        H.phase += 2.0 * 3.14159265358979 * 220.0 / BAND_MIC_RATE_HZ;
        if (H.phase > 6.283185307179586) H.phase -= 6.283185307179586;
    }
    H.pdm_produced += n;
    *got = n;
    return HAL_OK;
}

int hal_link_send_line(const char *line, size_t len)
{
    if (H.nlines >= HAL_HOST_MAX_LINES || len == 0 || len >= sizeof H.lines[0]) return HAL_ERR_FULL;
    if (line[len - 1] != '\n') return HAL_ERR_ARG;
    memcpy(H.lines[H.nlines], line, len - 1);
    H.lines[H.nlines][len - 1] = '\0';
    H.nlines++;
    return HAL_OK;
}

int hal_link_send_audio(const band_audio_chunk_t *chunk)
{
    if (H.level[BAND_PIN_REC_LED] != 1 || !H.pdm_running) H.audio_violations++;
    H.chunks++;
    H.last_chunk = *chunk;
    snprintf(H.last_stream, sizeof H.last_stream, "%s", chunk->stream);
    snprintf(H.last_session, sizeof H.last_session, "%s", chunk->session_id);
    memcpy(H.last_pcm, chunk->pcm, sizeof H.last_pcm);
    H.last_chunk.pcm = H.last_pcm;
    H.last_chunk.stream = H.last_stream;
    H.last_chunk.session_id = H.last_session;
    return HAL_OK;
}

int hal_link_set_pairing(bool open)
{
    H.pairing_calls++;
    if (H.pairing_fail) return HAL_ERR_IO;
    H.pairing_open = open;
    return HAL_OK;
}

int hal_battery_read_mv(int *vbat_mv)
{
    if (H.bat_fail) return HAL_ERR_IO;
    *vbat_mv = H.bat_mv;
    return HAL_OK;
}

int hal_link_set_conn_params(const band_conn_params_t *p)
{
    H.conn_calls++;
    if (H.conn_fail) return HAL_ERR_IO;
    H.conn_last = *p;
    H.conn_have = true;
    return HAL_OK;
}

int hal_audio_codec(void) { return H.codec; }

int hal_battery_read(int *pct, bool *charging)
{
    if (H.bat_fail) return HAL_ERR_IO;
    *pct = H.bat_pct;
    *charging = H.charging;
    return HAL_OK;
}
