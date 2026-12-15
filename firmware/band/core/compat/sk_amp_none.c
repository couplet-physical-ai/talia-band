#include "sk_amp.h"

#include "hal.h"

void sk_amp_init(sk_amp_t *amp)
{
    amp->capture_lock = false;
}

int sk_amp_capture_lock(sk_amp_t *amp, bool locked)
{
    amp->capture_lock = locked;
    return HAL_OK;
}
