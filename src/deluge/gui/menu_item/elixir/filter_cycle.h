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

class Sound;
class Kit;

namespace deluge::gui::menu_item::elixir {

/// A press on an Elixir row's Filter gold knob: the LXR filter type steps on (LP, HP, BP, Unity BP,
/// Notch, Peak, LP2, Off, then LP again) and the new type pops up. With `kit` (AFFECT ENTIRE), every
/// Elixir row in it takes the new type.
void cycleFilterType(Sound& sound, Kit* kit = nullptr);

} // namespace deluge::gui::menu_item::elixir
