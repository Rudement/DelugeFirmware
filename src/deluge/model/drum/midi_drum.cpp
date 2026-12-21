/*
 * Copyright © 2018-2023 Synthstrom Audible Limited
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

#include "model/drum/midi_drum.h"
#include "model/instrument/kit.h"
#include "gui/views/automation_view.h"
#include "gui/views/instrument_clip_view.h"
#include "hid/display/display.h"
#include "io/midi/midi_engine.h"
#include "model/drum/non_audio_drum.h"
#include "model/model_stack.h"
#include "model/clip/instrument_clip.h"
#include "model/note/note_row.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "modulation/automation/auto_param.h"
#include "modulation/midi/midi_param.h"
#include "modulation/midi/midi_param_collection.h"
#include "modulation/params/param_manager.h"
#include "gui/views/view.h"
#include "model/instrument/kit.h"
#include "storage/storage_manager.h"
#include "util/string.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string.h>
#include "gui/ui/ui.h"

MIDIDrum::MIDIDrum() : NonAudioDrum(DrumType::MIDI) {
	channel = 0;
	note = 0;
	for (int32_t i = 0; i < kNumGoldKnobs; i++) {
		knobCC[i] = kNoKnobCC;
		knobChannel[i] = kRowChannel;
		knobValue[i] = 64;
		knobName[i][0] = 0;
	}
}

void MIDIDrum::noteOn(ModelStackWithThreeMainThings* modelStack, uint8_t velocity, int16_t const* mpeValues,
                      int32_t fromMIDIChannel, uint32_t sampleSyncLength, int32_t ticksLate, uint32_t samplesLate) {
	ArpeggiatorSettings* arpSettings = getArpSettings();
	ArpReturnInstruction instruction;
	// Run everything by the Arp...
	arpeggiator.noteOn(arpSettings, note, velocity, &instruction, fromMIDIChannel, mpeValues);
	const bool arpGaveNoOffs = instruction.noteCodeOffPostArp[0] == ARP_NOTE_NONE;

	// Note-event seam, after the arp and before the dispatch, same as everywhere else.
	const bool keepNote = runMidiFxOnNoteEvent(instruction);

	// Fix #31: a note-off the MIDI FX chain added (Gate Time releasing an earlier held hit of this row) goes out
	// before the note-on. Any the arp returned here are still dropped, as they always were.
	if (arpGaveNoOffs) {
		for (int32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
			if (instruction.noteCodeOffPostArp[n] == ARP_NOTE_NONE) {
				break;
			}
			noteOffPostArp(instruction.noteCodeOffPostArp[n]);
		}
	}
	if (!keepNote) {
		return;
	}

	if (instruction.arpNoteOn != nullptr) {
		for (int32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
			if (instruction.arpNoteOn->noteCodeOnPostArp[n] == ARP_NOTE_NONE) {
				break;
			}
			noteOnPostArp(instruction.arpNoteOn->noteCodeOnPostArp[n], instruction.arpNoteOn, n);
			instruction.arpNoteOn->noteStatus[n] = ArpNoteStatus::PLAYING;
		}
	}
}

void MIDIDrum::noteOff(ModelStackWithThreeMainThings* modelStack, int32_t velocity) {
	ArpeggiatorSettings* arpSettings = getArpSettings();
	ArpReturnInstruction instruction;
	// Run everything by the Arp...
	arpeggiator.noteOff(arpSettings, note, &instruction);

	// Return value deliberately ignored: a swallowed note-off is a hanging note.
	(void)runMidiFxOnNoteEvent(instruction);

	for (int32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
		if (instruction.glideNoteCodeOffPostArp[n] == ARP_NOTE_NONE) {
			break;
		}
		noteOffPostArp(instruction.glideNoteCodeOffPostArp[n]);
	}
	for (int32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
		if (instruction.noteCodeOffPostArp[n] == ARP_NOTE_NONE) {
			break;
		}
		noteOffPostArp(instruction.noteCodeOffPostArp[n]);
	}
}

void MIDIDrum::noteOnPostArp(int32_t noteCodePostArp, ArpNote* arpNote, int32_t noteIndex) {
	NonAudioDrum::noteOnPostArp(noteCodePostArp, arpNote, noteIndex);
	lastVelocity = arpNote->velocity;
	midiEngine.sendNote(this, true, noteCodePostArp, arpNote->velocity, channel, kMIDIOutputFilterNoMPE);
	const bool live = auditioned || kit == nullptr || kit->getActiveClip() == nullptr;
	midiOutLedger_.noteOn(noteCodePostArp, channel, live ? nullptr : kit->getActiveClip());
}

void MIDIDrum::noteOffPostArp(int32_t noteCodePostArp) {
	NonAudioDrum::noteOffPostArp(noteCodePostArp);
	midiEngine.sendNote(this, false, noteCodePostArp, kDefaultNoteOffVelocity, channel, kMIDIOutputFilterNoMPE);
	midiOutLedger_.noteOff(noteCodePostArp);
}

void MIDIDrum::releaseHangingNotes(Clip const* onlyClip) {
	midiOutLedger_.release(onlyClip, [this](int32_t note, int32_t ch) {
		midiEngine.sendNote(this, false, note, kDefaultNoteOffVelocity, ch, kMIDIOutputFilterNoMPE);
	});
}

void MIDIDrum::killAllVoices() {
	if (hasActiveVoices()) {
		noteOff(nullptr);
	}
	arpeggiator.reset();
}

void MIDIDrum::writeToFile(Serializer& writer, bool savingSong, ParamManager* paramManager) {
	writer.writeOpeningTagBeginning("midiOutput", true);
	writeDrumTagsToFile(writer);
	writer.writeAttribute("channel", channel, false);
	writer.writeAttribute("note", note, false);
	writeGoldKnobsToFile(writer);
	writer.writeOpeningTagEnd();
	writeDrumChildTagsToFile(writer);

	NonAudioDrum::writeArpeggiatorToFile(writer);

	if (savingSong) {
		Drum::writeMIDICommandsToFile(writer);
	}
	writer.writeClosingTag("midiOutput", true, true);
}

Error MIDIDrum::readFromFile(Deserializer& reader, Song* song, Clip* clip, int32_t readAutomationUpToPos) {
	char const* tagName;

	while (*(tagName = reader.readNextTagOrAttributeName())) {
		if (!strcmp(tagName, "note")) {
			note = reader.readTagOrAttributeValueInt();
			reader.exitTag("note");
		}
		else if (!strcmp(tagName, "knobCC") || !strcmp(tagName, "knobCh") || !strcmp(tagName, "knobVal")
		         || !strcmp(tagName, "knobName")) {
			readKnobList(reader, tagName);
		}
		else if (NonAudioDrum::readDrumTagFromFile(reader, tagName)) {}
		else {
			reader.exitTag(tagName);
		}
	}

	return Error::NONE;
}

std::string MIDIDrum::getDrumName() {
	int32_t channelToDisplay = channel + 1;
	std::string buffer;

	if (display->haveOLED()) {
		if (!drumName.empty()) {
			buffer.append(drumName);
			buffer.append("\n");
		}
		buffer.append("MIDI CH");
		buffer.append(deluge::string::fromInt(channelToDisplay));
		buffer.append(": ");
		buffer.append(deluge::string::fromInt(note));
		buffer.append(" (");
		char noteLabel[kNoteCodeStringBufferSize];
		noteCodeToString(note, noteLabel);
		buffer.append(noteLabel);
		buffer.append(")");
	}
	else {

		// Old 7-seg logic adapted to std::string.
		if (channelToDisplay < 10 && note < 100) {
			buffer = " ";
		}

		// If can't fit everything on display, show channel as hexadecimal
		if (channelToDisplay >= 10 && note >= 100) {
			buffer.push_back('A' + channelToDisplay - 10);
		}
		else {
			buffer.append(deluge::string::fromInt(channelToDisplay));
		}

		buffer.push_back('.');

		if (note < 10 && channelToDisplay < 100) {
			buffer.push_back(' ');
		}
		buffer.append(deluge::string::fromInt(note));
	}

	return buffer;
}

int8_t MIDIDrum::modEncoderAction(ModelStackWithThreeMainThings* modelStack, int8_t offset, uint8_t whichModEncoder) {

	NonAudioDrum::modEncoderAction(modelStack, offset, whichModEncoder);

	if ((getCurrentUI()->getUIContextType() == UIType::INSTRUMENT_CLIP) && (currentUIMode == UI_MODE_AUDITIONING)) {
		if (whichModEncoder == 1) {
			modChange(modelStack, offset, &noteEncoderCurrentOffset, &note, 128);
		}
	}

	return -64;
}

void MIDIDrum::expressionEvent(int32_t newValue, int32_t expressionDimension) {

	// Aftertouch only
	if (expressionDimension == 2) {
		int32_t value7 = newValue >> 24;
		// Note: use the note code currently on post-arp, because this drum supports "Chord Simulator" and "Octaves" and
		// the note code could be different
		midiEngine.sendPolyphonicAftertouch(this, channel, value7, arpeggiator.active_note.noteCodeOnPostArp[0],
		                                    kMIDIOutputFilterNoMPE);
	}
}

void MIDIDrum::polyphonicExpressionEventOnChannelOrNote(int32_t newValue, int32_t expressionDimension,
                                                        int32_t channelOrNoteNumber,
                                                        MIDICharacteristic whichCharacteristic) {
	// Because this is a Drum, we disregard the noteCode (which is what channelOrNoteNumber always is in our case - but
	// yeah, that's all irrelevant.
	expressionEvent(newValue, expressionDimension);
}

// ---- MIDI Row Knobs -------------------------------------------------------------------------------------------

bool MIDIDrum::hasGoldKnobs() const {
	for (int32_t i = 0; i < kNumGoldKnobs; i++) {
		if (knobCC[i] != kNoKnobCC) {
			return true;
		}
	}
	return false;
}

// The knob lists are comma-separated, one entry per knob in knob-index order (page * 2 + knob, 0 = bottom, 1 = top):
//   knobCC="24,20,23,..."  CC number, or "-" for none
//   knobCh="10,10,-,..."   MIDI channel 1-16, or "-" for the row's own channel
//   knobVal="64,..."       last value sent, 0-127
//   knobName="BD Lev|BD Tune|..."  names, '|'-separated (up to 12 characters each)
void MIDIDrum::writeGoldKnobsToFile(Serializer& writer) {
	if (!hasGoldKnobs()) {
		return;
	}
	char buffer[kNumGoldKnobs * (kKnobNameLength + 1) + 1];

	auto writeNumbers = [&](const char* attribute, const uint8_t* values, uint8_t none, int32_t add) {
		int32_t pos = 0;
		for (int32_t i = 0; i < kNumGoldKnobs; i++) {
			if (i) {
				buffer[pos++] = ',';
			}
			if (values[i] == none) {
				buffer[pos++] = '-';
			}
			else {
				pos += snprintf(&buffer[pos], sizeof(buffer) - pos, "%d", values[i] + add);
			}
		}
		buffer[pos] = 0;
		writer.writeAttribute(attribute, buffer);
	};
	writeNumbers("knobCC", knobCC, kNoKnobCC, 0);
	writeNumbers("knobCh", knobChannel, kRowChannel, 1);
	writeNumbers("knobVal", knobValue, 255, 0);

	int32_t pos = 0;
	for (int32_t i = 0; i < kNumGoldKnobs; i++) {
		if (i) {
			buffer[pos++] = '|';
		}
		for (const char* c = knobName[i]; *c; c++) {
			if (*c != '"' && *c != '|' && *c != '<' && *c != '>' && *c != '&') {
				buffer[pos++] = *c;
			}
		}
	}
	buffer[pos] = 0;
	writer.writeAttribute("knobName", buffer);
}

void MIDIDrum::readKnobList(Deserializer& reader, char const* tagName) {
	std::string text;
	reader.readTagOrAttributeValueString(text);
	reader.exitTag(tagName);

	bool isName = !strcmp(tagName, "knobName");
	char separator = isName ? '|' : ',';
	int32_t index = 0;
	size_t start = 0;
	while (index < kNumGoldKnobs && start <= text.size()) {
		size_t end = text.find(separator, start);
		if (end == std::string::npos) {
			end = text.size();
		}
		std::string item = text.substr(start, end - start);

		if (isName) {
			size_t length = std::min<size_t>(item.size(), kKnobNameLength);
			memcpy(knobName[index], item.data(), length);
			knobName[index][length] = 0;
		}
		else {
			bool none = item.empty() || item[0] == '-';
			int32_t value = none ? -1 : atoi(item.c_str());
			if (!strcmp(tagName, "knobCC")) {
				knobCC[index] = (none || value < 0 || value > 127) ? kNoKnobCC : value;
			}
			else if (!strcmp(tagName, "knobCh")) {
				knobChannel[index] = (none || value < 1 || value > 16) ? kRowChannel : value - 1;
			}
			else {
				knobValue[index] = (none || value < 0 || value > 127) ? 64 : value;
			}
		}
		index++;
		start = end + 1;
	}
}

MIDIParamCollection* MIDIDrum::rowKnobCollection(ParamManager* paramManager) {
	if (paramManager == nullptr) {
		return nullptr;
	}
	ParamCollection* collection = paramManager->summaries[0].paramCollection;
	if (collection == nullptr || collection->getParamKind() != deluge::modulation::params::Kind::MIDI) {
		return nullptr;
	}
	MIDIParamCollection* midiCollection = static_cast<MIDIParamCollection*>(collection);
	return midiCollection->isRowKnobs ? midiCollection : nullptr;
}

ModelStackWithAutoParam* MIDIDrum::getParamFromModEncoder(int32_t whichModEncoder,
                                                          ModelStackWithThreeMainThings* modelStack, bool allowCreation) {
	int32_t index = goldKnobIndex(whichModEncoder);
	MIDIParamCollection* knobs = rowKnobCollection(modelStack->paramManager);

	// A real, automatable param: this row's knob automation, for a knob with a CC. Not with AFFECT ENTIRE (that turns
	// every row and records onto each itself - see modEncoderActionForNonExistentParam), and not while the audition
	// pad is held (the knobs set the row's channel and note then, as stock).
	if (knobs != nullptr && !broadcastToKit && index >= 0 && index < kNumGoldKnobs && knobCC[index] != kNoKnobCC
	    && !isUIModeActive(UI_MODE_AUDITIONING)) {
		ModelStackWithParamId* withId =
		    modelStack->addParamCollectionAndId(knobs, &modelStack->paramManager->summaries[0], index);
		ModelStackWithAutoParam* withParam = knobs->getAutoParamFromId(withId, allowCreation);
		if (withParam->autoParam != nullptr) {
			// Not automated: the knob sits where it was last sent, which this kit remembers across clips.
			if (!withParam->autoParam->isAutomated()) {
				withParam->autoParam->currentValue = knobValueToParamValue(knobValue[index]);
			}
			return withParam;
		}
	}

	// No automatable param: paramId 255 makes the knob indicators ask getKnobPosForNonExistentParam().
	return modelStack->addParamCollectionAndId(nullptr, nullptr, 255)->addAutoParam(nullptr);
}

// The Knob Layer's read-only lookup (fix #18): the same param as above, but a row knob's param that doesn't exist yet
// is not created (the lazy insert also moves the other knobs' params - see Temp Hold, review 12.5). It comes back as
// paramId 255, so the Knob Layer shows the knob where it was last sent, which is what the created param held. A knob
// with no row param (no CC, AFFECT ENTIRE, audition pad held) shows nothing, as before.
ModelStackWithAutoParam* MIDIDrum::getExistingParamFromModEncoder(int32_t whichModEncoder,
                                                                  ModelStackWithThreeMainThings* modelStack) {
	int32_t index = goldKnobIndex(whichModEncoder);
	if (rowKnobCollection(modelStack->paramManager) != nullptr && !broadcastToKit && index >= 0
	    && index < kNumGoldKnobs && knobCC[index] != kNoKnobCC && !isUIModeActive(UI_MODE_AUDITIONING)) {
		return getParamFromModEncoder(whichModEncoder, modelStack, false);
	}
	return modelStack->addParamCollectionAndId(nullptr, nullptr, 0)->addAutoParam(nullptr); // controls nothing
}

void MIDIDrum::sendKnobFromAutomation(int32_t index, int32_t value) {
	if (index < 0 || index >= kNumGoldKnobs || knobCC[index] == kNoKnobCC) {
		return;
	}
	value = std::clamp<int32_t>(value, 0, 127);
	knobValue[index] = value;
	int32_t sendChannel = (knobChannel[index] == kRowChannel) ? channel : knobChannel[index];
	midiEngine.sendCC(this, sendChannel, knobCC[index], value, kMIDIOutputFilterNoMPE);
}

int32_t MIDIDrum::getKnobPosForNonExistentParam(int32_t whichModEncoder, ModelStackWithAutoParam* modelStack) {
	int32_t index = goldKnobIndex(whichModEncoder);
	if (index < 0 || index >= kNumGoldKnobs || knobCC[index] == kNoKnobCC) {
		return -64;
	}
	return (int32_t)knobValue[index] - 64;
}

ActionResult MIDIDrum::modEncoderActionForNonExistentParam(int32_t offset, int32_t whichModEncoder,
                                                           ModelStackWithAutoParam* modelStack) {
	// Holding the row's audition pad: the gold knobs set the row's channel and note (stock), so send nothing.
	if (isUIModeActive(UI_MODE_AUDITIONING)) {
		return ActionResult::DEALT_WITH;
	}
	int32_t index = goldKnobIndex(whichModEncoder);
	if (index < 0 || index >= kNumGoldKnobs) {
		return ActionResult::NOT_DEALT_WITH;
	}
	if (knobCC[index] == kNoKnobCC) {
		display->displayPopup(display->haveOLED() ? "No CC on this knob" : "NOCC");
		return ActionResult::DEALT_WITH;
	}

	int32_t newValue = std::clamp<int32_t>((int32_t)knobValue[index] + offset, 0, 127);
	if (newValue == knobValue[index]) {
		return ActionResult::DEALT_WITH;
	}

	TimelineCounter* timelineCounter = modelStack ? modelStack->getTimelineCounterAllowNull() : nullptr;
	if (broadcastToKit && timelineCounter) {
		// Every MIDI row with a CC on this knob moves by the same amount from its own value. A CC two rows share
		// (TR-09 accent, shuffle) is sent once.
		InstrumentClip* clip = static_cast<InstrumentClip*>(timelineCounter);
		uint16_t sent[kNumGoldKnobs * 8];
		int32_t numSent = 0;
		for (int32_t i = 0; i < clip->noteRows.getNumElements(); i++) {
			Drum* drum = clip->noteRows.getElement(i)->drum;
			if (drum == nullptr || drum->type != DrumType::MIDI) {
				continue;
			}
			MIDIDrum* row = static_cast<MIDIDrum*>(drum);
			if (row->knobCC[index] == kNoKnobCC) {
				continue;
			}
			int32_t rowValue = (row == this) ? newValue : std::clamp<int32_t>((int32_t)row->knobValue[index] + offset, 0, 127);
			int32_t rowChannel = (row->knobChannel[index] == kRowChannel) ? row->channel : row->knobChannel[index];
			uint16_t key = (uint16_t)((rowChannel << 8) | row->knobCC[index]);
			bool already = false;
			for (int32_t s = 0; s < numSent; s++) {
				if (sent[s] == key) {
					already = true;
					break;
				}
			}
			if (already) {
				row->knobValue[index] = rowValue;
				continue;
			}
			if (numSent < (int32_t)(sizeof(sent) / sizeof(sent[0]))) {
				sent[numSent++] = key;
			}

			// Recorded into this row's own knob automation, same as turning the knob with just that row selected.
			// The automation sends the CC; a CC that is shared is recorded only on the first row that has it.
			if (!row->recordKnobTurn(clip, i, index, rowValue)) {
				row->knobValue[index] = rowValue;
				midiEngine.sendCC(row, rowChannel, row->knobCC[index], rowValue, kMIDIOutputFilterNoMPE);
			}
		}
	}
	else {
		knobValue[index] = newValue;
		int32_t sendChannel = (knobChannel[index] == kRowChannel) ? channel : knobChannel[index];
		midiEngine.sendCC(this, sendChannel, knobCC[index], newValue, kMIDIOutputFilterNoMPE);
	}

	showKnobPopup(index, newValue);
	return ActionResult::ACTIONED_AND_CAUSED_CHANGE;
}

bool MIDIDrum::recordKnobTurn(InstrumentClip* clip, int32_t noteRowIndex, int32_t index, int32_t value) {
	NoteRow* noteRow = clip->noteRows.getElement(noteRowIndex);
	ParamManagerForTimeline* knobParams = noteRow->getOrCreateKnobParams();
	MIDIParamCollection* knobs = rowKnobCollection(knobParams);
	if (knobs == nullptr) {
		return false;
	}
	char memory[MODEL_STACK_MAX_SIZE];
	ModelStackWithThreeMainThings* rowStack = setupModelStackWithTimelineCounter(memory, currentSong, clip)
	                                              ->addNoteRow(noteRowIndex, noteRow)
	                                              ->addOtherTwoThings(this, knobParams);
	ModelStackWithParamId* withId = rowStack->addParamCollectionAndId(knobs, &knobParams->summaries[0], index);
	ModelStackWithAutoParam* withParam = knobs->getAutoParamFromId(withId, true);
	if (withParam->autoParam == nullptr) {
		return false;
	}
	if (!withParam->autoParam->isAutomated()) {
		withParam->autoParam->currentValue = knobValueToParamValue(knobValue[index]);
	}
	withParam->autoParam->setValuePossiblyForRegion(knobValueToParamValue(value), withParam, view.modPos,
	                                                view.modLength);
	return true;
}

void MIDIDrum::showKnobPopup(int32_t index, int32_t newValue) {
	if (index < 0 || index >= kNumGoldKnobs) {
		return;
	}
	char text[40];
	if (display->haveOLED()) {
		if (knobName[index][0]) {
			// AFFECT ENTIRE: "All: Tune 70" - the row's own prefix ("BD ") dropped from the name.
			const char* name = knobName[index];
			size_t prefix = drumName.size();
			if (broadcastToKit && prefix && !strncmp(name, drumName.c_str(), prefix) && name[prefix] == ' ') {
				name += prefix + 1;
			}
			snprintf(text, sizeof(text), broadcastToKit ? "All: %s %d" : "%s: %d", name, (int)newValue);
		}
		else {
			snprintf(text, sizeof(text), "CC%d: %d", (int)knobCC[index], (int)newValue);
		}
	}
	else {
		snprintf(text, sizeof(text), "%d", (int)newValue);
	}
	display->displayPopup(text);
}

void MIDIDrum::knobLabel(int32_t index, char* out, size_t size) {
	if (index < 0 || index >= kNumGoldKnobs || knobCC[index] == kNoKnobCC) {
		snprintf(out, size, "%s", display->haveOLED() ? "(no CC)" : "----");
	}
	else if (knobName[index][0] && display->haveOLED()) {
		snprintf(out, size, "%s", knobName[index]);
	}
	else {
		snprintf(out, size, "CC%d", (int)knobCC[index]);
	}
}

void MIDIDrum::modButtonAction(uint8_t whichModButton, bool on, ParamManagerForTimeline* paramManager) {
	char top[24];
	char bottom[24];
	// The view has already set the page to this button.
	knobLabel(goldKnobIndex(1), top, sizeof(top));
	knobLabel(goldKnobIndex(0), bottom, sizeof(bottom));

	if (display->haveOLED()) {
		if (on) {
			char text[52];
			snprintf(text, sizeof(text), "%s\n%s", top, bottom);
			display->popupText(text);
		}
		else {
			display->cancelPopup();
		}
	}
	else {
		// 7-seg: the top knob while the button is held, the bottom one when it is let go (as stock).
		display->displayPopup(on ? top : bottom);
	}
}

// ---- MIDI Row Knobs in the automation view -------------------------------------------------------------------

MIDIDrum* MIDIDrum::automationViewRow(Clip* clip, bool affectEntire) {
	if (clip == nullptr || affectEntire || clip->type != ClipType::INSTRUMENT || clip->output == nullptr
	    || clip->output->type != OutputType::KIT || !runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::MidiRowKnobs)) {
		return nullptr;
	}
	Drum* drum = static_cast<Kit*>(clip->output)->selectedDrum;
	if (drum == nullptr || drum->type != DrumType::MIDI) {
		return nullptr;
	}
	MIDIDrum* midiDrum = static_cast<MIDIDrum*>(drum);
	return midiDrum->hasGoldKnobs() ? midiDrum : nullptr;
}

int32_t MIDIDrum::knobForPad(int32_t x, int32_t y) const {
	if (x < 0 || x >= kNumModButtons || y < 0 || y >= kNumPhysicalModKnobs) {
		return -1;
	}
	int32_t index = x * kNumPhysicalModKnobs + y;
	return (knobCC[index] == kNoKnobCC) ? -1 : index;
}

int32_t MIDIDrum::nextKnobWithCC(int32_t index, int32_t offset) const {
	int32_t step = (offset < 0) ? -1 : 1;
	if (index < 0 || index >= kNumGoldKnobs) {
		index = (step > 0) ? -1 : kNumGoldKnobs;
	}
	for (int32_t n = 0; n < kNumGoldKnobs; n++) {
		index = (index + step + kNumGoldKnobs) % kNumGoldKnobs;
		if (knobCC[index] != kNoKnobCC) {
			return index;
		}
	}
	return -1;
}
