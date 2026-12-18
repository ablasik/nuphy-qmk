/*
Copyright 2026 @ Dmytro <https://github.com/ablasik/nuphy-qmk>
SPDX-License-Identifier: GPL-2.0-or-later

Host unit tests for the extended macro grammar walker.

Build and run (no QMK needed):
  cc -std=c11 -Wall -Wextra -I. ../nuphy_seq_grammar.c test_nuphy_seq_grammar.c -o /tmp/nuphy_seq_test && /tmp/nuphy_seq_test
(The cc invocation runs from keyboards/nuphy/air75_v2/ansi/test/; see also
TEST_REPORT.md.)
*/

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "nuphy_seq_grammar.h"

// ---- test source: a byte array with a hard end ---------------------------

typedef struct {
    const uint8_t *data;
    uint16_t len;
    uint16_t pos;
    bool exhausted; // simulate a source that ends before any NUL
} test_src_t;

static int test_getter(void *arg) {
    test_src_t *s = (test_src_t *)arg;
    if (s->exhausted || s->pos >= s->len) {
        return -1;
    }
    return s->data[s->pos++];
}

static nuphy_seq_scan_result_t scan_bytes(const uint8_t *data, uint16_t len) {
    test_src_t s = {.data = data, .len = len, .pos = 0, .exhausted = false};
    return nuphy_seq_walk_scan(test_getter, &s);
}

// Collect all events of a walk into an event log.
typedef struct {
    nuphy_ev_kind_t kinds[32];
    uint8_t values[32];
    uint32_t mss[32];
    uint8_t count;
    nuphy_seq_status_t err;
    bool has_err;
} event_log_t;

static void walk_log(const uint8_t *data, uint16_t len, event_log_t *log) {
    memset(log, 0, sizeof(*log));
    test_src_t s = {.data = data, .len = len, .pos = 0, .exhausted = false};
    nuphy_seq_walker_t w;
    nuphy_seq_walker_init(&w, test_getter, &s);
    for (;;) {
        nuphy_seq_event_t ev;
        bool got = nuphy_seq_walker_step(&w, &ev);
        if (!got) {
            continue;
        }
        if (ev.kind == NUPHY_EV_END) {
            return;
        }
        if (ev.kind == NUPHY_EV_ERR) {
            log->err = ev.status;
            log->has_err = true;
            return;
        }
        assert(log->count < 32);
        log->kinds[log->count] = ev.kind;
        log->values[log->count] = ev.value;
        log->mss[log->count] = ev.ms;
        log->count++;
    }
}

#define TAP(kc) ((uint8_t[]){SS_QMK_PREFIX, SS_TAP_CODE, (kc)})
// Helper macros for building byte arrays in tests.
#define ARR(...) ((const uint8_t[]){__VA_ARGS__})
#define LEN(a) (sizeof(a) / sizeof((a)[0]))

// ---- tests ---------------------------------------------------------------

