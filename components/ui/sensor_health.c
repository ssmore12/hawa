#include "sensor_health.h"

void health_set_faulted(health_t *h) {
    *h = (health_t){.fails = HEALTH_FAIL_LIMIT, .wait_s = HEALTH_RETRY_S, .faulted = true};
}

health_step_t health_next(health_t *h) {
    if (!h->faulted || h->fails == 0) return HEALTH_READ;   /* fails == 0: just restarted, see if it reads */
    if (h->wait_s > 0) {
        h->wait_s--;
        return HEALTH_WAIT;
    }
    return HEALTH_RETRY;
}

void health_read_done(health_t *h, bool ok) {
    if (ok) {
        *h = (health_t){0};
    } else if (h->faulted || ++h->fails >= HEALTH_FAIL_LIMIT) {
        health_set_faulted(h);
    }
}

void health_retry_done(health_t *h, bool ok) {
    if (ok) {
        h->fails = 0;
    } else {
        h->wait_s = HEALTH_RETRY_S;
    }
}
