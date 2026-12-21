/*
 * Copyright © 2014-2023 Synthstrom Audible Limited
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

#include "definitions_cxx.hpp"
#include <cstdint>

class Sound;
class Voice;
class ParamManagerForTimeline;
constexpr uint32_t SOFT_CULL_INCREMENT = 65536;
class Envelope {
public:
	Envelope();

	uint32_t pos;
	EnvelopeStage state; // You may not set this directly, even from this class. Call setState()
	int32_t lastValue;
	int32_t lastValuePreCurrentStage;
	uint32_t timeEnteredState;
	bool ignoredNoteOff;
	uint32_t fastReleaseIncrement{1024};
	/// Rudement (from the LXR-02 envelope): curve, -50..+50. 0 = the stock Deluge curves, exactly.
	/// + = snappier (faster rise, faster initial fall), - = rounder/held (slow start, fast end).
	int8_t shape{0};
	/// Rudement (from the LXR-02 clap envelope): number of short bursts before the real decay.
	/// Each burst falls from full at the attack rate. 0 = off.
	uint8_t repeat{0};
	uint8_t repeatsLeft{0};
	/// `sustain` is the level the smoothed sustain starts from
	int32_t noteOn(bool directlyToDecay, int32_t sustain);
	int32_t noteOn(uint8_t envelopeIndex, Sound* sound, Voice* voice);
	void noteOff(uint8_t envelopeIndex, Sound* sound, ParamManagerForTimeline* paramManager);
	int32_t render(uint32_t numSamples, uint32_t attack, uint32_t decay, uint32_t sustain, uint32_t release,
	               const uint16_t* releaseTable);
	void unconditionalRelease(EnvelopeStage typeOfRelease = EnvelopeStage::RELEASE,
	                          uint32_t newFastReleaseIncrement = SOFT_CULL_INCREMENT);
	void unconditionalOff();
	void resumeAttack(int32_t oldLastValue);
	void resetTimeEntered();

private:
	void setState(EnvelopeStage newState);
	int32_t smoothedSustain{0};
};
