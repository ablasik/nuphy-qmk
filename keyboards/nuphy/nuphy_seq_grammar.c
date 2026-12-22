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

// Shared streaming grammar walker for extended NuPhy VIA macros. See
// nuphy_seq_grammar.h for the wire format and the step contract.
//
// Design notes:
// - Ordinary action bytes mirror quantum/send_string/send_string.c
//   (send_string_with_delay_impl): SS_QMK_PREFIX + tap/down/up/delay, all
//   other bytes are literal characters. Deliberate strictness differences
//   for extended macros: a truncated action or an unknown subtype is an
//   error instead of being silently skipped, so invalid sequences are
//   rejected before any side effect runs. Ordinary macros never reach this
//   walker's verdict: they keep using the stock playback path.
// - Only the exact "[[NUPHY:" prefix is reserved. Any other bracketed text,
//   including a lone '[' or "[[NUPHY" without the colon, is literal text.
//   A failed marker attempt re-injects its buffered bytes through the normal
//   path, so nested text such as "[[[NUPHY:RF]]" still resolves to a literal
//   '[' followed by the marker.
// - The marker must be terminal: after it, only NUL bytes may appear. A
//   second marker or trailing content is ERR_NONTERMINAL.
// - The marker must be balanced: every key-down needs a matching key-up in
//   LIFO order before it, or the sequence is ERR_UNBALANCED. Without this,
//   an unmatched down plus a no-op switch (already-active target or wired)
//   would leave the key pressed indefinitely.
// - Re-injection uses a bounded queue with head insertion. Every failed
//   attempt strictly shrinks the live byte count (one byte is emitted as a
//   character), so growth is impossible for well-formed inputs; a queue
//   overflow on pathological input fails closed with ERR_SYNTAX.

#include "nuphy_seq_grammar.h"

#include <string.h>

static const char NUPHY_W_MARKER_PREFIX[NUPHY_W_MARKER_PREFIX_LEN] = {'[', '[', 'N', 'U', 'P', 'H', 'Y', ':'};

const char *const nuphy_seq_channel_names[4] = {"RF", "BL_1", "BL_2", "BL_3"};
const uint8_t nuphy_seq_channel_values[4] = {0, 1, 2, 3};

void nuphy_seq_walker_init(nuphy_seq_walker_t *w, int (*getter)(void *), void *arg) {
    uint8_t *p = (uint8_t *)w;
    for (uint16_t i = 0; i < sizeof(*w); i++) {
        p[i] = 0;
    }
    w->state = NUPHY_W_STATE_NORMAL;
    w->getter = getter;
    w->arg = arg;
}

static bool nuphy_w_is_digit(uint8_t c) { return c >= '0' && c <= '9'; }

static void nuphy_w_fail(nuphy_seq_walker_t *w, nuphy_seq_event_t *ev, nuphy_seq_status_t status) {
    w->state = NUPHY_W_STATE_ERROR;
    ev->kind = NUPHY_EV_ERR;
    ev->value = 0;
    ev->ms = 0;
    ev->status = status;
    return;
}

// Queue `count` bytes for re-processing ahead of everything else. Returns
// false when the queue cannot hold them (pathological input: fail closed).
static bool nuphy_w_pend_front(nuphy_seq_walker_t *w, const uint8_t *bytes, uint8_t count) {
    uint8_t remaining = (uint8_t)(w->pend_len - w->pend_pos);
    if (count + remaining > NUPHY_W_PEND_SIZE) {
        return false;
    }
    if (count > 0 && remaining > 0) {
        memmove(&w->pend[count], &w->pend[w->pend_pos], remaining);
    }
    if (count > 0) {
        memcpy(&w->pend[0], bytes, count);
    }
    w->pend_len = (uint8_t)(count + remaining);
    w->pend_pos = 0;
    return true;
}

// The buffered bytes turned out not to be a reserved marker: emit the
// leading '[' as a literal character and re-inject everything else
// (buffered tail plus the byte that caused the mismatch, when present)
// through the normal path, ahead of any queued bytes.
static bool nuphy_w_marker_to_literal(nuphy_seq_walker_t *w, uint8_t b, bool have_b, nuphy_seq_event_t *ev) {
    uint8_t tail[NUPHY_W_SCRATCH_SIZE];
    uint8_t tail_len = 0;
    // scratch[1..scratch_len-1]
    for (uint8_t i = 1; i < w->scratch_len; i++) {
        tail[tail_len++] = w->scratch[i];
    }
    if (have_b) {
        tail[tail_len++] = b;
    }
    if (!nuphy_w_pend_front(w, tail, tail_len)) {
        nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_SYNTAX);
        return true;
    }
    w->scratch_len = 0;
    w->state = NUPHY_W_STATE_NORMAL;
    ev->kind = NUPHY_EV_CHAR;
    ev->value = '[';
    ev->ms = 0;
    return true;
}

