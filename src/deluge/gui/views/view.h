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
#include "gui/colour/colour.h"
#include "hid/button.h"
#include "model/model_stack.h"
#include "modulation/params/param.h"
#include "processing/audio_output.h"
#include <cstdint>

class InstrumentClip;
class NoteRow;
class UI;
class ModControllable;
class ParamManagerForTimeline;
class RootUI;
class ParamManagerForTimeline;
class MelodicInstrument;
class Drum;
class Instrument;
class TimelineCounter;
class Clip;
class Output;
class AudioClip;
class ModelStackWithThreeMainThings;
class ParamManagerForTimeline;
class LearnedMIDI;
class Kit;

// A view is where the user can interact with the pads - song view, Clip view, automation view and keyboard view.
// (Is that still a good description? This class is a bit of a mishmash of poorly organised code, sorry.)

/// Assorted utilities for manging the user interface.
/// What navigateThroughPresetsForInstrumentClip() may do with a MIDI clip's routing to transpose (#5356)
enum class TransposeRouting : uint8_t {
	KEEP,  ///< SELECT: never route to transpose, and leave a clip that's routed there alone
	LEAVE, ///< Route the clip back to a MIDI channel, as SELECT turned right would
	ENTER, ///< Route the clip to transpose, if the same rules as for a channel allow it
};

class View {
public:
	View();
	void focusRegained();
	ActionResult buttonAction(deluge::hid::Button b, bool on, bool inCardRoutine);
	void setTimeBaseScaleLedState();
	void setLedStates();

	void clipStatusMidiLearnPadPressed(bool on, Clip* whichLoopable);
	void noteRowMuteMidiLearnPadPressed(bool on, NoteRow* whichNoteRow);
	void endMidiLearnPressSession(MidiLearn newThingPressed = MidiLearn::NONE);
	void noteOnReceivedForMidiLearn(MIDICable& cable, int32_t channel, int32_t note, int32_t velocity);
	void pcReceivedForMIDILearn(MIDICable& cable, int32_t channel, int32_t pc) {}
	void ccReceivedForMIDILearn(MIDICable& cable, int32_t channel, int32_t cc, int32_t value);
	void drumMidiLearnPadPressed(bool on, Drum* drum, Kit* kit);
	void instrumentMidiLearnPadPressed(bool on, Instrument* instrument);
	void sectionMidiLearnPadPressed(bool on, uint8_t section);
	void midiLearnFlash();
	void setModLedStates();
	int32_t getModKnobMode();
	void modEncoderAction(int32_t whichModEncoder, int32_t offset);
	void modEncoderButtonAction(uint8_t whichModEncoder, bool on);
	void modButtonAction(uint8_t whichButton, bool on);
	void setKnobIndicatorLevels();
	void setKnobIndicatorLevel(uint8_t whichModEncoder);
	int32_t convertPatchCableKnobPosToIndicatorLevel(int32_t knobPos);
	void setActiveModControllableTimelineCounter(TimelineCounter* playPositionCounter,
	                                             bool shouldSendMidiFeedback = true);
	void setActiveModControllableWithoutTimelineCounter(ModControllable* modControllable, ParamManager* paramManager);
	void cycleThroughReverbPresets();
	char const* getReverbPresetDisplayName(int32_t preset);
	int32_t getCurrentReverbPreset();
	void setModRegion(uint32_t pos = 0xFFFFFFFF, uint32_t length = 0, int32_t noteRowId = 0);
	void notifyParamAutomationOccurred(ParamManager* paramManager, bool updateModLevels = true);
	void displayAutomation();
	void displayOutputName(Output* output, bool doBlink = true, Clip* clip = nullptr);
	void instrumentChanged(ModelStackWithTimelineCounter* modelStack, Instrument* newInstrument);
	void navigateThroughPresetsForInstrumentClip(int32_t offset, ModelStackWithTimelineCounter* modelStack,
	                                             bool doBlink = false,
	                                             TransposeRouting transposeRouting = TransposeRouting::KEEP);
	/// Routes a MIDI clip to transpose or back to a MIDI channel, for its Actions menu. Returns whether it changed.
	bool setClipRoutedToTranspose(ModelStackWithTimelineCounter* modelStack, bool on);
	void navigateThroughAudioOutputsForAudioClip(int32_t offset, AudioClip* clip, bool doBlink = false);
	bool changeOutputType(OutputType newOutputType, ModelStackWithTimelineCounter* modelStack, bool doBlink = false);
	void drawOutputNameFromDetails(OutputType outputType, int32_t slot, int32_t subSlot, char const* name,
	                               bool isNameEmpty, bool editedByUser, bool doBlink, Clip* clip = nullptr);
	void startMIDILearn();
	void endMIDILearn();
	[[nodiscard]] RGB getClipMuteSquareColour(Clip* clip, RGB thisColour, bool allowMIDIFlash = true);
	ActionResult clipStatusPadAction(Clip* clip, bool on, int32_t yDisplayIfInSessionView = -1);
	void flashPlayEnable();
	void flashPlayDisable();
	void flashPlayRoutine();

