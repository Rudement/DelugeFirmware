/*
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
#include "gui/menu_item/integer.h"
#include "model/song/song.h"
#include "playback/playback_handler.h"

namespace deluge::gui::menu_item::midi {

/// Rudement: moves the Deluge's MIDI clock out earlier (negative) or later (positive) by a number of ms, whether the
/// Deluge is the master or following an incoming clock. Saved with the song. 0 is stock behaviour.
class ClockOutOffset final : public Integer {
public:
	using Integer::Integer;
	[[nodiscard]] int32_t getMinValue() const override { return -99; }
	[[nodiscard]] int32_t getMaxValue() const override { return 99; }
	void readCurrentValue() override {
		this->setValue(currentSong != nullptr ? (int32_t)currentSong->midiClockOutOffsetMs : 0);
	}
	void writeCurrentValue() override {
		if (currentSong != nullptr) {
			if (this->getValue() == 0 && currentSong->midiClockOutOffsetMs != 0) {
				playbackHandler.midiClockOutRealign = true; // Fix #20: line up owed/early clocks, don't drop them
			}
			currentSong->midiClockOutOffsetMs = (int8_t)this->getValue();
		}
	}

protected:
	const char* getUnit() override { return "MS"; }
};

} // namespace deluge::gui::menu_item::midi
