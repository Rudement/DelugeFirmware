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

#include "playback/playback_handler.h"
#include "definitions_cxx.hpp"
#include "dsp/elixir/elixir_voice.h"
#include "extern.h"
#include "gui/l10n/l10n.h"
#include "gui/menu_item/elixir/elixir.h"
#include "gui/menu_item/sync_level.h"
#include "gui/ui/audio_recorder.h"
#include "gui/ui/knob_layer_label.h"
#include "gui/ui/load/load_song_ui.h"
#include "gui/ui/sound_editor.h"
#include "gui/ui/ui.h"
#include "gui/ui_timer_manager.h"
#include "gui/views/arranger_view.h"
#include "gui/views/automation_view.h"
#include "gui/views/instrument_clip_view.h"
#include "gui/views/performance_view.h"
#include "gui/views/session_view.h"
#include "gui/views/view.h"
#include "hid/button.h"
#include "hid/buttons.h"
#include "hid/display/display.h"
#include "hid/display/oled.h"
#include "hid/display/visualizer.h"
#include "hid/led/indicator_leds.h"
#include "hid/led/pad_leds.h"
#include "hid/matrix/matrix_driver.h"
#include "io/debug/log.h"
#include "io/midi/midi_device.h"
#include "io/midi/midi_engine.h"
#include "io/midi/midi_follow.h"
#include "io/midi/midi_transpose.h"
#include "memory/general_memory_allocator.h"
#include "model/action/action.h"
#include "model/action/action_logger.h"
#include "model/clip/audio_clip.h"
#include "model/clip/clip.h"
#include "model/clip/instrument_clip.h"
#include "model/clip/instrument_clip_minder.h"
#include "model/consequence/consequence.h"
#include "model/consequence/consequence_begin_playback.h"
#include "model/consequence/consequence_tempo_change.h"
#include "model/drum/midi_drum.h"
#include "model/instrument/elixir_roll.h"
#include "model/instrument/kit.h"
#include "model/instrument/midi_instrument.h"
#include "model/mod_controllable/mod_controllable_audio.h"
#include "model/model_stack.h"
#include "model/sample/sample_holder.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "model/song/track_link.h"
#include "model/sync.h"
#include "model/voice/voice.h"
#include "modulation/morph.h"
#include "modulation/temp_hold.h"
#include "playback/clock_output_scheduler.h"
#include "playback/mode/arrangement.h"
#include "playback/mode/session.h"
#include "processing/audio_output.h"
#include "processing/engines/audio_engine.h"
#include "processing/engines/cv_engine.h"
#include "processing/metronome/metronome.h"
#include "processing/sound/sound_drum.h"
#include "processing/sound/sound_instrument.h"
#include "processing/stem_export/stem_export.h"
#include "storage/audio/audio_file_manager.h"
#include "storage/flash_storage.h"
#include "storage/storage_manager.h"
#include "timers_interrupts/timers_interrupts.h"
#include "util/cfunctions.h"
#include "util/functions.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <math.h>
#include <new>
#include <string_view>

extern "C" {
#include "RZA1/gpio/gpio.h"
#include "RZA1/uart/sio_char.h"
}

PlaybackHandler playbackHandler{};

extern void songLoaded(Song* song);

#define slowpassedTimePerInternalTickSlowness 8

GlobalMIDICommand pendingGlobalMIDICommand = GlobalMIDICommand::NONE; // -1 means none
int32_t pendingGlobalMIDICommandNumClustersWritten;
// Review MIO-4: Morph Capture and Dice MIDI commands wait here for slowRoutine().
static bool pendingMorphCapture = false;
static bool pendingDiceRoll = false;
extern uint8_t currentlyAccessingCard;

// FineTempoKnob variable
int32_t tempoKnobMode = 1;

bool currentlyActioningSwungTickOrResettingPlayPos = false;

PlaybackHandler::PlaybackHandler() {
	tapTempoNumPresses = 0;
	playbackState = 0;
	analogInTicksPPQN = 24;
	analogOutTicksPPQN = 24;
	analogClockInputAutoStart = true;
	metronomeOn = false;
	midiOutClockEnabled = true;
	midiInClockEnabled = true;
	tempoMagnitudeMatchingEnabled = false;
	midiOutClockWhenSynced = true; // stock relays clock while following (fix #25)
	posToNextContinuePlaybackFrom = 0;
	stopOutputRecordingAtLoopEnd = false;
	recording = RecordingMode::OFF;
	countInBars = 1;
	timeLastMIDIStartOrContinueMessageSent = 0;
	currentVisualCountForCountIn = 0;
	skipAnalogClocks = 0;
	skipMidiClocks = 0;
}

extern "C" uint32_t triggerClockRisingEdgeTimes[];
extern "C" uint32_t triggerClockRisingEdgesReceived;
extern "C" uint32_t triggerClockRisingEdgesProcessed;

void PlaybackHandler::midiRoutine() {
	if ((stemExport.processStarted && stemExport.renderOffline)) [[unlikely]] {
		//  todo - should add the ability to block the task in the task manager instead but whatever
		return;
	}
	// Check incoming USB MIDI
	midiEngine.checkIncomingUsbMidi();

	// Check incoming Serial MIDI
	for (int32_t i = 0; i < 12 && midiEngine.checkIncomingSerialMidi(); i++) {
		;
	}
}

// This function will be called repeatedly, at all times, to see if it's time to do a tick, and such
void PlaybackHandler::routine() {
	if ((stemExport.processStarted && stemExport.renderOffline)) [[unlikely]] {
		//  todo - should add the ability to block the task in the task manager instead but whatever
		return;
	}
	// Check analog clock input
	if (triggerClockRisingEdgesProcessed != triggerClockRisingEdgesReceived) {
		uint32_t time =
		    triggerClockRisingEdgeTimes[triggerClockRisingEdgesProcessed & (TRIGGER_CLOCK_INPUT_NUM_TIMES_STORED - 1)];
		triggerClockRisingEdgesProcessed++;
		analogClockRisingEdge(time);
	}

	// If we're playing synced to analog clock input, auto-start mode, and there hasn't been a rising edge for a while,
	// then stop
	if (isExternalClockActive() && usingAnalogClockInput && analogClockInputAutoStart
	    && (int32_t)(AudioEngine::audioSampleTimer - timeLastAnalogClockInputRisingEdge) > (kSampleRate >> 1)) {
		endPlayback();
	}

	// Elixir Drums' roll strikes its drum from here, alongside the sequencer.
	deluge::elixir_roll::routine();
}

void PlaybackHandler::slowRoutine() {
	// Review MIO-4: Morph Capture and Dice from a MIDI command, done here rather than from the MIDI receive path.
	if ((pendingMorphCapture || pendingDiceRoll) && !currentlyAccessingCard && currentSong != nullptr) {
		if (pendingMorphCapture) {
			pendingMorphCapture = false;
			morph.capture();
		}
		if (pendingDiceRoll) {
			pendingDiceRoll = false;
			currentSong->rollSpiceDice();
		}
	}
	// See if any MIDI commands are pending which couldn't be actioned before (see comments in tryGlobalMIDICommands())
	if (pendingGlobalMIDICommand != GlobalMIDICommand::NONE && !currentlyAccessingCard) {

		D_PRINTLN("actioning pending command -----------------------------------------");

		if (actionLogger.allowedToDoReversion()) {

			switch (pendingGlobalMIDICommand) {
			case GlobalMIDICommand::UNDO:
				actionLogger.undo();
				break;

			case GlobalMIDICommand::REDO:
				actionLogger.redo();
				break;

			// we're explicitly only interedted in UNDO and REDO
			default:;
			}

			if (ALPHA_OR_BETA_VERSION && pendingGlobalMIDICommandNumClustersWritten) {
				char buffer[12];
				intToString(pendingGlobalMIDICommandNumClustersWritten, buffer);
				display->displayPopup(buffer);
			}
		}

		pendingGlobalMIDICommand = GlobalMIDICommand::NONE;
	}
}

void PlaybackHandler::playButtonPressed(int32_t buttonPressLatency) {

	// If not currently playing
	if (!playbackState) {
		setupPlaybackUsingInternalClock(buttonPressLatency);
		D_PRINTLN("Play");
	}

	// Or if currently playing...
	else {
		D_PRINTLN("~Play");

		bool accessibility = FlashStorage::accessibilityShortcuts;

		RootUI* rootUI = getRootUI();

		bool isArrangerView = rootUI == &arrangerView
		                      || (rootUI == &performanceView && currentSong->lastClipInstanceEnteredStartPos != -1)
		                      || (rootUI == &automationView && automationView.onArrangerView);

		bool isRestartShortcutPressed =
		    (accessibility && Buttons::isButtonPressed(deluge::hid::button::CROSS_SCREEN_EDIT))
		    || (!accessibility && Buttons::isButtonPressed(deluge::hid::button::X_ENC));

		bool isArrangementPadPressed = isArrangerView && isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW);
		// placeholders:
		// isSongPadPressed = restart playhead in song view
		// isClipPadPressed = restart playhead in clip view

		bool isSequencerPadPressed = isArrangementPadPressed; // add isSongPadPressed and isClipPadPressed here

		// If holding restart shortcut down...
		// or holding pad in arranger view (and eventually song and clip views)
		if (isRestartShortcutPressed || isSequencerPadPressed) {
			// If wanting to switch into arranger...
			if (currentPlaybackMode == &session && isArrangerView) {
				if (isArrangementPadPressed) {
					arrangementPosToStartAtOnSwitch = arrangerView.lastInteractedArrangementPos;
				}
				else {
					arrangementPosToStartAtOnSwitch = currentSong->xScroll[NAVIGATION_ARRANGEMENT];
				}
				session.armForSwitchToArrangement();
				if (display->haveOLED()) {
					renderUIsForOled();
				}
				else {
					sessionView.redrawNumericDisplay();
				}
				display->cancelPopup();
			}

			// Otherwise, if internal clock, restart playback
			else {
				if (isInternalClockActive() && recording != RecordingMode::ARRANGEMENT) {
					forceResetPlayPos(currentSong);
				}
				else {
					display->displayPopup(deluge::l10n::get(deluge::l10n::String::STRING_FOR_FOLLOWING_EXTERNAL_CLOCK));
				}
			}
		}

		// Or, normal
		else {

			// If playing synced to analog clock input and it's on auto-start mode, don't let them stop, because it'd
			// just auto-start again
			if (isExternalClockActive()) {
				if (usingAnalogClockInput && analogClockInputAutoStart) {
					return;
				}
			}
			else if (!isEitherClockActive()) {
				finishTempolessRecording(false, buttonPressLatency);
				return;
			}

			endPlayback();
		}
	}
}

static const uint32_t recordButtonUIModes[] = {UI_MODE_HORIZONTAL_ZOOM, UI_MODE_HORIZONTAL_SCROLL,
                                               UI_MODE_RECORD_COUNT_IN, UI_MODE_AUDITIONING, 0};

void PlaybackHandler::recordButtonPressed() {

	if (isUIModeWithinRange(recordButtonUIModes)) {

		if (recording == RecordingMode::OFF) {
			actionLogger.closeAction(ActionType::RECORD);
		}

		// Disallow recording to begin if song pre-loaded
		if (recording == RecordingMode::OFF && preLoadedSong) {
			return;
		}

		bool wasRecordingArrangement = (recording == RecordingMode::ARRANGEMENT);

		if (recording == RecordingMode::OFF) {
			recording = RecordingMode::NORMAL;
		}
		else {
			recording = RecordingMode::OFF;
		}

		if (recording == RecordingMode::OFF) {

			if (!wasRecordingArrangement && playbackState) {
				if (currentPlaybackMode == &session) {
					bool anyClipsRemoved = currentSong->deletePendingOverdubs(nullptr, nullptr, true);
					if (anyClipsRemoved) {
						// use root UI in case this is called from performance view
						sessionView.requestRendering(getRootUI());
					}
				}
				else {
					arrangement.endAnyLinearRecording();
				}
			}
		}
		setLedStates();
		if (wasRecordingArrangement) {
			currentSong->setParamsInAutomationMode(false);
			currentSong->endInstancesOfActiveClips(getActualArrangementRecordPos());
			currentSong->resumeClipsClonedForArrangementRecording();
			view.setModLedStates(); // Set song LED back
		}
	}
}

void PlaybackHandler::setupPlaybackUsingInternalClock(int32_t buttonPressLatency, bool allowCountIn,
                                                      bool restartingPlayback, bool restartingPlaybackAtBeginning) {
	if (!currentSong) {
		return;
	}

	decideOnCurrentPlaybackMode(); // Must be done up here - we reference currentPlaybackMode a bit below

	int32_t newPos = 0;

	RootUI* rootUI = getRootUI();

	// here we will figure out if we should start playback from the current screen or arrangement pad pressed
	bool startFromCurrentScreen = false;
	bool isArrangementPadPressed = false;

	// if we're restarting playback from beginning, do that
	if (!restartingPlaybackAtBeginning) {
		bool isArrangerView = (rootUI == &arrangerView)
		                      || (rootUI == &performanceView && currentSong->lastClipInstanceEnteredStartPos != -1)
		                      || (rootUI == &automationView && automationView.onArrangerView);

		// second priority - if we're holding pad in arranger, play from that pad
		isArrangementPadPressed = isArrangerView && isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW);

		// if not holding arranger pad, we'll check the scenarios for starting playback from current screen
		if (!isArrangementPadPressed) {
			// if playback was already on and you pressed restart shortcut
			if (restartingPlayback) {
				startFromCurrentScreen = true;
			}
			// if playback was off
			else {
				bool accessibility = FlashStorage::accessibilityShortcuts;
				bool isRestartShortcutPressed =
				    (accessibility && Buttons::isButtonPressed(deluge::hid::button::CROSS_SCREEN_EDIT))
				    || (!accessibility && Buttons::isButtonPressed(deluge::hid::button::X_ENC));

				bool alternativePlaybackStartBehaviour =
				    runtimeFeatureSettings.get(RuntimeFeatureSettingType::AlternativePlaybackStartBehaviour)
				    == RuntimeFeatureStateToggle::On;

				bool recordingToArranger = isArrangerView && (recording == RecordingMode::NORMAL);
				bool inArrangerCrossScreen = isArrangerView && currentSong->arrangerAutoScrollModeActive;

				// Cross screen (arranger auto scroll) and alternativePlaybackStartBehaviour both flip the
				// *default* direction so that plain play starts from the current screen; the restart shortcut
				// always toggles the other way. This guarantees one combo starts from the current screen and
				// the other from the beginning, even when cross screen and the community setting are both on
				// (issue #3166). Recording into arranger always starts from the current screen.

				bool startFromCurrentScreenByDefault = alternativePlaybackStartBehaviour || inArrangerCrossScreen;

				startFromCurrentScreen =
				    recordingToArranger || (isRestartShortcutPressed != startFromCurrentScreenByDefault);
			}
		}
	}

	int32_t navSys;
	// we might not need this but just always grab it for simplicity
	if (rootUI && rootUI->toTimelineView()) {
		navSys = ((TimelineView*)rootUI)->getNavSysId();
	}
	else {
		navSys = NAVIGATION_CLIP; // Keyboard view will cause this case
	}

	// playback restart command - restart should always restart, regardless of what else you're doing. playback
	// restart command follows play button logic
	if (restartingPlaybackAtBeginning) {
		newPos = 0;
	}
	// second priority - if you're holding an arranger pad then restart from there
	else if (isArrangementPadPressed) {
		newPos = arrangerView.lastInteractedArrangementPos;
	}
	// next is <> + play / cross screen + play, or recording into arranger - start from the current left edge scroll
	// position this is good even for cross screen playback since the last cursor position isn't visible
	else if (startFromCurrentScreen) {
		newPos = currentSong->xScroll[navSys];
	}

	// See if we're gonna do a tempoless record
	bool doingTempolessRecord = currentPlaybackMode->wantsToDoTempolessRecord(newPos);

	if (!doingTempolessRecord) {
		buttonPressLatency = 0;
	}

	// See if we want a count-in
	if (allowCountIn && !doingTempolessRecord && recording == RecordingMode::NORMAL && countInBars
	    && (!currentUIMode || currentUIMode == UI_MODE_HOLDING_HORIZONTAL_ENCODER_BUTTON) && getCurrentUI() == rootUI) {

		ticksLeftInCountIn = currentSong->getBarLength() * countInBars;
		currentVisualCountForCountIn = 0; // Reset it. In a moment it'll display as 4 - 12.
		currentUIMode = UI_MODE_RECORD_COUNT_IN;
	}
	else {
		ticksLeftInCountIn = 0;
	}

	// Remember that the "next" tick (the one we're gonna do right now) is to happen at now-time

	numOutputClocksWaitingToBeSent = 0;

	// Want to send start / continue message, probably
	if (currentlySendingMIDIOutputClocks()) {
		if (newPos) { // "continue"
			sendOutPositionViaMIDI(newPos,
			                       !ticksLeftInCountIn); // "Continue" message will only be sent if no count-in
		}
		else { // "start"
			if (!doingTempolessRecord && !ticksLeftInCountIn) {
				midiEngine.sendStart(this);
			}
		}
	}

	int32_t newPlaybackState = PLAYBACK_SWITCHED_ON;
	if (!doingTempolessRecord) {
		newPlaybackState |= PLAYBACK_CLOCK_INTERNAL_ACTIVE;
	}

	// The next timer tick will be 0, and we need to set this here because the call to setupPlayback(), below,
	// may well do things which need to look at the current internal tick count (e.g. AudioClip::resume()), and that
	// reads from this.
	nextTimerTickScheduled = 0;

	setupPlayback(newPlaybackState, newPos, true, true, buttonPressLatency);

	// Set this *after* calling setupPlayback, which will call the audio routine before we do the first tick
	timeNextTimerTickBig = (uint64_t)AudioEngine::audioSampleTimer << 32;

	swungTicksTilNextEvent = 0; // Need to ensure this, here, otherwise, it'll be set to some weird thing by some
	                            // recent call to expectEvent()
}

bool PlaybackHandler::currentlySendingMIDIOutputClocks() {
	// Rudement: while following an external clock, clock out stays quiet unless "Out When Synced" is on.
	// Start/stop/continue are only ever sent as master (internal clock), so they need nothing here.
	if (isExternalClockActive() && !midiOutClockWhenSynced) {
		return false;
	}
	return midiOutClockEnabled;
}

uint32_t PlaybackHandler::timerTicksToOutputTicks(uint32_t timerTicks) {
	// If inside world spinning faster than outside world
	if (currentSong->insideWorldTickMagnitude > 0) {
		timerTicks >>= currentSong->insideWorldTickMagnitude;

		// If outside world spinning faster than inside world
	}
	else if (currentSong->insideWorldTickMagnitude < 0) {
		timerTicks <<= (0 - currentSong->insideWorldTickMagnitude);
	}

	return timerTicks;
}

void PlaybackHandler::tapTempoAutoSwitchOff() {
	tapTempoNumPresses = 0;
	setLedStates();
}

void PlaybackHandler::decideOnCurrentPlaybackMode() {
	// If in arranger...
	if (getRootUI() == &arrangerView
	    || (!getRootUI() && currentSong && currentSong->lastClipInstanceEnteredStartPos != -1)) {
		goto useArranger;
	}

	if (!rootUIIsClipMinderScreen() && currentSong->lastClipInstanceEnteredStartPos != -1) {
		goto useArranger;
	}

	if (rootUIIsClipMinderScreen()
	    && (currentSong->lastClipInstanceEnteredStartPos != -1 || getCurrentClip()->isArrangementOnlyClip())) {
useArranger:
		currentPlaybackMode = &arrangement;
	}
	else {
		currentPlaybackMode = &session;
	}
}