	void activateMacro(uint32_t y);
	Clip* findNextClipForOutput(Output* output);
	bool renderMacros(int32_t column, uint32_t y, int32_t selectedMacro, RGB image[][kDisplayWidth + kSideBarWidth],
	                  uint8_t occupancyMask[][kDisplayWidth + kSideBarWidth]);

	// MIDI learn stuff
	MidiLearn thingPressedForMidiLearn = MidiLearn::NONE;
	bool deleteMidiCommandOnRelease;
	bool midiLearnFlashOn;
	bool shouldSaveSettingsAfterMidiLearn;

	LearnedMIDI* learnedThing;
	Instrument* instrumentPressedForMIDILearn;
	Drum* drumPressedForMIDILearn;

	// deceivingly this is used only while learning drums
	Kit* kitPressedForMIDILearn;

	ModelStackWithThreeMainThings activeModControllableModelStack;
	uint8_t dummy[MODEL_STACK_MAX_SIZE - sizeof(ModelStackWithThreeMainThings)];

	bool pendingParamAutomationUpdatesModLevels;

	bool clipArmFlashOn;
	bool blinkOn;

	uint32_t timeSaveButtonPressed;

	int32_t modNoteRowId;
	uint32_t modPos;
	// 0 if not currently editing a region / step / holding a note. If you're gonna refer to this, you absolutely have
	// to first check that the TimelineCounter you're thinking of setting some automation on
	// == activeModControllableTimelineCounter
	uint32_t modLength;

	int32_t calculateKnobPosForDisplay(deluge::modulation::params::Kind kind, int32_t paramID, int32_t knobPos);
	void displayModEncoderValuePopup(deluge::modulation::params::Kind kind, int32_t paramID, int32_t newKnobPos,
	                                 PatchSource source1 = PatchSource::NONE, PatchSource source2 = PatchSource::NONE);
	void flushPendingModEncoderValuePopup();
	void potentiallyMakeItHarderToTurnKnob(int32_t whichModEncoder, ModelStackWithAutoParam* modelStackWithParam,
	                                       int32_t newKnobPos);
	void sendMidiFollowFeedback(ModelStackWithAutoParam* modelStackWithParam = nullptr, int32_t knobPos = kNoSelection,
	                            bool isAutomation = false);

	// vu meter rendering
	bool displayVUMeter;
	bool potentiallyRenderVUMeter(RGB image[][kDisplayWidth + kSideBarWidth]);

	void getParameterNameFromModEncoder(int32_t whichModEncoder, char* parameterName);

	bool isClipContext();

	int32_t calculateKnobPosForModEncoderTurn(ModelStackWithAutoParam* modelStackWithParam, int32_t knobPos,
	                                          int32_t offset);

	/// Drop a throttled value popup that has not been replayed yet.
	///
	/// The mod-encoder *turn* popup is rate-limited and replayed on a timer. A popup put up by
	/// a knob *press* therefore lands first and is wiped a fraction of a second later by the
	/// stale value replaying over it. Anything that shows its own message from a press calls
	/// this first.
	void cancelPendingModEncoderValuePopup() { hasPendingModEncoderValuePopup = false; }

	/// True when this gold knob is the song's MORPH SLOT selector, whose SHIFT + press belongs to the morph.
	bool isMorphSlotKnob(uint8_t whichModEncoder);

