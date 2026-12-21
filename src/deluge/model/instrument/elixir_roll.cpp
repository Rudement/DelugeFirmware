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

#include "model/instrument/elixir_roll.h"
#include "definitions_cxx.hpp"
#include "extern.h"
#include "hid/buttons.h"
#include "model/clip/clip_instance.h"
#include "model/clip/instrument_clip.h"
#include "model/drum/drum.h"
#include "model/instrument/kit.h"
#include "model/model_stack.h"
#include "model/note/note_row.h"
#include "model/output.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "modulation/params/param.h"
#include "modulation/params/param_set.h"
#include "playback/playback_handler.h"
#include "processing/engines/audio_engine.h"
#include "processing/sound/sound_drum.h"

#include <algorithm>
#include <cmath>

namespace deluge::elixir_roll {

bool kitRepeatOn() {
	return runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::KitRepeat);
}

namespace {

namespace params = deluge::modulation::params;

// What is rolling. Fix #8 (reviews 11.3 / 13.2): these are only ever compared against what the song that was current
// at the press still holds (song_), never followed on their own, because a song swap, a deleted or undone clip, a
// preset change or a deleted row can free any of them while the knob is still held. See stillThere().
Song* song_ = nullptr;
Kit* kit_ = nullptr;
InstrumentClip* clip_ = nullptr;
SoundDrum* drum_ = nullptr;
bool rateFromClip_ = false;
bool sounding_ = false;
uint32_t lastHitTime_ = 0;
int64_t lastGridIndex_ = 0;

/// The note length the stutter knob is on, as notes per whole note: 4, 8, 16, 32 or 64. The same
/// five steps quantized stutter uses (Stutterer::beginStutter).
int32_t divisionFrom(ParamManager& paramManager) {
	UnpatchedParamSet* set = paramManager.getUnpatchedParamSet();
	const int32_t knobPos = set->paramValueToKnobPos(set->getValue(params::UNPATCHED_STUTTER_RATE), nullptr);
	if (knobPos < -39) {
		return 4;
	}
	if (knobPos < -14) {
		return 8;
	}
	if (knobPos < 14) {
		return 16;
	}
	if (knobPos < 39) {
		return 32;
	}
	return 64;
}

/// Forgets the roll without touching anything it pointed at.
void forget() {
	song_ = nullptr;
	kit_ = nullptr;
	clip_ = nullptr;
	drum_ = nullptr;
	sounding_ = false;
}

/// True if the kit, clip and drum are all still in the current song, which is still the song the roll began in.
/// Checked by pointer comparison only: nothing remembered is dereferenced until it has been found in a list the song
/// itself owns (fix #8).
bool stillThere() {
	if (currentSong == nullptr || song_ != currentSong || kit_ == nullptr || clip_ == nullptr || drum_ == nullptr) {
		return false;
	}
	// The kit is one of the song's tracks (not hibernated by a preset change, not deleted).
	bool kitFound = false;
	for (Output* output = currentSong->firstOutput; output != nullptr; output = output->next) {
		if (output == kit_) {
			kitFound = true;
			break;
		}
	}
	if (!kitFound) {
		return false;
	}
	// The clip is one of the song's clips: a session clip, or an arrangement-only clip on that kit.
	bool clipFound = currentSong->sessionClips.getIndexForClip(clip_) >= 0;
	if (!clipFound) {
		for (int32_t i = 0; i < kit_->clipInstances.getNumElements(); i++) {
			ClipInstance* instance = kit_->clipInstances.getElement(i);
			if (instance->clip == clip_) {
				clipFound = true;
				break;
			}
		}
	}
	if (!clipFound || clip_->output != kit_) {
		return false;
	}
	// The drum is still one of the kit's rows.
	for (Drum* drum = kit_->firstDrum; drum != nullptr; drum = drum->next) {
		if (drum == drum_) {
			return true;
		}
	}
	return false;
}

/// The row's NoteRow and its model stack (in `memory`), or nullptr if the row has gone.
ModelStackWithNoteRow* rowStack(char* memory, NoteRow** noteRowOut) {
	if (!stillThere()) {
		return nullptr;
	}
	int32_t index = -1;
	NoteRow* noteRow = clip_->getNoteRowForDrum(drum_, &index);
	if (noteRow == nullptr || !noteRow->paramManager.containsAnyMainParamCollections()) {
		return nullptr;
	}
	*noteRowOut = noteRow;
	return setupModelStackWithTimelineCounter(memory, currentSong, clip_)->addNoteRow(index, noteRow);
}

void strike(ModelStackWithNoteRow* modelStack, NoteRow* noteRow) {
	ModelStackWithThreeMainThings* stack = modelStack->addOtherTwoThings(drum_, &noteRow->paramManager);
	if (sounding_) {
		kit_->noteOffPreKitArp(stack, drum_);
	}
	kit_->noteOnPreKitArp(stack, drum_, kit_->defaultVelocity, zeroMPEValues);
	sounding_ = true;
	lastHitTime_ = AudioEngine::audioSampleTimer;
}

/// Where the song is, in internal ticks (fractional), while it plays.
double songTicks() {
	uint32_t remainder = 0;
	const int64_t ticks = playbackHandler.getCurrentInternalTickCount(&remainder);
	const float perTick = playbackHandler.getTimePerInternalTickFloat();
	return static_cast<double>(ticks) + (perTick > 0 ? remainder / perTick : 0.0);
}

} // namespace

