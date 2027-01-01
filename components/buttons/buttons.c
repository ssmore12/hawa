#include "buttons.h"
#include <stddef.h>
#include "driver/gpio.h"

#define DEBOUNCE_SAMPLES 3 /* a new level must hold for this many polls (30 ms) */

typedef struct {
    button_id_t id;
    gpio_num_t pin;
    int last_raw, stable, same_count;
} button_t;

static button_t buttons[] = {
    {BTN_UP,    GPIO_NUM_6,  1, 1, 0},
    {BTN_DOWN,  GPIO_NUM_7,  1, 1, 0},
    {BTN_LEFT,  GPIO_NUM_8,  1, 1, 0},
    {BTN_RIGHT, GPIO_NUM_9,  1, 1, 0},
    {BTN_OK,    GPIO_NUM_10, 1, 1, 0},
};

#define BUTTON_COUNT (sizeof(buttons) / sizeof(buttons[0]))

esp_err_t buttons_init(void) {
    gpio_config_t config = {
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    for (size_t i = 0; i < BUTTON_COUNT; i++) {
        config.pin_bit_mask |= 1ULL << buttons[i].pin;
    }
    return gpio_config(&config);
}

button_id_t buttons_poll(void) {
    /* Returning early skips the remaining buttons until the next poll, 10 ms later,
     * so two buttons pressed together are reported one after the other. */
    for (size_t i = 0; i < BUTTON_COUNT; i++) {
        button_t *b = &buttons[i];
        int raw = gpio_get_level(b->pin);
        if (raw != b->last_raw) {
            b->last_raw = raw;
            b->same_count = 1;
        } else if (b->same_count < DEBOUNCE_SAMPLES) {
            b->same_count++;
        }

        if (b->same_count >= DEBOUNCE_SAMPLES && raw != b->stable) {
            b->stable = raw;
            if (raw == 0) {
                return b->id;
            }
        }
    }
    return BTN_NONE;
}
