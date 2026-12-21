/*
 * Copyright (c) 2026 Rudement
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

namespace deluge::gui::colour {

/// Fine hue: one encoder click = one step of the 192-step hue wheel (used when the knob is pushed while turning).
///
/// Clip and kit-row colours are stored as a colourOffset whose step is 8/3 of a hue step (72 per lap), and songs
/// keep that. Alongside it sits a "fine" value of 0-7 extra hue steps. Three colourOffset steps are exactly eight
/// hue steps, so when fine runs past 0 or 7 it carries into colourOffset by 3. The resulting colour is
/// colourOffset's usual hue plus fine - identical to stock whenever fine is 0, which it is in every older song.
/// Turning up moves the hue the same way it always has, just in smaller steps.
template <typename Coarse>
inline void stepFineHue(Coarse& colourOffset, int8_t& colourFine, int32_t clicks) {
	int32_t fine = colourFine - clicks;
	while (fine < 0) {
		fine += 8;
		colourOffset += 3;
	}
	while (fine >= 8) {
		fine -= 8;
		colourOffset -= 3;
	}
	colourFine = static_cast<int8_t>(fine);
}

/// The colour gestures: a plain turn keeps the stock step (8/3 of a hue step, colourFine untouched); push-and-turn
/// (or shift + push-and-turn) takes the single in-between steps.
template <typename Coarse>
inline void stepHue(Coarse& colourOffset, int8_t& colourFine, int32_t clicks, bool fine) {
	if (fine) {
		stepFineHue(colourOffset, colourFine, clicks);
	}
	else {
		colourOffset += clicks;
	}
}

} // namespace deluge::gui::colour
