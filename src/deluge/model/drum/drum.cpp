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

#include "model/drum/drum.h"

#include "definitions_cxx.hpp"
#include "gui/views/instrument_clip_view.h"
#include "gui/views/view.h"
#include "hid/display/display.h"
#include "memory/general_memory_allocator.h"
#include "model/clip/instrument_clip.h"
#include "model/note/note_row.h"
#include "modulation/arpeggiator.h"
#include "modulation/params/param_set.h"
#include "storage/storage_manager.h"
#include "util/functions.h"
#include <string.h>

Drum::Drum(DrumType newType) : type(newType), arpeggiator(), arpSettings() {
	next = nullptr;

	earlyNoteVelocity = 0;
	earlyNoteStillActive = false;

	auditioned = false;
	lastMIDIChannelAuditioned = MIDI_CHANNEL_NONE;

	kit = nullptr;

	memset(lastExpressionInputsReceived, 0, sizeof(lastExpressionInputsReceived));
}

bool Drum::runMidiFxOnNoteEvent(ArpReturnInstruction& instruction) {
	if (midiFx.isEmpty()) {
		return true;
	}
	deluge::modulation::midi_fx::MidiFxContext context{.settings = &midiFxSettings,
	                                                   .arpIsOn = !ArpeggiatorBase::arpIsOff(&arpSettings)};
	return midiFx.onNoteEvent(context, instruction);
}

void Drum::flushMidiFx() {
	if (midiFx.isEmpty()) {
		return;
	}
	// Deliberately not gated on settings->enabled: switching the effect off is itself one of the
	// paths that must flush.
	deluge::modulation::midi_fx::MidiFxContext context{.settings = &midiFxSettings,
	                                                   .arpIsOn = !ArpeggiatorBase::arpIsOff(&arpSettings)};

	// Bounded loop over fresh instructions - four note-offs each. Same reasoning as
	// MelodicInstrument::flushMidiFx.
	constexpr int32_t kMaxFlushPasses = 8;
	for (int32_t pass = 0; pass < kMaxFlushPasses; pass++) {
		ArpReturnInstruction instruction;
		const bool moreToDo = midiFx.flush(context, instruction);
		dispatchMidiFxFlushNoteOffs(instruction);
		if (!moreToDo) {
			break;
		}
	}
}

void Drum::writeDrumTagsToFile(Serializer& writer) {
	// Called by subclasses, while the drum's own opening tag is still open, for the shared attributes.
	// Attributes only: a child tag written here would land inside the opening tag (see below).
	writer.writeAttribute("name", drumName.c_str());
}

void Drum::writeDrumChildTagsToFile(Serializer& writer) {
	// Called by subclasses AFTER their opening tag has been ended, for the shared child tags (except
	// for MIDI commands).
	//
	// MIDI FX gets its own tag, matching the melodic side. Until Nov 2026 this was written from
	// writeDrumTagsToFile(), i.e. in the middle of the drum's opening tag, before the drum's own
	// attributes: <midiOutput name="BD" <midiFx ... /> channel="12" note="36">. The XML reader gave up on
	// the tag at that '<', so a reloaded kit row lost every attribute after it - a MIDI row's channel and
	// note, a gate row's channel, a sound row's mode/polyphony/voice priority/transpose/path/max voices -
	// and the MIDI FX settings themselves. XMLDeserializer::readNextAttributeName() reads those files
	// back in full; this is the writer side.
	writer.writeOpeningTagBeginning("midiFx");
	midiFxSettings.writeCommonParamsToFile(writer);
	writer.closeTag();
}

void Drum::writeMIDICommandsToFile(Serializer& writer) {
	midiInput.writeNoteToFile(writer, "midiInput");
	muteMIDICommand.writeNoteToFile(writer, "midiMuteCommand");
}