// Call decideOnCurrentPlaybackMode() before this
void PlaybackHandler::setupPlayback(int32_t newPlaybackState, int32_t playFromPos, bool doOneLastAudioRoutineCall,
                                    bool shouldShiftAccordingToClipInstance,
                                    int32_t buttonPressLatencyForTempolessRecord) {

	actionLogger.closeAction(ActionType::RECORD);

	if (shouldShiftAccordingToClipInstance && currentPlaybackMode == &arrangement && rootUIIsClipMinderScreen()) {
		playFromPos += currentSong->lastClipInstanceEnteredStartPos;
	}

	ignoringMidiClockInput = false;
	stopOutputRecordingAtLoopEnd = false;

	lastSwungTickActioned = 0;
	firstSwungTickPending = true;
	lastTriggerClockOutTickDone = -1;
	lastMIDIClockOutTickDone = -1;
	timeLastMIDIClockOutTickSent = 0;
	midiClockOutStarted = false;
	midiClockOutRealign = false;
	timeLastTriggerClockOutTickSent = 0;

	swungTickScheduled = false;
	triggerClockOutTickScheduled = false;
	midiClockOutTickScheduled = false;

	swungTicksTilNextEvent = 0; // Until recently (Aug 2019) I did not do this here for some reason I can't remember
	                            // and insanely most stuff worked

	playbackState = newPlaybackState;
	cvEngine.playbackBegun(); // Call this *after* playbackState is set. If there's a count-in, nothing will happen

	// make exception for note / note row editor because we want to be able to hear note changes
	bool inNoteOrNoteRowEditor =
	    getCurrentUI() == &soundEditor && (soundEditor.inNoteEditor() || soundEditor.inNoteRowEditor());

	if (getRootUI() && ((getCurrentUI() == getRootUI()) || inNoteOrNoteRowEditor)) {
		getRootUI()->notifyPlaybackBegun();
	}

	currentPlaybackMode->setupPlayback(); // This doesn't call the audio routine

	arrangerView.reassessWhetherDoingAutoScroll(playFromPos);

	setLedStates();

	if (doOneLastAudioRoutineCall) {
		// Bit sneaky - we want to call the audio routine one last time, but need it to think that playback's not
		// happening so it doesn't do the first tick yet
		playbackState = 0;
		AudioEngine::routineWithClusterLoading();
		playbackState = newPlaybackState;
	}

	// May not call audio routine during this, cos that'd try doing ticks before everything's set up
	bool oldState = AudioEngine::audioRoutineLocked;
	AudioEngine::audioRoutineLocked = true;
	currentlyActioningSwungTickOrResettingPlayPos = true;
	// Start synced global LFOs with fresh state, including sounds without an active clip.
	// Periodic timer ticks only realign their phase.
	currentSong->resyncLFOs(true);
	// Have to do this after calling AudioEngine::routine()
	currentPlaybackMode->resetPlayPos(playFromPos, !ticksLeftInCountIn, buttonPressLatencyForTempolessRecord);
	currentlyActioningSwungTickOrResettingPlayPos = false;
	AudioEngine::audioRoutineLocked = oldState;

	posToNextContinuePlaybackFrom = playFromPos;

	metronomeOffset = playFromPos;

	// We can only set these to -1 after calling the stuff above
	// lastSwungTickDone = -1;

	// when starting playback send updated feedback values for the current clip
	// or active clip selected for midi follow control
	view.sendMidiFollowFeedback();
}

namespace {
/// Fix #14: Stop fades the endless Elixir voices (Attack or Decay 127) - see Sound::fadeOutEndlessElixirVoices().
void fadeOutEndlessElixirVoices(Output* output) {
	if (output->type == OutputType::SYNTH) {
		static_cast<Sound*>(static_cast<SoundInstrument*>(output))->fadeOutEndlessElixirVoices();
	}
	else if (output->type == OutputType::KIT) {
		for (Drum* drum = static_cast<Kit*>(output)->firstDrum; drum != nullptr; drum = drum->next) {
			if (drum->type == DrumType::SOUND) {
				static_cast<Sound*>(static_cast<SoundDrum*>(drum))->fadeOutEndlessElixirVoices();
			}
		}
	}
}

/// Rudement stop sweep: release every sequenced note a MIDI-out source of this song still has on at its output (MIDI
/// tracks, synths and kit rows with SOUND > MIDI > CHANNEL, kit MIDI rows). Live notes are left alone. Used by Stop,
/// and by a song change while playing (fix #39), where the old song's notes would otherwise stay on in the hardware.
void releaseHangingMidiOut(Song* song) {
	for (Output* thisOutput = song->firstOutput; thisOutput != nullptr; thisOutput = thisOutput->next) {
		if (thisOutput->type == OutputType::MIDI_OUT) {
			static_cast<MIDIInstrument*>(thisOutput)->releaseHangingNotes();
		}
		else if (thisOutput->type == OutputType::SYNTH) {
			static_cast<SoundInstrument*>(thisOutput)->releaseHangingMidiOut();
		}
		else if (thisOutput->type == OutputType::KIT) {
			for (Drum* thisDrum = static_cast<Kit*>(thisOutput)->firstDrum; thisDrum != nullptr;
			     thisDrum = thisDrum->next) {
				if (thisDrum->type == DrumType::SOUND) {
					static_cast<SoundDrum*>(thisDrum)->releaseHangingMidiOut();
				}
				else if (thisDrum->type == DrumType::MIDI) {
					static_cast<MIDIDrum*>(thisDrum)->releaseHangingNotes();
				}
			}
		}
	}
}
} // namespace

void PlaybackHandler::endPlayback() {
	if (isInternalClockActive() && currentlySendingMIDIOutputClocks()) {
		midiEngine.sendStop(this);
	}

	ignoringMidiClockInput = false;
	if (currentUIMode == UI_MODE_RECORD_COUNT_IN) {
		currentUIMode = UI_MODE_NONE;
	}

	bool wasRecordingArrangement = (recording == RecordingMode::ARRANGEMENT);

	// Rohan: Must happen after currentSong->endInstancesOfActiveClips() is called (ok I can't
	// remember why I wrote that, and now it needs to happen before so that
	// Clip::beingRecordedFrom is still set when playback ends, so notes stop)
	bool shouldDoInstantSongSwap = currentPlaybackMode->endPlayback();

	// Rudement stop sweep: the clips above have sent their note-offs. Any sequenced note a MIDI track still has
	// on at its output now is one whose note-off went astray (the arp, MIDI FX, Stochastic), and the hardware
	// would hold it - an external arp keeps running on it until Panic. Release exactly those notes. Notes
	// being played live are left alone.
	if (currentSong != nullptr) {
		releaseHangingMidiOut(currentSong);
	}

	// Fix #14: Elixir voices stuck at Attack/Decay 127 would otherwise sound (or sit silent, using CPU) forever.
	if (currentSong != nullptr) {
		for (Output* thisOutput = currentSong->firstOutput; thisOutput != nullptr; thisOutput = thisOutput->next) {
			fadeOutEndlessElixirVoices(thisOutput);
		}
		for (Output* thisOutput = currentSong->firstHibernatingInstrument; thisOutput != nullptr;
		     thisOutput = thisOutput->next) {
			fadeOutEndlessElixirVoices(thisOutput);
		}
	}

	// Do this after calling currentPlaybackMode->endPlayback(), cos for arrangement that has to get the current
	// tick, which needs to refer to which clock is active, which is stored in playbackState.
	playbackState = 0;

	cvEngine.playbackEnded(); // Call this *after* playbackState is set
	PadLEDs::clearTickSquares();

	// Sometimes, ending playback will trigger an instant song swap
	if (shouldDoInstantSongSwap) {
		doSongSwap(); // Has to happen after setting playbackState = 0, above
	}

	// Or if not doing a song swap, some UI stuff to do
	else {
		// if we're exporting stems, just turn recording mode off
		// we don't want to stop active clip instances because we want to let tails ring out
		if (stemExport.processStarted) {
			recording = RecordingMode::OFF;
			view.setModLedStates();
		}
		else if (wasRecordingArrangement) {
			currentSong->endInstancesOfActiveClips(getActualArrangementRecordPos(), true);
			recording = RecordingMode::OFF;
			view.setModLedStates();
		}

		if (currentSong && getRootUI()) {
			getRootUI()->playbackEnded();
		}
	}

	if (currentVisualCountForCountIn) {
		currentVisualCountForCountIn = 0;
		display->cancelPopup(); // In case the count-in was showing
	}

	setLedStates();
}

void PlaybackHandler::getMIDIClockOutTicksToInternalTicksRatio(uint32_t* internalTicksPer,
                                                               uint32_t* midiClockOutTicksPer) {
	*internalTicksPer = 1; // 12 rather than 24 so we get twice as many ticks, because only every 2nd one is rising-edge
	*midiClockOutTicksPer = 1;

	int16_t magnitudeAdjustment = currentSong->insideWorldTickMagnitude;

	if (magnitudeAdjustment >= 0) {
		*internalTicksPer <<= magnitudeAdjustment;
	}
	else {
		*midiClockOutTicksPer <<= -magnitudeAdjustment;
	}
}

uint32_t PlaybackHandler::getTimePerInternalTick() {
	if (isExternalClockActive()) {
		return timePerInternalTickMovingAverage; // lowpassedTimePerInternalTick
	}
	else {
		return currentSong->getTimePerTimerTickRounded();
	}
}

uint64_t PlaybackHandler::getTimePerInternalTickBig() {
	if (isExternalClockActive()) {
		return (uint64_t)timePerInternalTickMovingAverage << 32;
	}
	else {
		return currentSong->timePerTimerTickBig;
	}
}

float PlaybackHandler::getTimePerInternalTickFloat() {
	if (isExternalClockActive()) {
		return timePerInternalTickMovingAverage;
	}
	else {
		return currentSong->getTimePerTimerTickFloat();
	}
}

void PlaybackHandler::scheduleNextTimerTick(uint32_t doubleSwingInterval) {

	nextTimerTickScheduled = lastTimerTickActioned + doubleSwingInterval;

	uint64_t timeTilNextBig =
	    currentSong->timePerTimerTickBig
	    * (uint64_t)doubleSwingInterval; // To improve: this can overflow if tempo down around 0.001 BPM
	timeNextTimerTickBig = timeLastTimerTickBig + timeTilNextBig;
}

bool currentlyActioningTimerTick = false;

void PlaybackHandler::actionTimerTick() {

	currentlyActioningTimerTick = true;

	// Do this timer tick
	lastTimerTickActioned = nextTimerTickScheduled;
	timeLastTimerTickBig = timeNextTimerTickBig;

	// Do any swung ticks up to and including now.
	// Warning - this could do a song swap and reset a bunch of stuff
	while (lastSwungTickActioned + swungTicksTilNextEvent < lastTimerTickActioned) {
		actionSwungTick();
	}
	// avoid infinite loop when swung ticks til next event is 0 (e.g. something wants to be rechecked next render)
	if (lastSwungTickActioned + swungTicksTilNextEvent == lastTimerTickActioned) {
		actionSwungTick();
	}

	actionTimerTickPart2();

	currentlyActioningTimerTick = false;
}

// 2nd part of timer tick action. We need to be able to call just this part if a song swap has occurred *not* at the
// same time as a timer tick
void PlaybackHandler::actionTimerTickPart2() {

	// Schedule next timer tick. Normal case is two swing intervals away.
	int32_t leftShift = 10 - currentSong->swingInterval;
	leftShift = std::max(leftShift, 0_i32);
	uint32_t timeTilNextTimerTick = 3 << (leftShift); // That's doubleSwingInterval

	// But if count-in happening, limit it to one bar's length (or perhaps this should be one beat, to avoid slight
	// screwiness with very long swing intervals?)
	if (ticksLeftInCountIn) {
		uint32_t limit = currentSong->getBarLength();
		if (timeTilNextTimerTick > limit) {
			timeTilNextTimerTick = limit;
		}
	}

	scheduleNextTimerTick(timeTilNextTimerTick);

	// Schedule another swung tick
	scheduleSwungTickFromInternalClock();

	// If not in count-in...
	if (!ticksLeftInCountIn) {
		currentSong->resyncLFOs();
	}

	if (!stemExport.processStarted || (stemExport.processStarted && !stemExport.renderOffline)) {
		// Trigger clock output ticks
		if (cvEngine.isTriggerClockOutputEnabled()) {
			// Do any trigger clock output ticks up to and including now
			uint32_t internalTicksPer;
			uint32_t analogOutTicksPer;
			getAnalogOutTicksToInternalTicksRatio(&internalTicksPer, &analogOutTicksPer);
			uint64_t fractionLastTimerTick = lastTimerTickActioned * analogOutTicksPer;
			uint64_t fractionNextAnalogOutTick = (lastTriggerClockOutTickDone + 1) * internalTicksPer;

			// if we've fallen behind the timer ticks somehow then scheduling won't work properly so output
			// immediately otherwise set it to be done by the audio engine
			if (fractionNextAnalogOutTick < fractionLastTimerTick) {
				doTriggerClockOutTick();
				fractionNextAnalogOutTick += internalTicksPer;
			}
			// Schedule another trigger clock output tick
			scheduleTriggerClockOutTickParamsKnown(analogOutTicksPer, fractionLastTimerTick, fractionNextAnalogOutTick);
		}

		// MIDI clock output ticks
		int32_t midiClockOutOffsetSamples = getMIDIClockOutOffsetSamples();
		if (midiClockOutOffsetSamples != 0 && currentlySendingMIDIOutputClocks()) {
			// Rudement Clock Out Offset: clocks timed from the timer, moved by the song's offset
			scheduleMIDIClockOutTickInternalOffset(midiClockOutOffsetSamples);
		}
		else if (currentlySendingMIDIOutputClocks()) {
			// Do any MIDI clock output ticks up to and including now
			uint32_t internalTicksPer;
			uint32_t midiClockOutTicksPer;
			getMIDIClockOutTicksToInternalTicksRatio(&internalTicksPer, &midiClockOutTicksPer);
			uint64_t fractionLastTimerTick = lastTimerTickActioned * midiClockOutTicksPer;

			uint64_t fractionNextMIDIClockOutTick = (lastMIDIClockOutTickDone + 1) * internalTicksPer;
			// if we've fallen behind the timer ticks somehow then scheduling won't work properly so output
			// immediately otherwise set it to be done by the audio engine
			if (fractionNextMIDIClockOutTick < fractionLastTimerTick) {
				doMIDIClockOutTick();
				fractionNextMIDIClockOutTick += midiClockOutTicksPer;
			}

			// Schedule another MIDI clock output tick
			scheduleMIDIClockOutTickParamsKnown(midiClockOutTicksPer, fractionLastTimerTick,
			                                    fractionNextMIDIClockOutTick);
		}
	}
}

void PlaybackHandler::doTriggerClockOutTick() {
	triggerClockOutTickScheduled = false;
	lastTriggerClockOutTickDone++;
	timeLastTriggerClockOutTickSent = AudioEngine::audioSampleTimer;
	if (skipAnalogClocks) {
		skipAnalogClocks--;
	}
	else {
		cvEngine.analogOutTick();
	}
}

// Check these are enabled before calling this!
void PlaybackHandler::scheduleTriggerClockOutTick() {

	if (isExternalClockActive()) {
		scheduleTriggerClockOutTickFromExternalClock();
		return;
	}

	uint32_t internalTicksPer;
	uint32_t analogOutTicksPer;
	getAnalogOutTicksToInternalTicksRatio(&internalTicksPer, &analogOutTicksPer);
	uint64_t fractionLastTimerTick = lastTimerTickActioned * analogOutTicksPer;
	uint64_t fractionNextAnalogOutTick = (lastTriggerClockOutTickDone + 1) * internalTicksPer;

	scheduleTriggerClockOutTickParamsKnown(analogOutTicksPer, fractionLastTimerTick, fractionNextAnalogOutTick);
}

void PlaybackHandler::scheduleTriggerClockOutTickParamsKnown(uint32_t analogOutTicksPer, uint64_t fractionLastTimerTick,
                                                             uint64_t fractionNextAnalogOutTick) {
	if (fractionNextAnalogOutTick < nextTimerTickScheduled * analogOutTicksPer) {
		triggerClockOutTickScheduled = true;
		timeNextTriggerClockOutTick =
		    (timeLastTimerTickBig
		     + ((uint64_t)((fractionNextAnalogOutTick - fractionLastTimerTick) * currentSong->timePerTimerTickBig))
		           / analogOutTicksPer)
		    >> 32;
	}
}

void PlaybackHandler::scheduleTriggerClockOutTickFromExternalClock() {
	uint32_t internalTicksPer;
	uint32_t analogOutTicksPer;
	getAnalogOutTicksToInternalTicksRatio(&internalTicksPer, &analogOutTicksPer);

	uint32_t inputTicksPer;
	uint32_t internalTicksPerInput;
	getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPerInput);

	auto result = computeExternalClockSchedule(lastTriggerClockOutTickDone, lastInputTickReceived, internalTicksPer,
	                                           analogOutTicksPer, inputTicksPer, internalTicksPerInput,
	                                           timePerInputTickMovingAverage, timeLastInputTicks[0]);

	// Burst guard (issue #3587), mirroring scheduleMIDIClockOutTickFromExternalClock(). After a blocking song
	// load/save, buffered input clocks are drained in a tight loop and would each emit an output tick immediately,
	// bursting the analog clock and desyncing followers. If we'd emit sooner than is physically possible at the
	// current tempo, we're draining a backlog: skip the emit and realign instead, collapsing it to a single tick.
	bool wouldEmit =
	    (result.action == ClockScheduleAction::EmitAndSchedule || result.action == ClockScheduleAction::EmitAndResync);
	if (wouldEmit && timePerInputTickMovingAverage != 0) {
		// Real time we'd expect between successive analog out ticks at the current tempo.
		uint64_t timePerAnalogOutTick = (uint64_t)timePerInputTickMovingAverage * internalTicksPer * inputTicksPer
		                                / ((uint64_t)analogOutTicksPer * internalTicksPerInput);
		uint32_t timeSinceLastSent = AudioEngine::audioSampleTimer - timeLastTriggerClockOutTickSent;
		if (timeSinceLastSent < (timePerAnalogOutTick >> 1)) {
			resyncAnalogOutTicksToInternalTicks();
			return;
		}
	}

	switch (result.action) {
	case ClockScheduleAction::EmitAndResync:
		doTriggerClockOutTick();
		resyncAnalogOutTicksToInternalTicks();
		return;
	case ClockScheduleAction::EmitAndSchedule:
		doTriggerClockOutTick();
		[[fallthrough]];
	case ClockScheduleAction::Schedule:
		triggerClockOutTickScheduled = true;
		timeNextTriggerClockOutTick = result.scheduledTime;
		break;
	case ClockScheduleAction::None:
		break;
	}
}

// Check these are enabled before calling this!
void PlaybackHandler::scheduleMIDIClockOutTick() {

	if (isExternalClockActive()) {
		scheduleMIDIClockOutTickFromExternalClock();
		return;
	}

	if (int32_t offsetSamples = getMIDIClockOutOffsetSamples()) {
		scheduleMIDIClockOutTickInternalOffset(offsetSamples);
		return;
	}

	uint32_t internalTicksPer;
	uint32_t midiClockOutTicksPer;
	getMIDIClockOutTicksToInternalTicksRatio(&internalTicksPer, &midiClockOutTicksPer);
	uint64_t fractionLastTimerTick = lastTimerTickActioned * midiClockOutTicksPer;
	uint64_t fractionNextMIDIClockOutTick = (lastMIDIClockOutTickDone + 1) * internalTicksPer;

	scheduleMIDIClockOutTickParamsKnown(midiClockOutTicksPer, fractionLastTimerTick, fractionNextMIDIClockOutTick);
}

void PlaybackHandler::scheduleMIDIClockOutTickParamsKnown(uint32_t midiClockOutTicksPer, uint64_t fractionLastTimerTick,
                                                          uint64_t fractionNextMIDIClockOutTick) {
	if (fractionNextMIDIClockOutTick < nextTimerTickScheduled * midiClockOutTicksPer) {
		midiClockOutTickScheduled = true;
		timeNextMIDIClockOutTick =
		    (timeLastTimerTickBig
		     + ((uint64_t)((fractionNextMIDIClockOutTick - fractionLastTimerTick) * currentSong->timePerTimerTickBig))
		           / midiClockOutTicksPer)
		    >> 32;
	}
}

int32_t PlaybackHandler::getMIDIClockOutOffsetSamples() {
	if (currentSong == nullptr) {
		return 0;
	}
	if (currentSong->midiClockOutOffsetMs == 0) {
		// Fix #20: just gone to 0 with clocks owed or early. 1 sample keeps the offset timing, so owed clocks go out
		// as a quick run (never dropped, never a burst) and early ones wait; then back to the stock path.
		return midiClockOutRealign ? 1 : 0;
	}
	return (int32_t)currentSong->midiClockOutOffsetMs * (int32_t)kSampleRate / 1000;
}

// Fix #20: the MIDI clock out count the clock is at right now with no offset - the reference the offset timing is
// measured from (the last timer tick, or the last input tick while following).
int64_t PlaybackHandler::getMIDIClockOutTicksAtReference() {
	uint32_t internalTicksPer;
	uint32_t midiClockOutTicksPer;
	getMIDIClockOutTicksToInternalTicksRatio(&internalTicksPer, &midiClockOutTicksPer);
	int64_t internalTick = lastTimerTickActioned;
	if (isExternalClockActive()) {
		uint32_t inputTicksPer;
		uint32_t internalTicksPerInput;
		getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPerInput);
		internalTick = lastInputTickReceived * (int64_t)internalTicksPerInput / inputTicksPer;
	}
	return internalTick * midiClockOutTicksPer / internalTicksPer;
}

