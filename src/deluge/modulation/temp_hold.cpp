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

#include "modulation/temp_hold.h"
#include "gui/l10n/l10n.h"
#include "gui/ui/load/load_song_ui.h"
#include "gui/ui/sound_editor.h"
#include "gui/ui/ui.h"
#include "gui/views/view.h"
#include "hid/buttons.h"
#include "hid/display/display.h"
#include "extern.h"
#include "model/clip/clip.h"
#include "model/clip/instrument_clip.h"
#include "model/drum/drum.h"
#include "model/instrument/kit.h"
#include "model/output.h"
#include "model/mod_controllable/mod_controllable_audio.h"
#include "model/note/note_row.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "modulation/automation/auto_param.h"
#include "modulation/params/param_collection.h"
#include "modulation/params/param_collection_summary.h"
#include "modulation/params/param_manager.h"
#include "processing/engines/audio_engine.h"

namespace deluge::modulation::temp_hold {

TempHold tempHold{};

namespace {
/// The clip in the current song whose address is `timelineCounter`, or null. Only addresses are
/// compared, so a pointer to a clip that has since been deleted is never followed.
Clip* findLiveClip(TimelineCounter const* timelineCounter) {
	if (currentSong == nullptr || timelineCounter == nullptr) {
		return nullptr;
	}
	for (ClipArray* array : {&currentSong->sessionClips, &currentSong->arrangementOnlyClips}) {
		for (int32_t i = 0; i < array->getNumElements(); i++) {
			Clip* clip = array->getClipAtIndex(i);
			if (clip != nullptr && static_cast<TimelineCounter const*>(clip) == timelineCounter) {
				return clip;
			}
		}
	}
	return nullptr;
}

InstrumentClip* findLiveInstrumentClip(Clip const* wanted) {
	Clip* clip = findLiveClip(wanted);
	if (clip == nullptr || clip->type != ClipType::INSTRUMENT) {
		return nullptr;
	}
	return static_cast<InstrumentClip*>(clip);
}

/// The output in the current song's list whose address is `wanted`, or null.
Output* findLiveOutput(Output const* wanted) {
	if (currentSong == nullptr || wanted == nullptr) {
		return nullptr;
	}
	for (Output* output = currentSong->firstOutput; output != nullptr; output = output->next) {
		if (output == wanted) {
			return output;
		}
	}
	return nullptr;
}

/// The drum `wanted` if it is still one of `kit`'s drums, or null.
Drum* findDrumInKit(Kit* kit, Drum const* wanted) {
	for (Drum* drum = kit->firstDrum; drum != nullptr; drum = drum->next) {
		if (drum == wanted) {
			return drum;
		}
	}
	return nullptr;
}
} // namespace

bool TempHold::songMayBeMidChange() {
	// Not sdRoutineLock: that is set for every card read, including the sample streaming a playing song
	// does all the time, and the MIDI routine (the footswitch) and the scheduler (tickGlides) both run
	// inside those reads. Gating on it left releases and glides waiting forever during playback
	// (George, Dec 12: a kit's Mod FX depth never came back in song view while playing). The state
	// that is actually unsafe is a song load that has started deleting the old song.
	return currentSong == nullptr || loadSongUI.deletedPartsOfOldSong;
}

bool TempHold::captureTarget(ModelStackWithAutoParam* stack, TimelineCounter* owner, ParamTarget& out) {
	if (stack == nullptr || stack->paramCollection == nullptr || stack->autoParam == nullptr
	    || songMayBeMidChange()) {
		return false;
	}
	out.timelineCounter = owner;
	out.output = nullptr;
	out.drum = nullptr;
	out.rowKnobParams = false;
	out.melodicRow = false;
	out.rowY = 0;
	out.modControllable = stack->modControllable;
	out.paramManager = stack->paramManager;
	out.kind = stack->paramCollection->getParamKind();
	out.paramId = stack->paramId;

	if (owner != nullptr && owner == static_cast<TimelineCounter*>(currentSong)) {
		// Song-level FX. Never a row.
		return stack->getNoteRowAllowNull() == nullptr;
	}
	if (owner != nullptr) {
		Clip* clip = findLiveClip(owner);
		if (clip == nullptr || clip->output == nullptr) {
			return false;
		}
		out.output = clip->output;
		if (stack->getNoteRowAllowNull() != nullptr && clip->output->type != OutputType::KIT) {
			// A melodic row: only its own expression params. Pitch identifies it.
			if (clip->type != ClipType::INSTRUMENT || stack->paramManager != &stack->getNoteRowAllowNull()->paramManager) {
				return false;
			}
			out.melodicRow = true;
			out.rowY = stack->getNoteRowAllowNull()->y;
			return true;
		}
		if (stack->getNoteRowAllowNull() != nullptr) {
			// A kit row's own params (a sound row's knobs, an Elixir row, a MIDI row's knobs). The
			// drum is what identifies the row: rows move inside the clip when one is added or deleted,
			// the drum does not.
			if (stack->getNoteRowAllowNull()->drum == nullptr) {
				return false;
			}
			out.drum = stack->getNoteRowAllowNull()->drum;
			out.rowKnobParams = (stack->paramManager != &stack->getNoteRowAllowNull()->paramManager);
			if (out.rowKnobParams && stack->paramManager != stack->getNoteRowAllowNull()->knobParams) {
				return false;
			}
		}
		return true;
	}
	// No timeline counter: an arranger row with no clip, whose params live on the output itself.
	if (stack->getNoteRowAllowNull() != nullptr || currentSong == nullptr) {
		return false;
	}
	for (Output* output = currentSong->firstOutput; output != nullptr; output = output->next) {
		if (output->toModControllable() == stack->modControllable) {
			out.output = output;
			return true;
		}
	}
	return false;
}

bool TempHold::sameTarget(const ParamTarget& a, const ParamTarget& b) {
	return a.timelineCounter == b.timelineCounter && a.output == b.output && a.drum == b.drum
	       && a.melodicRow == b.melodicRow && (!a.melodicRow || a.rowY == b.rowY)
	       && a.rowKnobParams == b.rowKnobParams && a.kind == b.kind && a.paramId == b.paramId;
}

ModelStackWithAutoParam* TempHold::resolveTarget(const ParamTarget& target, void* memory) {
	if (songMayBeMidChange()) {
		return nullptr;
	}

	TimelineCounter* timelineCounter = nullptr;
	ModControllable* modControllable = nullptr;
	ParamManager* paramManager = nullptr;
	NoteRow* noteRow = nullptr;
	/// What the model stack calls the row: its index in a kit clip, its pitch in a melodic one.
	int32_t noteRowId = 0;

	if (target.timelineCounter != nullptr && target.timelineCounter == static_cast<TimelineCounter*>(currentSong)) {
		timelineCounter = currentSong;
		modControllable = &currentSong->globalEffectable;
		paramManager = &currentSong->paramManager;
	}
	else if (target.timelineCounter != nullptr) {
		Clip* clip = findLiveClip(target.timelineCounter);
		// A clip whose output changed (preset change, or a deleted clip's address reused) holds
		// params that no longer mean what was captured.
		if (clip == nullptr || clip->output == nullptr || clip->output != target.output) {
			return nullptr;
		}
		timelineCounter = clip;
		if (target.drum != nullptr) {
			if (clip->type != ClipType::INSTRUMENT || clip->output->type != OutputType::KIT) {
				return nullptr;
			}
			// Found through the live clip's rows, so the drum is alive if this returns a row.
			noteRow = static_cast<InstrumentClip*>(clip)->getNoteRowForDrum(target.drum, &noteRowId);
			if (noteRow == nullptr) {
				return nullptr;
			}
			modControllable = noteRow->drum->toModControllable();
			if (target.rowKnobParams) {
				// The knob ParamManager is its own allocation, so unlike the row's main one its
				// address does not move with the row - and a different one means it was remade.
				paramManager = noteRow->knobParams;
				if (paramManager == nullptr || paramManager != target.paramManager) {
					return nullptr;
				}
			}
			else {
				paramManager = &noteRow->paramManager;
			}
		}
		else if (target.melodicRow) {
			if (clip->type != ClipType::INSTRUMENT || clip->output->type == OutputType::KIT) {
				return nullptr;
			}
			noteRow = static_cast<InstrumentClip*>(clip)->getNoteRowForYNote(target.rowY);
			if (noteRow == nullptr) {
				return nullptr;
			}
			noteRowId = target.rowY;
			modControllable = clip->output->toModControllable();
			paramManager = &noteRow->paramManager;
		}
		else {
			modControllable = clip->output->toModControllable();
			paramManager = &clip->paramManager;
		}
	}
	else {
		Output* output = findLiveOutput(target.output);
		if (output == nullptr) {
			return nullptr;
		}
		modControllable = output->toModControllable();
		paramManager = output->getParamManager(currentSong);
	}

	// What the change was made through must be what the song would make it through now. A row's
	// ParamManager lives inside the row, so its address moves with the row and is not compared.
	if (modControllable == nullptr || paramManager == nullptr || modControllable != target.modControllable) {
		return nullptr;
	}
	if (noteRow == nullptr && paramManager != target.paramManager) {
		return nullptr;
	}

	// The collection is found again by kind. The AutoParam is found again by id - which is what
	// fixes MIDI params (review 12.5): a MIDI clip's or MIDI row's CC list inserts in order, so a
	// CC touched later in the hold moves the ones after it.
	ParamCollection* collection = nullptr;
	ParamCollectionSummary* summary = nullptr;
	for (int32_t i = 0; i < PARAM_COLLECTIONS_STORAGE_NUM; i++) {
		ParamCollection* candidate = paramManager->summaries[i].paramCollection;
		if (candidate == nullptr) {
			break;
		}
		if (candidate->getParamKind() == target.kind) {
			collection = candidate;
			summary = &paramManager->summaries[i];
			break;
		}
	}
	if (collection == nullptr) {
		return nullptr;
	}

	ModelStackWithParamId* withId = setupModelStackWithSong(memory, currentSong)
	                                    ->addTimelineCounter(timelineCounter)
	                                    ->addNoteRow(noteRowId, noteRow)
	                                    ->addOtherTwoThings(modControllable, paramManager)
	                                    ->addParamCollectionAndId(collection, summary, target.paramId);
	// Creation allowed: a patch cable turned to zero during the hold is deleted, and putting its
	// value back needs it again.
	ModelStackWithAutoParam* withParam = collection->getAutoParamFromId(withId, true);
	if (withParam == nullptr || withParam->autoParam == nullptr) {
		return nullptr;
	}
	// The same non-automated route the change itself took (see the header note).
	withParam->setTimelineCounter(nullptr);
	return withParam;
}

bool TempHold::shouldCapture() {
	if (!runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::TempHold)) {
		return false;
	}
	// Either half holds. A hand on SHIFT and a foot on the switch are the same gesture as far as
	// everything below here is concerned.
	return Buttons::isShiftButtonPressed() || tempHold.midiEngaged_;
}