// Source exhausted. Inside an established marker ("[[NUPHY:" seen), the
// segment is truncated. Inside a shorter prefix, the text was never a
// reserved marker: fall back to literal characters.
static bool nuphy_w_exhausted(nuphy_seq_walker_t *w, nuphy_seq_event_t *ev) {
    if (w->state == NUPHY_W_STATE_MARKER_TOKEN || w->state == NUPHY_W_STATE_MARKER_CLOSE) {
        nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_TRUNCATED);
        return true;
    }
    if (w->state == NUPHY_W_STATE_MARKER_CAND) {
        return nuphy_w_marker_to_literal(w, 0, false, ev);
    }
    w->state = NUPHY_W_STATE_DONE;
    ev->kind = NUPHY_EV_END;
    ev->value = 0;
    ev->ms = 0;
    return true;
}

static bool nuphy_w_feed(nuphy_seq_walker_t *w, uint8_t b, nuphy_seq_event_t *ev) {
    switch (w->state) {
    case NUPHY_W_STATE_NORMAL:
        if (b == 0) {
            w->state = NUPHY_W_STATE_DONE;
            ev->kind = NUPHY_EV_END;
            return true;
        }
        if (b == (uint8_t)'[') {
            w->scratch[0] = (uint8_t)'[';
            w->scratch_len = 1;
            w->state = NUPHY_W_STATE_MARKER_CAND;
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        if (b == SS_QMK_PREFIX) {
            w->state = NUPHY_W_STATE_ACTION_TYPE;
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        ev->kind = NUPHY_EV_CHAR;
        ev->value = b;
        ev->ms = 0;
        return true;

    case NUPHY_W_STATE_ACTION_TYPE:
        if (b == 0) {
            // Prefix followed by the segment end: clean stop (mirrors upstream).
            w->state = NUPHY_W_STATE_DONE;
            ev->kind = NUPHY_EV_END;
            return true;
        }
        if (b == SS_TAP_CODE || b == SS_DOWN_CODE || b == SS_UP_CODE) {
            w->action_type = b;
            w->state = NUPHY_W_STATE_ACTION_KEY;
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        if (b == SS_DELAY_CODE) {
            w->ms_acc = 0;
            w->delay_digits = 0;
            w->state = NUPHY_W_STATE_DELAY_DIGITS;
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_SYNTAX);
        return true;

    case NUPHY_W_STATE_ACTION_KEY:
        if (b == 0) {
            nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_SYNTAX); // truncated action
            return true;
        }
        ev->kind = (w->action_type == SS_TAP_CODE)   ? NUPHY_EV_TAP
                   : (w->action_type == SS_DOWN_CODE) ? NUPHY_EV_DOWN
                                                      : NUPHY_EV_UP;
        ev->value = b;
        ev->ms = 0;
        w->action_count++;
        if (ev->kind == NUPHY_EV_DOWN) {
            if (w->held_depth >= NUPHY_W_STACK_MAX) {
                nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_UNBALANCED);
                return true;
            }
            w->held_stack[w->held_depth++] = b;
        } else if (ev->kind == NUPHY_EV_UP) {
            // Strict LIFO: an up must release the most recent unmatched down.
            if (w->held_depth == 0 || w->held_stack[w->held_depth - 1] != b) {
                nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_UNBALANCED);
                return true;
            }
            w->held_depth--;
        }
        w->state = NUPHY_W_STATE_NORMAL;
        return true;

    case NUPHY_W_STATE_DELAY_DIGITS:
        if (nuphy_w_is_digit(b)) {
            w->ms_acc = w->ms_acc * 10 + (uint32_t)(b - '0');
            if (w->ms_acc > NUPHY_SEQ_MAX_DELAY_MS) {
                nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_DELAY_RANGE);
                return true;
            }
            w->delay_digits++;
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        if (w->delay_digits == 0) {
            nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_SYNTAX); // delay with no digits
            return true;
        }
        // End of digits: emit the delay, then handle the terminator byte.
        ev->kind = NUPHY_EV_DELAY;
        ev->value = 0;
        ev->ms = w->ms_acc;
        w->action_count++;
        if (b == '|') {
            w->state = NUPHY_W_STATE_NORMAL;
            return true;
        }
        if (b == 0) {
            // Upstream waits the delay (plus the inter-action interval), then
            // stops. The executor schedules the wait; END follows next step.
            w->state = NUPHY_W_STATE_DONE;
            return true;
        }
        // Some other byte: the delay is done; re-process the byte normally.
        w->state = NUPHY_W_STATE_NORMAL;
        if (!nuphy_w_pend_front(w, &b, 1)) {
            nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_SYNTAX);
            return true;
        }
        return true;

    case NUPHY_W_STATE_MARKER_CAND:
        if (b == (uint8_t)NUPHY_W_MARKER_PREFIX[w->scratch_len]) {
            w->scratch[w->scratch_len++] = b;
            if (w->scratch_len == NUPHY_W_MARKER_PREFIX_LEN) {
                w->state = NUPHY_W_STATE_MARKER_TOKEN;
            }
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        return nuphy_w_marker_to_literal(w, b, true, ev);

    case NUPHY_W_STATE_MARKER_TOKEN:
        if (b == ']') {
            w->state = NUPHY_W_STATE_MARKER_CLOSE;
            ev->kind = NUPHY_EV_NONE;
            return false;
        }
        if (b == 0) {
            nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_TRUNCATED);
            return true;
        }
        if (w->scratch_len >= NUPHY_W_MARKER_PREFIX_LEN + NUPHY_W_MARKER_TOKEN_MAX) {
            return nuphy_w_marker_to_literal(w, b, true, ev); // token overflow: literal text
        }
        w->scratch[w->scratch_len++] = b;
        ev->kind = NUPHY_EV_NONE;
        return false;

    case NUPHY_W_STATE_MARKER_CLOSE:
        if (b == ']') {
            uint8_t tok_len = (uint8_t)(w->scratch_len - NUPHY_W_MARKER_PREFIX_LEN);
            for (uint8_t c = 0; c < 4; c++) {
                uint8_t name_len = 0;
                while (nuphy_seq_channel_names[c][name_len]) {
                    name_len++;
                }
                if (tok_len != name_len) {
                    continue;
                }
                bool same = true;
                for (uint8_t k = 0; k < tok_len; k++) {
                    if (w->scratch[NUPHY_W_MARKER_PREFIX_LEN + k] != (uint8_t)nuphy_seq_channel_names[c][k]) {
                        same = false;
                        break;
                    }
                }
                if (same) {
                    if (w->held_depth != 0) {
                        // Keys still pressed at the marker: the no-op switch
                        // paths would never release them. Reject.
                        nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_UNBALANCED);
                        return true;
                    }
                    w->markers++;
                    w->channel = nuphy_seq_channel_values[c];
                    w->state = NUPHY_W_STATE_MARKER_TAIL;
                    ev->kind = NUPHY_EV_MARKER;
                    ev->value = w->channel;
                    ev->ms = 0;
                    return true;
                }
            }
            nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_BAD_CHANNEL);
            return true;
        }
        if (b == 0) {
            nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_TRUNCATED);
            return true;
        }
        return nuphy_w_marker_to_literal(w, b, true, ev);

    case NUPHY_W_STATE_MARKER_TAIL:
        if (b == 0) {
            w->state = NUPHY_W_STATE_DONE;
            ev->kind = NUPHY_EV_END;
            return true;
        }
        nuphy_w_fail(w, ev, NUPHY_SEQ_STATUS_ERR_NONTERMINAL);
        return true;

    default:
        // DONE / ERROR: stay terminal (step() handles these before feeding).
        ev->kind = (w->state == NUPHY_W_STATE_DONE) ? NUPHY_EV_END : NUPHY_EV_ERR;
        return true;
    }
}

