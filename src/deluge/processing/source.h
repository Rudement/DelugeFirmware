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
#include "dsp/elixir/elixir_voice.h"
#include "model/sample/sample_controls.h"
#include "storage/multi_range/multi_range_array.h"
#include "util/phase_increment_fine_tuner.h"

class Sound;
class ParamManagerForTimeline;
class WaveTable;
class SampleHolder;
class DxPatch;

class Source {
public:
	Source();
	~Source();

	SampleControls sampleControls;

	OscType oscType;

	// These are not valid for Samples
	int16_t transpose;
	int8_t cents;
	PhaseIncrementFineTuner fineTuner;

	MultiRangeArray ranges;

	DxPatch* dxPatch;

	/// Which Plaits model this source renders when oscType == PLAITS.
	uint8_t plaitsEngine = kPlaitsDefaultEngine;
	/// Take Plaits' AUX output instead of its main one.
	bool plaitsAux = false;

	/// Plaits' low-pass gate.
	///
	/// OFF is the original port behaviour: Plaits' LPG and internal decay are
	/// bypassed and the Deluge's own envelopes do all the amplitude work. Right
	/// for pads and anything sustained, and the safe default -- turning this on
	/// by default would change how every existing Plaits preset sounds.
	///
	/// ON pings the LPG on each note-on, which is where the plucks, bongos and
	/// blooming pads in the demo videos come from. On the module the LPG is
	/// always in circuit unless you patch LEVEL, so ON is the more faithful
	/// setting -- it is just not the more compatible one.
	///
	/// No effect on the eight self-enveloped engines (the three six-op FM
	/// banks, Inharmonic String, Modal Resonator and the three drums): upstream
	/// forces lpg_bypass for those regardless.
	bool plaitsLpg = false;

	/// LPG decay, 0..50 to match the menu. Maps to Plaits' patch.decay.
	///
	/// Only heard with plaitsLpg on: in Plaits 1.2 nothing but the LPG (and the
	/// internal modulation envelope, which this port keeps at zero depth) reads
	/// patch.decay. The drums and resonators take their decay from MORPH, as on
	/// the module.
	uint8_t plaitsDecay = 25;

	/// LPG colour, 0..50. Maps to patch.lpg_colour: how much the gate acts as a
	/// filter (dark, VCF-like) versus a plain VCA (bright). Only read when
	/// plaitsLpg is on.
	uint8_t plaitsLpgColour = 25;

	/// Everything the Elixir menu sets when oscType == ELIXIR (dsp/elixir_adapter.h has the
	/// overview). Decay and Tone are not in here: they are OSC 1's pulse width and wave index.
	deluge::dsp::elixir::Patch elixirPatch;
	/// Elixir on a kit row: the row's output goes through the kit's LXR FX slot (the LXR's audio
	/// out set to "FX"), not straight into the kit. Only matters while that slot's type isn't Off.
	bool elixirFxSend = false;
	/// The row's last Elixir note-on: audio sample clock and velocity (0..1). The kit's LXR FX modulators
	/// read them -- a retriggered LFO counts from the hit, a velocity modulator holds the last hit's value.
	uint32_t elixirTrigClock = 0;
	float elixirTrigVelocity = 0;

	bool dxPatchChanged = false;
	SampleRepeatMode repeatMode;

	int8_t timeStretchAmount;

	int16_t defaultRangeI; // -1 means none yet

	bool renderInStereo(Sound* s, SampleHolder* sampleHolder = nullptr);
	void setCents(int32_t newCents);
	void recalculateFineTuner();
	int32_t getLengthInSamplesAtSystemSampleRate(int32_t note, bool forTimeStretching = false);
	void detachAllAudioFiles();
	Error loadAllSamples(bool mayActuallyReadFiles);
	void setReversed(bool newReversed);
	int32_t getRangeIndex(int32_t note);
	MultiRange* getRange(int32_t note);
	MultiRange* getOrCreateFirstRange();
	bool hasAtLeastOneAudioFileLoaded();
	void doneReadingFromFile(Sound* sound);
	bool hasAnyLoopEndPoint();
	OscType getOscType();
	void setOscType(OscType newType);

	DxPatch* ensureDxPatch();

private:
	void destructAllMultiRanges();
};