void TempHold::midiEngage(bool on) {
	if (on) {
		midiEngaged_ = true;
		return;
	}
	midiEngaged_ = false;
	// Cleared first, so the guard at the top of end() sees the true state of both halves.
	end();
}

void TempHold::beginIfNeeded() {
	if (active_) {
		return;
	}
	active_ = true;
	song_ = currentSong;
	overflowed_ = false;
	numParams_ = 0;
	numSettings_ = 0;
}

void TempHold::abandon() {
	// Also called when what the tables point at is about to go away (song load, clip delete), so any
	// glide still running goes too.
	numGlides_ = 0;
	clearHold();
}

bool TempHold::holdsGroove(uint8_t templateId) const {
	if (!active_) {
		return false;
	}
	for (int32_t i = 0; i < numSettings_; i++) {
		if (settings_[i].groove.templateId == templateId) {
			return true;
		}
	}
	return false;
}

void TempHold::clearHold() {
	active_ = false;
	song_ = nullptr;
	overflowed_ = false;
	numParams_ = 0;
	numSettings_ = 0;
}

void TempHold::end() {
	if (!active_) {
		return;
	}

	// One half letting go is not the end of the hold while the other is still down. SHIFT released
	// with a foot still on the switch has to leave everything where it is, and the reverse likewise -
	// otherwise the two halves fight and whichever is let go of first wins.
	//
	// Both callers clear their own flag before getting here: Buttons::commandToggleShift() sets
	// shiftCurrentlyPressed false first, and midiEngage(false) clears midiEngaged_ first.
	if (midiEngaged_ || Buttons::isShiftButtonPressed()) {
		return;
	}

	// Fix #5: a song load that has started deleting the old song leaves nothing safe to restore into.
	if (songMayBeMidChange()) {
		abandon();
		return;
	}

	// A hold that spans a song load has nothing left to put anything back into. doSongSwap() calls
	// abandon(), and this catches anything that slipped past it.
	const bool sameSong = (song_ != nullptr && song_ == currentSong);
	const bool didAnything = (numParams_ > 0 || numSettings_ > 0);

	if (sameSong) {
		restoreParams();
		restoreSettings();
	}

	const bool tellThemItOverflowed = overflowed_;

	// Not abandon(): that would also kill the glides restoreParams() has just started.
	clearHold();

	// **Nothing is refreshed from here, deliberately.**
	//
	// This used to call View::setKnobIndicatorLevels() and View::sendMidiFollowFeedback() so the knob
	// rings and a following controller would catch up with the restored values. Both are functions
	// this fork has already had to guard once each - setKnobIndicatorLevels() reaches
	// Sound::getParamFromModEncoderDeeper(), and sendMidiFollowFeedback() walks the selected-clip
	// lookup the E411 family lives on - and calling them from inside the SHIFT release handler,
	// straight after writing values back through stored model stacks, is a moment nothing else in the
	// firmware calls them at.
	//
	// They were never needed. Both are cosmetic: the indicators and any following controller refresh
	// on the next UI event anyway, and the values themselves are already back by this point. A refresh
	// that cannot fail is worth more than one that is prettier by half a second.
	//
	// The one exception, added after hardware found it: a menu left open on a restored value kept
	// showing the value the hold put there, so the sound snapped back and the screen did not. That is
	// not cosmetic in the same way - it is the screen telling you something untrue about the state of
	// the song, on the page you are looking at.
	//
	// This refresh is a different animal from the two that were removed. It renders; it does not walk
	// the model the way setKnobIndicatorLevels() reaches into Sound::getParamFromModEncoderDeeper() or
	// sendMidiFollowFeedback() walks the selected-clip lookup. And it fires once per SHIFT release,
	// which is human rate - the FULL freeze (claude/oled-queue-full-freeze.md) was a popup per MIDI CC,
	// three orders of magnitude away from this. Guarded on the sound editor actually being open, so
	// nothing pays for it when no menu is showing.
	//
	// Both shapes are covered: a leaf item re-reads and redraws itself through readValueAgain(), and a
	// horizontal menu re-reads every item on the page as part of rendering it.
	// Not from inside a card read (a footswitch release arrives through the MIDI routine, which runs
	// there): the screen catches up on the next UI event instead.
	if (didAnything && sameSong && !sdRoutineLock && getCurrentUI() == &soundEditor) {
		if (MenuItem* item = soundEditor.getCurrentMenuItem(); item != nullptr) {
			item->readValueAgain();
		}
		if (display->haveOLED()) {
			renderUIsForOled();
		}
	}

	// The knob lights snap back too -- but not from here. This only books the redraw on the
	// DISPLAY_AUTOMATION UI timer, the same deferred path automation playback uses every few
	// milliseconds, so setKnobIndicatorLevels() runs later in ordinary UI context rather than inside
	// the SHIFT release handler (the concern above).
	if (didAnything && sameSong && view.activeModControllableModelStack.modControllable != nullptr) {
		view.notifyParamAutomationOccurred(view.activeModControllableModelStack.paramManager, true);
	}

	if (tellThemItOverflowed) {
		display->displayPopup(deluge::l10n::get(deluge::l10n::String::STRING_FOR_TEMP_HOLD_FULL));
	}
}