static void test_empty_segment(void) {
    uint8_t seg[] = {0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
    assert(r.action_count == 0);
}

static void test_plain_macro_unchanged(void) {
    // {KC_F18}hello{200} encoded: tap F18(0x6A), 'h','e','l','l','o', delay 200
    uint8_t seg[] = {SS_QMK_PREFIX, SS_TAP_CODE, 0x6A,
                     'h', 'e', 'l', 'l', 'o',
                     SS_QMK_PREFIX, SS_DELAY_CODE, '2', '0', '0', '|', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
    assert(r.action_count == 2); // tap + delay (chars are not actions)
}

static void test_chord_macro(void) {
    // C(G(KC_Q)) style chord: down CTRL, down GUI, tap Q, up GUI, up CTRL
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DOWN_CODE, 0xE1,
                     SS_QMK_PREFIX, SS_DOWN_CODE, 0xE7,
                     SS_QMK_PREFIX, SS_TAP_CODE, 0x14,
                     SS_QMK_PREFIX, SS_UP_CODE, 0xE7,
                     SS_QMK_PREFIX, SS_UP_CODE, 0xE1, 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
    assert(r.action_count == 5);
}

static void test_extended_all_channels(void) {
    struct {
        const char *name;
        uint8_t channel;
    } cases[] = {
        {"[[NUPHY:RF]]", 0},
        {"[[NUPHY:BL_1]]", 1},
        {"[[NUPHY:BL_2]]", 2},
        {"[[NUPHY:BL_3]]", 3},
    };
    for (unsigned c = 0; c < 4; c++) {
        uint8_t seg[64];
        uint16_t n = 0;
        // prefix: tap F18 + delay 200
        seg[n++] = SS_QMK_PREFIX; seg[n++] = SS_TAP_CODE; seg[n++] = 0x6A;
        seg[n++] = SS_QMK_PREFIX; seg[n++] = SS_DELAY_CODE;
        seg[n++] = '2'; seg[n++] = '0'; seg[n++] = '0'; seg[n++] = '|';
        uint16_t mlen = (uint16_t)strlen(cases[c].name);
        memcpy(seg + n, cases[c].name, mlen);
        n += mlen;
        seg[n++] = 0;
        nuphy_seq_scan_result_t r = scan_bytes(seg, n);
        assert(r.status == NUPHY_SEQ_STATUS_EXTENDED);
        assert(r.channel == cases[c].channel);
        assert(r.action_count == 2);
    }
}

static void test_event_order(void) {
    // tap F18, delay 200, marker BL_1
    uint8_t seg[] = {SS_QMK_PREFIX, SS_TAP_CODE, 0x6A,
                     SS_QMK_PREFIX, SS_DELAY_CODE, '2', '0', '0', '|',
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'B', 'L', '_', '1', ']', ']', 0};
    event_log_t log;
    walk_log(seg, LEN(seg), &log);
    assert(!log.has_err);
    assert(log.count == 3);
    assert(log.kinds[0] == NUPHY_EV_TAP && log.values[0] == 0x6A);
    assert(log.kinds[1] == NUPHY_EV_DELAY && log.mss[1] == 200);
    assert(log.kinds[2] == NUPHY_EV_MARKER && log.values[2] == 1);
}

static void test_nonterminal_marker(void) {
    uint8_t seg[] = {'[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'R', 'F', ']', ']',
                     SS_QMK_PREFIX, SS_TAP_CODE, 0x2C, 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_NONTERMINAL);
}

static void test_multiple_markers(void) {
    uint8_t seg[] = {'[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'R', 'F', ']', ']',
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'B', 'L', '_', '1', ']', ']', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_NONTERMINAL); // second marker is non-terminal
}

static void test_bad_channel(void) {
    uint8_t seg[] = {'[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'B', 'T', '_', '1', ']', ']', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_BAD_CHANNEL);
}

static void test_truncated_marker(void) {
    uint8_t seg[] = {'[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'B', 'L', '_', '1', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_TRUNCATED);
}

static void test_truncated_action(void) {
    uint8_t seg[] = {SS_QMK_PREFIX, SS_TAP_CODE, 0}; // keycode byte missing
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_SYNTAX);
}

static void test_prefix_with_null_is_clean_end(void) {
    uint8_t seg[] = {SS_QMK_PREFIX, 0}; // prefix then segment end: upstream stops cleanly
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
}

static void test_delay_range(void) {
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DELAY_CODE, '9', '9', '9', '9', '9', '9', '9', '|', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_DELAY_RANGE);
}

static void test_delay_max_ok(void) {
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DELAY_CODE, '6', '0', '0', '0', '0', '|', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
}

static void test_delay_without_digits(void) {
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DELAY_CODE, '|', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_SYNTAX);
}