	/// Knob Layer: a relative turn (ccValue, + up / - down) on knob index 0-15 turns one gold-knob position -
	/// page index / 2, the top knob for an even index and the bottom for an odd one - whichever page the mod
	/// buttons are on.
	void knobLayerCC(MIDICable& cable, int32_t index, int32_t ccNumber, int32_t ccValue);
	/// Knob Layer feedback: that gold-knob position's value as 0-127, or -1 if it controls nothing.
	int32_t knobLayerValue(int32_t index);
	/// Knob Layer names: what that gold-knob position controls, as its display name (a stable pointer, so it also
	/// tells when the knob's job changes), or nullptr if it controls nothing.
	const char* knobLayerName(int32_t index);
	/// Knob Layer names: the controller's title while the gold knobs are on it (the instrument, or SONG).
	void knobLayerTitle(char* out, int32_t size);

private:
	void clearModEncoderCenterHolds();
	void instrumentBeenEdited();
	void clearMelodicInstrumentMonoExpressionIfPossible();

	// vu meter rendering
	int32_t getMaxYDisplayForVUMeter(float level);
	int32_t cachedMaxYDisplayForVUMeterL;
	int32_t cachedMaxYDisplayForVUMeterR;
	void renderVUMeter(int32_t maxYDisplay, int32_t xDisplay, RGB thisImage[][kDisplayWidth + kSideBarWidth]);
	bool renderedVUMeter;

	// mod encoder action
	void modEncoderAction_nonExistentParam(int32_t whichModEncoder, int32_t offset,
	                                       ModelStackWithAutoParam* modelStackWithParam);
	void modEncoderAction_existentParam(int32_t whichModEncoder, int32_t offset,
	                                    ModelStackWithAutoParam* modelStackWithParam, bool noteTailsAllowedBefore);
	ModelStackWithAutoParam* getModelStackWithParam(int32_t whichModEncoder, bool& noteTailsAllowedBefore);
	/// AFFECT ENTIRE on a kit whose selected row is Elixir: the Elixir gold knobs turn every Elixir
	/// row's setting. False if this knob isn't one of those (the kit's own knob goes ahead).
	bool elixirAffectEntireKnob(int32_t whichModEncoder, int32_t offset);
	/// The selected Elixir row's param for that knob, in `memory`, when elixirAffectEntireKnob() would take it.
	ModelStackWithAutoParam* elixirAffectEntireIndicatorParam(int32_t whichModEncoder, char* memory);
	/// Knob Layer polling: the param a gold knob controls, only read - no clone for arrangement recording, nothing
	/// created (fix #18). autoParam may be NULL.
	ModelStackWithAutoParam* knobLayerReadParam(int32_t whichModEncoder, char* memory);
	/// The selected Elixir row's params, under AFFECT ENTIRE (whose changes redraw the knob lights).
	bool isAffectEntireElixirRowParams(ParamManager* paramManager);
	/// The mod button's display for the selected Elixir row under AFFECT ENTIRE. False if not that case.
	bool elixirAffectEntireModButton(uint8_t whichButton, bool on);

	// mod encoder button action
	void modEncoderButtonAction_deleteAutomation(uint8_t whichModEncoder);
	void modEncoderButtonAction_changeModControllable(uint8_t whichModEncoder, bool on);

	// Timing constants for display arbitration in displayModEncoderValuePopup (in AudioEngine sample units)
	static constexpr uint32_t MIN_DISPLAY_OWNERSHIP_TIME = kSampleRate; // 1 second (minimum juggling time)
	static constexpr uint32_t DISPLAY_TIMEOUT = kSampleRate / 4;        // 0.25 seconds (ball drop timeout)
	static constexpr uint32_t MIN_UPDATE_INTERVAL = kSampleRate / 22;   // ~45ms (minimum perceptible update frequency)

	bool hasPendingModEncoderValuePopup = false;
	deluge::modulation::params::Kind pendingPopupKind = deluge::modulation::params::Kind::NONE;
	int32_t pendingPopupParamID = -1;
	int32_t pendingPopupKnobPos = 0;
	PatchSource pendingPopupSource1 = PatchSource::NONE;
	PatchSource pendingPopupSource2 = PatchSource::NONE;
};

extern View view;
