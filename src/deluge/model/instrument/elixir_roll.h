/*
 * Copyright © 2026 Rudement
 *
 * This file is part of The Synthstrom Audible Deluge Firmware.
 *
 * The Synthstrom Audible Deluge Firmware is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

// Repeat: the LXR-02's roll / fill, on the stutter knob of an Elixir kit row -- and of sample kit rows
// while Kit Repeat is on.
//
// Press the stutter knob (Custom 1, top) and the drum keeps striking at the stutter knob's note
// length -- 4ths, 8ths, 16ths, 32nds or 64ths -- until the knob is let go. Nothing has to be played
// into it first, unlike stutter. While the song plays, the first hit waits for the next step of that
// note length and the repeats stay on its grid, so a roll lands on the beat however late the press
// was (fix #36). While stopped, the first hit is at once and the repeats follow the song's tempo.
// Turning the knob while holding it changes the length on the fly. With AFFECT ENTIRE on, the kit's
// stutter knob rolls the selected row.

#include <cstdint>

class Clip;
class Drum;
class InstrumentClip;
class Kit;
class Output;
class ParamManager;
class SoundDrum;

namespace deluge::elixir_roll {

/// Kit Repeat (Community Features ▸ Rudement upgrades): the stutter knob repeats sample kit rows instead of
/// stuttering them. Elixir rows always repeat, whatever this says.
bool kitRepeatOn();

/// Starts rolling `drum` (a row of `clip`, whose output is `kit`). With `rateFromClip`, the note
/// length comes from the clip's own (kit-level) stutter knob, as under AFFECT ENTIRE; otherwise
/// from the row's.
void begin(Kit* kit, InstrumentClip* clip, SoundDrum* drum, bool rateFromClip);

/// Stops the roll, if one is running. Safe whatever has happened to the song since the press: the note-off only goes
/// out if the kit, clip and drum are all still in the current song.
void end();

/// Stops the roll if it is on this clip / kit / drum. Called by whatever is about to delete, undo away or swap out
/// one of them (fix #8, reviews 11.3 / 13.2), so the roll ends cleanly while they still exist. Only compares pointers.
void forgetClip(Clip const* clip);
void forgetOutput(Output const* output);
void forgetDrum(Drum const* drum);

/// Called often (with the sequencer's own routine): strikes the drum when the next hit is due.
void routine();

} // namespace deluge::elixir_roll
