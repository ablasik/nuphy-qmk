/* Shared stub rf_queue.h for host executor tests; shape mirrors the real header. */
#pragma once
#include "quantum.h"

typedef struct {
    uint8_t cmd;
    uint8_t length;
    uint8_t repeat;
    uint8_t buffer[16];
} report_buffer_t;

typedef struct {
    bool (*enqueue)(report_buffer_t *report);
    bool (*dequeue)(report_buffer_t *report);
    bool (*is_empty)(void);
    void (*clear)(void);
} rf_queue_t;
