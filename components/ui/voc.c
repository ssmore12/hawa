#include "voc.h"
#include <math.h>

#define VOC_SMOOTHING 0.3f   /* weight of the newest reading; about 3 s of lag at 1 reading/s */

void voc_reset(voc_t *v) {
    *v = (voc_t){0};
}

void voc_request_baseline(voc_t *v) {
    v->rebase_pending = true;
}

void voc_update(voc_t *v, uint32_t ohms) {
    if (ohms == 0) return;
    if (v->smooth_ohms <= 0.0f) {
        v->smooth_ohms = (float)ohms;
    } else {
        v->smooth_ohms += VOC_SMOOTHING * ((float)ohms - v->smooth_ohms);
    }
    if (v->rebase_pending) {
        v->baseline_ohms = v->smooth_ohms;
        v->rebase_pending = false;
    }
}

bool voc_level(const voc_t *v, float *level) {
    if (v->baseline_ohms <= 0.0f || v->smooth_ohms <= 0.0f) return false;
    /* log2 makes the scale symmetric: half the resistance = +1, double = -1 */
    float l = log2f(v->baseline_ohms / v->smooth_ohms);
    *level = l > 1.0f ? 1.0f : (l < -1.0f ? -1.0f : l);
    return true;
}
