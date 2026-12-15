/*
 * opus_shim.c - the one HAL function firmware/band/core/band_codec.c needs, for the emulator's codec-20 library
 * (band_opus.py). Encoder errors go to stderr; audio is never logged.
 */
#include <stdarg.h>
#include <stdio.h>

#include "hal.h"

void hal_log(int level, const char *tag, const char *fmt, ...)
{
    va_list ap;
    if (level > HAL_LOG_WARN) return;
    fprintf(stderr, "band-emulator %s: ", tag);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