// Rudement Clock Out Offset while the Deluge is the master. The timer's tick times are known ahead, so each MIDI clock
// is sent at the time its tick falls plus the offset - before the Deluge's own tick when the offset is negative.
void PlaybackHandler::scheduleMIDIClockOutTickInternalOffset(int32_t offsetSamples) {
	if (nextTimerTickScheduled == 0) {
		return; // First timer tick not done yet; it will call back here.
	}
	uint32_t internalTicksPer;
	uint32_t midiClockOutTicksPer;
	getMIDIClockOutTicksToInternalTicksRatio(&internalTicksPer, &midiClockOutTicksPer);
	if (midiClockOutTicksPer == 0) {
		return;
	}

	const uint64_t perTickBig = currentSong->timePerTimerTickBig;
	int64_t timePerOut = (int64_t)((perTickBig * internalTicksPer / midiClockOutTicksPer) >> 32);
	if (timePerOut < 2) {
		timePerOut = 2;
	}
	const uint32_t now = AudioEngine::audioSampleTimer;
	const uint32_t nextTimerTickTime = (uint32_t)(timeNextTimerTickBig >> 32);

	// When the next MIDI clock falls, on the timer's clock, plus the offset.
	auto dueTime = [&]() -> uint32_t {
		int64_t nextOut = lastMIDIClockOutTickDone + 1;
		int64_t deltaFraction =
		    nextOut * (int64_t)internalTicksPer - lastTimerTickActioned * (int64_t)midiClockOutTicksPer;
		int64_t relBig = deltaFraction * (int64_t)perTickBig / (int64_t)midiClockOutTicksPer;
		uint32_t nominal = (uint32_t)((timeLastTimerTickBig + (uint64_t)relBig) >> 32);
		return nominal + (uint32_t)offsetSamples;
	};

	uint32_t due = dueTime();
	int32_t rel = (int32_t)(due - now);

	// Fix #20: far behind (a stall) is NOT skipped any more - skipping lost clocks for good and the follower fell
	// behind. Owed clocks go out below as a quick run, half a tick apart, like stock never dropping them.

	const uint32_t halfTick = (uint32_t)(timePerOut >> 1);
	if (rel <= 0) {
		// Due now (or catching up after a start with an earlier offset). Never closer than half a tick to the last.
		if (!midiClockOutStarted || (uint32_t)(now - timeLastMIDIClockOutTickSent) >= halfTick) {
			doMIDIClockOutTick();
			due = dueTime();
			rel = (int32_t)(due - now);
		}
	}

	if (rel > 0) {
		midiClockOutRealign = false; // nothing owed: lined up again
	}

	// Schedule the next one, keeping catch-up clocks at least half a tick apart.
	if (midiClockOutStarted) {
		uint32_t earliest = timeLastMIDIClockOutTickSent + halfTick;
		if ((int32_t)(due - earliest) < 0) {
			due = earliest;
		}
	}
	if ((int32_t)(due - now) < 0) {
		due = now; // never hand the audio engine a time already gone
	}
	// Only as far as the next timer tick, which schedules again (the tempo may change there). Until then the audio
	// engine asks again every render window.
	if ((int32_t)(due - nextTimerTickTime) < 0 || (int32_t)(due - now) <= 0) {
		midiClockOutTickScheduled = true;
		timeNextMIDIClockOutTick = due;
	}
	else {
		midiClockOutTickScheduled = false;
	}
}

void PlaybackHandler::scheduleMIDIClockOutTickFromExternalClock() {
	uint32_t internalTicksPer;
	uint32_t midiClockOutTicksPer;
	getMIDIClockOutTicksToInternalTicksRatio(&internalTicksPer, &midiClockOutTicksPer);

	uint32_t inputTicksPer;
	uint32_t internalTicksPerInput;
	getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPerInput);

	// Rudement: MIDI clock out offset (SETTINGS > MIDI > CLOCK > OFFSET) moves each outgoing clock against the
	// incoming one. 0 is the stock path, untouched.
	const int32_t offsetSamples = getMIDIClockOutOffsetSamples();
	auto result = (offsetSamples == 0)
	                  ? computeExternalClockSchedule(lastMIDIClockOutTickDone, lastInputTickReceived, internalTicksPer,
	                                                 midiClockOutTicksPer, inputTicksPer, internalTicksPerInput,
	                                                 timePerInputTickMovingAverage, timeLastInputTicks[0])
	                  : computeExternalClockScheduleWithOffset(
	                        lastMIDIClockOutTickDone, lastInputTickReceived, internalTicksPer, midiClockOutTicksPer,
	                        inputTicksPer, internalTicksPerInput, timePerInputTickMovingAverage, timeLastInputTicks[0],
	                        offsetSamples, AudioEngine::audioSampleTimer);

	// Burst guard (issue #3587). A blocking operation such as a song load or save stalls MIDI servicing, so incoming
	// clocks pile up in the input buffer and are then drained in a tight loop, each one wanting to emit an output
	// clock immediately. The emit-one-then-resync logic in computeExternalClockSchedule() can't catch this because
	// each backlog tick only puts us one tick behind. The result is a burst of clocks at a single instant that stalls
	// or desyncs followers. So if we'd emit a clock sooner than is physically possible at the current tempo, we know
	// we're draining a backlog: skip the emit and just realign the output counter, collapsing the backlog to a single
	// clock instead of a burst.
	bool wouldEmit =
	    (result.action == ClockScheduleAction::EmitAndSchedule || result.action == ClockScheduleAction::EmitAndResync);
	if (wouldEmit && timePerInputTickMovingAverage != 0) {
		// Real time we'd expect between successive output clocks at the current tempo.
		uint64_t timePerMIDIOutTick = (uint64_t)timePerInputTickMovingAverage * internalTicksPer * inputTicksPer
		                              / ((uint64_t)midiClockOutTicksPer * internalTicksPerInput);
		uint32_t timeSinceLastSent = AudioEngine::audioSampleTimer - timeLastMIDIClockOutTickSent;
		if (timeSinceLastSent < (timePerMIDIOutTick >> 1)) {
			if (offsetSamples != 0) {
				// With an offset the counter may be deliberately ahead of the input, so a resync would send ticks
				// again. Hold this one back to half a tick after the last instead.
				midiClockOutTickScheduled = true;
				timeNextMIDIClockOutTick = timeLastMIDIClockOutTickSent + (uint32_t)(timePerMIDIOutTick >> 1);
				return;
			}
			resyncMIDIClockOutTicksToInternalTicks();
			return;
		}
	}

	if (result.action == ClockScheduleAction::Schedule) {
		midiClockOutRealign = false; // Fix #20: nothing owed: lined up again
	}

	switch (result.action) {
	case ClockScheduleAction::EmitAndResync:
		doMIDIClockOutTick();
		resyncMIDIClockOutTicksToInternalTicks();
		return;
	case ClockScheduleAction::EmitAndSchedule:
		doMIDIClockOutTick();
		[[fallthrough]];
	case ClockScheduleAction::Schedule:
		midiClockOutTickScheduled = true;
		timeNextMIDIClockOutTick = result.scheduledTime;
		break;
	case ClockScheduleAction::None:
		break;
	}
}

void PlaybackHandler::doMIDIClockOutTick() {
	midiClockOutTickScheduled = false;
	lastMIDIClockOutTickDone++;
	timeLastMIDIClockOutTickSent = AudioEngine::audioSampleTimer;
	midiClockOutStarted = true;
	if (skipMidiClocks) {
		skipMidiClocks--;
	}
	else {
		midiEngine.sendClock(this, true);
	}
}

void PlaybackHandler::actionSwungTick() {

	currentlyActioningSwungTickOrResettingPlayPos = true;

	swungTickScheduled = false;
	firstSwungTickPending = false;

	lastSwungTickActioned += swungTicksTilNextEvent;

	int32_t swungTickIncrement; // Set it up up here so a goto, below, works

	bool swappedSong;

	// If count-in still happening...
	if (ticksLeftInCountIn) {

		ticksLeftInCountIn -= swungTicksTilNextEvent;

		// If count-in finished right now...
		if (!ticksLeftInCountIn) {

			// Very crudely reset a bunch of stuff to 0
			nextTimerTickScheduled -= lastTimerTickActioned;
			lastTimerTickActioned = 0;
			lastSwungTickActioned = 0;
			swungTicksTilNextEvent = 0;

			lastTriggerClockOutTickDone = -1;
			lastMIDIClockOutTickDone = -1;
			midiClockOutStarted = false;

			// May not call audio routine during this, cos that'd try doing ticks before everything's set up
			currentPlaybackMode->resetPlayPos(
			    posToNextContinuePlaybackFrom); // Have to do this after calling AudioEngine::routine()

			// Perhaps we'd like to send a MIDI "start" message, cos we didn't before
			cvEngine.playbackBegun();

			if (currentlySendingMIDIOutputClocks()) {
				if (posToNextContinuePlaybackFrom) {
					midiEngine.sendContinue(this); // Position pointer was already sent when "play" pressed
				}
				else {
					midiEngine.sendStart(this);
				}
			}

			display->cancelPopup();
			currentVisualCountForCountIn = 0;
			currentUIMode &= UI_MODE_AUDITIONING;

			// And then yeah, just keep going below
		}

		// Or if there was still more count-in left...
		else {

			int32_t newVisualCount = (uint32_t)(ticksLeftInCountIn - 1) / currentSong->getQuarterNoteLength() + 1;

			if (newVisualCount != currentVisualCountForCountIn) {
				currentVisualCountForCountIn = newVisualCount;
				char buffer[12];
				intToString(newVisualCount, buffer);
				display->displayPopup(buffer, 0, true, 255, 2);
			}
			swungTicksTilNextEvent = 2147483647;
			goto doMetronome;
		}
	}

	// This may possibly swap song, and / or even change currentPlaybackMode.
	// The latter is why we do still have to have this as a separate function.
	swappedSong = currentPlaybackMode->considerLaunchEvent(swungTicksTilNextEvent);

	swungTickIncrement = swungTicksTilNextEvent; // This might have got reset to 0 if there was a song swap
	swungTicksTilNextEvent = 2147483647;

	if (isEitherClockActive()) { // Occasionally, considerLaunchEvent() will stop playback
		currentPlaybackMode->doTickForward(swungTickIncrement);

		if (isEitherClockActive()) { // Occasionally, doTickForward() will stop playback

			// If we swapped song on just a swung tick that wasn't concurrent with a timer tick (unusual), we need
			// to go do some stuff that would normally happen as part of the timer tick
			if (swappedSong && isInternalClockActive() && !currentlyActioningTimerTick) {
				actionTimerTickPart2();
			}

			// If metronome on, make sure we stop on the right tick for that...
			if (metronomeOn) {
doMetronome:
				uint64_t currentMetronomeTick = lastSwungTickActioned;
				if (!ticksLeftInCountIn) {
					currentMetronomeTick += metronomeOffset;
				}

				uint32_t swungTicksPerQuarterNote = currentSong->getQuarterNoteLength();

				if ((currentMetronomeTick % swungTicksPerQuarterNote) == 0) {
					uint32_t phaseIncrement =
					    ((currentMetronomeTick % (swungTicksPerQuarterNote << 2)) == 0) ? 128411753 : 50960238;
					AudioEngine::metronome.trigger(phaseIncrement);
				}

				int32_t ticksIntoCurrentBeep = currentMetronomeTick % swungTicksPerQuarterNote;
				int32_t swungTicksTilNextMetronomeEvent =
				    swungTicksPerQuarterNote - ticksIntoCurrentBeep; // Ticks til next beep
				swungTicksTilNextEvent = std::min(swungTicksTilNextEvent, swungTicksTilNextMetronomeEvent);
			}
		}
	}

	currentlyActioningSwungTickOrResettingPlayPos = false;
}

void PlaybackHandler::scheduleSwungTick() {
	if (isInternalClockActive()) {
		scheduleSwungTickFromInternalClock();
	}
	else {
		scheduleSwungTickFromExternalClock();
	}
}

// This may be called when there already is one scheduled, to reschedule it, if the tempo has changed
void PlaybackHandler::scheduleSwungTickFromInternalClock() {

	// Tick-based MIDI/CV interpolation can produce a zero next-event interval via
	// ParamManagerForTimeline::processCurrentPos. That value can propagate into swungTicksTilNextEvent
	// during playback scheduling (see Clip::processCurrentPos). Clamp here so we always advance at least one swung
	// tick instead of re-actioning the current tick forever.
	if (swungTicksTilNextEvent < 1) {
		swungTicksTilNextEvent = 1; // Shouldn't ultimately be necessary, but...
	}

	int64_t nextSwungTick = lastSwungTickActioned + swungTicksTilNextEvent;

	if (nextSwungTick < nextTimerTickScheduled) {
		swungTickScheduled = true;
		uint32_t swungTicksIntoTimerBit = nextSwungTick - lastTimerTickActioned;

		if (currentSong->hasAnySwing()) {
			int32_t leftShift = 9 - currentSong->swingInterval;
			leftShift = std::max(leftShift, 0_i32);
			uint32_t swingInterval = 3 << (leftShift);

			// Before swing mid-point
			if (swungTicksIntoTimerBit <= swingInterval) {
				uint64_t timeInBig = currentSong->timePerTimerTickBig * swungTicksIntoTimerBit
				                     * (uint32_t)(50 + currentSong->swingAmount) / 50;
				scheduledSwungTickTime = (uint64_t)(timeLastTimerTickBig + timeInBig) >> 32;
			}

			// After swing mid-point
			else {
				uint32_t swungTicksTilEnd = (swingInterval << 1) - swungTicksIntoTimerBit;
				uint64_t timeTilEndBig = currentSong->timePerTimerTickBig * swungTicksTilEnd
				                         * (uint32_t)(50 - currentSong->swingAmount) / 50;
				scheduledSwungTickTime = (uint64_t)(timeNextTimerTickBig - timeTilEndBig) >> 32;
			}
		}
		else {
			scheduledSwungTickTime =
			    (timeLastTimerTickBig + swungTicksIntoTimerBit * currentSong->timePerTimerTickBig) >> 32;
		}
	}
}

// This just uses the rounded timePerTimerTick. Should be adequate
int32_t PlaybackHandler::getNumSwungTicksInSinceLastTimerTick(uint32_t* timeRemainder) {

	// If first timer tick not actioned yet (currently the only function that calls this function already separately
	// deals with this though)...
	if (!nextTimerTickScheduled) {
		if (timeRemainder) {
			*timeRemainder = 0;
		}
		return 0;
	}

	uint32_t timePerTimerTick = currentSong->getTimePerTimerTickRounded();

	uint32_t timePassed = AudioEngine::audioSampleTimer - (uint32_t)(timeLastTimerTickBig >> 32);

	if (currentSong->hasAnySwing()) {

		if (timeRemainder) {
			*timeRemainder = 0; // To be improved
		}

		int32_t leftShift = 9 - currentSong->swingInterval;
		leftShift = std::max(leftShift, 0_i32);
		uint32_t swingInterval = 3 << (leftShift);

		// First, see if we're in the first half still
		uint32_t timePassedFiddledWith = (uint32_t)(timePassed * 50) / (uint32_t)(50 + currentSong->swingAmount);
		uint32_t ticksIn = timePassedFiddledWith / timePerTimerTick;
		if (ticksIn < swingInterval) {
			return ticksIn;
		}

		// Or if we're still here, it's in the second half
		uint32_t timeTilNextTimerTick = (uint32_t)(timeNextTimerTickBig >> 32) - AudioEngine::audioSampleTimer;
		uint32_t timeTilNextFiddledWith =
		    (uint32_t)(timeTilNextTimerTick * 50) / (uint32_t)(50 - currentSong->swingAmount);
		if (!timeTilNextFiddledWith) {
			return 1; // Otherwise we'd get a negative number when subtracting 1 below
		}
		int32_t ticksTilEnd = (uint32_t)(timeTilNextFiddledWith - 1) / (uint32_t)timePerTimerTick + 1; // Rounds up.
		return (swingInterval << 1) - ticksTilEnd;
	}

	else {
		int32_t numSwungTicks = timePassed / timePerTimerTick;
		if (timeRemainder) {
			*timeRemainder = timePassed - numSwungTicks * timePerTimerTick;
		}
		return numSwungTicks;
	}
}

int32_t PlaybackHandler::getNumSwungTicksInSinceLastActionedSwungTick(uint32_t* timeRemainder) {
	if (currentlyActioningSwungTickOrResettingPlayPos) {
		if (timeRemainder) {
			*timeRemainder = 0;
		}
		return 0; // This will save some time, even though it was already returning the correct result.
	}

	return getActualSwungTickCount(timeRemainder) - lastSwungTickActioned;
}

int64_t PlaybackHandler::getActualSwungTickCount(uint32_t* timeRemainder) {

	int64_t actualSwungTick;

	// Internal clock
	if (isInternalClockActive()) {

		// If first timer tick not actioned yet (not sure if we ever get called in this case, though)...
		if (!nextTimerTickScheduled) {
			if (timeRemainder) {
				*timeRemainder = 0;
			}
			return 0;
		}

		actualSwungTick = lastTimerTickActioned + getNumSwungTicksInSinceLastTimerTick(timeRemainder);
	}

	// External clock
	else {

		if (timeRemainder) {
			*timeRemainder = 0; // TODO: fix this!
		}

		float currentInternalTick = getCurrentInternalTickFloatFollowingExternalClock();

		// No swing
		if (!currentSong->hasAnySwing()) {
			actualSwungTick = currentInternalTick;
		}

		// Yes swing
		else {

			int32_t leftShift = 9 - currentSong->swingInterval;
			leftShift = std::max(leftShift, 0_i32);
			uint32_t swingInterval = 3 << (leftShift);
			uint32_t doubleSwingInterval = swingInterval << 1;

			uint64_t startOfSwingBlock = (uint64_t)currentInternalTick / doubleSwingInterval * doubleSwingInterval;
			float posWithinSwingBlock = currentInternalTick - startOfSwingBlock;

			// First, see if we're in the first half still
			float swungTicksIn = (uint32_t)(posWithinSwingBlock * 50) / (uint32_t)(50 + currentSong->swingAmount);
			if (swungTicksIn < swingInterval) {
				actualSwungTick = startOfSwingBlock + swungTicksIn;
			}

			// Or, if we're in the second half
			else {
				float posTilEndOfSwingBlock = (float)doubleSwingInterval - posWithinSwingBlock;
				float swungTicksTilEnd =
				    (uint32_t)(posTilEndOfSwingBlock * 50) / (uint32_t)(50 - currentSong->swingAmount);
				actualSwungTick = startOfSwingBlock + doubleSwingInterval - (swungTicksTilEnd + 1); // Round that bit up
			}
		}
	}

	// Make sure the result isn't outside of its possible range

	if (actualSwungTick < lastSwungTickActioned) {
		actualSwungTick = lastSwungTickActioned;
		if (timeRemainder) {
			*timeRemainder = 0;
		}
	}

	else {
		int64_t nextSwungTickToAction = lastSwungTickActioned + swungTicksTilNextEvent;
		if (nextSwungTickToAction // Checking for special case when nextSwungTickToAction == 0, when playback first
		                          // starts. Unchecked, that would sometimes lead to us returning -1 when following
		                          // external clock.
		    && actualSwungTick >= nextSwungTickToAction) {
			actualSwungTick = nextSwungTickToAction - 1;
			if (timeRemainder) {
				*timeRemainder = getTimePerInternalTick() - 1; // A bit cheesy...
			}
		}
	}

	return actualSwungTick;
}

int64_t PlaybackHandler::getCurrentInternalTickCount(uint32_t* timeRemainder) {

	uint32_t timePerTimerTick = currentSong->getTimePerTimerTickRounded();

	int64_t internalTickCount;

	// Internal clock
	if (isInternalClockActive()) {

		// If no timer ticks have occurred yet, the answer is a resounding zero, and we have to have this as a
		// special case because timeLastTimerTickBig won't have been set yet. This will happen all the time during
		// playback setup, e.g. in AudioClip::resumePlayback()
		if (!nextTimerTickScheduled) {
			if (timeRemainder) {
				*timeRemainder = 0;
			}
			internalTickCount = 0;
		}

		// Or, the normal case - calculate the answer
		else {
			uint32_t timeSinceLastTimerTick = AudioEngine::audioSampleTimer - (uint32_t)(timeLastTimerTickBig >> 32);
			int32_t ticksSinceLastTimerTick = timeSinceLastTimerTick / timePerTimerTick;
			if (timeRemainder) {
				*timeRemainder = timeSinceLastTimerTick - (ticksSinceLastTimerTick * timePerTimerTick);
			}
			internalTickCount = lastTimerTickActioned + ticksSinceLastTimerTick;

			// Safety against rounding errors - make sure we don't give an internal tick count that's less than a
			// swung tick we already actioned. I've seen this happen (or at least become apparent) when at 6144
			// resolution with very shortened audio clip.
			if (internalTickCount < lastSwungTickActioned) {
				internalTickCount = lastSwungTickActioned;
			}
		}
	}

	// External clock
	else {

		if (timeRemainder) {
			*timeRemainder = 0; // TODO: fix this!
		}

		internalTickCount = getCurrentInternalTickFloatFollowingExternalClock();
	}

#if ALPHA_OR_BETA_VERSION
	if (internalTickCount < 0) {
		// Trying to narrow down "nofg" error, which Ron got most recently (Nov 2021). Wait no, he didn't have
		// playback on!
		FREEZE_WITH_ERROR("E429");
	}
#endif

	return internalTickCount;
}