void TempHold::noteParam(ModelStackWithAutoParam* modelStackWithParam, int32_t currentValue,
                         TimelineCounter* ownerTimelineCounter) {
	if (!active_) {
		return;
	}
	ParamTarget target;
	if (!captureTarget(modelStackWithParam, ownerTimelineCounter, target)) {
		// Something this hold cannot find again later. Let the change through unrecorded rather than
		// keep a pointer the restore might follow into freed memory.
		return;
	}

	// A new hold grabbing a param that is still gliding back from the last one: the value it should
	// come back to is where the glide was headed, not wherever the glide happened to be.
	for (int32_t i = 0; i < numGlides_; i++) {
		if (sameTarget(glides_[i].target, target)) {
			currentValue = glides_[i].toValue;
			glides_[i] = glides_[--numGlides_];
			break;
		}
	}

	// Keyed on the param's identity, not on the knob that moved it - see the header note. Turning
	// the same knob ten times inside one hold must still restore the value it had before the first
	// turn, even when the param has moved in memory in between.
	for (int32_t i = 0; i < numParams_; i++) {
		if (sameTarget(params_[i].target, target)) {
			return;
		}
	}

	if (numParams_ >= kMaxParams) {
		overflowed_ = true;
		return;
	}

	ParamEntry& entry = params_[numParams_];
	entry.target = target;
	entry.originalValue = currentValue;
	numParams_++;
}

