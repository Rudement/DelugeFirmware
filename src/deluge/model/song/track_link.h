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

#include <cstdint>

class Clip;
class ModelStackWithAutoParam;
class Output;

/// Track edit mode (song view). Shift + Affect-entire switches it on. Pressing a pad then picks that pad's track,
/// every clip on the track flashes, and a parameter turned with the gold knobs is written into the same parameter
/// of every clip on that track, so "pan the hi-hat" is one move instead of one per clip. SELECT opens the track's
/// sound menu, and parameters changed there (the four EQ bands among them) reach every clip the same way.
///
/// The mode itself is never saved. The values it writes are ordinary per-clip parameter values, so they are saved
/// with the song exactly like a value set one clip at a time.
namespace deluge::model::track_link {

/// True while the mode is on (whether or not a track has been picked yet).
bool modeIsOn();

/// True if the mode is on and `output` is the picked track.
bool isSelected(Output const* output);

/// Kits: true if the gold knobs should act on the kit's selected drum row rather than the whole kit.
/// Only meaningful for the picked track; consulted by InstrumentClip::getActiveModControllable.
bool targetsDrumRow(Output const* output);

/// Text for song view's screen while the mode is on ("TRACK EDIT", "WHOLE KIT", "DRUM ROW", "PICK A TRACK"), or
/// nullptr when the mode is off.
char const* statusText();

/// Shift + Affect-entire.
void toggleMode();

/// Leaves the mode and puts song view's knobs back as they were. Safe to call when the mode is off.
void exitMode();

/// Picks a track. `preferred` is the clip the knobs should target if it belongs to the track, such as the clip under
/// the pad that was pressed; pass nullptr to let the first suitable clip be used.
void selectOutput(Output* output, Clip* preferred);

/// Plain Affect-entire while the mode is on, on a kit track: switch between the whole kit and the selected drum row.
void toggleKitTarget();

/// SELECT while the mode is on: open the picked track's sound menu on top of song view, aimed at the clip the gold
/// knobs are on. Every parameter changed in that menu then reaches every clip on the track, the same as a knob turn.
/// Returns false if the mode is off, so SELECT keeps its ordinary meaning.
bool openMenu();

/// LOAD while the mode is on: open the preset browser for the picked track. The preset chosen replaces the
/// instrument on every clip of the track (kit rows line up as in a one-clip swap). The mode ends first, since the
/// track it picked is about to be replaced. Synth and kit tracks only. Returns false if the mode is off, so LOAD
/// keeps its ordinary meaning.
bool openLoad();
/// The clip the Track Edit menu is editing, or nullptr when that menu is not open. SoundEditor consults this so that,
/// with song view underneath, it still edits a clip rather than the song.
Clip* menuClip();

/// Called from SessionView::focusRegained. If song view is getting focus back from the Track Edit menu, puts the
/// song's current clip and the kit's Affect-entire back as they were, re-aims the knobs, and returns true so the mode
/// stays on. Returns false otherwise.
bool returnFromMenu();

/// Called just before the current song is replaced or deleted (song load, song swap, new song). Forgets the mode and
/// its menu entirely: every clip, output and flag it remembers belongs to the song that is going away. Nothing is
/// written anywhere, so it is safe whether or not that song still exists, and no UI is touched (none is open at
/// those moments). The next song view opens with the mode off, as it would after a power-on.
void forgetSong();

/// Called whenever `clip` leaves the current song or is freed (undo/redo of a clip's existence, a dropped pending
/// overdub, a deleted clip, Kit Split). If the gold knobs or the Track Edit menu were aimed at it, lets go of it at once,
/// so nothing reads or writes it after it is gone (fix #27, review 4.3). Only compares pointers. The knobs are re-aimed
/// at another clip on the track a moment later, from song view (reaimIfLost()).
void forgetClip(Clip const* clip);

/// Called whenever `output` leaves the current song's track list (deleted, hibernated, or its creation undone). If it is
/// the picked track, the mode goes back to "pick a track" (fix #27). Only compares pointers.
void forgetOutput(Output const* output);

/// Called from song view's flash timer and from a gold-knob turn while the knobs have nothing to act on. If forgetClip()
/// or forgetOutput() took the knobs' clip away, aims them at another clip on the picked track (or none) and redraws.
/// Returns true if it re-aimed (or cleared) anything.
bool reaimIfLost();

/// Called from AutoParam after a user edit has been applied to `source`. Writes the same value to the same
/// parameter of every other clip on the picked track. Does nothing unless the mode is on, the edit was made on a
/// clip of the picked track, and the parameter is a patched or unpatched one.
void propagate(int32_t value, ModelStackWithAutoParam const* source, bool shouldLogAction,
               bool mayDeleteNodesInLinearRun, bool doMPEMode);

} // namespace deluge::model::track_link
