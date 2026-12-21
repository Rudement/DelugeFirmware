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

#pragma once

#include "io/midi/midi_out_ledger.h"

#include "model/drum/non_audio_drum.h"

class MIDIParamCollection;
class ParamManager;
class InstrumentClip;
class Clip;

class MIDIDrum final : public NonAudioDrum {
public:
	MIDIDrum();

	void noteOn(ModelStackWithThreeMainThings* modelStack, uint8_t velocity, int16_t const* mpeValues,
	            int32_t fromMIDIChannel = MIDI_CHANNEL_NONE, uint32_t sampleSyncLength = 0, int32_t ticksLate = 0,
	            uint32_t samplesLate = 0) override;
	void noteOff(ModelStackWithThreeMainThings* modelStack, int32_t velocity = kDefaultLiftValue) override;
	void noteOnPostArp(int32_t noteCodePostArp, ArpNote* arpNote, int32_t noteIndex) override;
	void noteOffPostArp(int32_t noteCodePostArp) override;

	/// Rudement stop sweep: release this row's sequenced notes still on at the MIDI output (onlyClip == nullptr:
	/// any clip's). See io/midi/midi_out_ledger.h.
	void releaseHangingNotes(Clip const* onlyClip = nullptr);

private:
	MidiOutLedger midiOutLedger_;

public:
	void writeToFile(Serializer& writer, bool savingSong, ParamManager* paramManager) override;
	Error readFromFile(Deserializer& reader, Song* song, Clip* clip, int32_t readAutomationUpToPos) override;
	std::string getDrumName() override;
	int32_t getNumChannels() override { return 16; }
	void killAllVoices() override;

	int8_t modEncoderAction(ModelStackWithThreeMainThings* modelStack, int8_t offset, uint8_t whichModEncoder) override;

	void expressionEvent(int32_t newValue, int32_t expressionDimension) override;

	void polyphonicExpressionEventOnChannelOrNote(int32_t newValue, int32_t expressionDimension,
	                                              int32_t channelOrNoteNumber,
	                                              MIDICharacteristic whichCharacteristic) override;

	uint8_t note;
	int8_t noteEncoderCurrentOffset;

	// MIDI Row Knobs (Rudement): the gold knobs on a selected MIDI kit row send CCs. Sixteen knobs - the eight
	// gold-knob pages, bottom and top - each with its own CC, channel, name and last value. They are set in the
	// kit file (attributes knobCC / knobCh / knobVal / knobName on <midiOutput>); a row with no CCs behaves as stock.
	static constexpr int32_t kNumGoldKnobs = kNumModButtons * kNumPhysicalModKnobs;
	static constexpr uint8_t kNoKnobCC = 255;
	static constexpr uint8_t kRowChannel = 255;
	static constexpr int32_t kKnobNameLength = 12;
	uint8_t knobCC[kNumGoldKnobs];
	uint8_t knobChannel[kNumGoldKnobs]; // 0-15, or kRowChannel = this row's own MIDI channel
	uint8_t knobValue[kNumGoldKnobs];   // 0-127, the last value sent
	char knobName[kNumGoldKnobs][kKnobNameLength + 1];
	uint8_t goldKnobMode = 0;
	/// AFFECT ENTIRE on a kit of MIDI rows: this row's knobs turn the same knob on every MIDI row in the clip.
	bool broadcastToKit = false;

	bool hasGoldKnobs() const;
	/// Knob index for a gold knob on the current page: page * 2 + whichModEncoder (1 = top knob).
	int32_t goldKnobIndex(int32_t whichModEncoder) const { return goldKnobMode * kNumPhysicalModKnobs + whichModEncoder; }

	uint8_t* getModKnobMode() override { return &goldKnobMode; }
	ModelStackWithAutoParam* getParamFromModEncoder(int32_t whichModEncoder, ModelStackWithThreeMainThings* modelStack,
	                                                bool allowCreation = true) override;
	ModelStackWithAutoParam* getExistingParamFromModEncoder(int32_t whichModEncoder,
	                                                        ModelStackWithThreeMainThings* modelStack) override;
	int32_t getKnobPosForNonExistentParam(int32_t whichModEncoder, ModelStackWithAutoParam* modelStack) override;
	ActionResult modEncoderActionForNonExistentParam(int32_t offset, int32_t whichModEncoder,
	                                                 ModelStackWithAutoParam* modelStack) override;
	/// Holding a mod button shows what its two knobs do (top over bottom), as the stock knobs do.
	void modButtonAction(uint8_t whichModButton, bool on, ParamManagerForTimeline* paramManager) override;

	// ---- Automation (the knob moves record into the clip, like stock gold-knob automation) ----
	/// The knob-automation collection if `paramManager` is a MIDI row's knob ParamManager, else nullptr.
	static MIDIParamCollection* rowKnobCollection(ParamManager* paramManager);
	/// Knob value 0-127 <-> the automation's value (a MIDI param's: (value - 64) << 25).
	static int32_t knobValueToParamValue(int32_t value) { return (value - 64) << 25; }
	/// Automation (playback, undo, a step being held) moved knob `index` to `value` (0-127): send its CC.
	void sendKnobFromAutomation(int32_t index, int32_t value);
	/// The popup for knob `index` being at `value` - "BD Tune: 70", or "All: Tune 70" with AFFECT ENTIRE.
	void showKnobPopup(int32_t index, int32_t value);
	/// The automation view's MIDI row: the kit's selected drum if it is a MIDI row with knob CCs (MIDI Row Knobs on,
	/// AFFECT ENTIRE off), else nullptr. Its automation lanes are the knobs, laid out as the gold knobs are: pad
	/// column = mod button page (x 0-7), bottom row = bottom knob, row above = top knob.
	static MIDIDrum* automationViewRow(Clip* clip, bool affectEntire);
	static constexpr int32_t padXForKnob(int32_t index) { return index / kNumPhysicalModKnobs; }
	static constexpr int32_t padYForKnob(int32_t index) { return index % kNumPhysicalModKnobs; }
	/// Knob index for an automation-overview pad, or -1 if the pad isn't one of this row's knobs with a CC.
	int32_t knobForPad(int32_t x, int32_t y) const;
	/// The next knob with a CC after `index` (or before, offset < 0), wrapping. `index` -1 = start from the top.
	int32_t nextKnobWithCC(int32_t index, int32_t offset) const;
	/// Knob `index`'s name for display: its name from the kit file, else "CC24", else "(no CC)".
	void knobDisplayName(int32_t index, char* out, size_t size) { knobLabel(index, out, size); }

private:
	/// AFFECT ENTIRE: write knob `index` = `value` (0-127) into the automation of this row (row `noteRowIndex` of
	/// `clip`) as a hand turn would - recording if recording, else setting the value. False if it couldn't.
	bool recordKnobTurn(InstrumentClip* clip, int32_t noteRowIndex, int32_t index, int32_t value);
	void writeGoldKnobsToFile(Serializer& writer);
	void readKnobList(Deserializer& reader, char const* tagName);
	void knobLabel(int32_t index, char* out, size_t size);
};
