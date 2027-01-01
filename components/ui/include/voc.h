#pragma once

/*
 * Check VOC maths. Pure logic, no hardware, so it can be tested on a PC.
 *
 * The BME680 gives a gas resistance that falls when there are more VOCs. The absolute value means
 * little (it differs per sensor and drifts), so this only compares with a baseline taken earlier.
 */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float smooth_ohms;     /* 0 = no reading yet */
    float baseline_ohms;   /* 0 = no baseline yet */
    bool rebase_pending;   /* take the next reading as the baseline */
} voc_t;

void voc_reset(voc_t *v);
void voc_request_baseline(voc_t *v);        /* "the air right now is the reference" */
void voc_update(voc_t *v, uint32_t ohms);   /* feed one valid gas reading */

/* -1 = far fewer VOCs, 0 = same as the baseline, +1 = far more. False if there is no baseline yet. */
bool voc_level(const voc_t *v, float *level);
