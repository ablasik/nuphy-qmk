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

// Shared NuPhy adapter for the extended macro sequencer: runs one NVM macro segment
// byte by byte, non-blocking, and dispatches the terminal wireless switch
// through the same helpers the stock LNK_RF / LNK_BLE1..3 keycodes use
// (set_link_mode + uart_send_cmd(CMD_SET_LINK), see ansi.c and link_prev()).
//
// Timing notes:
// - Delays and the inter-action interval are timer-driven (timer_read32 /
//   timer_elapsed32, wrap-safe), so key scanning, radio servicing and the
//   watchdog are never stalled by a long sequence delay.
// - Taps are scheduled, not blocking: register_code on one tick,
//   unregister_code after NUPHY_SEQ_TAP_HOLD_MS (default 50 ms, matching the
//   stock COMBO_HOLD_MS rationale: the 2 ms TAP_CODE_DELAY used by tap_code()
//   proved too short for some hosts over Bluetooth/2.4G).
// - The switch itself reuses uart_send_cmd(), which blocks ~20 ms like the
//   stock key-release path does; it runs from housekeeping context, the same
//   context as every other key event.
// - Literal characters go through send_char_with_delay(), the same function
//   the stock macro path uses; those calls block for a few interval-ms each,
//   mirroring upstream macro behaviour.
//
// Switch flow (supervisor review 2026-12-18):
//   1. SWITCH_CHECK: skip everything below when the keyboard is wired or
//      already on the target channel (stock no-op policy) — no break_all_key,
//      no drain, no switch command.
//   2. DRAIN_PRE: wait for the RF report queue to empty so the macro's HID
//      reports are delivered on the source connection before anything else
//      happens (bounded by NUPHY_SEQ_DRAIN_TIMEOUT_MS).
//   3. RELEASE: release held keys with break_all_key() (only when keys are
//      actually held), which also drops stale queued reports.
//   4. DRAIN_POST: wait for the release report to flush (queue empty plus a
//      short guard), bounded the same way.
//   5. SWITCH: dispatch through the stock helpers.
//   If delivery cannot complete within a stage timeout, the sequence aborts
//   WITHOUT switching: stale queued reports are dropped (they must not surface
//   on a different host later) and held keys are released.
//
// Safety notes:
// - The segment is fully validated by the grammar walker before the first
//   side effect (nuphy_seq_walk_scan). The executor re-walks the same bytes
//   with the same logic, so an ERR event mid-run means buffer corruption;
//   the sequence then aborts and releases any held keys.
// - An external link change (dial switch, Fn+Tab, cable) while a sequence is
//   pending cancels it. The external switch path already released all keys
//   (switch_dev_link / LNK_* press handler), so cancellation does not resend
//   releases onto the wrong host.
// - While a sequence runs, a second macro start is rejected (no side effect).
// - The sequencer never sets f_rf_sw_press, so the long-press pairing path
//   (user_key_press -> CMD_NEW_ADV) cannot be triggered by a sequence.

#include "quantum.h"

#include "nuphy_seq.h"
#include "nuphy_seq_grammar.h"
#include "user_kb.h"
#include "rf_queue.h"
#include "send_string.h"
#include "dynamic_keymap.h"
#include "nvm_dynamic_keymap.h"

// rf.c owns the queue; it declares the extern locally there, same pattern.
extern rf_queue_t rf_queue;

// Cross-check the opcodes duplicated in nuphy_seq_grammar.h: including both
// headers compiles clean only while the definitions are token-identical, and
// the asserts below pin the effective values.
#include "send_string_keycodes.h"
_Static_assert(SS_QMK_PREFIX == 1 && SS_TAP_CODE == 1 && SS_DOWN_CODE == 2 &&
                   SS_UP_CODE == 3 && SS_DELAY_CODE == 4,
               "Send String opcodes drifted from nuphy_seq_grammar.h");

// Inter-action pause after each scheduled key event, matching the interval
// the stock macro playback uses (DYNAMIC_KEYMAP_MACRO_DELAY, config.h).
#define NUPHY_SEQ_INTERVAL DYNAMIC_KEYMAP_MACRO_DELAY

