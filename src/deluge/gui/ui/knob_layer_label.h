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

class MenuItem;

namespace deluge::gui::knob_layer {

/// Knob Layer names on the controller: up to four characters per knob (an OXI E16 label is four).
constexpr int kLabelLength = 4;

/// A four-character label for a parameter's display name, as getParamDisplayName gives it: the
/// seven-segment display's name for the same string when it has one that short, else built from
/// the words ("Env1 attack" -> "E1AT", "Delay rate" -> "DLRT"). out gets a NUL; "" for nullptr.
void labelFromName(const char* name, char out[kLabelLength + 1]);

/// The same for a menu setting: its column label when that is short already (the horizontal menus
/// have them), else its seven-segment name, else built from its name.
void labelFromMenuItem(MenuItem* item, char out[kLabelLength + 1]);

} // namespace deluge::gui::knob_layer