bool TempHold::noteObject(SettingsKind kind, Clip* clip, Drum* drum, Output* output, SettingsEntry** entryOut) {
	if (!active_ || (clip == nullptr && drum == nullptr) || songMayBeMidChange()) {
		return false;
	}
	for (int32_t i = 0; i < numSettings_; i++) {
		if (settings_[i].kind == kind && settings_[i].clip == clip && settings_[i].drum == drum) {
			return false;
		}
	}
	if (numSettings_ >= kMaxSettings) {
		overflowed_ = true;
		return false;
	}
	SettingsEntry& entry = settings_[numSettings_];
	entry.kind = kind;
	entry.clip = clip;
	entry.drum = drum;
	entry.output = output;
	*entryOut = &entry;
	numSettings_++;
	return true;
}

void TempHold::noteMidiFx(deluge::modulation::midi_fx::MidiFxSettings* settings) {
	if (!active_ || settings == nullptr || songMayBeMidChange()) {
		return;
	}
	// MIDI FX settings live on a melodic clip or on a kit drum. Which one is found here, while the
	// pointer is known good, so the restore can look the owner up again instead of trusting it.
	Clip* ownerClip = nullptr;
	Drum* ownerDrum = nullptr;
	Output* ownerOutput = nullptr;
	for (ClipArray* array : {&currentSong->sessionClips, &currentSong->arrangementOnlyClips}) {
		for (int32_t i = 0; i < array->getNumElements() && ownerClip == nullptr; i++) {
			Clip* clip = array->getClipAtIndex(i);
			if (clip != nullptr && clip->type == ClipType::INSTRUMENT
			    && &static_cast<InstrumentClip*>(clip)->midiFxSettings == settings) {
				ownerClip = clip;
			}
		}
	}
	if (ownerClip == nullptr) {
		for (Output* output = currentSong->firstOutput; output != nullptr && ownerDrum == nullptr;
		     output = output->next) {
			if (output->type != OutputType::KIT) {
				continue;
			}
			for (Drum* drum = static_cast<Kit*>(output)->firstDrum; drum != nullptr; drum = drum->next) {
				if (&drum->midiFxSettings == settings) {
					ownerDrum = drum;
					ownerOutput = output;
					break;
				}
			}
		}
	}

	SettingsEntry* entry = nullptr;
	if (!noteObject(SettingsKind::MIDI_FX, ownerClip, ownerDrum, ownerOutput, &entry)) {
		return;
	}
	// The whole struct, not the one field being edited. It is twenty-odd bytes, and a page-at-a-time
	// copy means a hold that walks across Velocity, Gate and Spice takes one entry rather than three
	// and cannot half-restore a page.
	entry->midiFx.cloneFrom(settings);
}