// Hold time between key-down and key-up for scheduled taps. Compile-time
// configurable; default matches the stock combo hold rationale in ansi.c
// (2 ms TAP_CODE_DELAY proved too short for some hosts over BT/2.4G).
#ifndef NUPHY_SEQ_TAP_HOLD_MS
#define NUPHY_SEQ_TAP_HOLD_MS 50
#endif

// Short guard after the release report, on top of the queue-empty check, so
// the radio has time to flush before CMD_SET_LINK. Pending hardware
// validation; tune from TEST_REPORT measurements if needed.
#define NUPHY_SEQ_SWITCH_GUARD_MS 100

// Per-stage bound for waiting on the RF report queue. If the queue cannot
// empty within this window, the switch is aborted (delivery not confirmed).
#define NUPHY_SEQ_DRAIN_TIMEOUT_MS 300

// Held-key tracking depth (modifiers plus a few keys). On overflow the extra
// keys are still sent, just not individually tracked; the switch path calls
// break_all_key(), which releases everything.
#define NUPHY_SEQ_HELD_MAX 8

typedef enum {
    SEQ_IDLE = 0,
    SEQ_RUN,
    SEQ_TAP_HOLD,
    SEQ_INTERVAL,
    SEQ_DELAY,
    SEQ_SWITCH_CHECK,
    SEQ_DRAIN_PRE,
    SEQ_RELEASE,
    SEQ_DRAIN_POST,
} seq_state_t;

static struct {
    seq_state_t state;
    nuphy_seq_walker_t walker;
    uint8_t channel;         // target link value (nuphy_seq_channel_values)
    uint8_t start_link;      // dev_info.link_mode at start, for cancel checks
    uint8_t pending_kc;      // keycode of the tap currently held
    uint32_t delay_ms;       // current delay length
    uint32_t deadline;       // timer_read32() reference for waits
    uint8_t held[NUPHY_SEQ_HELD_MAX];
    uint8_t held_count;
    bool running;
} seq = {
    .state = SEQ_IDLE,
};

// ---------------------------------------------------------------------------
// NVM byte source for the walker

static struct {
    uint32_t offset;
    uint32_t last; // last readable offset (macro_size - 1)
} g_src = {0, 0};

static int nuphy_seq_src_getter(void *arg) {
    (void)arg;
    if (g_src.offset > g_src.last) {
        return -1;
    }
    uint8_t b = 0;
    nvm_dynamic_keymap_macro_read_buffer(g_src.offset, 1, &b);
    g_src.offset++;
    return b;
}

static void nuphy_seq_src_reset(uint32_t start) {
    g_src.offset = start;
    g_src.last   = nvm_dynamic_keymap_macro_size() - 1;
}

// Locate the byte offset of macro segment `id`, mirroring the NUL-skipping
// walk in dynamic_keymap_macro_send(). Returns false when the segment does
// not exist (stock playback then no-ops, exactly as before).
static bool nuphy_seq_find_segment(uint8_t id, uint32_t *seg_start) {
    uint32_t offset = 0;
    uint32_t end    = nvm_dynamic_keymap_macro_size();
    while (id > 0) {
        if (offset == end) {
            return false;
        }
        uint8_t b = 0;
        nvm_dynamic_keymap_macro_read_buffer(offset, 1, &b);
        if (b == 0) {
            --id;
        }
        ++offset;
    }
    *seg_start = offset;
    return true;
}

// ---------------------------------------------------------------------------
// Held-key tracking

static void nuphy_seq_track_down(uint8_t kc) {
    for (uint8_t i = 0; i < seq.held_count; i++) {
        if (seq.held[i] == kc) {
            return; // already tracked
        }
    }
    if (seq.held_count < NUPHY_SEQ_HELD_MAX) {
        seq.held[seq.held_count++] = kc;
    }
}

static void nuphy_seq_track_up(uint8_t kc) {
    for (uint8_t i = 0; i < seq.held_count; i++) {
        if (seq.held[i] == kc) {
            seq.held[i] = seq.held[--seq.held_count];
            return;
        }
    }
}

static void nuphy_seq_release_tracked(void) {
    for (uint8_t i = 0; i < seq.held_count; i++) {
        unregister_code(seq.held[i]);
    }
    seq.held_count = 0;
}

// ---------------------------------------------------------------------------
// Switch dispatch (stock LNK_* release path, ansi.c)