static void test_delay_without_terminator(void) {
    // delay 100 followed directly by a tap (no '|')
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DELAY_CODE, '1', '0', '0',
                     SS_QMK_PREFIX, SS_TAP_CODE, 0x2C, 0};
    event_log_t log;
    walk_log(seg, LEN(seg), &log);
    assert(!log.has_err);
    assert(log.count == 2);
    assert(log.kinds[0] == NUPHY_EV_DELAY && log.mss[0] == 100);
    assert(log.kinds[1] == NUPHY_EV_TAP && log.values[1] == 0x2C);
}

static void test_delay_at_segment_end(void) {
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DELAY_CODE, '5', '0', '0', 0};
    event_log_t log;
    walk_log(seg, LEN(seg), &log);
    assert(!log.has_err);
    assert(log.count == 1);
    assert(log.kinds[0] == NUPHY_EV_DELAY && log.mss[0] == 500);
}

static void test_literal_brackets_not_reserved(void) {
    // "[[NUPHY" without the colon is literal text
    uint8_t seg[] = {'[', '[', 'N', 'U', 'P', 'H', 'Y', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
}

static void test_lone_bracket_at_end(void) {
    // segment ending with a literal '[' must stay ordinary text
    uint8_t seg[] = {'a', 'b', '[', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);

    // source exhausted mid-candidate: also ordinary text
    event_log_t log;
    uint8_t seg2[] = {'a', '['};
    walk_log(seg2, LEN(seg2), &log);
    assert(!log.has_err);
    assert(log.count == 2);
    assert(log.kinds[0] == NUPHY_EV_CHAR && log.values[0] == 'a');
    assert(log.kinds[1] == NUPHY_EV_CHAR && log.values[1] == '[');
}

static void test_literal_then_marker(void) {
    // "[[[NUPHY:RF]]": leading literal bracket, then the marker
    uint8_t seg[] = {'[',
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'R', 'F', ']', ']', 0};
    event_log_t log;
    walk_log(seg, LEN(seg), &log);
    assert(!log.has_err);
    assert(log.count == 2);
    assert(log.kinds[0] == NUPHY_EV_CHAR && log.values[0] == '[');
    assert(log.kinds[1] == NUPHY_EV_MARKER && log.values[1] == 0);
}

static void test_exhausted_full_prefix_truncated(void) {
    // "[[NUPHY:" established, source ends without NUL: truncated marker
    nuphy_seq_scan_result_t r = scan_bytes(ARR('[', '[', 'N', 'U', 'P', 'H', 'Y', ':'), 8);
    assert(r.status == NUPHY_SEQ_STATUS_ERR_TRUNCATED);
}

static void test_exhausted_short_prefix_literal(void) {
    // "[[NUP" then source ends: never a reserved marker, literal text
    event_log_t log;
    uint8_t seg[] = {'[', '[', 'N', 'U', 'P'};
    walk_log(seg, LEN(seg), &log);
    assert(!log.has_err);
    // 5 literal chars
    assert(log.count == 5);
    for (uint8_t i = 0; i < 5; i++) {
        assert(log.kinds[i] == NUPHY_EV_CHAR);
    }
    assert(log.values[0] == '[');
}

static void test_marker_token_overflow_is_literal(void) {
    // token longer than the buffer: stays literal text, no crash, no marker
    uint8_t seg[64];
    uint16_t n = 0;
    const char *pre = "[[NUPHY:";
    memcpy(seg + n, pre, 8); n += 8;
    for (int i = 0; i < 30; i++) seg[n++] = 'X';
    seg[n++] = ']'; seg[n++] = ']'; seg[n++] = 0;
    nuphy_seq_scan_result_t r = scan_bytes(seg, n);
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
}

static void test_chars_and_text(void) {
    uint8_t seg[] = {'h', 'i', 0};
    event_log_t log;
    walk_log(seg, LEN(seg), &log);
    assert(!log.has_err);
    assert(log.count == 2);
    assert(log.kinds[0] == NUPHY_EV_CHAR && log.values[0] == 'h');
    assert(log.kinds[1] == NUPHY_EV_CHAR && log.values[1] == 'i');
}

static void test_full_buffer_no_nul_exhausts(void) {
    // pathological: cap reached without NUL -> source exhausted -> clean end
    uint8_t seg[] = {'a', 'b', 'c'};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
}

// ---- balance (review finding: unmatched DOWN must not reach the switch) ----

static void test_unbalanced_down_at_marker(void) {
    // a key-down with no matching up, then the marker
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DOWN_CODE, 0x2C,
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'R', 'F', ']', ']', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_UNBALANCED);
}