void TempHold::notePlayFxRow(InstrumentClip* clip, NoteRow* row) {
	if (clip == nullptr || row == nullptr || row->drum == nullptr) {
		return;
	}
	SettingsEntry* entry = nullptr;
	if (!noteObject(SettingsKind::PLAY_FX_ROW, clip, row->drum, clip->output, &entry)) {
		return;
	}
	entry->clockShift = row->playFxClockShift;
	entry->beatStretch = row->playFxBeatStretch;
	entry->division = row->playFxDivision;
	entry->loopRemix = row->loopRemix;
	entry->groove = row->groove;
}

void TempHold::notePlayFxClip(InstrumentClip* clip) {
	if (clip == nullptr) {
		return;
	}
	SettingsEntry* entry = nullptr;
	if (!noteObject(SettingsKind::CLIP_WIDE_FX, clip, nullptr, clip->output, &entry)) {
		return;
	}
	entry->clockShift = clip->playFxClockShift;
	entry->beatStretch = clip->playFxBeatStretch;
	entry->division = clip->playFxDivision;
	entry->strumAmount = clip->strumAmount;
	entry->strumDirection = clip->strumDirection;
	entry->strumContour = clip->strumContour;
	entry->loopRemix = clip->loopRemix;
	entry->groove = clip->groove;
}