static void nuphy_seq_do_switch(void) {
    if (dev_info.link_mode == LINK_USB) {
        return; // wired: stock LNK_* keycodes are ignored, mirror that policy
    }
    if (dev_info.link_mode == seq.channel) {
        return; // already on the target: preceding actions ran, switch is a no-op
    }
    rf_sw_temp      = seq.channel;
    set_link_mode();               // copies rf_sw_temp into dev_info, clears f_rf_sw_press
    uart_send_cmd(CMD_SET_LINK, 10, 20);
    for (uint8_t i = 0; i < 4; i++) {
        rgb_matrix_set_color(led_idx.LINK[i], RGB_OFF);
    }
    rgb_matrix_update_pwm_buffers();
}

// ---------------------------------------------------------------------------
// Lifecycle

static void nuphy_seq_finish(void) {
    seq.state   = SEQ_IDLE;
    seq.running = false;
}

static void nuphy_seq_abort(bool release_keys) {
    if (release_keys) {
        nuphy_seq_release_tracked();
    } else {
        seq.held_count = 0; // external switch already released everything
    }
    nuphy_seq_finish();
}

// Delivery of the macro's reports cannot be confirmed (queue stuck, e.g.
// source disconnected). Abort WITHOUT switching: drop the queued reports so
// stale keys cannot surface on a different host later, release anything held,
// and leave the channel alone.
static void nuphy_seq_abort_delivery_failed(void) {
    break_all_key(); // releases held keys and clears the stale queue
    seq.held_count = 0;
    nuphy_seq_finish();
}

bool nuphy_seq_busy(void) { return seq.state != SEQ_IDLE; }

bool nuphy_seq_handle_keycode(uint16_t keycode, keyrecord_t *record) {
    if (keycode < QK_MACRO || keycode > QK_MACRO_MAX) {
        return false;
    }
    if (record->event.pressed) {
        if (seq.running) {
            return true; // busy: reject with no side effect
        }
        if (keycode - QK_MACRO >= DYNAMIC_KEYMAP_MACRO_COUNT) {
            return false; // let the core reject out-of-range ids as before
        }
        uint32_t size = nvm_dynamic_keymap_macro_size();
        if (size == 0) {
            return false;
        }
        uint8_t last = 0;
        nvm_dynamic_keymap_macro_read_buffer(size - 1, 1, &last);
        if (last != 0) {
            return false; // aborted buffer write: stock playback no-ops, keep that
        }
        uint32_t seg_start = 0;
        if (!nuphy_seq_find_segment((uint8_t)(keycode - QK_MACRO), &seg_start)) {
            return false; // empty segment: stock playback no-ops, keep that
        }
        nuphy_seq_src_reset(seg_start);
        nuphy_seq_scan_result_t scan = nuphy_seq_walk_scan(nuphy_seq_src_getter, NULL);
        if (scan.status == NUPHY_SEQ_STATUS_NORMAL) {
            return false; // ordinary macro: exact stock playback path
        }
        if (scan.status != NUPHY_SEQ_STATUS_EXTENDED) {
            return true; // invalid extended macro: consume, run nothing
        }
        seq.channel    = scan.channel;
        seq.start_link = dev_info.link_mode;
        seq.delay_ms   = 0;
        seq.held_count = 0;
        nuphy_seq_src_reset(seg_start);
        nuphy_seq_walker_init(&seq.walker, nuphy_seq_src_getter, NULL);
        seq.state   = SEQ_RUN;
        seq.running = true;
        return true;
    }
    // Release events are never consumed: the QMK core ignores QK_MACRO
    // releases, and not tracking them keeps the sequencer safe when a
    // release is lost (e.g. layer switch while the key is held).
    return false;
}

// ---------------------------------------------------------------------------
// Non-blocking executor