bool nuphy_seq_walker_step(nuphy_seq_walker_t *w, nuphy_seq_event_t *ev) {
    ev->kind = NUPHY_EV_NONE;
    ev->value = 0;
    ev->ms = 0;
    ev->status = NUPHY_SEQ_STATUS_NORMAL;

    if (w->state == NUPHY_W_STATE_DONE) {
        ev->kind = NUPHY_EV_END;
        return true;
    }
    if (w->state == NUPHY_W_STATE_ERROR) {
        ev->kind = NUPHY_EV_ERR;
        return true;
    }

    for (;;) {
        uint8_t b;
        if (w->pend_pos < w->pend_len) {
            b = w->pend[w->pend_pos++];
        } else {
            int g = w->getter(w->arg);
            if (g < 0) {
                if (nuphy_w_exhausted(w, ev)) {
                    return true;
                }
                continue; // defensive; exhausted always resolves
            }
            w->consumed++;
            b = (uint8_t)g;
        }
        if (nuphy_w_feed(w, b, ev)) {
            return true;
        }
    }
}

nuphy_seq_scan_result_t nuphy_seq_walk_scan(int (*getter)(void *), void *arg) {
    nuphy_seq_walker_t w;
    nuphy_seq_walker_init(&w, getter, arg);
    nuphy_seq_scan_result_t res = {
        .status = NUPHY_SEQ_STATUS_NORMAL,
        .channel = 0,
        .consumed = 0,
        .action_count = 0,
    };
    nuphy_seq_event_t ev;
    for (;;) {
        if (!nuphy_seq_walker_step(&w, &ev)) {
            continue;
        }
        if (ev.kind == NUPHY_EV_END) {
            res.status = (w.markers == 1) ? NUPHY_SEQ_STATUS_EXTENDED : NUPHY_SEQ_STATUS_NORMAL;
            res.channel = w.channel;
            res.consumed = w.consumed;
            res.action_count = w.action_count;
            return res;
        }
        if (ev.kind == NUPHY_EV_ERR) {
            res.status = ev.status;
            res.consumed = w.consumed;
            res.action_count = w.action_count;
            return res;
        }
    }
}
