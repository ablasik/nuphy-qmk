/* Shared stub quantum.h for host executor tests. Provides only what nuphy_seq.c
 * and the doubles need. Not part of the firmware build. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    struct {
        bool pressed;
    } event;
} keyrecord_t;

#define QK_MACRO     0x7700
#define QK_MACRO_MAX 0x777F
#define KC_NO        0
#define RGB_OFF      0

uint32_t timer_read32(void);
uint32_t timer_elapsed32(uint32_t then);

void tap_code(uint16_t keycode);
void register_code(uint16_t keycode);
void unregister_code(uint16_t keycode);

void rgb_matrix_set_color(int idx, uint32_t color);
void rgb_matrix_update_pwm_buffers(void);
