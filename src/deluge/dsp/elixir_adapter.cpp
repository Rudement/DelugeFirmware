/*
 * Copyright © 2026 Synthstrom Audible Limited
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

#include "dsp/elixir_adapter.h"

#include "memory/memory_allocator_interface.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace deluge::dsp::elixir {

namespace {

inline float clampUnit(float f) {
	return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
}

/// Same scaling the Bouls adapter uses for the same two params -- they read identically whichever
/// door you came through.
inline float unitFromHalfPrecisionParam(int32_t finalValue) {
	return clampUnit(static_cast<float>(finalValue) * (1.0f / 1073741824.0f));
}
inline float unitFromBipolarParam(int32_t finalValue) {
	return clampUnit((static_cast<float>(finalValue) + 1073741824.0f) * (1.0f / 2147483648.0f));
}

inline int32_t saturateToInt32(double v) {
	if (v >= 2147483647.0) {
		return 2147483647;
	}
	if (v <= -2147483648.0) {
		return -2147483648;
	}
	return static_cast<int32_t>(v);
}

} // namespace

Controls controlsFromParams(int32_t decayFinal, int32_t toneFinal) {
	Controls c;
	// A knob parked on a whole LXR value (every converted kit's settings) gives exactly that value,
	// not 20.99998: the LXR's envelopes and pitch-mod curve take whole numbers.
	auto snap = [](float x) {
		const float r = std::round(x);
		return std::fabs(x - r) < 0.002f ? r : x;
	};
	c.decay = snap(unitFromBipolarParam(decayFinal) * 127.0f);
	c.tone = snap(unitFromBipolarParam(toneFinal) * 127.0f);
	return c;
}

int32_t lxrFromKnobParam(int32_t value) {
	if (value == kKnobUnset) {
		return -1;
	}
	return static_cast<int32_t>(std::lround((static_cast<double>(value) + 2147483648.0) * (127.0 / 4294967296.0)));
}

int32_t knobParamFromLxr(int32_t lxr) {
	lxr = std::clamp<int32_t>(lxr, 0, 127);
	if (lxr == 0) {
		return -2147483648; // (not kKnobUnset, which is one above)
	}
	return saturateToInt32(static_cast<double>(lxr) * (4294967296.0 / 127.0) - 2147483648.0);
}

void applyKnobValues(Controls& c, const int32_t* values) {
	auto lxr = [](int32_t v) { return static_cast<int16_t>(lxrFromKnobParam(v)); };
	c.attack = lxr(values[0]);
	c.cutoff = lxr(values[1]);
	c.resonance = lxr(values[2]);
	c.drive = lxr(values[3]);
	c.lfoRate = lxr(values[4]);
	c.lfoAmount = lxr(values[5]);
}

int32_t decayParamValueFor(float lxrValue) {
	// The whole param range, as Tone: -2^31..2^31 reads as 0..1 (file format 2).
	return toneParamValueFor(lxrValue);
}

int32_t toneParamValueFor(float lxrValue) {
	// Full-range param: -2^31..2^31 reads as 0..1, so 0 is the middle.
	const float unit = clampUnit(lxrValue / 127.0f);
	return saturateToInt32((static_cast<double>(unit) - 0.5) * 4294967296.0);
}

int32_t lxrFromMacroParam(int32_t paramValue) {
	return static_cast<int32_t>(std::lround((static_cast<double>(paramValue) + 2147483648.0) * (127.0 / 4294967296.0)));
}

Voice* solicitVoice() {
	void* memory = allocMaxSpeed(sizeof(Voice));
	if (memory == nullptr) {
		return nullptr;
	}
	return new (memory) Voice();
}

void voiceUnassigned(Voice* voice) {
	if (voice == nullptr) {
		return;
	}
	voice->~Voice();
	delugeDealloc(voice);
}

bool renderForDeluge(Voice& voice, int32_t* buffer, int32_t numSamples, uint32_t phaseIncrement, const Patch& patch,
                     const Controls& controls) {
	// The voice works in the LXR's signed 16-bit range. x1024 (<< 10) puts a full-scale LXR voice at the level of a
	// full-scale sample, but the LXR's factory patches sit well below full scale. Measured on the unit (Rudey, Nov 4
	// 2026, with a test setting in 3 dB steps): Elixir kits peak with sample kits at the same volume at +21 dB over
	// that, so x1024 * 8 * 1.414: << 13 as the voice copies each block out, then x sqrt(2).
	const bool playing = voice.render(buffer, numSamples, phaseIncrement, patch, controls, kOutShift);
	// x sqrt(2): 0.70710678 in Q31, then >> 30 rather than >> 31. At most 2^28 in, so it fits.
	for (int32_t i = 0; i < numSamples; i++) {
		buffer[i] = static_cast<int32_t>((static_cast<int64_t>(buffer[i]) * 1518500250) >> 30);
	}
	return playing;
}

} // namespace deluge::dsp::elixir