float PlaybackHandler::getCurrentInternalTickFloatFollowingExternalClock() {

	// If we've only actually received one (or none - is that possible?) input tick...
	if (lastInputTickReceived <= 0) {
		// We're before it, which won't make sense to the caller, so just say we're at 0
		return 0;
	}

	int32_t t = 0;

	int32_t timeSinceLastInputTick = AudioEngine::audioSampleTimer - timeLastInputTicks[t];

	float currentInputTick;

	// If that input tick hasn't "happened" yet and is currently just scheduled to happen soon, then the current
	// internal tick is before it
	if (timeSinceLastInputTick < 0) {

goAgain:
		int32_t timeSincePreviousInputTick = AudioEngine::audioSampleTimer - timeLastInputTicks[t + 1];

		// If the previous one also hasn't happened yet, look a further one back
		if (timeSincePreviousInputTick < 0) {
			timeSinceLastInputTick = timeSincePreviousInputTick;
			t++;
			if (t >= lastInputTickReceived) {
				return 0; // If all the input ticks received so far have not yet "happened"
			}
			// If we just didn't remember that far back - should never really happen
			if (t >= kNumInputTicksForMovingAverage - 1) {
				// Gonna be inexact, sorry!
				currentInputTick = lastInputTickReceived - kNumInputTicksForMovingAverage;
				goto gotCurrentInputTick;
			}
			goto goAgain;
		}

		// Just see how far apart the last two received input ticks were (even though we haven't actually actioned
		// the most recent one yet)
		int32_t timeBetweenInputTicks = timeLastInputTicks[t] - timeLastInputTicks[t + 1];

		// Should now be impossible for them to be at the same time, since we should be looking at one in the future
		// and one not
		if (ALPHA_OR_BETA_VERSION && timeBetweenInputTicks <= 0) {
			FREEZE_WITH_ERROR("E337");
		}

		currentInputTick =
		    (float)timeSincePreviousInputTick / (uint32_t)timeBetweenInputTicks + lastInputTickReceived - t - 1;
	}

	// Or if it has happened...
	else {
		if (timeSinceLastInputTick >= timePerInputTickMovingAverage) {
			timeSinceLastInputTick = timePerInputTickMovingAverage - 1;
		}
		currentInputTick = (float)timeSinceLastInputTick / timePerInputTickMovingAverage + lastInputTickReceived;
	}

gotCurrentInputTick:
	uint32_t internalTicksPer;
	uint32_t inputTicksPer;
	getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);

	float currentInternalTick = currentInputTick / inputTicksPer * internalTicksPer;

	return currentInternalTick;
}

int32_t PlaybackHandler::getInternalTickTime(int64_t internalTickCount) {

	// Internal clock
	if (isInternalClockActive()) {

		// If first timer tick hasn't even occurred yet, various values will not yet be valid. The time of the first
		// tick will not even have been decided. So, use audioDriver.audioSampleTimer in its place, since that is
		// what our returned value will be compared to.
		if (!nextTimerTickScheduled) {
			return AudioEngine::audioSampleTimer
			       + (((int64_t)currentSong->timePerTimerTickBig * internalTickCount) >> 32);
		}

		int32_t numTicksAfterLastTimerTick = internalTickCount - lastTimerTickActioned; // Could be negative
		return (int64_t)(timeLastTimerTickBig + (int64_t)currentSong->timePerTimerTickBig * numTicksAfterLastTimerTick)
		       >> 32;
	}

	// External clock
	else {
		uint32_t internalTicksPer;
		uint32_t inputTicksPer;
		getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);

		float inputTickCount = (float)(internalTickCount * inputTicksPer) / internalTicksPer;

		return (int32_t)timeLastInputTicks[0]
		       + (int32_t)((inputTickCount - lastInputTickReceived) * (int32_t)timePerInputTickMovingAverage);
	}
}

// Caller must remove OLED working animation.
void PlaybackHandler::doSongSwap(bool preservePlayPosition) {
	AudioEngine::logAction("PlaybackHandler::doSongSwap start");

	if (currentSong) {

		currentSong->stopAllAuditioning();

		// If playing...
		if (isEitherClockActive()) {

			// If we're preserving the tempo (either cos we chose to or because we're following external clock)
			if (isExternalClockActive() || songSwapShouldPreserveTempo) {

				// Since we're currentlyPlaying, we know that there still is a currentSong

				// We want to keep the old song's tempo. We need to account for the fact that the two songs might
				// have different magnitudes though, before we do anything like copy the timePerTimerTick. So we
				// apply any difference in magnitude to the timePerTimerTick before we copy / compare it.
				int32_t magnitudeDifference =
				    preLoadedSong->insideWorldTickMagnitude - currentSong->insideWorldTickMagnitude;

				if (magnitudeDifference >= 0) {
					currentSong->timePerTimerTickBig >>= magnitudeDifference;
				}
				else {
					currentSong->timePerTimerTickBig <<= (0 - magnitudeDifference);
				}

				// If tempo magnitude matching, we now need to look at how similar the (potentially modified)
				// timePerTimerTick's are, and shift magnitudes if they're really different
				if (tempoMagnitudeMatchingEnabled) {
					while (preLoadedSong->timePerTimerTickBig > currentSong->timePerTimerTickBig * 1.414) {
						currentSong->timePerTimerTickBig <<= 1;
						preLoadedSong->insideWorldTickMagnitude--;
					}
					while (preLoadedSong->timePerTimerTickBig < currentSong->timePerTimerTickBig * 0.707) {
						currentSong->timePerTimerTickBig >>= 1;
						preLoadedSong->insideWorldTickMagnitude++;
					}
				}

				preLoadedSong->timePerTimerTickBig = currentSong->timePerTimerTickBig;
			}

			// Any MIDI or gate notes wouldn't be stopped by our killAllVoices() call below
			currentSong->stopAllMIDIAndGateNotesPlaying();

			// Fix #39: that skips synth clips (their voices are killed or tailed below) - but a synth or kit row with
			// SOUND > MIDI > CHANNEL set has notes on in the MIDI gear too, and nothing would ever turn them off: the
			// Virus held a note after a song change. Release whatever the old song still has on at its outputs, as
			// Stop does. Live notes are left alone.
			releaseHangingMidiOut(currentSong);
		}
	}

	// Fix #20 (review 13.4): with a Clock Out Offset, the clock out runs ahead of (negative) or behind (positive) the
	// song's own ticks. The reset below would throw that away - a +40 ms offset lost the clocks still waiting to go
	// out, so the follower slipped ~2 clocks per song change. Carry how far ahead/behind it is across the swap
	// instead, so the clock stream carries on as if no song change happened. If the new song has a different offset,
	// the clock then slides to it (later = a short pause, earlier = a quick run), never gaining or losing a clock.
	bool carryClockOut = false;
	int64_t clockOutLead = 0;
	if (currentSong != nullptr && preLoadedSong != nullptr && isEitherClockActive()
	    && currentlySendingMIDIOutputClocks()
	    && (currentSong->midiClockOutOffsetMs != 0 || preLoadedSong->midiClockOutOffsetMs != 0)) {
		carryClockOut = true;
		clockOutLead = lastMIDIClockOutTickDone + 1 - getMIDIClockOutTicksAtReference();
	}

	// Fix #8 (reviews 11.3 / 13.2): a Kit Repeat / Elixir roll held on the stutter knob through the swap points at the
	// old song's clip, kit and drum. End it now, while they still exist, so its note-off reaches the old kit before
	// its voices are killed or handed to the song tail.
	deluge::elixir_roll::end();

	// Swap stuff over. With Song change tails on, the old song is released rather than killed and keeps ringing
	// under the new one for a few seconds (only while playing - a stopped swap has nothing to ring out).
	bool tailing = false;
	if (currentSong != nullptr && isEitherClockActive()) {
		tailing = AudioEngine::beginSongTail(currentSong);
	}
	if (!tailing) {
		AudioEngine::killAllVoices(true);
	}
	midiFollow.clearStoredClips(); // need to clear clip pointers stored for previous song
	morph.clear();                 // same reason: every delta points into the previous song
	// Fix #5: and so does every Temp Hold entry. A hold still open (SHIFT or the footswitch down
	// through a song change) starts afresh in the new song rather than restoring into the old one.
	deluge::modulation::temp_hold::tempHold.abandon();
	// Fix #6 (review 4.2): Track Edit (and its menu, if a NEXT_SONG command or song launch caught it open) points
	// at the previous song's clips and tracks. Forget it before the song goes; the new song starts with it off.
	deluge::model::track_link::forgetSong();
	currentSong = preLoadedSong;
	morph.adoptPending(); // the loaded song's saved morph slots, now that it is current
	AudioEngine::mustUpdateReverbParamsBeforeNextRender = true;
	preLoadedSong = nullptr;
	preLoadedSongIsComplete = false;
	loadSongUI.deletedPartsOfOldSong = false;

	currentSong->sendAllMIDIPGMs();
	AudioEngine::getReverbParamsFromSong(currentSong);

	// Some more "if we're playing" stuff - this needs to happen after currentSong is swapped over, because
	// resyncInternalTicksToInputTicks() references it
	if (isEitherClockActive()) {

		// If beginning in arranger, not allowed to preserve play position (the caller never actually tries to do
		// this anyway)
		if (currentSong->lastClipInstanceEnteredStartPos != -1) {
			preservePlayPosition = false;
		}

		// If we are (still) preserving position, do that
		if (preservePlayPosition) {
			resyncInternalTicksToInputTicks(currentSong);
		}

		// Otherwise, reset play position
		else {
			lastTimerTickActioned = 0;
			lastInputTickReceived = 0;
			lastSwungTickActioned = 0;

			lastTriggerClockOutTickDone = -1;
			lastMIDIClockOutTickDone = -1;
			if (carryClockOut) { // Fix #20
				lastMIDIClockOutTickDone += clockOutLead;
				if (currentSong->midiClockOutOffsetMs == 0) {
					midiClockOutRealign = true;
				}
			}

			// Set it so the tick which we're gonna do right now, at the start of the new song, has 0 increment
			swungTicksTilNextEvent = 0;
		}

		// A live song swap bypasses setupPlayback(). Reset the incoming song's
		// synced LFO state after establishing its clock position, before starting clips.
		currentSong->resyncLFOs(true);

		// And now, if switching to arranger (in which case, remember, we definitely didn't preserve play position),
		// do that
		if (currentSong->lastClipInstanceEnteredStartPos != -1) {
			currentPlaybackMode = &arrangement;
			arrangement.setupPlayback();
			arrangement.resetPlayPos(currentSong->lastClipInstanceEnteredStartPos);
		}

		// Or if we weren't switching to the arranger, the equivalent of that would get called from
		// Session::considerLaunchEvent()
	}

	AudioEngine::bypassCulling = true;

	display->displayLoadingAnimationText("Loading"); // More loading might need to happen now, or still be happening
	currentUIMode = UI_MODE_LOADING_SONG_NEW_SONG_PLAYING;
	AudioEngine::logAction("PlaybackHandler::doSongSwap end");
}

void PlaybackHandler::analogClockRisingEdge(uint32_t time) {

	// If not already playing, start now, if set to auto-start. But not if the settings haven't yet been read
	if (!playbackState) {
		if (analogClockInputAutoStart && FlashStorage::settingsBeenRead) {
			usingAnalogClockInput = true;
			setupPlaybackUsingExternalClock(false);
		}
	}

	if (playbackState) {
		inputTick(true, time);
	}

	timeLastAnalogClockInputRisingEdge = AudioEngine::audioSampleTimer;
}

void PlaybackHandler::setupPlaybackUsingExternalClock(bool switchingFromInternalClock, bool fromContinueCommand) {
	if (!currentSong) {
		return;
	}

	ticksLeftInCountIn = 0;

	numInputTicksToSkip = 0;

	if (switchingFromInternalClock) {

		uint32_t internalTicksPer;
		uint32_t inputTicksPer;
		getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);

		lastInputTickReceived = round((uint64_t)getCurrentInternalTickCount() * inputTicksPer / internalTicksPer) - 1;

		playbackState &= ~PLAYBACK_CLOCK_INTERNAL_ACTIVE;
	}
	else {
		lastInputTickReceived = -1;
	}

	// internalTickScheduled = false;

	tempoMagnitudeMatchingActiveNow = (!switchingFromInternalClock && !fromContinueCommand
	                                   && tempoMagnitudeMatchingEnabled && !usingAnalogClockInput);
	// Tempo magnitude matching just wouldn't really make sense if playing from a "continue" command, because each
	// time we realise the tempo is actually double or half, that'd mean we'd have to re-interpret the
	// start-position at the new magnitude, so completely jump the play-cursor to a different place, whose first
	// beat we already missed hearing. Also, Logic, and for that matter the Deluge itself, when outputting a
	// "continue", will output several "clock" messages simultaneously to achieve a finer resolution start position,
	// and when hearing these, well, this looks like infinite tempo.

	numInputTickTimesCounted = 0;

	stickyCurrentTimePerInternalTickInverse = veryCurrentTimePerInternalTickInverse =
	    currentSong->divideByTimePerTimerTick; // Sets defaults
	timePerInternalTickMovingAverage = lowpassedTimePerInternalTick = stickyTimePerInternalTick =
	    currentSong->getTimePerTimerTickRounded();

	slowpassedTimePerInternalTick = stickyTimePerInternalTick << slowpassedTimePerInternalTickSlowness;

	// Imagine the user had just hit the play button - how fast would we expect to see internal ticks happening?
	uint64_t targetedTimePerInternalTick = stickyTimePerInternalTick;

	// Convert this to input tick time - and that's how often we're expecting to see input ticks.
	uint32_t internalTicksPer;
	uint32_t inputTicksPer;
	getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);
	targetedTimePerInputTick = targetedTimePerInternalTick * internalTicksPer / inputTicksPer;

	// If we don't yet know the time per input tick, go with the estimation we just made
	if (timePerInputTickMovingAverage == 0) {
		timePerInputTickMovingAverage = targetedTimePerInputTick;
	}

	int32_t newPlaybackState = PLAYBACK_SWITCHED_ON | PLAYBACK_CLOCK_EXTERNAL_ACTIVE;

	if (!switchingFromInternalClock) {
		bool shouldShiftAccordingToClipInstance = (!fromContinueCommand && posToNextContinuePlaybackFrom == 0);
		decideOnCurrentPlaybackMode();
		setupPlayback(newPlaybackState, posToNextContinuePlaybackFrom, false, shouldShiftAccordingToClipInstance);
		posToNextContinuePlaybackFrom = 0;
	}
	else {
		playbackState = newPlaybackState;
		setLedStates();
	}
}

void PlaybackHandler::positionPointerReceived(uint8_t data1, uint8_t data2) {
	D_PRINTLN("position");
	uint32_t pos = (((uint32_t)data2 << 7) | data1) * 6;

	if (currentSong->insideWorldTickMagnitude >= 0) {
		pos <<= currentSong->insideWorldTickMagnitude;
	}
	else {
		pos >>= (0 - currentSong->insideWorldTickMagnitude);
	}

	// If following external clock right now, jump to the position (actually 1 tick before the position, so the next
	// "clock" message will play that pos)
	if (isExternalClockActive()) {

		// But, to get around a weird "bug" with Ableton and my Mbox, don't do this if pos is 0 and we've only done
		// the first input tick
		if (pos == 0 && lastInputTickReceived == 0) {
			return;
		}

		currentPlaybackMode->resetPlayPos((int32_t)pos);
	}

	// Otherwise, even if playing to internal clock, just store the position, to use if we receive a "continue"
	// message
	else {
		posToNextContinuePlaybackFrom = pos;
	}
}

void PlaybackHandler::startMessageReceived() {
	if (ignoringMidiClockInput || !midiInClockEnabled) {
		return;
	}
	D_PRINTLN("start");
	// If we already are playing
	if (playbackState) {

		// If we received this message only just after having started playback ourself, assume we're getting our
		// output echoed back to us, and just ignore it
		if (startIgnoringMidiClockInputIfNecessary()) {
			return;
		}

		// Otherwise, end our internal playback so we can start playing following an external clock.
		endPlayback();
	}

	usingAnalogClockInput = false;
	posToNextContinuePlaybackFrom = 0; // Start from pos 0
	setupPlaybackUsingExternalClock(false);
}

bool PlaybackHandler::startIgnoringMidiClockInputIfNecessary() {

	if (isInternalClockActive()
	    && (int32_t)(AudioEngine::audioSampleTimer - timeLastMIDIStartOrContinueMessageSent) < 50 * 44) {
		D_PRINTLN("ignoring midi clock input");
		ignoringMidiClockInput = true;
		return true;
	}

	else {
		return false;
	}
}

void PlaybackHandler::continueMessageReceived() {
	if (ignoringMidiClockInput || !midiInClockEnabled) {
		return;
	}

	D_PRINTLN("continue");
	// If we already are playing
	if (playbackState) {

		// If we received this message only just after having started playback ourself, assume we're getting our
		// output echoed back to us, and just ignore it
		if (startIgnoringMidiClockInputIfNecessary()) {
			return;
		}

		// If already following external clock, there's nothing to do: if we already received a song position
		// pointer, that will have already taken effect
		if (isExternalClockActive()) {
			return;
		}

		endPlayback();
	}

	usingAnalogClockInput = false;
	// posToNextContinuePlaybackFrom is left at whatever value it's at - playback will continue from there.
	setupPlaybackUsingExternalClock(false, true);
}

void PlaybackHandler::stopMessageReceived() {
	if (ignoringMidiClockInput || !midiInClockEnabled) {
		return;
	}
	if (isExternalClockActive()) {
		endPlayback();
	}
}

void PlaybackHandler::clockMessageReceived(uint32_t time) {
	if (ignoringMidiClockInput || !midiInClockEnabled) {
		return;
	}
	// D_PRINTLN("clock");

	if (playbackState) {
		inputTick(false, time);
	}
}

void PlaybackHandler::scheduleSwungTickFromExternalClock() {
	// Tick-based MIDI/CV interpolation can produce a zero next-event interval via
	// ParamManagerForTimeline::processCurrentPos. That value can propagate into swungTicksTilNextEvent
	// during playback scheduling (see Clip::processCurrentPos). Clamp here so we always advance at least one swung
	// tick instead of re-actioning the current tick forever. But at the start of playback, tick 0 hasn't been actioned
	// yet and a 0 here is what schedules it - clamping then would skip everything on the first tick.
	if (swungTicksTilNextEvent < 1 && !firstSwungTickPending) {
		swungTicksTilNextEvent = 1;
	}

	uint64_t nextSwungTick = lastSwungTickActioned + swungTicksTilNextEvent;
	uint64_t internalTickPositionForNextSwungTickTimes50;
	if (!currentSong->hasAnySwing()) {
		internalTickPositionForNextSwungTickTimes50 = nextSwungTick * 50;
	}
	else {

		int32_t leftShift = 10 - currentSong->swingInterval;
		leftShift = std::max(leftShift, 0_i32);
		uint32_t doubleSwingInterval = 3 << (leftShift);

		uint32_t swungTickWithinInterval = nextSwungTick % doubleSwingInterval;
		uint64_t startOfSwingInterval = nextSwungTick - swungTickWithinInterval;

		uint32_t internalTickWithinIntervalTimes50;

		// If in first half of interval
		if (swungTickWithinInterval <= (doubleSwingInterval >> 1)) {
			internalTickWithinIntervalTimes50 = swungTickWithinInterval * (50 + currentSong->swingAmount);
		}

		// Or if in second half of interval
		else {
			int32_t ticksTilEnd = doubleSwingInterval - swungTickWithinInterval;
			internalTickWithinIntervalTimes50 =
			    doubleSwingInterval * 50 - ticksTilEnd * (50 - currentSong->swingAmount);
		}

		internalTickPositionForNextSwungTickTimes50 = internalTickWithinIntervalTimes50 + (startOfSwingInterval * 50);
	}

	uint32_t internalTicksPer;
	uint32_t inputTicksPer;
	getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);

	int64_t inputTickPositionForNextSwungTickTimes50TimesInternalTicksPer =
	    internalTickPositionForNextSwungTickTimes50 * inputTicksPer;

	int64_t lastInputTickReceivedTimes50 = lastInputTickReceived * 50;

	// If this next swung tick is gonna happen before we're going to receive the *next* input tick
	// (possibly right on this current input tick that we've just received but haven't actually processed yet)...
	if (inputTickPositionForNextSwungTickTimes50TimesInternalTicksPer
	    < (lastInputTickReceivedTimes50 + 50) * internalTicksPer) {
		swungTickScheduled = true;
		uint64_t inputTickFractionTimes50TimesInternalTicksPer =
		    inputTickPositionForNextSwungTickTimes50TimesInternalTicksPer
		    - (lastInputTickReceivedTimes50 * internalTicksPer);
		// TODO: if we're scheduling a swung tick which corresponds to a couple of input ticks back in time, which
		// could happen if they haven't actually "happened" yet and only been "received", I feel like the current
		// method would be quite inexact and we should be looking at timeLastInputTicks[some_higher_number]. Though
		// would that do less smoothing out of jitter?

		// Another important note here: inputTickFractionTimes50TimesInternalTicksPer may be negative because the
		// scheduled swung tick might be further back in time than the scheduled time of the most recently received
		// input tick - I think particularly for very high resolution songs? This is fine, and even if we end up
		// with a time which has already passed, the swung tick will still get actioned on the next audio routine
		// call. The key point is just that the below calculation must correctly deal with negative numbers.
		scheduledSwungTickTime =
		    timeLastInputTicks[0]
		    + (int64_t)(inputTickFractionTimes50TimesInternalTicksPer * timePerInputTickMovingAverage)
		          / (int32_t)(internalTicksPer * 50);
	}
}

