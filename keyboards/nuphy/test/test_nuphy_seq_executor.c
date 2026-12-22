/* Shared executor-level host tests for nuphy_seq.c (review item 4): queue
 * ordering, drain timeouts, cancellation, key releases, tap hold timing.
 *
 * Compiled and run by test/run_executor_tests.sh, which stages
 * nuphy_seq.c next to stub headers and links it with executor_doubles.c.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "nuphy_seq.h"
#include "nuphy_seq_grammar.h"
#include "user_kb.h"
#include "executor_doubles.h"

// ---- helpers --------------------------------------------------------------

// Mimic housekeeping: one task() call per millisecond.
static void pump(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        g_now++;
        nuphy_seq_task();
    }
}

static keyrecord_t press_rec = {.event = {.pressed = true}};
static keyrecord_t release_rec = {.event = {.pressed = false}};

static bool press_macro(uint8_t id) {
    return nuphy_seq_handle_keycode(QK_MACRO + id, &press_rec);
}

static bool release_macro(uint8_t id) {
    return nuphy_seq_handle_keycode(QK_MACRO + id, &release_rec);
}

// Byte-array builders for macro segments.
#define TAP(kc) SS_QMK_PREFIX, SS_TAP_CODE, (kc)
#define DOWN(kc) SS_QMK_PREFIX, SS_DOWN_CODE, (kc)
#define UP(kc) SS_QMK_PREFIX, SS_UP_CODE, (kc)
#define DELAY(...) SS_QMK_PREFIX, SS_DELAY_CODE, __VA_ARGS__, '|'
#define MK_1 'B', 'L', '_', '1'
#define MK_2 'B', 'L', '_', '2'
#define MK_R 'R', 'F'
#define MK_PRE '[', '[', 'N', 'U', 'P', 'H', 'Y', ':'
#define MK_END ']', ']'

static void load_one(const uint8_t *seg, uint16_t len) {
    const uint8_t *segs[1] = {seg};
    uint16_t lens[1] = {len};
    nvm_load(segs, lens, 1);
}

// Walk the log from index `from` and compare (name, value) pairs in order.
static int check_log_seq(int from, const char *const *names, const int *values, int count) {
    for (int k = 0; k < count; k++) {
        int found = -1;
        for (int i = from; i < g_log_count; i++) {
            if (strcmp(g_log[i].name, names[k]) == 0 && g_log[i].value == values[k]) {
                found = i;
                break;
            }
        }
        if (found < 0) {
            return -1;
        }
        from = found + 1;
    }
    return from;
}

// ---- scenarios ------------------------------------------------------------

// 1. Order and tap-hold timing: tap F18, delay 200, switch BL_1.
static void test_order_and_hold(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), DELAY('2', '0', '0'),
                           MK_PRE, MK_1, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_2; // start on BT2, switch to BT1

    assert(press_macro(0));
    pump(700);

    assert(!nuphy_seq_busy());
    // Blocking tap_code must never be used.
    assert(log_count_of("tap") == 0);
    // down at ~0, up at ~50 (hold), no break (nothing held at switch time).
    int i_down = log_index_of("down", 0);
    int i_up = log_index_of("up", 0);
    assert(i_down >= 0 && i_up > i_down);
    assert(g_log[i_down].value == 0x6A);
    assert(g_log[i_up].value == 0x6A);
    uint32_t hold = g_log[i_up].time - g_log[i_down].time;
    assert(hold >= 48 && hold <= 55); // 50 ms hold, 1 ms pump granularity
    // No held keys -> break_all_key must NOT be called.
    assert(log_count_of("break") == 0);
    // Switch dispatched with the right channel, after the delay + guard.
    int i_cmd = log_index_of("cmd", 0);
    int i_setlink = log_index_of("setlink", 0);
    assert(i_setlink >= 0 && i_cmd > i_setlink);
    assert(g_log[i_setlink].value == LINK_BT_1);
    assert(g_log[i_cmd].value == CMD_SET_LINK);
    assert(g_log[i_cmd].time > g_log[i_up].time + 200); // delay honored
    assert(dev_info.link_mode == LINK_BT_1);
    assert(log_count_of("led") == 4 && log_count_of("ledflush") == 1);
    // QK_MACRO releases are never consumed: the core ignores them, and not
    // tracking them survives a lost release (layer switch while held).
    assert(!release_macro(0));
}

// 2. Unmatched DOWN before the marker: rejected before execution, even when
//    the switch target differs (review finding: it would leave the key held).
static void test_unbalanced_rejected(void) {
    doubles_reset();
    const uint8_t seg[] = {DOWN(0x2C), MK_PRE, MK_R, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_1; // target RF differs from the start link

    assert(press_macro(0)); // consumed: rejected, nothing runs
    pump(700);

    assert(!nuphy_seq_busy());
    assert(g_log_count == 0);
    assert(dev_info.link_mode == LINK_BT_1);
}

// 2b. Regression for the review finding: unmatched DOWN followed by a marker
//     that hits a NO-OP switch path (already-active target, wired). Before
//     balance validation this registered the key and then skipped the release,
//     leaving it pressed indefinitely. Now the macro is rejected up front.
static void test_unbalanced_noop_paths_rejected(void) {
    const uint8_t seg[] = {DOWN(0x2C), MK_PRE, MK_1, MK_END};

    // Already on the target channel.
    doubles_reset();
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_1; // marker target == active link
    assert(press_macro(0));
    pump(700);
    assert(!nuphy_seq_busy());
    assert(g_log_count == 0); // key never pressed -> nothing can stick
    assert(log_count_of("down") == 0 && log_count_of("break") == 0);
    assert(dev_info.link_mode == LINK_BT_1);

    // Wired mode.
    doubles_reset();
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_USB;
    assert(press_macro(0));
    pump(700);
    assert(!nuphy_seq_busy());
    assert(g_log_count == 0);
    assert(log_count_of("down") == 0);
    assert(dev_info.link_mode == LINK_USB);

    // Sanity: the same macro shape WITH a matching up runs normally.
    doubles_reset();
    const uint8_t seg_ok[] = {DOWN(0x2C), UP(0x2C), MK_PRE, MK_1, MK_END};
    load_one(seg_ok, sizeof(seg_ok));
    dev_info.link_mode = LINK_BT_2;
    assert(press_macro(0));
    pump(700);
    assert(!nuphy_seq_busy());
    assert(log_count_of("down") == 1 && log_count_of("up") == 1);
    assert(dev_info.link_mode == LINK_BT_1);
}

// 3. Explicit down/up pair: nothing held at the marker -> no break call,
//    switch after the final up.
static void test_drain_order(void) {
    doubles_reset();
    const uint8_t seg[] = {DOWN(0x2C), UP(0x2C), MK_PRE, MK_R, MK_END};
    load_one(seg, sizeof(seg));

    assert(press_macro(0));
    pump(700);

    assert(log_count_of("break") == 0);
    assert(log_index_of("cmd", 0) > log_index_of("up", 1));
    assert(dev_info.link_mode == LINK_RF_24);
}

// 4. Drain PRE timeout: queue never empties -> abort, no switch, queue dropped.
static void test_drain_pre_timeout(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), MK_PRE, MK_1, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_2; // target BL_1 differs from the start link
    g_queue_empty = false; // reports never delivered

    assert(press_macro(0));
    pump(800);

    assert(!nuphy_seq_busy());
    assert(log_count_of("down") == 1 && log_count_of("up") == 1); // tap ran
    assert(log_count_of("cmd") == 0);                             // no switch
    assert(log_count_of("setlink") == 0);
    assert(log_count_of("break") == 1); // stale queue dropped
    assert(dev_info.link_mode == LINK_BT_2); // unchanged
}

// 5. Drain POST timeout: release flush never completes -> abort, no switch.
static void test_drain_post_timeout(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), MK_PRE, MK_2, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_1; // switch to BL_2

    assert(press_macro(0));
    // Let the tap run with the queue jammed...
    g_queue_empty = false;
    pump(70);
    // ...briefly empty so DRAIN_PRE passes...
    g_queue_empty = true;
    pump(2);
    // ...then jammed again for DRAIN_POST.
    g_queue_empty = false;
    pump(800);

    assert(!nuphy_seq_busy());
    assert(log_count_of("cmd") == 0);   // no switch
    assert(log_count_of("break") == 1); // abort cleanup
    assert(dev_info.link_mode == LINK_BT_1);
}

// 6. External link change cancels; no switch, no extra releases.
static void test_cancel_on_link_change(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), DELAY('5', '0', '0'),
                           MK_PRE, MK_1, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_2;

    assert(press_macro(0));
    pump(120); // mid-delay
    dev_info.link_mode = LINK_BT_3; // user switched by hand
    pump(800);

    assert(!nuphy_seq_busy());
    assert(log_count_of("cmd") == 0);
    assert(log_count_of("setlink") == 0);
    assert(log_count_of("break") == 0); // silent cancel: external path released
    assert(dev_info.link_mode == LINK_BT_3);
}

// 7. Already on target: actions run, switch is a full no-op.
static void test_noop_already_on_target(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), MK_PRE, MK_1, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_1; // already the target

    assert(press_macro(0));
    pump(700);

    assert(!nuphy_seq_busy());
    assert(log_count_of("down") == 1 && log_count_of("up") == 1); // actions ran
    assert(log_count_of("break") == 0);  // no release storm
    assert(log_count_of("cmd") == 0);    // no switch command
    assert(log_count_of("setlink") == 0);
}

// 8. Wired: actions run, switch skipped (stock policy).
static void test_wired_noop(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), MK_PRE, MK_R, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_USB;

    assert(press_macro(0));
    pump(700);

    assert(!nuphy_seq_busy());
    assert(log_count_of("down") == 1 && log_count_of("up") == 1);
    assert(log_count_of("break") == 0);
    assert(log_count_of("cmd") == 0);
    assert(dev_info.link_mode == LINK_USB);
}

// 9. Chord ordering: down E1, down E7, tap 14 (held 50 ms), up E7, up E1.
static void test_chord_order(void) {
    doubles_reset();
    const uint8_t seg[] = {DOWN(0xE1), DOWN(0xE7), TAP(0x14), UP(0xE7), UP(0xE1),
                           MK_PRE, MK_2, MK_END};
    load_one(seg, sizeof(seg));
    dev_info.link_mode = LINK_BT_1;

    assert(press_macro(0));
    pump(700);

    const char *names[6] = {"down", "down", "down", "up", "up", "up"};
    const int values[6] = {0xE1, 0xE7, 0x14, 0x14, 0xE7, 0xE1};
    assert(check_log_seq(0, names, values, 6) > 0);
    assert(log_count_of("break") == 0); // all released by the macro itself
    assert(dev_info.link_mode == LINK_BT_2);
}

// 10. Busy rejection and invalid-macro rejection: no side effects.
static void test_busy_and_invalid(void) {
    doubles_reset();
    const uint8_t seg0[] = {TAP(0x6A), MK_PRE, MK_1, MK_END};
    const uint8_t seg1[] = {'h', 'i'}; // ordinary macro
    const uint8_t seg2[] = {MK_PRE, 'B', 'T', '_', '1', MK_END}; // invalid channel
    const uint8_t *segs[3] = {seg0, seg1, seg2};
    uint16_t lens[3] = {sizeof(seg0), sizeof(seg1), sizeof(seg2)};
    nvm_load(segs, lens, 3);

    // Invalid macro: consumed, nothing runs.
    int log_before = g_log_count;
    assert(press_macro(2));   // invalid: consumed, nothing runs
    assert(!release_macro(2)); // releases are never consumed
    assert(g_log_count == log_before);
    assert(!nuphy_seq_busy());

    // Ordinary macro: not consumed by the sequencer (stock path runs it).
    assert(!press_macro(1));
    assert(g_log_count == log_before);

    // Start the extended sequence; a second macro press is rejected.
    assert(press_macro(0));
    assert(press_macro(1)); // busy rejection, consumed
    assert(press_macro(0)); // same key again, consumed
    assert(g_log_count == log_before); // nothing ran yet (no ticks passed)
    pump(700);
    assert(!nuphy_seq_busy());
    assert(log_count_of("down") == 1); // only macro 0's tap ran
    // Releases fall through to the core (harmless): macro 1's press was
    // consumed by the busy rejection, but no release tracking is needed.
    assert(!release_macro(0));
    assert(!release_macro(1));
    // After the sequence finished, new macros start normally.
    assert(!press_macro(1));
}

// 11. Aborted buffer write (last byte != 0): stock no-op behavior preserved.
static void test_aborted_buffer_noop(void) {
    doubles_reset();
    const uint8_t seg[] = {TAP(0x6A), MK_PRE, MK_1, MK_END};
    load_one(seg, sizeof(seg));
    g_nvm[g_nvm_size - 1] = 0xFF; // simulate aborted buffer write

    assert(!press_macro(0)); // fall through to stock path (which no-ops)
    pump(700);
    assert(g_log_count == 0);
    assert(!nuphy_seq_busy());
}

int main(void) {
    test_order_and_hold();
    test_unbalanced_rejected();
    test_unbalanced_noop_paths_rejected();
    test_drain_order();
    test_drain_pre_timeout();
    test_drain_post_timeout();
    test_cancel_on_link_change();
    test_noop_already_on_target();
    test_wired_noop();
    test_chord_order();
    test_busy_and_invalid();
    test_aborted_buffer_noop();
    printf("all executor tests passed\n");
    return 0;
}
