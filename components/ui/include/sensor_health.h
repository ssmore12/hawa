#pragma once

/*
 * Decides, for one sensor, when to read it, when to call it broken, and when to try restarting it.
 * Pure logic (no I2C), so it can be tested on a PC. Call health_next() once per poll (1 s).
 */

#include <stdbool.h>

#define HEALTH_FAIL_LIMIT 5   /* failed reads in a row before the sensor counts as broken */
#define HEALTH_RETRY_S    5   /* polls between restart attempts */

typedef enum {
    HEALTH_READ,    /* read it, then call health_read_done() */
    HEALTH_RETRY,   /* restart it, then call health_retry_done() */
    HEALTH_WAIT,    /* leave it alone this time */
} health_step_t;

typedef struct {
    int fails;
    int wait_s;      /* seconds until the next restart attempt */
    bool faulted;    /* cleared only by a good read, not by a restart that was merely acknowledged */
} health_t;

void health_set_faulted(health_t *h);
health_step_t health_next(health_t *h);
void health_read_done(health_t *h, bool ok);
void health_retry_done(health_t *h, bool ok);