void PlaybackHandler::inputTick(bool fromTriggerClock, uint32_t time) {

	if (numInputTicksToSkip > 0) {
		numInputTicksToSkip--;
		return;
	}

	// If we were using the internal clock, we want to start again using the external clock, kinda
	if (isInternalClockActive()) {

		// If we're in our count-in, that's incompatible with following external clock, so we'll just have to ignore
		// the incoming clock for now. This has the slightly weird effect that after the count-in is over, we'll
		// switch to following external clock, so tempo might abruptly change. But that's probably better than just
		// permanently ignoring incoming clock, which could create more unclearness.
		if (ticksLeftInCountIn) {
			return;
		}
		usingAnalogClockInput = fromTriggerClock;
		setupPlaybackUsingExternalClock(true);
	}

	uint32_t timeTilInputTick;

	// The 40 here is a fine-tuned amount to stop everything wrapping wrong when CPU load heavy. 28 to 98 seemed to
	// work correctly
	if (time) {
		timeTilInputTick =
		    (((uint32_t)(time - (uint32_t)AudioEngine::i2sTXBufferPos) >> (2 + NUM_MONO_OUTPUT_CHANNELS_MAGNITUDE))
		     + 40)
		    & (SSI_TX_BUFFER_NUM_SAMPLES - 1);
	}
	else {
		timeTilInputTick = 0;
	}

	uint32_t timeThisInputTick = AudioEngine::audioSampleTimer + timeTilInputTick;

	// If we're doing tempo magnitude matching, do all that
	if (tempoMagnitudeMatchingActiveNow) {
		if (lastInputTickReceived == -1) {
			timeVeryFirstInputTick = timeThisInputTick; // Remember, lastInputTickReceived hasn't been increased yet
			                                            // for the input-tick we're processing right now
		}
		else {
			uint32_t timeSinceVeryFirst = timeThisInputTick - timeVeryFirstInputTick;
			uint32_t expectedTimeSinceVeryFirst =
			    targetedTimePerInputTick
			    * (lastInputTickReceived + 1); // Remember, lastInputTickReceived hasn't been increased yet for the
			                                   // input-tick we're processing right now
			if (expectedTimeSinceVeryFirst < 1) {
				expectedTimeSinceVeryFirst = 1;
			}

			// If input ticks coming in too slow (and not about to overflow any numbers)...
			while (expectedTimeSinceVeryFirst < 2147483648uL
			       && timeSinceVeryFirst > expectedTimeSinceVeryFirst * 1.46) {
				currentSong->insideWorldTickMagnitude++;
				expectedTimeSinceVeryFirst <<= 1;
				targetedTimePerInputTick <<= 1;
			}

			// If input ticks coming in too fast (and not about to make any numbers 0)...
			while (targetedTimePerInputTick > 1 && timeSinceVeryFirst < expectedTimeSinceVeryFirst * 0.68) {
				currentSong->insideWorldTickMagnitude--;
				expectedTimeSinceVeryFirst >>= 1;
				targetedTimePerInputTick >>= 1;
			}

			// If we've done this enough times, don't do it again
			if (lastInputTickReceived >= kNumInputTicksToAllowTempoTargeting) {
				tempoMagnitudeMatchingActiveNow = false;
				D_PRINTLN("finished tempo magnitude matching. magnitude =  %d", currentSong->insideWorldTickMagnitude);
			}
		}
	}

	lastInputTickReceived++;

	// We do need an accurate measure of internal tick time immediately, for syncing LFOs
	if (lastInputTickReceived != 0) {
		uint32_t timeLastInputTickTook = timeThisInputTick - timeLastInputTicks[0];

		D_PRINTLN("time since last:  %d", timeLastInputTickTook);

		uint32_t internalTicksPer;
		uint32_t inputTicksPer;
		getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);

		uint32_t thisTimePerInternalTick = timeLastInputTickTook * inputTicksPer / internalTicksPer;

		veryCurrentTimePerInternalTickInverse = 2147483647 / ((thisTimePerInternalTick * 3) >> 1);

		// Lowpass
		int32_t distanceToGo = thisTimePerInternalTick - lowpassedTimePerInternalTick;
		lowpassedTimePerInternalTick += (distanceToGo + (1 << 1)) >> 2;

		// Slowpass
		distanceToGo =
		    thisTimePerInternalTick
		    - (slowpassedTimePerInternalTick >> slowpassedTimePerInternalTickSlowness); // Ok this looks weird...
		slowpassedTimePerInternalTick += distanceToGo;

		// Sticky
		// Or, if new value is just 10% different than lowpassed value, we'll change, too

		// 0.1% = 1074815565
		// 0.2% = 1075889307
		// 0.5% = 1079110533
		// 1% = 1084479242
		// 2% = 1095216660
		// 5% = 1127428915
		if ((lowpassedTimePerInternalTick >> 2) > multiply_32x32_rshift32(1127428915, stickyTimePerInternalTick)
		    || (stickyTimePerInternalTick >> 2) > multiply_32x32_rshift32(1127428915, lowpassedTimePerInternalTick)) {
			// D_PRINTLN("5% tempo jump");
			// D_PRINTLN(lowpassedTimePerInternalTick);
			slowpassedTimePerInternalTick = lowpassedTimePerInternalTick << slowpassedTimePerInternalTickSlowness;
			stickyTimePerInternalTick = lowpassedTimePerInternalTick;

			stickyCurrentTimePerInternalTickInverse = 2147483647 / ((stickyTimePerInternalTick * 3) >> 1);
		}
		else if ((slowpassedTimePerInternalTick >> (slowpassedTimePerInternalTickSlowness + 2))
		             > multiply_32x32_rshift32(1084479242, stickyTimePerInternalTick)
		         || (stickyTimePerInternalTick >> 2) > multiply_32x32_rshift32(
		                1084479242, slowpassedTimePerInternalTick >> slowpassedTimePerInternalTickSlowness)) {
			// D_PRINTLN("1% tempo jump");
			stickyTimePerInternalTick = lowpassedTimePerInternalTick =
			    slowpassedTimePerInternalTick >> slowpassedTimePerInternalTickSlowness;

			stickyCurrentTimePerInternalTickInverse = 2147483647 / ((stickyTimePerInternalTick * 3) >> 1);
		}
	}

	// Calculating time per input tick for the purpose of scheduling internal ticks. TODO: this code largely mirrors
	// what the tempo magnitude matching code above does - could be combined. Or not?
	if (numInputTickTimesCounted) {
		timePerInputTickMovingAverage =
		    (uint32_t)(timeThisInputTick - timeLastInputTicks[numInputTickTimesCounted - 1]) / numInputTickTimesCounted;
		resetTimePerInternalTickMovingAverage();
	}

	if (numInputTickTimesCounted < kNumInputTicksForMovingAverage) {
		numInputTickTimesCounted++;
	}
	for (int32_t i = numInputTickTimesCounted - 1; i >= 1; i--) {
		timeLastInputTicks[i] = timeLastInputTicks[i - 1];
	}

	timeLastInputTicks[0] = timeThisInputTick;

	// Schedule an upcoming swung tick. Can only do this after updating timeLastInputTicks[0], just above.
	// TODO: would it be better, in the case where swungTickScheduled is already true, to go and adjust /
	// re-schedule it now we have more information?
	if (!swungTickScheduled) {
		scheduleSwungTickFromExternalClock();
	}

	// Schedule clock output ticks. Under external clock, timer ticks don't fire, so we must
	// schedule clock output from here using the input tick time base. Unlike swung ticks, we
	// always reschedule on every input tick to keep timing aligned with the latest tempo estimate.
	if (cvEngine.isTriggerClockOutputEnabled()) {
		scheduleTriggerClockOutTick();
	}
	if (currentlySendingMIDIOutputClocks()) {
		scheduleMIDIClockOutTick();
	}
}

uint32_t PlaybackHandler::getTimePerInternalTickInverse(bool getStickyValue) {
	if (isExternalClockActive()) {
		if (getStickyValue) {
			return stickyCurrentTimePerInternalTickInverse;
		}
		else {
			return veryCurrentTimePerInternalTickInverse;
		}
	}
	else {
		return currentSong->divideByTimePerTimerTick;
	}
}

void PlaybackHandler::resetTimePerInternalTickMovingAverage() {
	// Only do this if no tempo-targeting (that'd be a disaster!!), and if some input ticks have actually been
	// received
	if (!tempoMagnitudeMatchingActiveNow && lastInputTickReceived > 0) {

		uint32_t internalTicksPer;
		uint32_t inputTicksPer;
		getInternalTicksToInputTicksRatio(&inputTicksPer, &internalTicksPer);

		timePerInternalTickMovingAverage = timePerInputTickMovingAverage * inputTicksPer / internalTicksPer;
	}
}

void PlaybackHandler::getAnalogOutTicksToInternalTicksRatio(uint32_t* internalTicksPer, uint32_t* analogOutTicksPer) {
	*internalTicksPer =
	    12; // 12 rather than 24 so we get twice as many ticks, because only every 2nd one is rising-edge
	*analogOutTicksPer = analogOutTicksPPQN;

	int16_t magnitudeAdjustment = currentSong->insideWorldTickMagnitude;

	if (magnitudeAdjustment >= 0) {
		*internalTicksPer <<= magnitudeAdjustment;
	}
	else {
		*analogOutTicksPer <<= -magnitudeAdjustment;
	}
}

void PlaybackHandler::getInternalTicksToInputTicksRatio(uint32_t* inputTicksPer, uint32_t* internalTicksPer) {

	int16_t inputTickMagnitude;
	uint32_t inputTickScale;

	inputTickMagnitude = currentSong->insideWorldTickMagnitude;
	inputTickScale = currentSong->getInputTickScale();

	if (usingAnalogClockInput) {
		*inputTicksPer = analogInTicksPPQN;
		*internalTicksPer = 8; // Will usually get multiplied by 3 ( *= inputTickScale below ) to make 24
	}
	else {
		*inputTicksPer = 3;
		*internalTicksPer = 1; // Will usually get multiplied by 3 ( *= inputTickScale below ) to make 3
	}

	*internalTicksPer *= inputTickScale;

	if (inputTickMagnitude >= 0) {
		*internalTicksPer <<= inputTickMagnitude;
	}
	else {
		*inputTicksPer <<= (0 - inputTickMagnitude);
	}
}

// To be called if we need to skip the analog-out tick count to a different place, because some scaling stuff has
// changed. At this point, whatever device is following our clock will cease to be correctly synced to us
void PlaybackHandler::resyncAnalogOutTicksToInternalTicks() {

	if (!cvEngine.isTriggerClockOutputEnabled()) {
		return;
	}

	uint32_t internalTicksPer;
	uint32_t analogOutTicksPer;
	getAnalogOutTicksToInternalTicksRatio(&internalTicksPer, &analogOutTicksPer);
	lastTriggerClockOutTickDone = (uint64_t)getCurrentInternalTickCount() * analogOutTicksPer / internalTicksPer;

	// The clock output is a square wave toggled by analogOutTick(). After jumping the tick
	// counter, clockState must match the new counter's parity to avoid phase inversion
	// (which would halve the apparent clock rate for edge-triggered followers like Pam's).
	cvEngine.clockState = (lastTriggerClockOutTickDone & 1);
}

void PlaybackHandler::resyncMIDIClockOutTicksToInternalTicks() {

	if (!currentlySendingMIDIOutputClocks()) {
		return;
	}

	uint32_t internalTicksPer;
	uint32_t midiClockOutTicksPer;
	getMIDIClockOutTicksToInternalTicksRatio(&internalTicksPer, &midiClockOutTicksPer);
	lastMIDIClockOutTickDone = (uint64_t)getCurrentInternalTickCount() * midiClockOutTicksPer / internalTicksPer;
}

/** On OLED displayes both Swing amount and interval, on 7seg only the interval. */
void PlaybackHandler::commandDisplaySwingInterval() {
	DEF_STACK_STRING_BUF(text, 30);
	if (display->haveOLED()) {
		text.append("Swing: ");
		if (currentSong->swingAmount == 0) {
			text.append("off");
		}
		else {
			text.appendInt(currentSong->swingAmount + 50);
		}
		text.append("\n");
	}
	syncValueToString(currentSong->swingInterval, text, currentSong->getInputTickMagnitude());
	display->popupTextTemporary(text.c_str(), PopupType::SWING);
}

void PlaybackHandler::commandClearTempoAutomation() {
	currentSong->clearTempoAutomation();
}

/** On OLED displayes both Swing amount and interval, on 7seg only the amount. */
void PlaybackHandler::commandDisplaySwingAmount() {
	DEF_STACK_STRING_BUF(text, 30);
	if (display->haveOLED()) {
		text.append("Swing: ");
		if (currentSong->swingAmount == 0) {
			text.append("off");
		}
		else {
			text.appendInt(currentSong->swingAmount + 50);
		}
		text.append("\n");
		syncValueToString(currentSong->swingInterval, text, currentSong->getInputTickMagnitude());
	}
	else {
		if (currentSong->swingAmount == 0) {
			text.append("OFF");
		}
		else {
			text.appendInt(currentSong->swingAmount + 50);
		}
	}
	display->popupTextTemporary(text.c_str(), PopupType::SWING);
}

void PlaybackHandler::commandEditSwingInterval(int8_t offset) {
	currentSong->changeSwingInterval(wrapSwingIntervalSyncLevel(currentSong->swingInterval + offset));
	commandDisplaySwingInterval();
}

void PlaybackHandler::commandEditSwingAmount(int8_t offset) {
	int32_t newSwingAmount = std::clamp(currentSong->swingAmount + offset, -49, 49);
	if (newSwingAmount != currentSong->swingAmount) {
		actionLogger.recordSwingChange(currentSong->swingAmount, newSwingAmount);
		currentSong->swingAmount = newSwingAmount;
	}
	commandDisplaySwingAmount();
}

void PlaybackHandler::commandNudgeClock(int8_t offset) {
	if (!isEitherClockActive()) {
		// Nothing to nudge
		return;
	}
	if (isInternalClockActive()) {
		if (currentlySendingMIDIOutputClocks()) {
			if (offset < 0) {
				// Send one extra clock
				midiEngine.sendClock(this);
				cvEngine.analogOutTick();
			}
			else if (offset > 0) {
				// Skip one clock
				skipAnalogClocks++;
				skipMidiClocks++;
			}
		}
		else {
			// Nothing to nudge? TODO: Should we instead nudge the internal clock? Could be
			// useful for manual beat syncs.
			return;
		}
	}
	else if (isExternalClockActive()) {
		if (offset < 0) {
			inputTick(); // Perform extra tick
		}
		else {
			numInputTicksToSkip++; // Perform one less tick
		}
	}
	display->displayPopup(deluge::l10n::get(deluge::l10n::String::STRING_FOR_SYNC_NUDGED));
}

void PlaybackHandler::commandEditClockOutScale(int8_t offset) {
	// If playing synced, double or halve our own playing speed relative to the outside world
	if (isExternalClockActive()) {
		if (offset < 0 || currentSong->mayDoubleTempo()) { // Know when to disallow tempo doubling

			// Get current tempo
			int32_t magnitude;
			int8_t whichValue;
			getCurrentTempoParams(&magnitude, &whichValue);

			magnitude -= offset;

			currentSong->setTempoFromParams(magnitude, whichValue, true);

			// We need to speed up (and resync) relative to incoming clocks
			currentSong->insideWorldTickMagnitude += offset;
			resyncInternalTicksToInputTicks(currentSong);

			// We do not need to call resyncAnalogOutTicksToInternalTicks(). Yes the insideWorldTickMagnitude has
			// changed, but whatever effect this has on the scaling of input ticks to internal ticks, it has the
			// opposite effect on the scaling of internal ticks to analog out ticks, so nothing needs to change
		}
	}

	// Otherwise, change the output-tick scale - if we're actually sending out-ticks
	else {

		currentSong->insideWorldTickMagnitude -= offset;

		if (isInternalClockActive()) {

			// Fix MIDI beat clock output
			if (currentlySendingMIDIOutputClocks()) {
				resyncMIDIClockOutTicksToInternalTicks();
				sendOutPositionViaMIDI(getCurrentInternalTickCount());
			}

			// Fix analog out clock
			resyncAnalogOutTicksToInternalTicks();
		}

		commandDisplayTempo();
	}
}

void PlaybackHandler::commandEditTempoCoarse(int8_t offset) {
	// Get current tempo
	int32_t magnitude;
	int8_t whichValue;
	if (currentUIMode == UI_MODE_HOLDING_ARRANGEMENT_ROW) [[unlikely]] {
		int32_t pos = arrangerView.getPosFromSquare(arrangerView.xPressed, currentSong->xScroll[NAVIGATION_ARRANGEMENT],
		                                            currentSong->xZoom[NAVIGATION_ARRANGEMENT]);
		getTempoParamsAtArrangementPos(pos, &magnitude, &whichValue);
	}
	else {
		getCurrentTempoParams(&magnitude, &whichValue);
	}

	whichValue += offset;

	if (whichValue >= 16) {
		whichValue -= 16;
		magnitude--;
	}
	else if (whichValue < 0) {
		whichValue += 16;
		magnitude++;
	}

	currentSong->setTempoFromParams(magnitude, whichValue, true);

	displayTempoFromParams(magnitude, whichValue);
}

void PlaybackHandler::commandEditTempoFine(int8_t offset) {
	int32_t tempoBPM = calculateBPMForDisplay() + 0.5f;
	tempoBPM += offset;
	if (tempoBPM > 0) {
		currentSong->setBPM(tempoBPM, true);
		displayTempoBPM(tempoBPM);
	}
}

void PlaybackHandler::tempoEncoderAction(int8_t offset, bool encoderButtonPressed, bool shiftButtonPressed) {

	if (Buttons::isButtonPressed(deluge::hid::button::TAP_TEMPO)) {
		if (display->hasPopupOfType(PopupType::SWING)) {
			// If not yet displaying, don't change the value
			return commandEditSwingInterval(offset);
		}
		else {
			return commandDisplaySwingInterval();
		}
	}

	offset = std::max((int8_t)-1, std::min((int8_t)1, offset));

	// Nudging sync
	if (Buttons::isButtonPressed(deluge::hid::button::X_ENC)) {
		return commandNudgeClock(offset);
	}

	// Adjust swing
	else if (shiftButtonPressed) {
		if (display->hasPopupOfType(PopupType::SWING)) {
			return commandEditSwingAmount(offset);
		}
		else {
			return commandDisplaySwingAmount();
		}
	}

	// If MIDI learn button down, change clock out scale
	else if (Buttons::isButtonPressed(deluge::hid::button::LEARN)) {
		return commandEditClockOutScale(offset);
	}

	// Otherwise, change tempo
	else {
		// if external clock is not active
		if (!isExternalClockActive()) {
			// allow tempo editing if the following conditions are met:
			// a) the tempo popup is displayed
			// b) we have an OLED display and are in session view
			// c) we have an OLED display, are in arranger view and are not holding a pad
			//   - if you are holding a pad in arranger view, tempo is edited with a popup
			UI* currentUI = getCurrentUI();
			bool isOLEDSessionView =
			    display->haveOLED()
			    && (currentUI == &sessionView
			        || (currentUI == &arrangerView && currentUIMode != UI_MODE_HOLDING_ARRANGEMENT_ROW));
			if (display->hasPopupOfType(PopupType::TEMPO) || isOLEDSessionView) {
				// Truth table for how we decide between adjusting coarse and fine tempo:
				//
				// Setting | Button | Mode
				// -----------------------
				//  On     | Off    | Fine
				//  On     | On     | Coarse
				//  Off    | Off    | Coarse
				//  Off    | On     | Fine
				//
				bool feature = runtimeFeatureSettings.get(RuntimeFeatureSettingType::FineTempoKnob)
				               == RuntimeFeatureStateToggle::On;
				bool button = Buttons::isButtonPressed(deluge::hid::button::TEMPO_ENC);

				if (feature == button) {
					return commandEditTempoCoarse(offset);
				}
				else {
					return commandEditTempoFine(offset);
				}
			}
			else {
				commandDisplayTempo();
			}
		}
	}
}

