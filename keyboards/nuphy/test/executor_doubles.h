/* NuPhy shared test API for the executor-level host tests. Not part of the
 * firmware build; compiled only by test/run_executor_tests.sh. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define LOG_MAX 512

typedef struct {
    char name[24];
    int value;
    uint32_t time;
} log_entry_t;

extern log_entry_t g_log[];
extern int g_log_count;

extern uint32_t g_now;        // fake clock, milliseconds
extern uint8_t g_nvm[];       // fake macro NVM
extern uint32_t g_nvm_size;
extern bool g_queue_empty;    // default answer of rf_queue.is_empty()

// Reset all doubles to a known state: link BT_1 connected, empty queue,
// empty macro NVM, empty log, clock at 0.
void doubles_reset(void);

// Load the macro NVM image: segments separated and terminated by NUL,
// final byte NUL. count = number of segments (macros 0..count-1).
void nvm_load(const uint8_t *const *segments, const uint16_t *seglens, int count);

// Log helpers
int log_count_of(const char *name);
int log_index_of(const char *name, int occurrence); // -1 when absent