void begin(Kit* kit, InstrumentClip* clip, SoundDrum* drum, bool rateFromClip) {
	end();
	if (kit == nullptr || clip == nullptr || drum == nullptr) {
		return;
	}
	song_ = currentSong;
	kit_ = kit;
	clip_ = clip;
	drum_ = drum;
	rateFromClip_ = rateFromClip;

	char memory[MODEL_STACK_MAX_SIZE];
	NoteRow* noteRow = nullptr;
	ModelStackWithNoteRow* modelStack = rowStack(memory, &noteRow);
	if (modelStack == nullptr) {
		forget();
		return;
	}
	if (playbackHandler.isEitherClockActive()) {
		// Fix #36 (George's call): while the song plays, the first hit waits for the next step of the knob's note
		// length, so the roll lands on the beat. Always the next step, even when pushed a hair late. routine() strikes
		// when the grid index moves on from the one the push fell in.
		const int32_t division = divisionFrom(rateFromClip_ ? clip_->paramManager : noteRow->paramManager);
		const double ticksPerHit = currentSong->getSixteenthNoteLength() * 16.0 / division;
		lastGridIndex_ = static_cast<int64_t>(std::floor(songTicks() / ticksPerHit));
	}
	else {
		// Stopped: there is no grid to wait for, so the first hit is now, as before.
		strike(modelStack, noteRow);
	}
}

void end() {
	if (drum_ != nullptr && sounding_) {
		// Only if everything is still there (rowStack checks): otherwise the drum's voices went with it.
		char memory[MODEL_STACK_MAX_SIZE];
		NoteRow* noteRow = nullptr;
		if (ModelStackWithNoteRow* modelStack = rowStack(memory, &noteRow)) {
			kit_->noteOffPreKitArp(modelStack->addOtherTwoThings(drum_, &noteRow->paramManager), drum_);
		}
	}
	forget();
}

void forgetClip(Clip const* clip) {
	if (clip != nullptr && clip == clip_) {
		end();
	}
}

void forgetOutput(Output const* output) {
	if (output != nullptr && output == kit_) {
		end();
	}
}

void forgetDrum(Drum const* drum) {
	if (drum != nullptr && drum == drum_) {
		end();
	}
}

void routine() {
	if (drum_ == nullptr) {
		return;
	}
	// A release that went to another view (the knob let go after the screen changed) still stops it.
	if (!Buttons::isButtonPressed(deluge::hid::button::MOD_ENCODER_0)
	    && !Buttons::isButtonPressed(deluge::hid::button::MOD_ENCODER_1)) {
		end();
		return;
	}
	char memory[MODEL_STACK_MAX_SIZE];
	NoteRow* noteRow = nullptr;
	ModelStackWithNoteRow* modelStack = rowStack(memory, &noteRow);
	if (modelStack == nullptr) {
		// The row, clip, kit or song went away mid-roll (normally end() has already been called by whatever took it).
		forget();
		return;
	}

	const int32_t division = divisionFrom(rateFromClip_ ? clip_->paramManager : noteRow->paramManager);
	const uint32_t now = AudioEngine::audioSampleTimer;
	const uint32_t sinceLastHit = now - lastHitTime_;

	if (playbackHandler.isEitherClockActive()) {
		// On the grid of that note length, so the roll stays in time with the song.
		const double ticksPerHit = currentSong->getSixteenthNoteLength() * 16.0 / division;
		const int64_t gridIndex = static_cast<int64_t>(std::floor(songTicks() / ticksPerHit));
		if (gridIndex != lastGridIndex_) {
			lastGridIndex_ = gridIndex;
			// Skip a grid line that comes right after a hit made while stopped (Play pressed mid-roll), rather than
			// flamming it. The first hit of a roll begun while playing is never skipped (fix #36).
			const double samplesPerHit = ticksPerHit * playbackHandler.getTimePerInternalTickFloat();
			if (!sounding_ || sinceLastHit >= static_cast<uint32_t>(samplesPerHit * 0.5)) {
				strike(modelStack, noteRow);
			}
		}
	}
	else {
		// Stopped: at the song's tempo, counted from the press.
		const float bpm = std::clamp(currentSong->calculateBPM(), 1.f, 999.f);
		const auto samplesPerHit = static_cast<uint32_t>(kSampleRate * 60.f / bpm * 4.f / division);
		if (sinceLastHit >= samplesPerHit) {
			strike(modelStack, noteRow);
		}
	}
}

} // namespace deluge::elixir_roll