void PlaybackHandler::sendOutPositionViaMIDI(int32_t pos, bool sendContinueMessageToo) {
	uint32_t newOutputTicksDone = timerTicksToOutputTicks(pos);
	uint32_t positionPointer = newOutputTicksDone / 6;
	int32_t surplusOutputTicks = (newOutputTicksDone % 6);

	// Or if position pointer too big to fit into 14-bit number...
	if (positionPointer >= 16384) {

		if (currentPlaybackMode == &session) {
			Clip* longestClip = currentSong->getLongestClip(false, true);
			// In rare case of no play-enabled Clip, we'll just have to send position-0
			if (!longestClip) {
				positionPointer = 0;
				surplusOutputTicks = 0;
			}

			// Or, more normally, get the position from our current play-position within the longest Clip
			else {
				// Have to do a fair bit of working-backwards to get output clock ticks from Song ticks
				uint32_t internalTicks = longestClip->getActualCurrentPosAsIfPlayingInForwardDirection();
				newOutputTicksDone = timerTicksToOutputTicks(internalTicks);
				positionPointer = newOutputTicksDone / 6;
				surplusOutputTicks = newOutputTicksDone % 6;
			}
		}

		else {
			positionPointer &= 16383;
		}
	}

	surplusOutputTicks++; // Need one extra one to make the follower "play" the position the pointer points to,
	                      // right now.

	midiEngine.sendPositionPointer(this, positionPointer);

	// If we've just switched output clocks back on and they were off, we'd better send a continue message
	// BUT this didn't work in Ableton! In Live 8, you could instead put a "start" message *before* sending the
	// position pointer. But this doesn't work anymore in Live 9, so let's just do it the "proper" MIDI way always.
	if (sendContinueMessageToo) {
		midiEngine.sendContinue(this);
	}

	for (int32_t i = 0; i < surplusOutputTicks; i++) {
		midiEngine.sendClock(this, i != 0);
	}
}

void PlaybackHandler::setMidiOutClockMode(bool newValue) {
	if (newValue == midiOutClockEnabled) {
		return;
	}
	int32_t oldValue = midiOutClockEnabled;
	midiOutClockEnabled = newValue;

	// If currently playing on internal clock...
	if (isInternalClockActive()) {

		// If we just enabled the output clock...
		if (!oldValue) {
			resyncMIDIClockOutTicksToInternalTicks();
			sendOutPositionViaMIDI(getCurrentInternalTickCount(), true);
		}

		// Or if we just disabled it...
		else if (!newValue) {
			midiClockOutTickScheduled = false;
			midiEngine.sendStop(this);
		}
	}
}

void PlaybackHandler::setMidiInClockEnabled(bool newValue) {
	if (newValue == midiInClockEnabled) {
		return;
	}
	midiInClockEnabled = newValue;

	// If currently playing synced...
	if (!newValue && isExternalClockActive() && !usingAnalogClockInput) {
		endPlayback();
	}
}

void PlaybackHandler::getCurrentTempoParams(int32_t* magnitude, int8_t* whichValue) {
	getTempoParamsFromTimePer(currentSong->timePerTimerTickBig, magnitude, whichValue);
}

void PlaybackHandler::getTempoParamsFromTimePer(uint64_t timePer, int32_t* magnitude, int8_t* whichValue) {
	*magnitude = 0;
	while (timePer > ((uint64_t)metronomeValueBoundaries[15] << (1 + 32))) {
		timePer >>= 1;
		(*magnitude)++;
	}

	while (timePer <= ((uint64_t)metronomeValueBoundaries[15] << 32)) {
		timePer <<= 1;
		(*magnitude)--;
	}

	*whichValue = 15;

	for (int32_t i = 0; i < 16; i++) {
		if (timePer > ((uint64_t)metronomeValueBoundaries[i] << 32)) {
			*whichValue = i;
			break;
		}
	}
}

float PlaybackHandler::getTempoBPMAtArrangementPos(int32_t pos) {
	char model_stack_memory[MODEL_STACK_MAX_SIZE];
	auto* model_stack = currentSong->setupModelStackWithSongAsTimelineCounter(model_stack_memory);
	auto* tempo_param = currentSong->getModelStackWithParam(model_stack, params::UnpatchedGlobal::UNPATCHED_TEMPO);

	if (tempo_param && tempo_param->autoParam) {
		return tempo_param->autoParam->getValuePossiblyAtPos(pos, tempo_param) / 100.0f;
	}

	return calculateBPM(currentSong->getTimePerTimerTickFloat());
}

void PlaybackHandler::getTempoParamsAtArrangementPos(int32_t pos, int32_t* magnitude, int8_t* whichValue) {
	float bpm = getTempoBPMAtArrangementPos(pos);
	double scaledBPM = ldexp(static_cast<double>(bpm), currentSong->getInputTickMagnitude());
	uint64_t timePer = static_cast<uint64_t>((110250.0 / scaledBPM) * 4294967296.0 + 0.5);
	getTempoParamsFromTimePer(timePer, magnitude, whichValue);
}

void PlaybackHandler::displayTempoFromParams(int32_t magnitude, int8_t whichValue) {
	float tempoBPM = metronomeValuesBPM[whichValue];
	magnitude += currentSong->insideWorldTickMagnitude + currentSong->insideWorldTickMagnitudeOffsetFromBPM;
	if (magnitude > 0) {
		tempoBPM /= ((uint32_t)1 << magnitude);
	}
	else if (magnitude < 0) {
		tempoBPM *= ((uint32_t)1 << (0 - magnitude));
	}
	displayTempoBPM(tempoBPM);
}

void PlaybackHandler::commandDisplayTempo() {
	float bpm = calculateBPMForDisplay();
	displayTempoBPM(bpm);
}
// takes into account incoming clock sync
float PlaybackHandler::calculateBPMForDisplay() {
	// if we're in arranger view and holding pad, display BPM at that position
	if (currentUIMode == UI_MODE_HOLDING_ARRANGEMENT_ROW) [[unlikely]] {
		int32_t pos = arrangerView.getPosFromSquare(arrangerView.xPressed, currentSong->xScroll[NAVIGATION_ARRANGEMENT],
		                                            currentSong->xZoom[NAVIGATION_ARRANGEMENT]);
		return getTempoBPMAtArrangementPos(pos);
	}
	return calculateBPM(getTimePerInternalTickFloat());
}

float PlaybackHandler::calculateBPM(float timePerInternalTick) {
	return currentSong->calculateBPM(timePerInternalTick);
}

void PlaybackHandler::getTempoStringForOLED(float tempoBPM, StringBuf& buffer) {
	if (tempoBPM >= 9999.5) {
		buffer.append("FAST");
	}
	else {
		int32_t numDecimalPlaces = (tempoBPM >= 1000 || isExternalClockActive()) ? 0 : 2;
		buffer.appendFloat(tempoBPM, 0, numDecimalPlaces);
	}
}

void PlaybackHandler::displayTempoBPM(float tempoBPM) {
	// The 7-seg needs to work so much harder there's no point trying to share the code.
	DEF_STACK_STRING_BUF(text, 27);
	if (display->haveOLED()) {
		UI* currentUI = getCurrentUI();
		bool isOLEDSessionView = currentUI == &sessionView || currentUI == &arrangerView;
		bool visualizerActive = isOLEDSessionView && deluge::hid::display::Visualizer::isActive(view);

		// Song and Arranger normally draw tempo directly into the main framebuffer. While the
		// Visualizer is active that makes the tempo and graph overwrite one another. Route tempo
		// through the popup layer when priority is Off so the graph yields cleanly; with priority On,
		// keep the graph on screen and suppress the readout while still recording the new tempo.
		if (visualizerActive) {
			sessionView.lastDisplayedTempo = tempoBPM;
			if (deluge::hid::display::Visualizer::hasPriority()) {
				return;
			}
			text.append("Tempo: ");
			getTempoStringForOLED(tempoBPM, text);
			display->popupTextTemporary(text.c_str(), PopupType::TEMPO);
			return;
		}

		// if we're currently in song or arranger view, we'll render tempo on the display instead of a popup
		// except: if you're in arranger view and holding a pad, show popup for tempo at the pad's position
		if (isOLEDSessionView && !(currentUI == &arrangerView && currentUIMode == UI_MODE_HOLDING_ARRANGEMENT_ROW)
		    && !deluge::hid::display::OLED::isPermanentPopupPresent()) {
			sessionView.lastDisplayedTempo = tempoBPM;
			getTempoStringForOLED(tempoBPM, text);
			sessionView.displayTempoBPM(deluge::hid::display::OLED::main, text, true);
			deluge::hid::display::OLED::markChanged();
		}
		else {
			text.append("Tempo: ");
			getTempoStringForOLED(tempoBPM, text);
			display->popupTextTemporary(text.c_str(), PopupType::TEMPO);
		}
	}
	else {
		if (tempoBPM >= 9999.5) {
			return display->popupTextTemporary("FAST", PopupType::TEMPO);
		}

		int32_t divisor = 1;
		int32_t dotMask = (1 << 7);

		if (tempoBPM >= 999.95) {}
		else if (tempoBPM >= 99.995) {
			divisor = 10;
			dotMask |= (1 << 1);
		}
		else if (tempoBPM >= 9.9995) {
			divisor = 100;
			dotMask |= (1 << 2);
		}
		else {
			divisor = 1000;
			dotMask |= (1 << 3);
		}

		int32_t roundedBigger = tempoBPM * divisor + 0.5; // This will now be a 4 digit number
		double roundedSmallerAgain = (double)roundedBigger / divisor;

		bool isPerfect = false;

		// It might get supplied here as a 0, even if it's actually very slightly above that, but we don't want do
		// display that as an integer
		if (roundedBigger != 0 && !isExternalClockActive()) {

			// Compare to current tempo to see if 100% accurate
			double roundedSmallerHere = roundedSmallerAgain;
			if (currentSong->insideWorldTickMagnitude > 0) {
				roundedSmallerHere *= ((uint32_t)1 << (currentSong->insideWorldTickMagnitude));
			}
			double newTempoSamples = (double)110250 / roundedSmallerHere;
			if (currentSong->insideWorldTickMagnitude < 0) {
				newTempoSamples *= ((uint32_t)1 << (-currentSong->insideWorldTickMagnitude));
			}

			uint64_t newTimePerTimerTickBig = newTempoSamples * 4294967296 + 0.5;

			isPerfect = (currentSong->timePerTimerTickBig == newTimePerTimerTickBig);
		}

		int32_t roundedTempoBPM = roundedSmallerAgain + 0.5;

		// If perfect and integer...
		if (isPerfect && roundedBigger == roundedTempoBPM * divisor) {
			text.appendInt(roundedTempoBPM);
			display->popupTextTemporary(text.c_str(), PopupType::TEMPO);
		}
		else {
			text.appendInt(roundedBigger, 4);
			// This is what popupTextTemporary() does, except for passing in the dotMask
			display->displayPopup(text.c_str(), 3, false, dotMask, 1, PopupType::TEMPO);
		}
	}
}

void PlaybackHandler::setLedStates() {

	indicator_leds::setLedState(IndicatorLED::PLAY, playbackState);

	if (audioRecorder.recordingSource < AUDIO_INPUT_CHANNEL_FIRST_INTERNAL_OPTION
	    && recording != RecordingMode::ARRANGEMENT) {
		indicator_leds::setLedState(IndicatorLED::RECORD, recording == RecordingMode::NORMAL);
	}

	bool syncedLEDOn = isExternalClockActive();
	setOutputState(SYNCED_LED.port, SYNCED_LED.pin, syncedLEDOn);

	indicator_leds::setLedState(IndicatorLED::TAP_TEMPO, metronomeOn);
}

void PlaybackHandler::toggleMetronomeStatus() {
	metronomeOn = !metronomeOn;
	setLedStates();
	if (isEitherClockActive() && metronomeOn) {
		expectEvent();
	}
}

// Called when playing synced and sync scaling or magnitude have been changed - e.g. when user doubles or halves
// tempo, or sync scaling is activated
void PlaybackHandler::resyncInternalTicksToInputTicks(Song* song) {
	if (isExternalClockActive()) {
		// This works. Although it doesn't do anything special to account for swing, no long-term out-of-sync-ness
		// results - I tested.
		lastSwungTickActioned = getCurrentInternalTickFloatFollowingExternalClock();
		currentPlaybackMode->resyncToSongTicks(song);

		// In most cases, if we're here, we'll want to alter the "following" internal tick tempo to "remember" what
		// time-scaling stuff we changed. This happens routinely every ~24 clocks anyway, but sometimes it makes
		// sense to store this change instantly, e.g. if we just changed time-scaling like we probably just did
		resetTimePerInternalTickMovingAverage();
	}
}

// This is that special MIDI command for Todd T
void PlaybackHandler::forceResetPlayPos(Song* song, bool restartingPlaybackAtBeginning) {
	if (playbackState) {

		endPlayback();

		if (isExternalClockActive()) {
			setupPlaybackUsingExternalClock();
		}

		else {
			setupPlaybackUsingInternalClock(0, false, true, restartingPlaybackAtBeginning);
		}
	}
}

void PlaybackHandler::grabTempoFromClip(Clip* clip) {

	if (clip->type != ClipType::AUDIO || clip->getCurrentlyRecordingLinearly()
	    || !((AudioClip*)clip)->sampleHolder.audioFile) {
		display->displayPopup(deluge::l10n::get(deluge::l10n::String::STRING_FOR_CANT_GRAB_TEMPO_FROM_CLIP));
		return;
	}

	uint64_t loopLengthSamples = ((AudioClip*)clip)->sampleHolder.getLengthInSamplesAtSystemSampleRate(true);
	Action* action = actionLogger.getNewAction(ActionType::TEMPO_CHANGE);

	// setTempoFromAudioClipLength(loopLengthSamples, action);

	double timePerTick = (double)loopLengthSamples / clip->loopLength;

	uint64_t timePerBigBefore = currentSong->timePerTimerTickBig;

	currentSong->setTempoFromNumSamples(timePerTick, false);

	// Record that change, ourselves. We sent false above because that mechanism of recording it would do all this
	// other stuff
	if (action) {

		void* consMemory = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(ConsequenceTempoChange));

		if (consMemory) {
			ConsequenceTempoChange* newConsequence =
			    new (consMemory) ConsequenceTempoChange(timePerBigBefore, currentSong->timePerTimerTickBig);
			action->addConsequence(newConsequence);
		}
	}

	commandDisplayTempo();
}

uint32_t PlaybackHandler::setTempoFromAudioClipLength(uint64_t loopLengthSamples, Action* action) {

	uint32_t ticksLong = 3;

	float timePerTick;

	uint32_t timePerTimerTick = currentSong->getTimePerTimerTickRounded();

	while (true) {
		timePerTick = (float)loopLengthSamples / ticksLong;
		if (timePerTick < timePerTimerTick * 1.41) {
			break;
		}
		ticksLong <<= 1;
	}
	uint64_t timePerBigBefore = currentSong->timePerTimerTickBig;

	currentSong->setTempoFromNumSamples(timePerTick, false);

	// Record that change, ourselves. We sent false above because that mechanism of recording it would do all this
	// other stuff
	if (action) {

		void* consMemory = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(ConsequenceTempoChange));

		if (consMemory) {
			ConsequenceTempoChange* newConsequence =
			    new (consMemory) ConsequenceTempoChange(timePerBigBefore, currentSong->timePerTimerTickBig);
			action->addConsequence(newConsequence);
		}
	}

	commandDisplayTempo();

	return ticksLong;
}

void PlaybackHandler::finishTempolessRecording(bool shouldStartPlaybackAgain, int32_t buttonLatencyForTempolessRecord,
                                               bool shouldExitRecordMode) {

	bool foundAnyYet = false;
	uint32_t ticksLong = 3;

	Action* action = nullptr;

	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, currentSong);

	for (int32_t c = 0; c < currentSong->sessionClips.getNumElements(); c++) {
		Clip* clip = currentSong->sessionClips.getClipAtIndex(c);

		if (clip->getCurrentlyRecordingLinearly()) {
			ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

			Clip* nextPendingOverdub = currentSong->getPendingOverdubWithOutput(clip->output);

			clip->finishLinearRecording(modelStackWithTimelineCounter, nullptr,
			                            buttonLatencyForTempolessRecord); // nextPendingOverdub doesn't actually get
			                                                              // used in this call, for audioClips

			// If first one found, calculate tempo and everything
			if (!foundAnyYet) {
				SampleHolder* sampleHolder = &((AudioClip*)clip)->sampleHolder;
				if (!sampleHolder->audioFile) {
					continue; // Could maybe happen if some error?
				}
				foundAnyYet = true;
				uint64_t loopLengthSamples = sampleHolder->getDurationInSamples(true);
				action = actionLogger.getNewAction(ActionType::RECORD, ActionAddition::ALLOWED);

				ticksLong = setTempoFromAudioClipLength(loopLengthSamples, action);
			}

			// Set length, if different
			if (clip->loopLength != ticksLong) {

				uint32_t oldLength = clip->loopLength;
				clip->loopLength = ticksLong;

				action->recordClipLengthChange(clip, oldLength);
			}

			clip->originalLength =
			    ticksLong; // Reset this. After tempoless recording, actual original length is irrelevant

			if (nextPendingOverdub) {
				nextPendingOverdub->copyBasicsFrom(clip); // Copy this again, in case it's changed since it was created
			}
		}
	}

	// Used to call endPlayback() here, but it actually isn't needed
	if (!shouldStartPlaybackAgain) {
		endPlayback();
	}

	if (shouldExitRecordMode && recording == RecordingMode::NORMAL) {
		recording = RecordingMode::OFF;
		setLedStates();
	}

	// Unless the user just hit the play button to stop playback, we probably just want it to start again - so they
	// hear the loop they just recorded
	if (shouldStartPlaybackAgain) {

		// And remember that this tempoless-record Action included beginning playback, so undoing / redoing it later
		// will stop and start playback respectively
		if (action) {
			void* consMemory = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(ConsequenceBeginPlayback));

			if (consMemory) {
				ConsequenceBeginPlayback* newConsequence = new (consMemory) ConsequenceBeginPlayback();
				action->addConsequence(newConsequence);
			}
		}

		setupPlaybackUsingInternalClock(0,
		                                false); // Send 0 for buttonPressLatency - cos we know that another
		                                        // tempoless record is not about to begin, cos we just finished one
	}
}

static const uint32_t noteRecordingUIModes[] = {UI_MODE_HORIZONTAL_ZOOM, UI_MODE_HORIZONTAL_SCROLL, UI_MODE_AUDITIONING,
                                                UI_MODE_RECORD_COUNT_IN, 0};

bool PlaybackHandler::shouldRecordNotesNow() {
	return (isEitherClockActive() && recording != RecordingMode::OFF && isUIModeWithinRange(noteRecordingUIModes)
	        && (!playbackHandler.ticksLeftInCountIn
	            || getTimeLeftInCountIn()
	                   <= kLinearRecordingEarlyFirstNoteAllowance) // If doing a count-in, only allow notes to be
	                                                               // recorded up to 100mS early
	);
}

int32_t PlaybackHandler::getTimeLeftInCountIn() {
	uint32_t remainder;
	uint32_t ticks =
	    playbackHandler.ticksLeftInCountIn - playbackHandler.getNumSwungTicksInSinceLastActionedSwungTick(&remainder);
	int32_t timeLeft = ticks * playbackHandler.getTimePerInternalTick() - remainder;
	if (timeLeft < 0) {
		timeLeft = 0;
	}
	return timeLeft;
}

void PlaybackHandler::stopAnyRecording() {
	if (playbackState && recording != RecordingMode::OFF) {
		bool wasRecordingArrangement = (recording == RecordingMode::ARRANGEMENT);
		recording = RecordingMode::OFF;

		setLedStates();
		if (wasRecordingArrangement) {
			view.setModLedStates();
		}
	}
}

