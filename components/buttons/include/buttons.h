#pragma once
#include "esp_err.h"

typedef enum {
    BTN_NONE,
    BTN_UP,
    BTN_DOWN,
    BTN_LEFT,
    BTN_RIGHT,
    BTN_OK,
} button_id_t;

/* Configure the five button pins as inputs with pull-ups (pressed = 0). */
esp_err_t buttons_init(void);

/* Call every BUTTONS_POLL_MS. Returns a newly pressed button once per press, or BTN_NONE. */
button_id_t buttons_poll(void);

#define BUTTONS_POLL_MS 10