namespace {
/// The delay "amount" (which on the Deluge is the feedback) in either of its two homes: the patched
/// GLOBAL_DELAY_FEEDBACK on a Sound, the unpatched UNPATCHED_DELAY_AMOUNT on a Kit, audio clip or the
/// song. Both of those owners are ModControllableAudio, which is what makes the cast in
/// restoreParams() safe - nothing else carries either param.
/// Mod FX "how much" params - depth, feedback, offset - in both homes: Sound (depth patched; feedback
/// and offset unpatched-shared) and GlobalEffectable (all unpatched-global). Rate is left out on
/// purpose: a rate that sweeps back over a second and a half is a swoop, not a tail.
bool isModFxTailParam(ModelStackWithAutoParam* stack) {
	if (stack->paramCollection == nullptr) {
		return false;
	}
	namespace p = deluge::modulation::params;
	const auto kind = stack->paramCollection->getParamKind();
	const int32_t id = stack->paramId;
	if (kind == p::Kind::PATCHED) {
		return id == p::GLOBAL_MOD_FX_DEPTH;
	}
	if (kind == p::Kind::UNPATCHED_SOUND || kind == p::Kind::UNPATCHED_GLOBAL) {
		if (id == p::UNPATCHED_MOD_FX_FEEDBACK || id == p::UNPATCHED_MOD_FX_OFFSET) {
			return true;
		}
		return kind == p::Kind::UNPATCHED_GLOBAL && id == p::UNPATCHED_MOD_FX_DEPTH;
	}
	return false;
}

bool isDelayAmount(ModelStackWithAutoParam* stack) {
	if (stack->modControllable == nullptr || stack->paramCollection == nullptr) {
		return false;
	}
	const auto kind = stack->paramCollection->getParamKind();
	return (kind == deluge::modulation::params::Kind::PATCHED
	        && stack->paramId == deluge::modulation::params::GLOBAL_DELAY_FEEDBACK)
	       || (kind == deluge::modulation::params::Kind::UNPATCHED_GLOBAL
	           && stack->paramId == deluge::modulation::params::UNPATCHED_DELAY_AMOUNT);
}
} // namespace

void TempHold::restoreParams() {
	const bool tails = runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::TempHoldTails);
	for (int32_t i = 0; i < numParams_; i++) {
		ParamEntry& entry = params_[i];
		char memory[MODEL_STACK_MAX_SIZE];
		// Looked up again now, in the song as it is - see the noteParam() note in the header. A param
		// whose clip, row or sound is gone comes back as null and is skipped.
		ModelStackWithAutoParam* stack = resolveTarget(entry.target, memory);
		if (stack == nullptr) {
			continue;
		}
		// Temp Hold tails: a delay amount coming back down lets what is in the delay ring out rather
		// than stop dead. Told before the write, so the delay still knows the amount it was holding.
		if (tails && isDelayAmount(stack)) {
			static_cast<ModControllableAudio*>(stack->modControllable)->delay.beginTail();
		}
		// Mod FX has no buffer to ring out - its "tail" is the sound of the effect leaving. So with
		// Tails on its params glide back instead of snapping. See tickGlides().
		if (tails && isModFxTailParam(stack) && numGlides_ < kMaxParams) {
			GlideEntry& glide = glides_[numGlides_++];
			glide.target = entry.target;
			glide.fromValue = stack->autoParam->getCurrentValue();
			glide.toValue = entry.originalValue;
			glide.startTime = AudioEngine::audioSampleTimer;
			glideSong_ = currentSong;
			continue;
		}
		// The stack's timeline counter is nulled (that is what made the original change
		// non-automated), so this write is a live value change too and modPos / modLength are along
		// for the ride rather than doing anything.
		stack->autoParam->setValuePossiblyForRegion(entry.originalValue, stack, view.modPos, view.modLength);
	}
	numParams_ = 0;
}