void PlaybackHandler::tapTempoButtonPress(bool useNormalTapTempoBehaviour) {
	if (tapTempoNumPresses == 0) {
		tapTempoFirstPressTime = AudioEngine::audioSampleTimer;
	}
	else {
		uint64_t totalTimeBetweenBig = (uint64_t)(uint32_t)(AudioEngine::audioSampleTimer - tapTempoFirstPressTime)
		                               << 32;
		uint64_t timePerQuarterNoteBig = totalTimeBetweenBig / tapTempoNumPresses;

		int16_t magnitudeChange = currentSong->insideWorldTickMagnitude + 3;

		if (magnitudeChange >= 0) {
			timePerQuarterNoteBig >>= magnitudeChange;
		}
		else {
			timePerQuarterNoteBig <<= (-magnitudeChange);
		}
		// timePerQuarterNote no longer represents quarter notes, but 3-ticks's

		if (useNormalTapTempoBehaviour || (tapTempoNumPresses > 2)) {
			actionLogger.closeAction(ActionType::TEMPO_CHANGE); // Don't add to previous action
			currentSong->setTimePerTimerTick(timePerQuarterNoteBig / 3,
			                                 true); // Put the fraction in the middle; it's more likely to be
			                                        // accurate since we've been rounding down
			actionLogger.closeAction(ActionType::TEMPO_CHANGE); // Don't allow next action to add to this one

			commandDisplayTempo();
		}
	}
	tapTempoNumPresses++;

	indicator_leds::blinkLed(IndicatorLED::TAP_TEMPO, 255, 1);

	uiTimerManager.setTimer(TimerName::TAP_TEMPO_SWITCH_OFF, 1100);
}

// Returns whether the message has been used up by a command
bool PlaybackHandler::tryGlobalMIDICommands(MIDICable& cable, int32_t channel, int32_t note) {

	bool foundAnything = false;

	for (int32_t c = 0; c < kNumGlobalMIDICommands; c++) {
		GlobalMIDICommand command = static_cast<GlobalMIDICommand>(c);

		if (midiEngine.globalMIDICommands[c].equalsChannelOrZone(&cable, channel)
		    && command == GlobalMIDICommand::TRANSPOSE) {
			foundAnything = true;
			MIDITranspose::doTranspose(true, note);
		}

		else if (midiEngine.globalMIDICommands[c].equalsNoteOrCC(&cable, channel, note)) {
			switch (command) {
			case GlobalMIDICommand::PLAYBACK_RESTART:
				if (recording != RecordingMode::ARRANGEMENT) {
					forceResetPlayPos(currentSong, true);
				}
				break;

			case GlobalMIDICommand::PLAY:
				playButtonPressed(kMIDIKeyInputLatency);
				break;

			case GlobalMIDICommand::RECORD:
				recordButtonPressed();
				break;

			case GlobalMIDICommand::LOOP:
			case GlobalMIDICommand::LOOP_CONTINUOUS_LAYERING:
				tryLoopCommand(command);
				break;

			case GlobalMIDICommand::LOOP_HOLD:
				// Hold to Loop is withheld 2026-10-25: a Loop (hold) command learned by an earlier build does
				// nothing. To bring it back, call loopHoldPress() here and re-list it in the MIDI commands menu.
				break;

			case GlobalMIDICommand::REDO:
			case GlobalMIDICommand::UNDO:
				if (actionLogger.allowedToDoReversion()) {
					// We're going to "pend" it rather than do it right now in any case.
					// Firstly, we don't want to do it while we may be in some card access routine - e.g. by a
					// SampleRecorder. Secondly, reversion can take a lot of time, and may want to call the audio
					// routine - which is locked cos we're in it!
					pendingGlobalMIDICommand = command;
					pendingGlobalMIDICommandNumClustersWritten = 0;
				}
				break;

			case GlobalMIDICommand::FILL:
				currentSong->changeFillMode(true);
				break;

			case GlobalMIDICommand::NEXT_SONG:
				currentSong->loadNextSong();
				break;

			case GlobalMIDICommand::SHIFT:
				Buttons::commandToggleShift(true);
				indicator_leds::setLedState(indicator_leds::LED::SHIFT, Buttons::isShiftButtonPressed());
				break;

			case GlobalMIDICommand::MORPH_CAPTURE:
				// Momentary, and like DICE with no note-off half: a capture is an instant, not a
				// state you hold. Nothing in tryGlobalMIDICommandsOff answers for this one.
				// Review MIO-4: pended like UNDO/REDO - a capture walks the whole song and allocates, and MIDI is
				// read inside card routines and song swaps. slowRoutine() runs it once the card is free.
				pendingMorphCapture = true;
				break;

			case GlobalMIDICommand::TEMP_HOLD:
				// The held half of Temp Hold, for a footswitch. Unlike SHIFT above it, this engages
				// only the hold: the SHIFT modifier itself stays off, so a pad press while the
				// switch is down still does its ordinary job rather than its shifted one. That is
				// the whole reason this is its own command instead of "learn a switch to SHIFT",
				// which already works and already brings the rest of SHIFT with it.
				deluge::modulation::temp_hold::tempHold.midiEngage(true);
				break;

			case GlobalMIDICommand::DICE:
				// Momentary, and deliberately with no note-off half: a roll is an instant, not a
				// state you hold. Nothing in tryGlobalMIDICommandsOff answers for this one.
				pendingDiceRoll = true; // review MIO-4: run from slowRoutine(), like MORPH_CAPTURE above
				break;

			// case GlobalMIDICommand::TAP:
			default:
				if (getCurrentUI() == getRootUI()) {
					if (currentUIMode == UI_MODE_NONE) {
						tapTempoButtonPress(true);
					}
				}
				break;
			}

			foundAnything = true;
		}
	}

	return foundAnything;
}

void PlaybackHandler::tryLoopCommand(GlobalMIDICommand command) {
	if (actionLogger.allowedToDoReversion()
	    // Not quite sure if this describes exactly what we want but it'll do...
	    || currentUIMode == UI_MODE_RECORD_COUNT_IN) {
		OverDubType overdubNature =
		    (command == GlobalMIDICommand::LOOP) ? OverDubType::Normal : OverDubType::ContinuousLayering;
		loopCommand(overdubNature);
	}
}

namespace {
// Set by a hold-to-loop press that left a loop recording, counting in or about to start. Only then does the
// release have anything of its own to end.
bool loopHoldEngaged = false;

/// Is a loop being made right now that a hold-to-loop release should end: counting in, recording tempoless,
/// waiting to start as an overdub, or recording into a clip that has not already been told to stop.
bool loopHoldHasSomethingToEnd() {
	if (!playbackHandler.playbackState) {
		return false;
	}
	if (playbackHandler.ticksLeftInCountIn) {
		return true;
	}
	if (currentPlaybackMode != &session || playbackHandler.recording == RecordingMode::ARRANGEMENT) {
		return false;
	}
	if (!playbackHandler.isEitherClockActive()) {
		return true; // Tempoless recording: the first loop, whose length is the hold.
	}
	for (int32_t c = 0; c < currentSong->sessionClips.getNumElements(); c++) {
		Clip* clip = currentSong->sessionClips.getClipAtIndex(c);
		if (clip->isPendingOverdub) {
			return true;
		}
		if (clip->armState == ArmState::OFF && clip->getCurrentlyRecordingLinearly()) {
			return true;
		}
	}
	return false;
}
} // namespace

void PlaybackHandler::loopHoldPress() {
	// A press while a loop is already being made is the stock second press: it ends that loop, and the release
	// that follows has nothing of its own to end.
	bool wasMakingALoop = loopHoldHasSomethingToEnd();
	loopHoldEngaged = false;
	tryLoopCommand(GlobalMIDICommand::LOOP);
	if (!wasMakingALoop) {
		loopHoldEngaged = loopHoldHasSomethingToEnd();
	}
}

void PlaybackHandler::loopHoldRelease() {
	if (!loopHoldEngaged) {
		return;
	}
	loopHoldEngaged = false;
	// Only ever ends things. If the loop already stopped some other way, a LOOP press here would start a new one.
	if (loopHoldHasSomethingToEnd()) {
		tryLoopCommand(GlobalMIDICommand::LOOP);
	}
}

// Returns whether the message has been used up by a note-off command
bool PlaybackHandler::tryGlobalMIDICommandsOff(MIDICable& cable, int32_t channel, int32_t note) {

	bool foundAnything = false;

	if (midiEngine.globalMIDICommands[util::to_underlying(GlobalMIDICommand::TRANSPOSE)].equalsChannelOrZone(&cable,
	                                                                                                         channel)) {
		MIDITranspose::doTranspose(false, note);
		foundAnything = true;
	}
	// Check for FILL command at index [8]
	else if (midiEngine.globalMIDICommands[util::to_underlying(GlobalMIDICommand::FILL)].equalsNoteOrCC(&cable, channel,
	                                                                                                    note)) {
		currentSong->changeFillMode(false);
		foundAnything = true;
	}
	else if (midiEngine.globalMIDICommands[util::to_underlying(GlobalMIDICommand::TEMP_HOLD)].equalsNoteOrCC(
	             &cable, channel, note)) {
		// The release half. Putting the values back is the whole point of the feature, so this has
		// to answer every time - a footswitch whose release went missing would leave the hold open
		// with nothing left to close it.
		deluge::modulation::temp_hold::tempHold.midiEngage(false);
		foundAnything = true;
	}
	else if (midiEngine.globalMIDICommands[util::to_underlying(GlobalMIDICommand::LOOP_HOLD)].equalsNoteOrCC(
	             &cable, channel, note)) {
		loopHoldRelease();
		foundAnything = true;
	}
	else if (midiEngine.globalMIDICommands[util::to_underlying(GlobalMIDICommand::SHIFT)].equalsNoteOrCC(
	             &cable, channel, note)) {
		Buttons::commandToggleShift(false);
		indicator_leds::setLedState(indicator_leds::LED::SHIFT, Buttons::isShiftButtonPressed());
		foundAnything = true;
	}

	return foundAnything;
}

void PlaybackHandler::programChangeReceived(MIDICable& cable, int32_t channel, int32_t program) {
	// If user assigning MIDI commands, do that
	if (currentUIMode == UI_MODE_MIDI_LEARN) {
		if (getCurrentUI()->pcReceivedForMidiLearn(cable, channel, program)) {}
		else {
			view.pcReceivedForMIDILearn(cable, channel, program);
		}
	}
	else {
		// we build ontop of the CC hack
		offerNoteToLearnedThings(cable, true, channel + IS_A_PC, program);
	}
}
bool PlaybackHandler::offerNoteToLearnedThings(MIDICable& cable, bool on, int32_t channel, int32_t note) {

	// Otherwise, enact the relevant MIDI command, if it can be found

	bool foundAnything = false;

	// Check global function commands - Off variant checks note off for momentary commands
	if (on) {
		foundAnything = tryGlobalMIDICommands(cable, channel, note);
	}
	else {
		foundAnything = tryGlobalMIDICommandsOff(cable, channel, note);
	}

	// Go through all sections
	for (int32_t s = 0; s < kMaxNumSections; s++) {
		if (currentSong->sections[s].launchMIDICommand.equalsNoteOrCC(&cable, channel, note)) {
			if (on) {
				if (arrangement.hasPlaybackActive()) {
					switchToSession();
				}
				session.armSection(s, kMIDIKeyInputLatency);
			}
			foundAnything = true;
		}
	}

	// Go through all Clips in session only
	for (int32_t c = currentSong->sessionClips.getNumElements() - 1; c >= 0; c--) {
		Clip* clip = currentSong->sessionClips.getClipAtIndex(c);

		// Mute action on Clip?
		if (clip->muteMIDICommand.equalsNoteOrCC(&cable, channel, note)) {
			if (on) {

				if (arrangement.hasPlaybackActive()) {
					switchToSession();
				}

				// Beware - calling this might insert or delete a Clip!
				session.toggleClipStatus(clip, &c, Buttons::isShiftButtonPressed(), kMIDIKeyInputLatency);

				// use root UI in case this is called from performance view
				sessionView.requestRendering(getRootUI(), 0, 0xFFFFFFFF);
			}
			foundAnything = true;
		}
	}

	return foundAnything;
}

void PlaybackHandler::noteMessageReceived(MIDICable& cable, bool on, int32_t channel, int32_t note, int32_t velocity,
                                          bool* doingMidiThru) {
	// If user assigning/learning MIDI commands, do that
	if (currentUIMode == UI_MODE_MIDI_LEARN && on) {
		// Checks velocity to let note-offs pass through,
		// so no risk of stuck note if they pressed learn while holding a note
		int32_t channelOrZone = cable.ports[MIDI_DIRECTION_INPUT_TO_DELUGE].channelToZone(channel);

		if (getCurrentUI()->noteOnReceivedForMidiLearn(cable, channelOrZone, note, velocity)) {}
		else {
			view.noteOnReceivedForMidiLearn(cable, channelOrZone, note, velocity);
		}
		return;
	}

	// Otherwise, enact the relevant MIDI command, if it can be found

	if (offerNoteToLearnedThings(cable, on, channel, note)) {
		return;
	}

	bool shouldRecordNotesNowNow = shouldRecordNotesNow();

	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, currentSong);

	// See if note message received should be processed by midi follow mode
	midiFollow.noteMessageReceived(cable, on, channel, note, velocity, doingMidiThru, shouldRecordNotesNowNow,
	                               modelStack);

	// Go through all Instruments...
	for (Output* thisOutput = currentSong->firstOutput; thisOutput; thisOutput = thisOutput->next) {

		// Only send if not muted - but let note-offs through always, for safety
		if (!on || currentSong->isOutputActiveInArrangement(thisOutput)) {

			ModelStackWithTimelineCounter* modelStackWithTimelineCounter =
			    modelStack->addTimelineCounter(thisOutput->getActiveClip());
			// Output is a MIDI instrument, kit, or melodic instrument
			// Midi instruments will hand control to NonAudioInstrument which inherits from melodic
			thisOutput->offerReceivedNote(modelStackWithTimelineCounter, cable, on, channel, note, velocity,
			                              shouldRecordNotesNowNow
			                                  && currentSong->isOutputActiveInArrangement(
			                                      thisOutput), // Definitely don't record if muted in arrangement
			                              doingMidiThru);
		}
	}
}

void PlaybackHandler::expectEvent() {
	if (!currentlyActioningSwungTickOrResettingPlayPos && isEitherClockActive()) {
		int32_t newSwungTicksTilNextEvent = getNumSwungTicksInSinceLastActionedSwungTick() + 1;
		if (newSwungTicksTilNextEvent < swungTicksTilNextEvent) {
			swungTicksTilNextEvent = newSwungTicksTilNextEvent;
			scheduleSwungTick();
		}
	}
}

bool PlaybackHandler::subModeAllowsRecording() {
	return (currentUIMode == UI_MODE_NONE || currentUIMode == UI_MODE_HORIZONTAL_ZOOM
	        || currentUIMode == UI_MODE_HORIZONTAL_SCROLL);
}

bool PlaybackHandler::isCurrentlyRecording() {
	return (playbackState && recording != RecordingMode::OFF);
}

void PlaybackHandler::switchToArrangement() {
	currentPlaybackMode = &arrangement;
	stopOutputRecordingAtLoopEnd = false;
	session.endPlayback();
	arrangement.setupPlayback();
	arrangement.resetPlayPos(arrangementPosToStartAtOnSwitch);
	arrangerView.reassessWhetherDoingAutoScroll();
	if (display->haveOLED()) {
		if (!isUIModeActive(UI_MODE_CLIP_PRESSED_IN_SONG_VIEW)
		    && !isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW_AUDITION)) {
			renderUIsForOled();
		}
	}
	else {
		sessionView.redrawNumericDisplay();
	}

	if (getCurrentUI() == &sessionView) {
		PadLEDs::reassessGreyout();
	}
}

void PlaybackHandler::switchToSession() {
	if (recording != RecordingMode::OFF) {
		arrangement.endAnyLinearRecording();
	}
	currentPlaybackMode = &session;

	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStackWithThreeMainThings* modelStack = currentSong->setupModelStackWithSongAsTimelineCounter(modelStackMemory);

	currentSong->paramManager.expectNoFurtherTicks(modelStack);

	session.setupPlayback();
	stopOutputRecordingAtLoopEnd = false;

	if (getCurrentUI() == &sessionView) {
		PadLEDs::reassessGreyout();
	}
}

bool dealingWithReceivedMIDIPitchBendRightNow = false;

void PlaybackHandler::pitchBendReceived(MIDICable& cable, uint8_t channel, uint8_t data1, uint8_t data2,
                                        bool* doingMidiThru) {

	bool isMPE = cable.ports[MIDI_DIRECTION_INPUT_TO_DELUGE].isChannelPartOfAnMPEZone(channel);

	if (isMPE) {
		cable.inputChannels[channel].defaultInputMPEValues[0] = (((uint32_t)data1 | ((uint32_t)data2 << 7)) - 8192)
		                                                        << 2;
	}
	else {
		// If the SoundEditor is the active UI, give it first dibs on the message
		if (getCurrentUI() == &soundEditor) {
			if (soundEditor.pitchBendReceived(cable, channel, data1, data2)) {
				return;
			}
		}
	}

	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, currentSong);

	dealingWithReceivedMIDIPitchBendRightNow = true;

	// See if pitch bend received should be processed by midi follow mod
	midiFollow.pitchBendReceived(cable, channel, data1, data2, doingMidiThru, modelStack);

	// Go through all Outputs...
	for (Output* thisOutput = currentSong->firstOutput; thisOutput; thisOutput = thisOutput->next) {

		ModelStackWithTimelineCounter* modelStackWithTimelineCounter =
		    modelStack->addTimelineCounter(thisOutput->getActiveClip());

		bool usedForParam = false;

		if (!isMPE && modelStackWithTimelineCounter->timelineCounterIsSet()) { // Do we still need to check this?
			// See if it's learned to a parameter
			usedForParam = thisOutput->offerReceivedPitchBendToLearnedParams(
			    cable, channel, data1, data2,
			    modelStackWithTimelineCounter); // NOTE: this call may change
			                                    // modelStackWithTimelineCounter->timelineCounter etc!
		}

		if (!usedForParam) {
			thisOutput->offerReceivedPitchBend(modelStackWithTimelineCounter, cable, channel, data1, data2,
			                                   doingMidiThru);
		}
	}

	dealingWithReceivedMIDIPitchBendRightNow = false;
}

