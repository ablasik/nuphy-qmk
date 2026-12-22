/*
Copyright 2026 @ Dmytro <https://github.com/ablasik/nuphy-qmk>

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

// Shared streaming grammar walker for extended NuPhy VIA macros. No QMK
// dependencies: this header and nuphy_seq_grammar.c compile on the host for
// unit tests (see test/test_nuphy_seq_grammar.c).
//
// Wire format (one macro segment, NUL-terminated):
//   0x01 0x01 <kc>          tap            (SS_QMK_PREFIX + SS_TAP_CODE)
//   0x01 0x02 <kc>          key down       (SS_DOWN_CODE)
//   0x01 0x03 <kc>          key up         (SS_UP_CODE)
//   0x01 0x04 <digits> '|'  delay in ms    (SS_DELAY_CODE; '|' optional)
//   any other byte          literal character
//
// One reserved marker may appear as literal text and must be terminal:
//   [[NUPHY:BL_1]] / [[NUPHY:BL_2]] / [[NUPHY:BL_3]] / [[NUPHY:RF]]
// Channel values match the board's link-mode constants:
//   RF -> 0 (LINK_RF_24), BL_1 -> 1 (LINK_BT_1), BL_2 -> 2, BL_3 -> 3.
//
// The walker is resumable: each nuphy_seq_walker_step() call pulls bytes from
// a getter callback and returns at most one event. A DELAY event tells the
// caller to wait ms milliseconds before the next step. This lets the board
// run long sequences without blocking key scanning or radio servicing.

#include <stdbool.h>
#include <stdint.h>

// Send String opcodes (quantum/send_string/send_string_keycodes.h). Duplicated
// here so the walker stays dependency-free; nuphy_seq.c cross-checks them
// with static asserts at build time.
#define SS_QMK_PREFIX 1
#define SS_TAP_CODE 1
#define SS_DOWN_CODE 2
#define SS_UP_CODE 3
#define SS_DELAY_CODE 4

// Upper bound for a single delay, in milliseconds. VIA has no documented
// delay limit; this bounds runaway values and arithmetic overflow.
#define NUPHY_SEQ_MAX_DELAY_MS 60000u

typedef enum {
    NUPHY_W_STATE_INIT = 0,
    NUPHY_W_STATE_NORMAL,
    NUPHY_W_STATE_ACTION_TYPE,
    NUPHY_W_STATE_ACTION_KEY,
    NUPHY_W_STATE_DELAY_DIGITS,
    NUPHY_W_STATE_MARKER_CAND,
    NUPHY_W_STATE_MARKER_TOKEN,
    NUPHY_W_STATE_MARKER_CLOSE,
    NUPHY_W_STATE_MARKER_TAIL,
    NUPHY_W_STATE_DONE,
    NUPHY_W_STATE_ERROR,
} nuphy_w_state_t;

typedef enum {
    NUPHY_EV_NONE = 0,
    NUPHY_EV_TAP,
    NUPHY_EV_DOWN,
    NUPHY_EV_UP,
    NUPHY_EV_DELAY,
    NUPHY_EV_CHAR,
    NUPHY_EV_MARKER,
    NUPHY_EV_END,
    NUPHY_EV_ERR,
} nuphy_ev_kind_t;

typedef enum {
    NUPHY_SEQ_STATUS_NORMAL = 0, // walked to end without a marker
    NUPHY_SEQ_STATUS_EXTENDED,   // exactly one terminal marker seen
    // A second marker, or content after the marker, is a non-terminal error.
    NUPHY_SEQ_STATUS_ERR_NONTERMINAL,
    // An extended macro must not leave keys pressed: every key-down needs a
    // matching key-up (LIFO order) before the terminal marker. An unmatched
    // down, an up with nothing held, a crossed release, or a down stack
    // deeper than NUPHY_W_STACK_MAX is rejected before any side effect —
    // otherwise the no-op switch path (already-active target or wired) would
    // leave the key pressed indefinitely.
    NUPHY_SEQ_STATUS_ERR_UNBALANCED,
    NUPHY_SEQ_STATUS_ERR_BAD_CHANNEL,
    NUPHY_SEQ_STATUS_ERR_TRUNCATED,
    NUPHY_SEQ_STATUS_ERR_SYNTAX,
    NUPHY_SEQ_STATUS_ERR_DELAY_RANGE,
} nuphy_seq_status_t;

typedef struct {
    nuphy_ev_kind_t kind;
    uint8_t value;             // keycode, character, or channel
    uint32_t ms;               // delay length (EV_DELAY)
    nuphy_seq_status_t status; // error status (EV_ERR)
} nuphy_seq_event_t;

// Marker resolution buffer: 8-byte prefix + token (max 8) + closing bracket,
// with headroom. A separate pending queue holds bytes re-injected after a
// failed marker attempt; re-injection is inserted at the queue head so it is
// processed before the bytes that follow it in the stream.
#define NUPHY_W_SCRATCH_SIZE 32
#define NUPHY_W_PEND_SIZE 48
#define NUPHY_W_MARKER_PREFIX_LEN 8
#define NUPHY_W_MARKER_TOKEN_MAX 8
// Bound for unmatched key-down tracking. Chords are a handful of keys;
// deeper stacks are rejected instead of risking unbounded state.
#define NUPHY_W_STACK_MAX 16

typedef struct {
    nuphy_w_state_t state;
    int (*getter)(void *arg); // returns next byte, or -1 when source exhausted
    void *arg;
    uint8_t scratch[NUPHY_W_SCRATCH_SIZE];
    uint8_t scratch_len;
    uint8_t pend[NUPHY_W_PEND_SIZE]; // re-injection queue
    uint8_t pend_len;                // bytes in queue
    uint8_t pend_pos;                // next byte to feed from the queue
    uint8_t action_type;   // tap/down/up pending in ACTION_KEY
    uint8_t delay_digits;  // digit count of the delay being parsed
    uint8_t held_stack[NUPHY_W_STACK_MAX]; // unmatched key-downs, LIFO
    uint8_t held_depth;
    uint32_t ms_acc;       // delay accumulation
    uint16_t consumed;     // bytes pulled from the getter
    uint8_t markers;       // markers seen (scan bookkeeping)
    uint8_t channel;       // channel of the (single) marker seen
    uint16_t action_count; // tap/down/up/delay events emitted
} nuphy_seq_walker_t;

typedef struct {
    nuphy_seq_status_t status;
    uint8_t channel;      // valid when status == EXTENDED
    uint16_t consumed;    // bytes pulled from the getter
    uint16_t action_count;
} nuphy_seq_scan_result_t;

void nuphy_seq_walker_init(nuphy_seq_walker_t *w, int (*getter)(void *), void *arg);

// Advance the walker. Returns true when *ev carries an event, false when the
// walker reached a terminal state without emitting (the terminal event is
// returned once: step after DONE/ERROR still returns the END/ERR event once).
// Simpler contract: the function always fills *ev; kind NUPHY_EV_NONE means
// "no event this step, keep stepping"; kinds DONE/ERROR are final.
bool nuphy_seq_walker_step(nuphy_seq_walker_t *w, nuphy_seq_event_t *ev);

// Run the walker to completion (scan only, no side effects). The getter must
// be synchronous and bounded; a getter returning -1 ends the source.
nuphy_seq_scan_result_t nuphy_seq_walk_scan(int (*getter)(void *), void *arg);

// Exact channel names and their link-mode values, for docs and tests.
extern const char *const nuphy_seq_channel_names[4];
extern const uint8_t nuphy_seq_channel_values[4];
