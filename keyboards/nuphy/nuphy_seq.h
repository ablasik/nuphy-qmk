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

#include <stdbool.h>
#include <stdint.h>

#include "quantum.h"

// Shared non-blocking extended macro sequencer for NuPhy wireless switching.
//
// A VIA macro whose stored bytes contain one reserved terminal marker
// ([[NUPHY:BL_1]], [[NUPHY:BL_2]], [[NUPHY:BL_3]], [[NUPHY:RF]]) is run by
// this sequencer instead of the stock Send String playback: ordinary taps,
// chords, characters and delays execute first, then the wireless channel
// switch is dispatched through the same board helpers the stock LNK_RF /
// LNK_BLE1..3 keycodes and Fn+Tab (link_prev) use.
//
// Macros without a marker keep the exact stock playback path. Invalid
// extended macros are rejected before any side effect.

// Called from process_record_kb for every key event. Returns true when the
// event was consumed by the sequencer (extended macro start, busy rejection,
// or the release of a consumed press).
bool nuphy_seq_handle_keycode(uint16_t keycode, keyrecord_t *record);

// Non-blocking tick. Call from housekeeping_task_kb.
void nuphy_seq_task(void);

// True while an extended sequence is running (a second macro start is
// rejected while true).
bool nuphy_seq_busy(void);
