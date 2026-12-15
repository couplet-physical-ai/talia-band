/*
 * compat/sk_amp.h - the Band has no speaker or amplifier. The vendored capture gate (sk_rec.c) mutes the
 * amplifier before capture; on the Band that step is a no-op that always confirms (sk_amp_none.c).
 */
#ifndef SK_AMP_H
#define SK_AMP_H

#include <stdbool.h>

typedef struct {
    bool capture_lock;   /* mirrors sk_rec's lock, for tests */
} sk_amp_t;

void sk_amp_init(sk_amp_t *amp);
/* Called only by sk_rec.c. Always HAL_OK: there is nothing to mute. */
int  sk_amp_capture_lock(sk_amp_t *amp, bool locked);

#endif