bool Drum::readDrumTagFromFile(Deserializer& reader, char const* tagName) {
	if (!strcmp(tagName, "name")) {
		reader.readTagOrAttributeValueString(drumName);
		reader.exitTag("name");
	}
	else if (!strcmp(tagName, "midiMuteCommand")) {
		muteMIDICommand.readNoteFromFile(reader);
		reader.exitTag();
	}
	else if (!strcmp(tagName, "midiInput")) {
		midiInput.readNoteFromFile(reader);
		reader.exitTag();
	}
	// A drum saved before MIDI FX existed has no such tag, so the settings keep their defaults,
	// and every effect is neutral at its default.
	else if (!strcmp(tagName, "midiFx")) {
		reader.match('{');
		while (*(tagName = reader.readNextTagOrAttributeName())) {
			if (!midiFxSettings.readCommonTagsFromFile(reader, tagName)) {
				reader.exitTag(tagName);
			}
		}
		reader.match('}'); // End midiFx value object.
		// Close the tag, as for midiInput above. The loop ends on the tag's "/>", which leaves the parser's caller
		// depth one level deeper than the file depth; whatever is read next is then read out of step. The arpeggiator
		// that follows starts with "mode", which current firmware skips without reading its value - and with the depths
		// out of step that skip did nothing, the parser gave up on the file, and a kit loaded only its first row.
		reader.exitTag("midiFx");
		midiFxSettings.finishReading();
	}
	else {
		return false;
	}

	return true;
}

void Drum::recordNoteOnEarly(int32_t velocity, bool noteTailsAllowed) {
	earlyNoteVelocity = velocity;
	earlyNoteStillActive = noteTailsAllowed;
}

void Drum::drumWontBeRenderedForAWhile() { // This is virtual, and gets extended in SoundDrum
	killAllVoices();
}

extern bool expressionValueChangesMustBeDoneSmoothly;

void Drum::getCombinedExpressionInputs(int16_t* combined) {
	for (int32_t i = 0; i < kNumExpressionDimensions; i++) {
		int32_t combinedValue =
		    (int32_t)lastExpressionInputsReceived[0][i] + (int32_t)lastExpressionInputsReceived[1][i];
		combined[i] = lshiftAndSaturate<8>(combinedValue);
	}
}

void Drum::expressionEventPossiblyToRecord(ModelStackWithTimelineCounter* modelStack, int16_t newValue,
                                           int32_t expressionDimension, int32_t level) {

	// Ok we have to first combine the expression inputs that the user might have sent at both MPE/polyphonic/finger
	// level, *and* at channel/instrument level. Yes, we combine these here at the input before the data gets recorded
	// or sounded, because unlike for Instruments, we're a Drum, and all we have is the NoteRow level to store this
	// stuff.
	lastExpressionInputsReceived[level][expressionDimension] = newValue >> 8; // Store value
	int32_t combinedValue =
	    (int32_t)newValue + ((int32_t)lastExpressionInputsReceived[!level][expressionDimension] << 8);
	combinedValue = lshiftAndSaturate<16>(combinedValue);

	expressionValueChangesMustBeDoneSmoothly = true;

	// If recording, we send the new value to the AutoParam, which will also sound that change right now.
	if (modelStack
	        ->timelineCounterIsSet()) { // && playbackHandler.isEitherClockActive() && playbackHandler.recording) {
		modelStack->getTimelineCounter()->possiblyCloneForArrangementRecording(modelStack);

		ModelStackWithNoteRow* modelStackWithNoteRow =
		    ((InstrumentClip*)modelStack->getTimelineCounter())->getNoteRowForDrum(modelStack, this);
		NoteRow* noteRow = modelStackWithNoteRow->getNoteRowAllowNull();
		if (!noteRow) {
			goto justSend;
		}

		bool success =
		    noteRow->recordPolyphonicExpressionEvent(modelStackWithNoteRow, combinedValue, expressionDimension, true);
		if (!success) {
			goto justSend;
		}
	}

	// Or if not recording, just sound the change ourselves here (as opposed to the AutoParam doing it).
	else {
justSend:
		expressionEvent(combinedValue, expressionDimension); // Virtual function
	}

	expressionValueChangesMustBeDoneSmoothly = false;
}
