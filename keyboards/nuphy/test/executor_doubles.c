/* Shared test doubles for the executor-level host tests: fake clock, fake macro
 * NVM, fake RF queue, and a call log for every QMK/board function the
 * executor touches. Compiled only by test/run_executor_tests.sh. */
#include <stdio.h>
#include <string.h>

#include "nuphy_seq.h"
#include "nuphy_seq_grammar.h"
#include "user_kb.h"
#include "rf_queue.h"
#include "send_string.h"
#include "nvm_dynamic_keymap.h"
#include "dynamic_keymap.h"
#include "quantum.h"

#include "executor_doubles.h"

log_entry_t g_log[LOG_MAX];
int g_log_count = 0;
uint32_t g_now = 0;
uint8_t g_nvm[4096];
uint32_t g_nvm_size = 0;
bool g_queue_empty = true;

DEV_INFO_STRUCT dev_info = {0};
uint8_t rf_sw_temp = 0;
led_index_t led_idx = {0};

static void log_add(const char *name, int value) {
    if (g_log_count < LOG_MAX) {
        snprintf(g_log[g_log_count].name, sizeof(g_log[g_log_count].name), "%s", name);
        g_log[g_log_count].value = value;
        g_log[g_log_count].time = g_now;
        g_log_count++;
    }
}

void doubles_reset(void) {
    memset(g_log, 0, sizeof(g_log));
    g_log_count = 0;
    g_now = 0;
    memset(g_nvm, 0, sizeof(g_nvm));
    g_nvm_size = 0;
    g_queue_empty = true;
    dev_info.link_mode = LINK_BT_1;
    dev_info.rf_state = RF_CONNECT;
    dev_info.rf_channel = LINK_BT_1;
    dev_info.ble_channel = LINK_BT_1;
    rf_sw_temp = 0;
    for (int i = 0; i < 4; i++) {
        led_idx.LINK[i] = i;
    }
}

void nvm_load(const uint8_t *const *segments, const uint16_t *seglens, int count) {
    uint32_t n = 0;
    for (int s = 0; s < count; s++) {
        memcpy(&g_nvm[n], segments[s], seglens[s]);
        n += seglens[s];
        g_nvm[n++] = 0; // segment terminator
    }
    // Macro buffer layout rule checked by dynamic_keymap_macro_send / the
    // sequencer: the last byte of the buffer must be NUL.
    if (n == 0) {
        g_nvm[n++] = 0;
    }
    g_nvm_size = n;
}

int log_count_of(const char *name) {
    int c = 0;
    for (int i = 0; i < g_log_count; i++) {
        if (strcmp(g_log[i].name, name) == 0) {
            c++;
        }
    }
    return c;
}

int log_index_of(const char *name, int occurrence) {
    int seen = 0;
    for (int i = 0; i < g_log_count; i++) {
        if (strcmp(g_log[i].name, name) == 0) {
            if (seen++ == occurrence) {
                return i;
            }
        }
    }
    return -1;
}

// ---- fake clock -----------------------------------------------------------

uint32_t timer_read32(void) { return g_now; }
uint32_t timer_elapsed32(uint32_t then) { return g_now - then; }

// ---- QMK key functions ----------------------------------------------------

void tap_code(uint16_t keycode) {
    log_add("tap", keycode); // the sequencer must NOT use blocking tap_code
}

void register_code(uint16_t keycode) { log_add("down", keycode); }
void unregister_code(uint16_t keycode) { log_add("up", keycode); }

// ---- RGB ------------------------------------------------------------------

void rgb_matrix_set_color(int idx, uint32_t color) {
    (void)color;
    log_add("led", idx);
}
void rgb_matrix_update_pwm_buffers(void) { log_add("ledflush", 0); }

// ---- board functions ------------------------------------------------------

// Mirrors the real set_link_mode(): rf_sw_temp becomes the active link.
void set_link_mode(void) {
    log_add("setlink", rf_sw_temp);
    dev_info.link_mode = rf_sw_temp;
    dev_info.rf_channel = rf_sw_temp;
    dev_info.ble_channel = rf_sw_temp;
}

// Mirrors the real break_all_key(): release everything and drop the queue.
void break_all_key(void) {
    log_add("break", 0);
    g_queue_empty = true;
}

uint8_t uart_send_cmd(uint8_t cmd, uint8_t ack_cnt, uint8_t delayms) {
    (void)ack_cnt;
    (void)delayms;
    log_add("cmd", cmd);
    return 0;
}

void send_char_with_delay(char ascii_code, uint8_t interval) {
    (void)interval;
    log_add("char", (uint8_t)ascii_code);
}

// ---- fake macro NVM -------------------------------------------------------

uint32_t nvm_dynamic_keymap_macro_size(void) { return g_nvm_size; }

void nvm_dynamic_keymap_macro_read_buffer(uint32_t offset, uint32_t size, uint8_t *data) {
    for (uint32_t i = 0; i < size; i++) {
        data[i] = (offset + i < g_nvm_size) ? g_nvm[offset + i] : 0;
    }
}

// ---- fake RF queue --------------------------------------------------------

static bool doubles_is_empty(void) { return g_queue_empty; }
static bool doubles_enqueue(report_buffer_t *report) { (void)report; return true; }
static bool doubles_dequeue(report_buffer_t *report) { (void)report; return false; }
static void doubles_clear(void) { g_queue_empty = true; }

rf_queue_t rf_queue = {
    .enqueue = doubles_enqueue,
    .dequeue = doubles_dequeue,
    .is_empty = doubles_is_empty,
    .clear = doubles_clear,
};