static void test_balanced_chord_then_marker_ok(void) {
    // down E1, down E7, up E7, up E1, then the marker: balanced, valid
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DOWN_CODE, 0xE1,
                     SS_QMK_PREFIX, SS_DOWN_CODE, 0xE7,
                     SS_QMK_PREFIX, SS_UP_CODE, 0xE7,
                     SS_QMK_PREFIX, SS_UP_CODE, 0xE1,
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'B', 'L', '_', '1', ']', ']', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_EXTENDED);
    assert(r.channel == 1);
}

static void test_stray_up_rejected(void) {
    // an up with nothing held, then the marker
    uint8_t seg[] = {SS_QMK_PREFIX, SS_UP_CODE, 0x2C,
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'R', 'F', ']', ']', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_UNBALANCED);
}

static void test_crossed_releases_rejected(void) {
    // down A, down B, up A (crossed), then the marker
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DOWN_CODE, 0x2C,
                     SS_QMK_PREFIX, SS_DOWN_CODE, 0x2D,
                     SS_QMK_PREFIX, SS_UP_CODE, 0x2C,
                     '[', '[', 'N', 'U', 'P', 'H', 'Y', ':', 'R', 'F', ']', ']', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_ERR_UNBALANCED);
}

static void test_stack_overflow_rejected(void) {
    // more unmatched downs than the stack holds, then the marker
    uint8_t seg[64];
    uint16_t n = 0;
    for (int i = 0; i < NUPHY_W_STACK_MAX + 1; i++) {
        seg[n++] = SS_QMK_PREFIX;
        seg[n++] = SS_DOWN_CODE;
        seg[n++] = (uint8_t)(0x20 + i);
    }
    const char *mk = "[[NUPHY:RF]]";
    memcpy(seg + n, mk, 12);
    n += 12;
    seg[n++] = 0;
    nuphy_seq_scan_result_t r = scan_bytes(seg, n);
    assert(r.status == NUPHY_SEQ_STATUS_ERR_UNBALANCED);
}

static void test_unbalanced_plain_macro_unchanged(void) {
    // ordinary macro (no marker) with an unmatched down keeps stock semantics
    uint8_t seg[] = {SS_QMK_PREFIX, SS_DOWN_CODE, 0x2C, 'x', 0};
    nuphy_seq_scan_result_t r = scan_bytes(seg, LEN(seg));
    assert(r.status == NUPHY_SEQ_STATUS_NORMAL);
}

int main(void) {
    test_empty_segment();
    test_plain_macro_unchanged();
    test_chord_macro();
    test_extended_all_channels();
    test_event_order();
    test_nonterminal_marker();
    test_multiple_markers();
    test_bad_channel();
    test_truncated_marker();
    test_truncated_action();
    test_prefix_with_null_is_clean_end();
    test_delay_range();
    test_delay_max_ok();
    test_delay_without_digits();
    test_delay_without_terminator();
    test_delay_at_segment_end();
    test_literal_brackets_not_reserved();
    test_lone_bracket_at_end();
    test_literal_then_marker();
    test_exhausted_full_prefix_truncated();
    test_exhausted_short_prefix_literal();
    test_marker_token_overflow_is_literal();
    test_chars_and_text();
    test_full_buffer_no_nul_exhausts();
    test_unbalanced_down_at_marker();
    test_balanced_chord_then_marker_ok();
    test_stray_up_rejected();
    test_crossed_releases_rejected();
    test_stack_overflow_rejected();
    test_unbalanced_plain_macro_unchanged();
    printf("all grammar tests passed\n");
    return 0;
}