namespace {
/// Knob Layer state. lastValue is where each controller knob was last known to be (from what it sent, or
/// what we sent it); only movement from there counts. -1 = not known yet.
MIDICable* knobLayerCable = nullptr;
int16_t knobLayerLastValue[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
int16_t knobLayerLastSent[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
uint32_t knobLayerLastTurned[16] = {};

/// The E16 Elixir scene: CC 20-83 on channel 16 (see menu_item/elixir/elixir.h). What we last sent each knob,
/// when each was last turned, and the layout / names last sent.
namespace elixir_cc = deluge::gui::menu_item::elixir;
int16_t elixirCcLastSent[elixir_cc::kNumCcs];
uint32_t elixirCcLastTurned[elixir_cc::kNumCcs] = {};
uint32_t elixirCcSignature = 0xFFFFFFFFu;
bool elixirNamesDue = true;
void elixirCcForgetSent() {
	for (int16_t& v : elixirCcLastSent) {
		v = -1;
	}
}

/// Knob Layer and Elixir CCs that arrived while the card routine had the floor (fix #11). Every card read yields
/// to the MIDI routine while it waits, including the reads of a preset or song load, when the knobs' target can
/// be half swapped. Stock holds the gold knobs back at those moments (interpretEncoders); these CCs reach the same
/// gold-knob and Elixir code, so they are held back too: the latest value of each knob waits here and is applied
/// by the feedback task, which never runs inside the card routine. -1 = nothing waiting.
int16_t knobLayerDeferred[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
std::array<int16_t, elixir_cc::kNumCcs> elixirCcDeferred = [] {
	std::array<int16_t, elixir_cc::kNumCcs> a{};
	a.fill(-1);
	return a;
}();

/// True while it is not safe to act on a Knob Layer / Elixir CC: inside the card routine, as for the gold knobs.
/// Same exception as stock's gold knobs: while a song loads in the background with the old one still playing
/// (launch armed), the current song is whole and the knobs keep working.
bool knobLayerMustWait() {
	return sdRoutineLock && currentUIMode != UI_MODE_LOADING_SONG_UNESSENTIAL_SAMPLES_ARMED;
}

void elixirCcClearDeferred() {
	elixirCcDeferred.fill(-1);
}

/// A knob's new position: only the movement from where it was last known to be counts.
void knobLayerApply(MIDICable& cable, int32_t index, int32_t value) {
	int16_t& last = knobLayerLastValue[index];
	const int32_t offset = (last < 0) ? 0 : (value - last);
	last = static_cast<int16_t>(value);
	if (offset != 0) {
		if (getCurrentUI() == &soundEditor) {
			soundEditor.knobLayerCC(index, offset, value);
		}
		else {
			view.knobLayerCC(cable, index, index + 1, offset);
		}
	}
}

/// Knob Layer names: the 16 labels and a title, sent to the controller as one SysEx message whenever what the
/// knobs control changes, and when the controller asks (F0 00 21 7B 01 4B 00 F7, sent as it opens its knob page).
/// F0 00 21 7B 01 4B 01, 16 x 4 characters (space-padded), up to 15 title characters, F7.
/// 00 21 7B is Synthstrom's ID; 01 the Deluge; 4B ('K') Knob Layer names; then 00 = request, 01 = the names.
/// Nothing is repeated on a timer: the E16 redraws its header on every SysEx it gets, which flickers.
constexpr int32_t kKnobNamesTitleLength = 15;
constexpr int32_t kKnobNamesHeader = 7;
constexpr int32_t kKnobNamesMaxBytes = kKnobNamesHeader + 16 * 4 + kKnobNamesTitleLength + 1;
uint8_t knobNamesSent[kKnobNamesMaxBytes];
int32_t knobNamesSentLength = 0;
uint32_t knobNamesSignature = 0;
bool knobNamesRequested = false;

uint32_t mixSignature(uint32_t h, uintptr_t v) {
	return (h ^ static_cast<uint32_t>(v)) * 16777619u;
}

void knobLayerSendNames(bool inMenu) {
	// What each knob controls - a menu setting, or a param's name - plus whose knobs they are.
	uint32_t signature = 2166136261u;
	signature = mixSignature(signature, inMenu ? 1 : 2);
	signature = mixSignature(
	    signature, inMenu ? reinterpret_cast<uintptr_t>(soundEditor.getCurrentMenuItem())
	                      : reinterpret_cast<uintptr_t>(view.activeModControllableModelStack.modControllable));
	signature = mixSignature(signature, reinterpret_cast<uintptr_t>(getCurrentOutput()));
	for (int32_t i = 0; i < 16; i++) {
		signature = mixSignature(signature, inMenu ? reinterpret_cast<uintptr_t>(soundEditor.knobLayerTarget(i))
		                                           : reinterpret_cast<uintptr_t>(view.knobLayerName(i)));
	}
	const bool changed = signature != knobNamesSignature;
	const bool due = knobNamesRequested;
	if (!changed && !due) {
		return;
	}
	knobNamesSignature = signature;
	knobNamesRequested = false;

	uint8_t message[kKnobNamesMaxBytes] = {0xF0, 0x00, 0x21, 0x7B, 0x01, 0x4B, 0x01};
	int32_t length = kKnobNamesHeader;
	namespace kl = deluge::gui::knob_layer;
	for (int32_t i = 0; i < 16; i++) {
		char label[kl::kLabelLength + 1];
		if (inMenu) {
			kl::labelFromMenuItem(soundEditor.knobLayerTarget(i), label);
			// The LFO / envelope grids: its number, then three letters of the setting ("1SHA", "3ATK").
			const int32_t row = soundEditor.knobLayerRow(i);
			if (row > 0 && label[0] != '\0') {
				label[3] = label[2];
				label[2] = label[1];
				label[1] = label[0];
				label[0] = static_cast<char>('0' + row);
				label[kl::kLabelLength] = '\0';
				if (label[1] == '\0') {
					label[2] = label[3] = '\0';
				}
				else if (label[2] == '\0') {
					label[3] = '\0';
				}
			}
		}
		else {
			kl::labelFromName(view.knobLayerName(i), label);
		}
		bool ended = false;
		for (int32_t c = 0; c < kl::kLabelLength; c++) {
			ended = ended || label[c] == '\0';
			const char ch = ended ? ' ' : label[c];
			message[length++] = (ch >= 0x20 && ch <= 0x7E) ? static_cast<uint8_t>(ch) : '?';
		}
	}
	char title[kKnobNamesTitleLength + 1] = "";
	if (inMenu && soundEditor.knobLayerTitle() != nullptr) {
		std::strncpy(title, soundEditor.knobLayerTitle(), kKnobNamesTitleLength);
		title[kKnobNamesTitleLength] = '\0';
	}
	else if (inMenu) {
		MenuItem* current = soundEditor.getCurrentMenuItem();
		if (current != nullptr) {
			const std::string_view t = current->getTitle();
			const size_t n = std::min(t.size(), static_cast<size_t>(kKnobNamesTitleLength));
			std::memcpy(title, t.data(), n);
			title[n] = '\0';
		}
	}
	else {
		view.knobLayerTitle(title, sizeof(title));
	}
	for (int32_t c = 0; title[c] != '\0' && c < kKnobNamesTitleLength; c++) {
		const char ch = title[c];
		message[length++] = (ch >= 0x20 && ch <= 0x7E) ? static_cast<uint8_t>(ch) : '?';
	}
	message[length++] = 0xF7;

	if (!due && length == knobNamesSentLength && std::memcmp(message, knobNamesSent, length) == 0) {
		return; // a different job with the same names: nothing new to show
	}
	knobLayerCable->sendSysex(message, length);
	std::memcpy(knobNamesSent, message, length);
	knobNamesSentLength = length;
}
} // namespace

void PlaybackHandler::knobLayerFeedbackRoutine() {
	if (knobLayerCable == nullptr || !runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::KnobLayer)) {
		// Switched off: nothing held back from the card routine may land later.
		for (int16_t& v : knobLayerDeferred) {
			v = -1;
		}
		elixirCcClearDeferred();
		return;
	}

	// Turns that came in during the card routine (fix #11). This task never runs inside it, so the preset or song
	// that was loading has finished swapping in; they land on whatever the knobs point at now, as stock's held-back
	// gold-knob turns do.
	for (int32_t i = 0; i < 16; i++) {
		const int16_t v = knobLayerDeferred[i];
		if (v >= 0) {
			knobLayerDeferred[i] = -1;
			knobLayerApply(*knobLayerCable, i, v);
		}
	}
	for (int32_t i = 0; i < elixir_cc::kNumCcs; i++) {
		const int16_t v = elixirCcDeferred[i];
		if (v >= 0) {
			elixirCcDeferred[i] = -1;
			elixir_cc::ccReceived(elixir_cc::kCcFirst + i, v);
		}
	}

	const bool inMenu = (getCurrentUI() == &soundEditor);
	if (!inMenu && getCurrentUI() != getRootUI()) {
		return; // a browser, a popup UI... - nothing for the knobs
	}
	for (int32_t i = 0; i < 16; i++) {
		// Leave a knob alone while it's being turned, so the two don't fight; it gets its value once it stops.
		if (AudioEngine::audioSampleTimer - knobLayerLastTurned[i] < static_cast<uint32_t>(kSampleRate / 6)) {
			continue;
		}
		const int32_t v = inMenu ? soundEditor.knobLayerValue(i) : view.knobLayerValue(i);
		if (v < 0 || v == knobLayerLastSent[i]) {
			continue;
		}
		knobLayerCable->sendCC(15, i + 1, v);
		knobLayerLastSent[i] = static_cast<int16_t>(v);
		knobLayerLastValue[i] = static_cast<int16_t>(v); // the controller's knob now sits here
	}
	knobLayerSendNames(inMenu);

	// The Elixir scene: every knob's value, sent when it changes; and, when the layout changes (another row,
	// another drum type, another FX type) or the E16 asks, every value again and the knobs' names, a page at a time.
	int16_t values[elixir_cc::kNumCcs];
	char names[elixir_cc::kNumCcs][4];
	const uint32_t signature = elixir_cc::ccValues(values, names);
	if (signature != elixirCcSignature) {
		elixirCcSignature = signature;
		elixirCcForgetSent();
		elixirNamesDue = true;
	}
	for (int32_t i = 0; i < elixir_cc::kNumCcs; i++) {
		if (AudioEngine::audioSampleTimer - elixirCcLastTurned[i] < static_cast<uint32_t>(kSampleRate / 6)) {
			continue;
		}
		if (values[i] < 0 || values[i] == elixirCcLastSent[i]) {
			continue;
		}
		knobLayerCable->sendCC(15, elixir_cc::kCcFirst + i, values[i]);
		elixirCcLastSent[i] = values[i];
	}
	if (elixirNamesDue) {
		elixirNamesDue = false;
		// F0 00 21 7B 01 4B 04, page, 16 x 4 characters, F7
		for (int32_t page = 0; page < elixir_cc::kNumCcs / 16; page++) {
			uint8_t message[8 + 16 * 4 + 1];
			const uint8_t header[] = {0xF0, 0x00, 0x21, 0x7B, 0x01, 0x4B, 0x04, static_cast<uint8_t>(page)};
			std::memcpy(message, header, sizeof(header));
			for (int32_t k = 0; k < 16; k++) {
				for (int32_t c = 0; c < 4; c++) {
					const char ch = names[page * 16 + k][c];
					message[8 + k * 4 + c] = static_cast<uint8_t>((ch >= 32 && ch < 127) ? ch : ' ');
				}
			}
			message[sizeof(message) - 1] = 0xF7;
			knobLayerCable->sendSysex(message, sizeof(message));
		}
	}
}

void PlaybackHandler::knobLayerNamesRequested(MIDICable& cable) {
	if (!runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::KnobLayer)) {
		return;
	}
	knobLayerCable = &cable;
	knobNamesRequested = true; // the next feedback tick sends them
	elixirCcForgetSent();      // and the Elixir scene's values and names
	elixirNamesDue = true;
}

void PlaybackHandler::midiCCReceived(MIDICable& cable, uint8_t channel, uint8_t ccNumber, uint8_t value,
                                     bool* doingMidiThru) {
	// true only if it's an MPE member channel, and therefore only used for per note expression
	bool isMPE = cable.ports[MIDI_DIRECTION_INPUT_TO_DELUGE].isChannelPartOfAnMPEZone(channel);

	if (isMPE) {
		cable.inputChannels[channel].defaultInputMPEValues[1] = (value - 64) << 9;
	}
	else {
		int32_t channelOrZone = cable.ports[MIDI_DIRECTION_INPUT_TO_DELUGE].channelToZone(channel);
		// Knob Layer: CC 1-16 on channel 16 are sixteen knobs that follow what you are doing - the open menu's
		// settings, or else the sixteen gold-knob positions. They go nowhere else while the switch is on.
		if (channel == 15 && ccNumber >= 1 && ccNumber <= 16
		    && runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::KnobLayer)) {
			// Only how far each knob moved counts, never where it is, so nothing jumps to the controller's
			// position. The first message from a knob just marks where it starts.
			knobLayerCable = &cable;
			knobLayerLastTurned[ccNumber - 1] = AudioEngine::audioSampleTimer;
			knobLayerLastSent[ccNumber - 1] = -1; // send the result back once the knob stops
			if (knobLayerMustWait()) {
				// Inside the card routine (a preset or song may be half loaded): keep the newest position; the
				// feedback task applies it once the card routine is done. The baseline isn't moved, so the whole
				// turn still counts then.
				knobLayerDeferred[ccNumber - 1] = value;
				return;
			}
			knobLayerDeferred[ccNumber - 1] = -1; // this message carries the whole turn from the old baseline
			knobLayerApply(cable, ccNumber - 1, value);
			return;
		}
		// The E16 Elixir scene: CC 20-83 on channel 16 set Elixir settings (absolute). They go nowhere else while
		// the Knob Layer switch is on.
		if (channel == 15 && ccNumber >= elixir_cc::kCcFirst && ccNumber < elixir_cc::kCcFirst + elixir_cc::kNumCcs
		    && runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::KnobLayer)) {
			knobLayerCable = &cable;
			elixirCcLastTurned[ccNumber - elixir_cc::kCcFirst] = AudioEngine::audioSampleTimer;
			elixirCcLastSent[ccNumber - elixir_cc::kCcFirst] = -1; // send the result back once the knob stops
			if (knobLayerMustWait()) {
				// Absolute value: the newest one waits for the feedback task (see knobLayerDeferred).
				elixirCcDeferred[ccNumber - elixir_cc::kCcFirst] = value;
				return;
			}
			elixirCcDeferred[ccNumber - elixir_cc::kCcFirst] = -1;
			elixir_cc::ccReceived(ccNumber, value);
			return;
		}
		// If the SoundEditor is the active UI, give it first dibs on the message
		if (getCurrentUI() == &soundEditor && soundEditor.midiCCReceived(cable, channelOrZone, ccNumber, value)) {
			return;
		}
		// then midi learn is second priority
		else if (currentUIMode == UI_MODE_MIDI_LEARN) {
			view.ccReceivedForMIDILearn(cable, channelOrZone, ccNumber, value);
			// we don't want this learn to immediately trigger the thing it was learnt to so just return
			return;
		}
		// check if it was learned to on/off commands (loop, drums, section launch etc.)
		else if (offerNoteToLearnedThings(cable, value > 0, channelOrZone + IS_A_CC, ccNumber)) {
			return;
		}
	}

	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, currentSong);

	// See if midi cc received should be processed by midi follow mode
	midiFollow.midiCCReceived(cable, channel, ccNumber, value, doingMidiThru, modelStack);

	// See if midi cc received has been learned to a song param
	ModelStackWithThreeMainThings* modelStackWithThreeMainThings =
	    currentSong->setupModelStackWithSongAsTimelineCounter(modelStackMemory);
	if (modelStackWithThreeMainThings) {
		ModControllableAudio* modControllable = (ModControllableAudio*)modelStackWithThreeMainThings->modControllable;
		if (modControllable) {
			modControllable->offerReceivedCCToLearnedParamsForSong(cable, channel, ccNumber, value,
			                                                       modelStackWithThreeMainThings);
		}
	}

	// Go through all Outputs...
	for (Output* thisOutput = currentSong->firstOutput; thisOutput; thisOutput = thisOutput->next) {

		// If it has an activeClip... (Hmm, interesting, we don't allow MIDI control of params when no activeClip?
		// Yeah this checks out, as the various offerReceivedCCToLearnedParams()'s require a timelineCounter, but
		// this seems restrictive for the user...)
		if (thisOutput->getActiveClip()) {

			ModelStackWithTimelineCounter* modelStackWithTimelineCounter =
			    modelStack->addTimelineCounter(thisOutput->getActiveClip());

			if (!isMPE) {
				// See if it's learned to a parameter
				// NOTE: this call may change modelStackWithTimelineCounter->timelineCounter etc!
				thisOutput->offerReceivedCCToLearnedParams(cable, channel, ccNumber, value,
				                                           modelStackWithTimelineCounter);
			}

			thisOutput->offerReceivedCC(modelStackWithTimelineCounter, cable, channel, ccNumber, value, doingMidiThru);
		}
	}
}

// noteCode -1 means channel-wide, including for MPE input (which then means it could still then just apply to one
// note).
void PlaybackHandler::aftertouchReceived(MIDICable& cable, int32_t channel, int32_t value, int32_t noteCode,
                                         bool* doingMidiThru) {

	bool isMPE = (noteCode == -1 && cable.ports[MIDI_DIRECTION_INPUT_TO_DELUGE].isChannelPartOfAnMPEZone(channel));

	if (isMPE) {
		cable.inputChannels[channel].defaultInputMPEValues[2] = value << 8;
	}

	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, currentSong);

	// See if aftertouch received should be processed by midi follow mode
	midiFollow.aftertouchReceived(cable, channel, value, noteCode, doingMidiThru, modelStack);

	// Go through all Instruments...
	for (Output* thisOutput = currentSong->firstOutput; thisOutput; thisOutput = thisOutput->next) {

		ModelStackWithTimelineCounter* modelStackWithTimelineCounter =
		    modelStack->addTimelineCounter(thisOutput->getActiveClip());

		thisOutput->offerReceivedAftertouch(modelStackWithTimelineCounter, cable, channel, value, noteCode,
		                                    doingMidiThru);
	}
}

int32_t PlaybackHandler::getActualArrangementRecordPos() {
	return getActualSwungTickCount() + arrangement.playbackStartedAtPos;
}

int32_t PlaybackHandler::getArrangementRecordPosAtLastActionedSwungTick() {
	return lastSwungTickActioned + arrangement.playbackStartedAtPos;
}

// Warning - this might get called during card routine!
void PlaybackHandler::loopCommand(OverDubType overdubNature) {
	bool anyGotArmedToStop;
	bool mustEndTempolessRecordingAfter = false;

	// If not playing yet, start
	if (!playbackState) {
		if (recording == RecordingMode::OFF) {
			recording = RecordingMode::NORMAL;
		}
		playButtonPressed(kMIDIKeyInputLatency);
	}

	// Or, if doing count-in, stop that and playback altogether
	else if (ticksLeftInCountIn) {
		endPlayback();

probablyExitRecordMode:
		// Exit RECORD mode, as indicated on LED
		if (playbackHandler.recording == RecordingMode::NORMAL) {
			playbackHandler.recording = RecordingMode::OFF;
			playbackHandler.setLedStates();
		}
	}

	// Or if in arranger, do nothing
	else if (currentPlaybackMode == &arrangement) {}

	// Or if recording from session to arrangement, we're not allowed to do any loopy stuff during that
	else if (playbackHandler.recording == RecordingMode::ARRANGEMENT) {}

	// Or if tempoless recording, close that
	else if (!isEitherClockActive()) {

		mustEndTempolessRecordingAfter = true;

		// And if LAYERING command, make an overdub too
		if (overdubNature == OverDubType::ContinuousLayering) {
			goto doCreateNextOverdub;
		}
	}

	// If pending overdubs already exist, then delete those.
	else if (currentSong->deletePendingOverdubs()) {
		// TODO: this traverses all Clips. So does further down. This could be combined
		session.launchSchedulingMightNeedCancelling();
		// use root UI in case this is called from performance view
		sessionView.requestRendering(getRootUI());

		goto probablyExitRecordMode;
	}

	else {

		// If any Clips are currently already recording, arm them to stop
		anyGotArmedToStop = false;

		// For each Clip in session
		for (int32_t c = currentSong->sessionClips.getNumElements() - 1; c >= 0; c--) {
			Clip* clip = currentSong->sessionClips.getClipAtIndex(c);
			if (clip->armState == ArmState::OFF && clip->getCurrentlyRecordingLinearly()) {
				anyGotArmedToStop = true;
				session.toggleClipStatus(clip, &c, false, kMIDIKeyInputLatency);
			}
		}

		// Or if none were recording, or if it was the LAYERING command, then create a new overdub (potentially in
		// addition to having armed the old one to stop
		if (!anyGotArmedToStop || overdubNature == OverDubType::ContinuousLayering) {

doCreateNextOverdub:

			Clip* clipToCreateOverdubFrom = nullptr;
			int32_t clipIndexToCreateOverdubFrom;

			// If we're holding down a Clip in Session View, prioritize that
			if (getRootUI() == &sessionView && currentUIMode == UI_MODE_CLIP_PRESSED_IN_SONG_VIEW) {
				clipToCreateOverdubFrom = sessionView.getClipForLayout();
				clipIndexToCreateOverdubFrom = sessionView.getClipIndexForLayout();
				sessionView.performActionOnPadRelease = false;
			}

			// Otherwise, prioritize the currentClip - so long as it's not arrangement-only
			else if (getCurrentClip() && !getCurrentClip()->isArrangementOnlyClip()) {
				clipToCreateOverdubFrom = getCurrentClip();
				clipIndexToCreateOverdubFrom = currentSong->sessionClips.getIndexForClip(clipToCreateOverdubFrom);
			}

			// If we've decided which Clip to create overdub from...
			if (clipToCreateOverdubFrom) {

				// So long as it's got an input source...
				if (clipToCreateOverdubFrom->type != ClipType::AUDIO
				    || ((AudioOutput*)clipToCreateOverdubFrom->output)->inputChannel > AudioInputChannel::NONE) {

					// If that Clip wasn't armed to record linearly...
					if (!clipToCreateOverdubFrom->armedForRecording) {

						// Ron's suggestion - just exit out of record mode.
						if (recording != RecordingMode::OFF) {
							recording = RecordingMode::OFF;
						}

						// Or if we weren't in record mode... heck, who knows, maybe just switch it back on?
						else {
							recording = RecordingMode::NORMAL;
						}
						setLedStates();
					}

					// Or if that Clip was armed to record linearly...
					else {
						// ensure that audio clips will clone outputs to layer continuously
						if (overdubNature == OverDubType::ContinuousLayering) {
							clipToCreateOverdubFrom->overdubsShouldCloneOutput = true;
						}

						if (recording == RecordingMode::OFF) {
							recording = RecordingMode::NORMAL;
							setLedStates();
						}

						Clip* overdub = currentSong->createPendingNextOverdubBelowClip(
						    clipToCreateOverdubFrom, clipIndexToCreateOverdubFrom, overdubNature);
						if (overdub) {
							session.scheduleOverdubToStartRecording(overdub, clipToCreateOverdubFrom);
						}
					}
				}
				else {
					display->displayPopup(
					    deluge::l10n::get(deluge::l10n::String::STRING_FOR_AUDIO_TRACK_HAS_NO_INPUT_CHANNEL));
				}
			}
			else {
				display->displayPopup(
				    deluge::l10n::get(deluge::l10n::String::STRING_FOR_CREATE_OVERDUB_FROM_WHICH_CLIP));
			}
		}
	}

	if (mustEndTempolessRecordingAfter) {
		bool shouldExitRecordMode = (overdubNature != OverDubType::ContinuousLayering);
		finishTempolessRecording(true, kMIDIKeyInputLatency, shouldExitRecordMode);
	}
}