void nuphy_seq_task(void) {
    if (seq.state == SEQ_IDLE) {
        return;
    }

    // External link change cancels the sequence (dial, Fn+Tab, cable).
    if (dev_info.link_mode != seq.start_link) {
        nuphy_seq_abort(false);
        return;
    }

    switch (seq.state) {
    case SEQ_RUN: {
        for (;;) {
            nuphy_seq_event_t ev;
            if (!nuphy_seq_walker_step(&seq.walker, &ev)) {
                break; // defensive: the getter is synchronous, this cannot happen
            }
            switch (ev.kind) {
            case NUPHY_EV_TAP:
                // Scheduled tap: down now, up after the hold time. tap_code()
                // would hold only TAP_CODE_DELAY (2 ms), which stock nuphy
                // code documents as too short over BT/2.4G.
                register_code(ev.value);
                nuphy_seq_track_down(ev.value);
                seq.pending_kc = ev.value;
                seq.deadline   = timer_read32();
                seq.state      = SEQ_TAP_HOLD;
                return;
            case NUPHY_EV_DOWN:
                register_code(ev.value);
                nuphy_seq_track_down(ev.value);
                seq.deadline = timer_read32();
                seq.state    = SEQ_INTERVAL;
                return;
            case NUPHY_EV_UP:
                unregister_code(ev.value);
                nuphy_seq_track_up(ev.value);
                seq.deadline = timer_read32();
                seq.state    = SEQ_INTERVAL;
                return;
            case NUPHY_EV_CHAR:
                send_char_with_delay((char)ev.value, NUPHY_SEQ_INTERVAL);
                break; // stays in SEQ_RUN; blocking mirrors the stock path
            case NUPHY_EV_DELAY:
                seq.delay_ms = ev.ms;
                seq.deadline = timer_read32();
                seq.state    = SEQ_DELAY;
                return;
            case NUPHY_EV_MARKER:
                seq.state = SEQ_SWITCH_CHECK;
                return;
            case NUPHY_EV_ERR:
                // Validated before start; a mid-run error means buffer
                // corruption. Abort and release anything still held.
                nuphy_seq_abort(true);
                return;
            case NUPHY_EV_END:
                nuphy_seq_finish(); // defensive: validation guarantees a marker
                return;
            default:
                break;
            }
        }
        break;
    }
    case SEQ_INTERVAL:
        if (timer_elapsed32(seq.deadline) >= NUPHY_SEQ_INTERVAL) {
            seq.state = SEQ_RUN;
        }
        break;
    case SEQ_DELAY:
        if (timer_elapsed32(seq.deadline) >= seq.delay_ms) {
            seq.state = SEQ_RUN;
        }
        break;
    case SEQ_TAP_HOLD:
        if (timer_elapsed32(seq.deadline) >= NUPHY_SEQ_TAP_HOLD_MS) {
            unregister_code(seq.pending_kc);
            nuphy_seq_track_up(seq.pending_kc);
            seq.deadline = timer_read32();
            seq.state    = SEQ_INTERVAL;
        }
        break;
    case SEQ_SWITCH_CHECK:
        // Stock no-op policy: wired keyboards ignore wireless switch keys,
        // and switching to the already-active channel does nothing. In both
        // cases the preceding actions have run; skip release/drain/switch.
        if (dev_info.link_mode == LINK_USB || dev_info.link_mode == seq.channel) {
            nuphy_seq_finish();
            return;
        }
        seq.deadline = timer_read32();
        seq.state    = SEQ_DRAIN_PRE;
        break;
    case SEQ_DRAIN_PRE:
        // Let the macro's HID reports leave the MCU first, on the source
        // connection, before any release or switch.
        if (rf_queue.is_empty()) {
            seq.deadline = timer_read32();
            seq.state    = SEQ_RELEASE;
        } else if (timer_elapsed32(seq.deadline) >= NUPHY_SEQ_DRAIN_TIMEOUT_MS) {
            nuphy_seq_abort_delivery_failed();
        }
        break;
    case SEQ_RELEASE:
        // Release held keys (if any). break_all_key() also drops stale queued
        // reports, so nothing old can surface after the link change.
        if (seq.held_count > 0) {
            break_all_key();
            seq.held_count = 0;
        }
        seq.deadline = timer_read32();
        seq.state    = SEQ_DRAIN_POST;
        break;
    case SEQ_DRAIN_POST: {
        // Let the release report flush, plus a short guard for the radio.
        uint32_t waited  = timer_elapsed32(seq.deadline);
        bool drained     = rf_queue.is_empty();
        bool guard_done  = waited >= NUPHY_SEQ_SWITCH_GUARD_MS;
        if (drained && guard_done) {
            nuphy_seq_do_switch();
            nuphy_seq_finish();
        } else if (waited >= NUPHY_SEQ_DRAIN_TIMEOUT_MS) {
            nuphy_seq_abort_delivery_failed();
        }
        break;
    }
    default:
        nuphy_seq_finish();
        break;
    }
}