void TempHold::dropGlide(ModelStackWithAutoParam* modelStackWithParam, TimelineCounter* ownerTimelineCounter) {
	if (numGlides_ == 0) {
		return;
	}
	ParamTarget target;
	if (!captureTarget(modelStackWithParam, ownerTimelineCounter, target)) {
		return;
	}
	for (int32_t i = 0; i < numGlides_; i++) {
		if (sameTarget(glides_[i].target, target)) {
			glides_[i] = glides_[--numGlides_];
			return;
		}
	}
}

void TempHold::tickGlides() {
	if (numGlides_ == 0) {
		return;
	}
	// The song the glides belong to is gone - abandon() normally catches this first, but a glide must
	// never write into a different project.
	if (glideSong_ != currentSong || songMayBeMidChange()) {
		numGlides_ = 0;
		return;
	}
	const uint32_t now = AudioEngine::audioSampleTimer;
	for (int32_t i = 0; i < numGlides_;) {
		GlideEntry& glide = glides_[i];
		char memory[MODEL_STACK_MAX_SIZE];
		// Looked up again every step: the clip can be deleted, or its row moved, mid-glide.
		ModelStackWithAutoParam* stack = resolveTarget(glide.target, memory);
		const uint32_t elapsed = now - glide.startTime;
		const bool done = elapsed >= kGlideSamples;
		if (stack != nullptr) {
			int32_t value = glide.toValue;
			if (!done) {
				const int64_t span = static_cast<int64_t>(glide.toValue) - glide.fromValue;
				value = static_cast<int32_t>(glide.fromValue + (span * elapsed) / kGlideSamples);
			}
			stack->autoParam->setValuePossiblyForRegion(value, stack, view.modPos, view.modLength);
		}
		if (done || stack == nullptr) {
			glides_[i] = glides_[--numGlides_];
			continue;
		}
		i++;
	}
}

void TempHold::restoreSettings() {
	for (int32_t i = 0; i < numSettings_; i++) {
		SettingsEntry& entry = settings_[i];
		// Every owner is looked up again in the song as it is now. A clip or drum deleted (or a kit
		// row removed) during the hold is simply not there, and nothing is written.
		switch (entry.kind) {
		case SettingsKind::MIDI_FX: {
			deluge::modulation::midi_fx::MidiFxSettings* settings = nullptr;
			if (entry.drum != nullptr) {
				Output* output = findLiveOutput(entry.output);
				if (output != nullptr && output->type == OutputType::KIT) {
					if (Drum* drum = findDrumInKit(static_cast<Kit*>(output), entry.drum); drum != nullptr) {
						settings = &drum->midiFxSettings;
					}
				}
			}
			else if (InstrumentClip* clip = findLiveInstrumentClip(entry.clip); clip != nullptr) {
				settings = &clip->midiFxSettings;
			}
			if (settings != nullptr) {
				settings->cloneFrom(&entry.midiFx);
			}
			break;
		}
		case SettingsKind::PLAY_FX_ROW: {
			InstrumentClip* clip = findLiveInstrumentClip(entry.clip);
			if (clip == nullptr || clip->output != entry.output) {
				break;
			}
			NoteRow* row = clip->getNoteRowForDrum(entry.drum);
			if (row == nullptr) {
				break;
			}
			row->playFxClockShift = entry.clockShift;
			row->playFxBeatStretch = entry.beatStretch;
			row->playFxDivision = entry.division;
			row->loopRemix = entry.loopRemix;
			row->groove = entry.groove;
			break;
		}
		case SettingsKind::CLIP_WIDE_FX: {
			InstrumentClip* clip = findLiveInstrumentClip(entry.clip);
			if (clip == nullptr) {
				break;
			}
			clip->playFxClockShift = entry.clockShift;
			clip->playFxBeatStretch = entry.beatStretch;
			clip->playFxDivision = entry.division;
			clip->strumAmount = entry.strumAmount;
			clip->strumDirection = entry.strumDirection;
			clip->strumContour = entry.strumContour;
			clip->loopRemix = entry.loopRemix;
			clip->groove = entry.groove;
			break;
		}
		case SettingsKind::NONE:
		default:
			break;
		}
	}
	numSettings_ = 0;
}

} // namespace deluge::modulation::temp_hold
