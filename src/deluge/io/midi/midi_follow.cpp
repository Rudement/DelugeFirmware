/*
 * Copyright (c) 2024 Sean Ditny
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

#include "io/midi/midi_follow.h"
#include "definitions_cxx.hpp"
#include "extern.h"
#include "gui/l10n/l10n.h"
#include "gui/views/arranger_view.h"
#include "gui/views/automation_view.h"
#include "gui/views/instrument_clip_view.h"
#include "gui/views/performance_view.h"
#include "gui/views/session_view.h"
#include "gui/views/view.h"
#include "hid/display/display.h"
#include "io/midi/midi_device.h"
#include "io/midi/midi_engine.h"
#include "io/midi/midi_takeover.h"
#include "model/clip/clip_instance.h"
#include "model/clip/instrument_clip.h"
#include "model/drum/drum.h"
#include "model/instrument/kit.h"
#include "model/instrument/melodic_instrument.h"
#include "model/note/note_row.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "modulation/params/param.h"
#include "modulation/params/param_set.h"
#include "playback/mode/session.h"
#include "processing/engines/audio_engine.h"
#include "storage/flash_storage.h"
#include "storage/storage_manager.h"
#include "util/d_string.h"
#include <cstdlib>

extern "C" {
#include "RZA1/uart/sio_char.h"
}

using namespace deluge;
using namespace gui;

#define SETTINGS_FOLDER "SETTINGS"
#define MIDI_FOLLOW_XML "SETTINGS/MIDIFollow.XML"
#define MIDI_DEFAULTS_TAG "defaults"
#define MIDI_DEFAULTS_RUDEMENT_MAP_VERSION_TAG "rudementMapVersion"
#define MIDI_DEFAULTS_SETTINGS_TAG "settings"
// channels
#define MIDI_DEFAULTS_SETTINGS_CHANNELS_TAG "channels"
#define MIDI_DEFAULTS_SETTINGS_CHANNEL_TAG "channel"
#define MIDI_DEFAULTS_SETTINGS_DEVICE_TAG "device"
// root note
#define MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_TAG "kit_root_note"
#define MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_NOTE_TAG "note"
#define MIDI_DEFAULTS_SETTINGS_FEEDBACK_TAG "feedback"
#define MIDI_DEFAULTS_SETTINGS_FEEDBACK_AUTOMATION_TAG "automation"
#define MIDI_DEFAULTS_SETTINGS_FEEDBACK_FILTER_TAG "filter"
#define MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_TAG "display_param"
#define MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_POPUP_TAG "popup"
#define MIDI_DEFAULTS_CC_TAG "cc_mappings"

namespace {
/// Review MIO-2 / R8: the MIDIFollow.XML map version this build writes. 0 = a file from before the stamp. A stamped
/// file says which params it already had a chance to map, so a default the user took out is not put back.
constexpr int32_t kRudementMapVersion = 1;
int32_t fileMapVersion = 0;

/// The params Rudement added to MIDI Follow (map version 1). A file older than the stamp never knew them, so these -
/// and only these - get their default CC when the file doesn't mention them.
bool isRudementUnpatchedParam(int32_t u) {
	switch (u) {
	case params::UNPATCHED_SEAR_TONE:
	case params::UNPATCHED_LOW_MID:
	case params::UNPATCHED_LOW_MID_FREQ:
	case params::UNPATCHED_HIGH_MID:
	case params::UNPATCHED_HIGH_MID_FREQ:
	case params::UNPATCHED_GRISTLE_ON:
	case params::UNPATCHED_GRISTLE_RATE:
	case params::UNPATCHED_GRISTLE_DEPTH:
	case params::UNPATCHED_GRISTLE_SHAPE:
	case params::UNPATCHED_GRISTLE_BIAS:
	case params::UNPATCHED_GRISTLE_MODE:
	case params::UNPATCHED_GRISTLE_LEVEL:
	case params::UNPATCHED_GRISTLE_FREQ:
	case params::UNPATCHED_GRISTLE_RES:
	case params::UNPATCHED_GRISTLE_DIRT:
	case params::UNPATCHED_GRISTLE_PATTERN:
	case params::UNPATCHED_GRISTLE_VARIATION:
	case params::UNPATCHED_GRISTLE_SYNC:
	case params::UNPATCHED_GRISTLE_BLEND:
	case params::UNPATCHED_MORPH:
	case params::UNPATCHED_MORPH_SLOT:
		return true;
	default:
		return false;
	}
}
bool isRudementSoundParam(size_t paramId) {
	if (paramId < params::UNPATCHED_START) {
		return paramId == params::LOCAL_SEAR;
	}
	return isRudementUnpatchedParam(static_cast<int32_t>(paramId - params::UNPATCHED_START));
}
} // namespace

constexpr int32_t PARAM_ID_NONE = 255;
constexpr int32_t MIDI_CC_MUTE = 89;
constexpr int32_t MIDI_CC_SOLO = 90;

EnumStringMap<MIDIFollowChannelType, kNumMIDIFollowChannelTypesIncludingTracks> channelTypeMap = {
    {{{MIDIFollowChannelType::A, "a"},
      {MIDIFollowChannelType::B, "b"},
      {MIDIFollowChannelType::C, "c"},
      {MIDIFollowChannelType::Track1, "track_1"},
      {MIDIFollowChannelType::Track2, "track_2"},
      {MIDIFollowChannelType::Track3, "track_3"},
      {MIDIFollowChannelType::Track4, "track_4"},
      {MIDIFollowChannelType::Track5, "track_5"},
      {MIDIFollowChannelType::Track6, "track_6"},
      {MIDIFollowChannelType::Track7, "track_7"},
      {MIDIFollowChannelType::Track8, "track_8"},
      {MIDIFollowChannelType::Track9, "track_9"},
      {MIDIFollowChannelType::Track10, "track_10"},
      {MIDIFollowChannelType::Track11, "track_11"},
      {MIDIFollowChannelType::Track12, "track_12"},
      {MIDIFollowChannelType::Track13, "track_13"},
      {MIDIFollowChannelType::Track14, "track_14"},
      {MIDIFollowChannelType::Track15, "track_15"},
      {MIDIFollowChannelType::Track16, "track_16"}}}};

EnumStringMap<MIDIFollowFeedbackChannelType, kNumMIDIFollowFeedbackChannelTypes> feedbackChannelTypeMap = {
    {{{MIDIFollowFeedbackChannelType::NONE, "none"},
      {MIDIFollowFeedbackChannelType::A, "a"},
      {MIDIFollowFeedbackChannelType::B, "b"},
      {MIDIFollowFeedbackChannelType::C, "c"},
      {MIDIFollowFeedbackChannelType::Track, "track"},
      {MIDIFollowFeedbackChannelType::TrackAndA, "track_a"},
      {MIDIFollowFeedbackChannelType::TrackAndB, "track_b"},
      {MIDIFollowFeedbackChannelType::TrackAndC, "track_c"}}}};

EnumStringMap<MIDIFollowFeedbackAutomationMode, kNumMIDIFollowFeedbackAutomationModes> feedbackAutomationModeMap = {
    {{{MIDIFollowFeedbackAutomationMode::DISABLED, "disabled"},
      {MIDIFollowFeedbackAutomationMode::LOW, "low"},
      {MIDIFollowFeedbackAutomationMode::MEDIUM, "medium"},
      {MIDIFollowFeedbackAutomationMode::HIGH, "high"}}}};

PLACE_SDRAM_BSS MidiFollow midiFollow{};

// initialize variables
MidiFollow::MidiFollow() {
	init();
}

void MidiFollow::init() {
	initState();
	initDefaultMappings();
}

void MidiFollow::factoryReset(bool showPopup) {
	if (showPopup) {
		display->displayPopup(display->haveOLED() ? l10n::get(l10n::String::STRING_FOR_RESET_MIDI_FOLLOW)
		                                          : l10n::get(l10n::String::STRING_FOR_FACTORY_RESET));
	}

	f_unlink(MIDI_FOLLOW_XML);
	for (auto& midiChannelType : midiEngine.midiFollowChannelType) {
		midiChannelType.clear();
	}
	midiEngine.midiFollowKitRootNote = 36;
	midiEngine.midiFollowDisplayParam = false;
	midiEngine.midiFollowFeedbackChannelType = MIDIFollowFeedbackChannelType::NONE;
	midiEngine.midiFollowFeedbackAutomation = MIDIFollowFeedbackAutomationMode::DISABLED;
	midiEngine.midiFollowFeedbackFilter = false;
	successfullyReadDefaultsFromFile = false;
	readDefaultsFromFile();
}

void MidiFollow::initState() {
	successfullyReadDefaultsFromFile = false;
	for (int32_t i = 0; i < (kMaxMIDIValue + 1); i++) {
		timeLastCCSent[i] = 0;
		previousKnobPos[i] = kNoSelection;
	}

	timeAutomationFeedbackLastSent = 0;
}

void MidiFollow::clearMappings() {
	ccToSoundParam.fill(PARAM_ID_NONE);
	ccToGlobalParam.fill(PARAM_ID_NONE);

	soundParamToCC.fill(MIDI_CC_NONE);
	globalParamToCC.fill(MIDI_CC_NONE);
}

void MidiFollow::initDefaultMappings() {
	clearMappings();

	// SOUND PARAMS
	// NOTE: when adding an UNPATCHED param, make sure you add params::UNPATCHED_START to it for the indexes

	ccToSoundParam[3] = params::LOCAL_PITCH_ADJUST;
	soundParamToCC[params::LOCAL_PITCH_ADJUST] = 3;
	ccToSoundParam[5] = params::UNPATCHED_START + params::UNPATCHED_PORTAMENTO;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_PORTAMENTO] = 5;
	ccToSoundParam[7] = params::GLOBAL_VOLUME_POST_FX;
	soundParamToCC[params::GLOBAL_VOLUME_POST_FX] = 7;
	ccToSoundParam[10] = params::LOCAL_PAN;
	soundParamToCC[params::LOCAL_PAN] = 10;
	ccToSoundParam[12] = params::LOCAL_OSC_A_PITCH_ADJUST;
	soundParamToCC[params::LOCAL_OSC_A_PITCH_ADJUST] = 12;
	ccToSoundParam[13] = params::LOCAL_OSC_B_PITCH_ADJUST;
	soundParamToCC[params::LOCAL_OSC_B_PITCH_ADJUST] = 13;
	ccToSoundParam[14] = params::LOCAL_MODULATOR_0_PITCH_ADJUST;
	soundParamToCC[params::LOCAL_MODULATOR_0_PITCH_ADJUST] = 14;
	ccToSoundParam[15] = params::LOCAL_MODULATOR_1_PITCH_ADJUST;
	soundParamToCC[params::LOCAL_MODULATOR_1_PITCH_ADJUST] = 15;
	ccToSoundParam[16] = params::GLOBAL_MOD_FX_RATE;
	soundParamToCC[params::GLOBAL_MOD_FX_RATE] = 16;
	ccToSoundParam[17] = params::UNPATCHED_START + params::UNPATCHED_MOD_FX_FEEDBACK;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_MOD_FX_FEEDBACK] = 17;
	ccToSoundParam[18] = params::UNPATCHED_START + params::UNPATCHED_MOD_FX_OFFSET;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_MOD_FX_OFFSET] = 18;
	ccToSoundParam[19] = params::LOCAL_FOLD;
	soundParamToCC[params::LOCAL_FOLD] = 19;
	ccToSoundParam[20] = params::UNPATCHED_START + params::UNPATCHED_STUTTER_RATE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_STUTTER_RATE] = 20;
	ccToSoundParam[21] = params::LOCAL_OSC_A_VOLUME;
	soundParamToCC[params::LOCAL_OSC_A_VOLUME] = 21;
	ccToSoundParam[23] = params::LOCAL_OSC_A_PHASE_WIDTH;
	soundParamToCC[params::LOCAL_OSC_A_PHASE_WIDTH] = 23;
	ccToSoundParam[24] = params::LOCAL_CARRIER_0_FEEDBACK;
	soundParamToCC[params::LOCAL_CARRIER_0_FEEDBACK] = 24;
	ccToSoundParam[25] = params::LOCAL_OSC_A_WAVE_INDEX;
	soundParamToCC[params::LOCAL_OSC_A_WAVE_INDEX] = 25;
	ccToSoundParam[26] = params::LOCAL_OSC_B_VOLUME;
	soundParamToCC[params::LOCAL_OSC_B_VOLUME] = 26;
	ccToSoundParam[27] = params::UNPATCHED_START + params::UNPATCHED_COMPRESSOR_THRESHOLD;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_COMPRESSOR_THRESHOLD] = 27;

	// Sear. CC 22 and 31 are claimed by neither the Deluge's default map nor the MIDI
	// spec — checked against both before choosing.
	ccToSoundParam[22] = params::LOCAL_SEAR;
	soundParamToCC[params::LOCAL_SEAR] = 22;
	ccToSoundParam[31] = params::UNPATCHED_START + params::UNPATCHED_SEAR_TONE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_SEAR_TONE] = 31;
	ccToSoundParam[28] = params::LOCAL_OSC_B_PHASE_WIDTH;
	soundParamToCC[params::LOCAL_OSC_B_PHASE_WIDTH] = 28;
	ccToSoundParam[29] = params::LOCAL_CARRIER_1_FEEDBACK;
	soundParamToCC[params::LOCAL_CARRIER_1_FEEDBACK] = 29;
	ccToSoundParam[30] = params::LOCAL_OSC_B_WAVE_INDEX;
	soundParamToCC[params::LOCAL_OSC_B_WAVE_INDEX] = 30;
	ccToSoundParam[36] = params::UNPATCHED_START + params::UNPATCHED_REVERSE_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_REVERSE_PROBABILITY] = 36;
	ccToSoundParam[37] = params::UNPATCHED_START + params::UNPATCHED_SPREAD_VELOCITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_SPREAD_VELOCITY] = 37;
	ccToSoundParam[39] = params::UNPATCHED_START + params::UNPATCHED_ARP_SPREAD_OCTAVE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_SPREAD_OCTAVE] = 39;
	ccToSoundParam[40] = params::UNPATCHED_START + params::UNPATCHED_ARP_SPREAD_GATE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_SPREAD_GATE] = 40;
	ccToSoundParam[41] = params::LOCAL_NOISE_VOLUME;
	soundParamToCC[params::LOCAL_NOISE_VOLUME] = 41;
	ccToSoundParam[42] = params::UNPATCHED_START + params::UNPATCHED_ARP_RHYTHM;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_RHYTHM] = 42;
	ccToSoundParam[43] = params::UNPATCHED_START + params::UNPATCHED_ARP_SEQUENCE_LENGTH;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_SEQUENCE_LENGTH] = 43;
	ccToSoundParam[44] = params::UNPATCHED_START + params::UNPATCHED_ARP_CHORD_POLYPHONY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_CHORD_POLYPHONY] = 44;
	ccToSoundParam[45] = params::UNPATCHED_START + params::UNPATCHED_ARP_RATCHET_AMOUNT;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_RATCHET_AMOUNT] = 45;
	ccToSoundParam[46] = params::UNPATCHED_START + params::UNPATCHED_NOTE_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_NOTE_PROBABILITY] = 46;
	ccToSoundParam[47] = params::UNPATCHED_START + params::UNPATCHED_ARP_BASS_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_BASS_PROBABILITY] = 47;
	ccToSoundParam[48] = params::UNPATCHED_START + params::UNPATCHED_ARP_CHORD_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_CHORD_PROBABILITY] = 48;
	ccToSoundParam[49] = params::UNPATCHED_START + params::UNPATCHED_ARP_RATCHET_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_RATCHET_PROBABILITY] = 49;
	ccToSoundParam[50] = params::UNPATCHED_START + params::UNPATCHED_ARP_GATE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_GATE] = 50;
	ccToSoundParam[51] = params::GLOBAL_ARP_RATE;
	soundParamToCC[params::GLOBAL_ARP_RATE] = 51;
	ccToSoundParam[52] = params::GLOBAL_DELAY_FEEDBACK;
	soundParamToCC[params::GLOBAL_DELAY_FEEDBACK] = 52;
	ccToSoundParam[53] = params::GLOBAL_DELAY_RATE;
	soundParamToCC[params::GLOBAL_DELAY_RATE] = 53;
	ccToSoundParam[54] = params::LOCAL_MODULATOR_0_VOLUME;
	soundParamToCC[params::LOCAL_MODULATOR_0_VOLUME] = 54;
	ccToSoundParam[55] = params::LOCAL_MODULATOR_0_FEEDBACK;
	soundParamToCC[params::LOCAL_MODULATOR_0_FEEDBACK] = 55;
	ccToSoundParam[56] = params::LOCAL_MODULATOR_1_VOLUME;
	soundParamToCC[params::LOCAL_MODULATOR_1_VOLUME] = 56;
	ccToSoundParam[57] = params::LOCAL_MODULATOR_1_FEEDBACK;
	soundParamToCC[params::LOCAL_MODULATOR_1_FEEDBACK] = 57;
	ccToSoundParam[58] = params::GLOBAL_LFO_FREQ_1;
	soundParamToCC[params::GLOBAL_LFO_FREQ_1] = 58;
	ccToSoundParam[59] = params::LOCAL_LFO_LOCAL_FREQ_1;
	soundParamToCC[params::LOCAL_LFO_LOCAL_FREQ_1] = 59;
	ccToSoundParam[60] = params::UNPATCHED_START + params::UNPATCHED_SIDECHAIN_SHAPE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_SIDECHAIN_SHAPE] = 60;
	// TODO: replace this with the patch cable from sidechain to volume, once midi follow supports patch cables
	// ccToSoundParam[61] = params::GLOBAL_VOLUME_POST_REVERB_SEND;
	// soundParamToCC[params::GLOBAL_VOLUME_POST_REVERB_SEND] = 61;
	ccToSoundParam[62] = params::UNPATCHED_START + params::UNPATCHED_BITCRUSHING;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_BITCRUSHING] = 62;
	ccToSoundParam[63] = params::UNPATCHED_START + params::UNPATCHED_SAMPLE_RATE_REDUCTION;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_SAMPLE_RATE_REDUCTION] = 63;
	ccToSoundParam[70] = params::LOCAL_LPF_MORPH;
	soundParamToCC[params::LOCAL_LPF_MORPH] = 70;
	ccToSoundParam[71] = params::LOCAL_LPF_RESONANCE;
	soundParamToCC[params::LOCAL_LPF_RESONANCE] = 71;
	ccToSoundParam[72] = params::LOCAL_ENV_0_RELEASE;
	soundParamToCC[params::LOCAL_ENV_0_RELEASE] = 72;
	ccToSoundParam[73] = params::LOCAL_ENV_0_ATTACK;
	soundParamToCC[params::LOCAL_ENV_0_ATTACK] = 73;
	ccToSoundParam[74] = params::LOCAL_LPF_FREQ;
	soundParamToCC[params::LOCAL_LPF_FREQ] = 74;
	ccToSoundParam[75] = params::LOCAL_ENV_0_DECAY;
	soundParamToCC[params::LOCAL_ENV_0_DECAY] = 75;
	ccToSoundParam[76] = params::LOCAL_ENV_0_SUSTAIN;
	soundParamToCC[params::LOCAL_ENV_0_SUSTAIN] = 76;
	ccToSoundParam[77] = params::LOCAL_ENV_1_ATTACK;
	soundParamToCC[params::LOCAL_ENV_1_ATTACK] = 77;
	ccToSoundParam[78] = params::LOCAL_ENV_1_DECAY;
	soundParamToCC[params::LOCAL_ENV_1_DECAY] = 78;
	ccToSoundParam[79] = params::LOCAL_ENV_1_SUSTAIN;
	soundParamToCC[params::LOCAL_ENV_1_SUSTAIN] = 79;
	ccToSoundParam[80] = params::LOCAL_ENV_1_RELEASE;
	soundParamToCC[params::LOCAL_ENV_1_RELEASE] = 80;
	ccToSoundParam[81] = params::LOCAL_HPF_FREQ;
	soundParamToCC[params::LOCAL_HPF_FREQ] = 81;
	ccToSoundParam[82] = params::LOCAL_HPF_RESONANCE;
	soundParamToCC[params::LOCAL_HPF_RESONANCE] = 82;
	ccToSoundParam[83] = params::LOCAL_HPF_MORPH;
	soundParamToCC[params::LOCAL_HPF_MORPH] = 83;
	ccToSoundParam[84] = params::UNPATCHED_START + params::UNPATCHED_BASS_FREQ;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_BASS_FREQ] = 84;
	ccToSoundParam[85] = params::UNPATCHED_START + params::UNPATCHED_TREBLE_FREQ;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_TREBLE_FREQ] = 85;
	ccToSoundParam[86] = params::UNPATCHED_START + params::UNPATCHED_BASS;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_BASS] = 86;
	ccToSoundParam[87] = params::UNPATCHED_START + params::UNPATCHED_TREBLE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_TREBLE] = 87;
	ccToSoundParam[88] = params::UNPATCHED_START + params::UNPATCHED_LOW_MID;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_LOW_MID] = 88;
	// The four-band EQ's three extra controls. NOT 111/112 as on the 1.2.1 branch: upstream took
	// 102-113 for the Env3/Env4/LFO3/LFO4 params after 1.2.1 shipped, so that whole block is gone.
	//
	// Low-Mid Freq also had to move OFF CC 89. MIDI_CC_MUTE is 89, and on a per-track follow
	// channel midiCCReceivedForSpecificTrack() intercepts it as "toggle clip mute" and returns
	// before any param lookup happens — so the knob worked on channels A/B/C and silently muted
	// clips everywhere else.
	//
	// 33/34/35 are the LSB halves of the 14-bit pairs for mod wheel / breath / CC 3. The Deluge is
	// 7-bit only and never sends or consumes them, so they are free in practice. Deliberately NOT
	// 32 (Bank Select LSB, which DAWs really do send alongside program changes) and not 38 (Data
	// Entry LSB, which rides along with the RPN traffic MPE uses).
	ccToSoundParam[33] = params::UNPATCHED_START + params::UNPATCHED_LOW_MID_FREQ;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_LOW_MID_FREQ] = 33;
	ccToSoundParam[34] = params::UNPATCHED_START + params::UNPATCHED_HIGH_MID;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_HIGH_MID] = 34;
	ccToSoundParam[35] = params::UNPATCHED_START + params::UNPATCHED_HIGH_MID_FREQ;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_HIGH_MID_FREQ] = 35;

	// The Gristleizer. NOT the 102-110 the 1.2.1 branch uses: upstream claimed 102-113 for the
	// Env3/Env4/LFO3/LFO4 params after 1.2.1 shipped, so none of that block is available here.
	//
	// 114-119 are undefined in the MIDI spec and free in this map. 92, 94 and 95 are the legacy
	// tremolo / detune / phaser depth controllers, which nothing in this decade transmits. The
	// remaining free numbers were deliberately passed over: 64-69 are pedals and switches a
	// keyboard really does send, 96-101 carry the data-entry and NRPN/RPN traffic MPE relies on,
	// and 120-127 are channel mode messages that midi_engine.cpp never routes to a param at all
	// (it gates on `data1 < 120`).
	// Gristle On has NO default CC (fix #22). It used to be 89, but on a per-track follow channel
	// upstream reads 89 as "toggle clip mute" (MIDI_CC_MUTE, midiCCReceivedForSpecificTrack) before
	// any param lookup, so a Gristle On knob there muted and unmuted the clip. It can still be learned.
	ccToSoundParam[114] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_RATE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_RATE] = 114;
	ccToSoundParam[115] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_DEPTH;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_DEPTH] = 115;
	ccToSoundParam[116] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_SHAPE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_SHAPE] = 116;
	ccToSoundParam[117] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_BIAS;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_BIAS] = 117;
	ccToSoundParam[118] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_MODE;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_MODE] = 118;
	ccToSoundParam[119] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_FREQ;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_FREQ] = 119;
	ccToSoundParam[92] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_RES;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_RES] = 92;
	ccToSoundParam[94] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_LEVEL;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_LEVEL] = 94;
	ccToSoundParam[95] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_DIRT;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_DIRT] = 95;
	// The Slicer. 9 is undefined in the MIDI spec, 2 and 8 are defined but never used by this
	// firmware. Chosen over the 96-101 block on purpose — that is data entry and NRPN, and a
	// controller sweeping one of those can make a receiver do something it was not asked to.
	// Pattern has NO default CC (fix #22): it used to be 90, which upstream reads as "solo" on a
	// per-track follow channel (MIDI_CC_SOLO), the same clash as Gristle On on 89. It can be learned.
	ccToSoundParam[9] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_VARIATION;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_VARIATION] = 9;
	ccToSoundParam[8] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_SYNC;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_SYNC] = 8;
	ccToSoundParam[2] = params::UNPATCHED_START + params::UNPATCHED_GRISTLE_BLEND;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_GRISTLE_BLEND] = 2;
	ccToSoundParam[91] = params::GLOBAL_REVERB_AMOUNT;
	soundParamToCC[params::GLOBAL_REVERB_AMOUNT] = 91;
	ccToSoundParam[93] = params::GLOBAL_MOD_FX_DEPTH;
	soundParamToCC[params::GLOBAL_MOD_FX_DEPTH] = 93;
	ccToSoundParam[102] = params::LOCAL_ENV_2_ATTACK;
	soundParamToCC[params::LOCAL_ENV_2_ATTACK] = 102;
	ccToSoundParam[103] = params::LOCAL_ENV_2_DECAY;
	soundParamToCC[params::LOCAL_ENV_2_DECAY] = 103;
	ccToSoundParam[104] = params::LOCAL_ENV_2_SUSTAIN;
	soundParamToCC[params::LOCAL_ENV_2_SUSTAIN] = 104;
	ccToSoundParam[105] = params::LOCAL_ENV_2_RELEASE;
	soundParamToCC[params::LOCAL_ENV_2_RELEASE] = 105;
	ccToSoundParam[106] = params::LOCAL_ENV_3_ATTACK;
	soundParamToCC[params::LOCAL_ENV_3_ATTACK] = 106;
	ccToSoundParam[107] = params::LOCAL_ENV_3_DECAY;
	soundParamToCC[params::LOCAL_ENV_3_DECAY] = 107;
	ccToSoundParam[108] = params::LOCAL_ENV_3_SUSTAIN;
	soundParamToCC[params::LOCAL_ENV_3_SUSTAIN] = 108;
	ccToSoundParam[109] = params::LOCAL_ENV_3_RELEASE;
	soundParamToCC[params::LOCAL_ENV_3_RELEASE] = 109;
	ccToSoundParam[110] = params::GLOBAL_LFO_FREQ_2;
	soundParamToCC[params::GLOBAL_LFO_FREQ_2] = 110;
	ccToSoundParam[111] = params::LOCAL_LFO_LOCAL_FREQ_2;
	soundParamToCC[params::LOCAL_LFO_LOCAL_FREQ_2] = 111;
	ccToSoundParam[112] = params::UNPATCHED_START + params::UNPATCHED_ARP_SWAP_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_SWAP_PROBABILITY] = 112;
	ccToSoundParam[113] = params::UNPATCHED_START + params::UNPATCHED_ARP_GLIDE_PROBABILITY;
	soundParamToCC[params::UNPATCHED_START + params::UNPATCHED_ARP_GLIDE_PROBABILITY] = 113;

	// GLOBAL PARAMS
	// NOTE: Here you add the global param, assigning the same CC as its relative sound param

	ccToGlobalParam[3] = params::UNPATCHED_PITCH_ADJUST;
	globalParamToCC[params::UNPATCHED_PITCH_ADJUST] = 3;
	ccToGlobalParam[7] = params::UNPATCHED_VOLUME;
	globalParamToCC[params::UNPATCHED_VOLUME] = 7;
	ccToGlobalParam[10] = params::UNPATCHED_PAN;
	globalParamToCC[params::UNPATCHED_PAN] = 10;
	ccToGlobalParam[16] = params::UNPATCHED_MOD_FX_RATE;
	globalParamToCC[params::UNPATCHED_MOD_FX_RATE] = 16;
	ccToGlobalParam[17] = params::UNPATCHED_MOD_FX_FEEDBACK;
	globalParamToCC[params::UNPATCHED_MOD_FX_FEEDBACK] = 17;
	ccToGlobalParam[18] = params::UNPATCHED_MOD_FX_OFFSET;
	globalParamToCC[params::UNPATCHED_MOD_FX_OFFSET] = 18;
	ccToGlobalParam[20] = params::UNPATCHED_STUTTER_RATE;
	globalParamToCC[params::UNPATCHED_STUTTER_RATE] = 20;
	ccToGlobalParam[51] = params::UNPATCHED_ARP_RATE;
	globalParamToCC[params::UNPATCHED_ARP_RATE] = 51;
	ccToGlobalParam[52] = params::UNPATCHED_DELAY_AMOUNT;
	globalParamToCC[params::UNPATCHED_DELAY_AMOUNT] = 52;
	ccToGlobalParam[53] = params::UNPATCHED_DELAY_RATE;
	globalParamToCC[params::UNPATCHED_DELAY_RATE] = 53;
	ccToGlobalParam[60] = params::UNPATCHED_SIDECHAIN_SHAPE;
	globalParamToCC[params::UNPATCHED_SIDECHAIN_SHAPE] = 60;
	ccToGlobalParam[61] = params::UNPATCHED_SIDECHAIN_VOLUME;
	globalParamToCC[params::UNPATCHED_SIDECHAIN_VOLUME] = 61;
	ccToGlobalParam[62] = params::UNPATCHED_BITCRUSHING;
	globalParamToCC[params::UNPATCHED_BITCRUSHING] = 62;
	ccToGlobalParam[63] = params::UNPATCHED_SAMPLE_RATE_REDUCTION;
	globalParamToCC[params::UNPATCHED_SAMPLE_RATE_REDUCTION] = 63;
	ccToGlobalParam[70] = params::UNPATCHED_LPF_MORPH;
	globalParamToCC[params::UNPATCHED_LPF_MORPH] = 70;
	ccToGlobalParam[71] = params::UNPATCHED_LPF_RES;
	globalParamToCC[params::UNPATCHED_LPF_RES] = 71;
	ccToGlobalParam[74] = params::UNPATCHED_LPF_FREQ;
	globalParamToCC[params::UNPATCHED_LPF_FREQ] = 74;
	ccToGlobalParam[81] = params::UNPATCHED_HPF_FREQ;
	globalParamToCC[params::UNPATCHED_HPF_FREQ] = 81;
	ccToGlobalParam[82] = params::UNPATCHED_HPF_RES;
	globalParamToCC[params::UNPATCHED_HPF_RES] = 82;
	ccToGlobalParam[83] = params::UNPATCHED_HPF_MORPH;
	globalParamToCC[params::UNPATCHED_HPF_MORPH] = 83;
	// The reverse entries below must echo the CC on the line above them. They previously read
	// 74/81/71/82 — the LPF and HPF numbers — because this block was copied from the filter block
	// above and only the forward half was updated. The forward map decided which CC moved the
	// param, so Bass and Treble responded correctly and the bug was inaudible from the controller;
	// it showed up only in the other direction, where the Deluge transmitted EQ feedback on the
	// filter CCs. On a bidirectional surface that lights up the wrong knob and, worse, feeds LPF
	// and HPF positions back from EQ moves.
	ccToGlobalParam[84] = params::UNPATCHED_BASS_FREQ;
	globalParamToCC[params::UNPATCHED_BASS_FREQ] = 84;
	ccToGlobalParam[85] = params::UNPATCHED_TREBLE_FREQ;
	globalParamToCC[params::UNPATCHED_TREBLE_FREQ] = 85;
	ccToGlobalParam[86] = params::UNPATCHED_BASS;
	globalParamToCC[params::UNPATCHED_BASS] = 86;
	ccToGlobalParam[87] = params::UNPATCHED_TREBLE;
	globalParamToCC[params::UNPATCHED_TREBLE] = 87;
	ccToGlobalParam[88] = params::UNPATCHED_LOW_MID;
	globalParamToCC[params::UNPATCHED_LOW_MID] = 88;
	// Morph: CC 4 (fix #22). CC 4 (foot controller) is free in both maps, so it never takes a CC away
	// from anything stock does. It was 102, but 102 is upstream's Env 3 attack, and in the song-level
	// views the Morph route below took it over. Before that it was 90 (Gristleator Pattern clash).
	ccToGlobalParam[4] = params::UNPATCHED_MORPH;
	globalParamToCC[params::UNPATCHED_MORPH] = 4;
	// See the comment on the sound-param side above for why these are 33/34/35 and not 89/111/112.
	ccToGlobalParam[33] = params::UNPATCHED_LOW_MID_FREQ;
	globalParamToCC[params::UNPATCHED_LOW_MID_FREQ] = 33;
	ccToGlobalParam[34] = params::UNPATCHED_HIGH_MID;
	globalParamToCC[params::UNPATCHED_HIGH_MID] = 34;
	ccToGlobalParam[35] = params::UNPATCHED_HIGH_MID_FREQ;
	globalParamToCC[params::UNPATCHED_HIGH_MID_FREQ] = 35;

	// See the comment on the sound-param side above for why these numbers.
	// Gristle On: no default CC (fix #22, see the sound map).
	ccToGlobalParam[114] = params::UNPATCHED_GRISTLE_RATE;
	globalParamToCC[params::UNPATCHED_GRISTLE_RATE] = 114;
	ccToGlobalParam[115] = params::UNPATCHED_GRISTLE_DEPTH;
	globalParamToCC[params::UNPATCHED_GRISTLE_DEPTH] = 115;
	ccToGlobalParam[116] = params::UNPATCHED_GRISTLE_SHAPE;
	globalParamToCC[params::UNPATCHED_GRISTLE_SHAPE] = 116;
	ccToGlobalParam[117] = params::UNPATCHED_GRISTLE_BIAS;
	globalParamToCC[params::UNPATCHED_GRISTLE_BIAS] = 117;
	ccToGlobalParam[118] = params::UNPATCHED_GRISTLE_MODE;
	globalParamToCC[params::UNPATCHED_GRISTLE_MODE] = 118;
	ccToGlobalParam[119] = params::UNPATCHED_GRISTLE_FREQ;
	globalParamToCC[params::UNPATCHED_GRISTLE_FREQ] = 119;
	ccToGlobalParam[92] = params::UNPATCHED_GRISTLE_RES;
	globalParamToCC[params::UNPATCHED_GRISTLE_RES] = 92;
	ccToGlobalParam[94] = params::UNPATCHED_GRISTLE_LEVEL;
	globalParamToCC[params::UNPATCHED_GRISTLE_LEVEL] = 94;
	ccToGlobalParam[95] = params::UNPATCHED_GRISTLE_DIRT;
	globalParamToCC[params::UNPATCHED_GRISTLE_DIRT] = 95;
	// The Slicer, same four numbers as the sound map above so one controller template drives
	// both a synth track and the song FX.
	// Pattern: no default CC (fix #22, see the sound map).
	ccToGlobalParam[9] = params::UNPATCHED_GRISTLE_VARIATION;
	globalParamToCC[params::UNPATCHED_GRISTLE_VARIATION] = 9;
	ccToGlobalParam[8] = params::UNPATCHED_GRISTLE_SYNC;
	globalParamToCC[params::UNPATCHED_GRISTLE_SYNC] = 8;
	ccToGlobalParam[2] = params::UNPATCHED_GRISTLE_BLEND;
	globalParamToCC[params::UNPATCHED_GRISTLE_BLEND] = 2;
	ccToGlobalParam[91] = params::UNPATCHED_REVERB_SEND_AMOUNT;
	globalParamToCC[params::UNPATCHED_REVERB_SEND_AMOUNT] = 91;
	ccToGlobalParam[93] = params::UNPATCHED_MOD_FX_DEPTH;
	globalParamToCC[params::UNPATCHED_MOD_FX_DEPTH] = 93;
}

/// checks to see if there is an active clip for the current context
/// cases where there is an active clip:
/// 1) pressing and holding a clip pad in arranger view, song row view, song grid view
/// 2) pressing and holding the audition pad of a row in arranger view and in
///	   arranger performance view, arranger automation view
/// 3) entering a clip or previousy held a clip
Clip* MidiFollow::getSelectedOrActiveClip() {
	Clip* clip = nullptr;

	clip = getSelectedClip();

	// Fall back only when no arranger row is held. A selected row without a clip must not control another output.
	if (!clip && !isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW_AUDITION)
	    && !isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW)) {
		clip = getCurrentClip();
		if (clip) {
			Output* output = clip->output;
			if (output) {
				clip = output->getActiveClip();
			}
		}
	}

	return clip;
}

/// see if you are pressing and holding a clip in arranger view, song row view, song grid view
/// see if you are pressing and holding audition pad in arranger view, arranger perf view, or
/// arranger automation view
/// if you're in a clip, this will return that clip
Clip* MidiFollow::getSelectedClip() {
	Clip* clip = nullptr;
	// True when the clip below came from something the player is physically holding right now,
	// which outranks a standing grid-hold lock for as long as it is held.
	bool heldGesture = false;

	RootUI* rootUI = getRootUI();
	UIType uiType = UIType::NONE;
	if (rootUI) {
		uiType = rootUI->getUIType();
	}

	switch (uiType) {
	case UIType::SESSION:
		// Grid Launch mode: gated by hold time, see getGridSelectedClip(). Rows layout has no
		// such gesture defined, so it keeps the original instant-on-touch behaviour -- and so does
		// the grid with the Grid Follow Lock switch Off.
		if (currentSong->sessionLayout == SessionLayoutType::SessionLayoutTypeGrid && isGridLockEnabled()) {
			clip = getGridSelectedClip();
		}
		else {
			clip = sessionView.getClipForLayout();
		}
		break;
	case UIType::ARRANGER:
		clip = arrangerView.getClipForSelection();
		heldGesture = (clip != nullptr);
		break;
	case UIType::PERFORMANCE:
		// if you're in the arranger performance view, check if you're holding audition pad
		if (currentSong->lastClipInstanceEnteredStartPos != -1) {
			clip = arrangerView.getClipForSelection();
			heldGesture = (clip != nullptr);
		}
		break;
	case UIType::AUTOMATION:
		// if you're in the arranger automation view, check if you're holding audition pad
		if (automationView.onArrangerView) {
			clip = arrangerView.getClipForSelection();
			heldGesture = (clip != nullptr);
			break;
		}
		[[fallthrough]]; // you're in automation clip view
	default:             // if you're in a clip view, then return the current clip
		clip = getCurrentClip();
	}

	// A grid-hold lock is meant to outlast Session view. Without this, opening any other track's
	// clip view hands Follow straight back to whatever is on screen -- so the locked clip and the
	// track being edited both look like they are being controlled, which is the opposite of what
	// the lock is for. In Session grid view the lock is already the answer above, and holding a
	// pad there is how you re-target or release it; a pad or audition pad being physically held
	// somewhere else still wins, since that is a deliberate momentary selection.
	if (uiType != UIType::SESSION && !heldGesture) {
		Clip* locked = getValidatedGridSelectedClip();
		if (locked) {
			clip = locked;
		}
	}

	return clip;
}

/// How long a grid pad can be held before it stops counting as the MIDI Follow lock gesture.
/// Two seconds is well past any hold that means "lock this one", and comfortably short of a hold
/// that means "leave the pad down while I read the track name off the display".
constexpr int32_t kGridFollowLockMaxHold = kSampleRate * 2;

/// The lock gesture is a window, not just a floor. Below Hold Time is an ordinary launch tap and
/// never touched the lock; above kGridFollowLockMaxHold is a look at the name, which now doesn't
/// either. Both ends are checked in the same place so the read-time path and the release handler
/// can never disagree about whether a given press was the gesture.
bool MidiFollow::isGridLockEnabled() {
	return runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::MidiFollowGridLock);
}

bool MidiFollow::isGridLockGesture(uint32_t pressTime) {
	if (!isGridLockEnabled()) {
		return false;
	}
	int32_t held = (int32_t)(AudioEngine::audioSampleTimer - pressTime);
	return (held >= FlashStorage::holdTime) && (held < kGridFollowLockMaxHold);
}

/// gridSelectedClip is a bare pointer kept for as long as the lock lasts, so it has to be checked
/// against the Song before anything is done with it. clearStoredClips() and removeClip() cover the
/// routes that announce themselves, but a Clip can stop being usable without either being called --
/// deleted through a path that doesn't reach removeClip(), or belonging to a Song that went away.
/// A pointer that no longer appears in the Song is dropped here rather than followed: following it
/// is how a param lookup ends up on a ParamManager whose collections have been taken away, which is
/// what E411 catches.
Clip* MidiFollow::getValidatedGridSelectedClip() {
	if (!gridSelectedClip) {
		return nullptr;
	}
	// Switched off while a lock was standing: the menu toggle drops it too, this is the backstop.
	if (!isGridLockEnabled()) {
		gridSelectedClip = nullptr;
		return nullptr;
	}
	if (!currentSong
	    || (currentSong->sessionClips.getIndexForClip(gridSelectedClip) == -1
	        && currentSong->arrangementOnlyClips.getIndexForClip(gridSelectedClip) == -1)) {
		gridSelectedClip = nullptr;
		return nullptr;
	}
	if (!gridSelectedClip->output) {
		gridSelectedClip = nullptr;
		return nullptr;
	}
	return gridSelectedClip;
}

/// Session view, Grid layout, Launch mode only -- Edit mode dispatches through a different
/// handler entirely and is untouched by any of this.
///
/// Grid taps launch clips constantly during a live set, and every one of them used to become
/// Follow's new target for however long the pad stayed down, gold-knob style. A live launch is
/// usually only down for a moment, but "a moment" is still long enough to catch a CC in transit
/// -- a control meant for the synth being built would land on the drum kit that was just
/// launched instead, and there was no way to launch a clip without briefly stealing the target.
///
/// A pad has to be held past Settings > Defaults > Hold Time -- the same threshold Shift,
/// button taps and Performance View's FX pad latch already use -- and released again before
/// kGridFollowLockMaxHold, before it can claim the selection; once claimed it is kept in
/// gridSelectedClip rather than re-read from whatever pad happens to be down. An ordinary
/// tap-to-launch never reaches the bottom of that window and a pad held down to read the track's
/// name off the display goes out the top of it, so neither disturbs Follow's target.
///
/// The release handler owns the lock transition. Until release confirms a valid gesture, MIDI
/// Follow keeps answering with the existing lock (or the ordinary active clip when no lock exists).
/// This keeps the control target synchronized with the pulsing lock indicator: crossing Hold Time
/// by itself cannot silently move a controller to a pad whose pulse has not yet been confirmed.
Clip* MidiFollow::getGridSelectedClip() {
	return getValidatedGridSelectedClip();
}

void MidiFollow::gridClipHeldForSelection(Clip* clip) {
	gridSelectedClip = clip;
}

/// returns activeClip for the selected output
/// special case for note and performance data where you want to let notes,
/// midi modulation sources (e.g. mod wheel), and MPE through to the active clip
Clip* MidiFollow::getActiveClip(ModelStack* modelStack) {
	// In Session grid view a Follow lock decides where notes and performance data go, exactly as
	// it already decides where CCs go (see getSelectedClip()). Without this, a launch tap on
	// another pad made that pad the current clip and the keys followed it, while the CCs and the
	// pulse stayed on the locked clip. The lock is claimed or released only by the hold gesture,
	// never by what is current. If the locked track has no active clip, the locked clip itself
	// takes the notes.
	RootUI* rootUI = getRootUI();
	if (rootUI && rootUI->getUIType() == UIType::SESSION
	    && currentSong->sessionLayout == SessionLayoutType::SessionLayoutTypeGrid) {
		Clip* locked = getValidatedGridSelectedClip();
		if (locked != nullptr && locked->type == ClipType::INSTRUMENT) {
			Clip* lockedActive = locked->output->getActiveClip();
			return lockedActive != nullptr ? lockedActive : locked;
		}
	}

	// Arranger audition pads select an output without changing the current clip. Use the same selection as CCs.
	Clip* clip = getSelectedClip();
	if (!clip && !isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW_AUDITION)
	    && !isUIModeActive(UI_MODE_HOLDING_ARRANGEMENT_ROW)) {
		clip = getCurrentClip();
	}
	if (!clip || clip->type != ClipType::INSTRUMENT || !clip->output) {
		return nullptr;
	}

	Output* output = clip->output;
	// Activate the selected clip only if its output is available; do not replace a clip that is playing.
	if (!clip->isActiveOnOutput() && currentPlaybackMode->isOutputAvailable(output)) {
		output->setActiveClip(modelStack->addTimelineCounter(clip));
	}
	return output->getActiveClip();
}

/// used to forward midi messages to specific tracks
const size_t MidiFollow::getTrackCount() const {
	size_t count = 0;
	Output* currentTrack = currentSong->firstOutput;
	while (currentTrack != nullptr) {
		if (currentTrack->getActiveClip() != nullptr) {
			++count;
		}
		currentTrack = currentTrack->next;
	}

	return count;
}

/// used to forward midi messages to specific tracks
Output* MidiFollow::getTrackFromIndex(uint32_t track_index, uint32_t maxTrack) {
	uint32_t count = 0;
	Output* currentTrack = currentSong->firstOutput;
	while (currentTrack != nullptr) {
		if (currentTrack->getActiveClip() != nullptr) {
			if (((maxTrack - 1) - count) == track_index) {
				return currentTrack;
			}

			++count;
		}
		currentTrack = currentTrack->next;
	}

	return nullptr;
}

namespace {
/// Fix #30: a Rudement effect that is switched Off in Community Features > Rudement upgrades takes
/// nothing from MIDI Follow, so its CCs (default or learned) do what they do in stock: nothing.
/// Sear, the 4-band EQ's two mid bands and the Gristleizer (Slicer included) are the effects whose
/// params have CCs. The params keep their values; only MIDI Follow stops reaching them.
/// `unpatchedId` is an unpatched param id without UNPATCHED_START: the shared ids are the same
/// number in the sound and global sets.
bool unpatchedParamSwitchedOff(int32_t unpatchedId) {
	if (unpatchedId == params::UNPATCHED_SEAR_TONE) {
		return !runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::EnableSear);
	}
	if (unpatchedId >= params::UNPATCHED_LOW_MID && unpatchedId <= params::UNPATCHED_HIGH_MID_FREQ) {
		return !runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::FourBandEq);
	}
	if (unpatchedId >= params::UNPATCHED_GRISTLE_ON && unpatchedId <= params::UNPATCHED_GRISTLE_BLEND) {
		return !runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::EnableGristleizer);
	}
	return false;
}

/// A sound-map id: patched below UNPATCHED_START, unpatched (offset by UNPATCHED_START) above.
bool soundParamSwitchedOff(int32_t soundParamId) {
	if (soundParamId == PARAM_ID_NONE) {
		return false;
	}
	if (soundParamId < params::UNPATCHED_START) {
		return soundParamId == params::LOCAL_SEAR && !runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::EnableSear);
	}
	return unpatchedParamSwitchedOff(soundParamId - params::UNPATCHED_START);
}

bool globalParamSwitchedOff(int32_t globalParamId) {
	return globalParamId != PARAM_ID_NONE && unpatchedParamSwitchedOff(globalParamId);
}

/// Whether the param a CC would reach in this clip belongs to a switched-Off effect. Audio clips and
/// kits with Affect Entire on use the global map, everything else the sound map - the same split
/// getModelStackWithParamForClip makes.
bool ccParamSwitchedOff(Clip* clip, int32_t soundParamId, int32_t globalParamId) {
	if (!clip) {
		return false;
	}
	bool global = clip->output->type == OutputType::AUDIO
	              || (clip->output->type == OutputType::KIT && ((InstrumentClip*)clip)->affectEntire);
	return global ? globalParamSwitchedOff(globalParamId) : soundParamSwitchedOff(soundParamId);
}
} // namespace

/// based on the current context, as determined by clip returned from the getSelectedClip function
/// obtain the modelStackWithParam for that context and return it so it can be used by midi follow
ModelStackWithAutoParam*
MidiFollow::getModelStackWithParam(ModelStackWithTimelineCounter* modelStackWithTimelineCounter, Clip* clip,
                                   int32_t soundParamId, int32_t globalParamId, bool displayError) {
	ModelStackWithAutoParam* modelStackWithParam = nullptr;

	// non-null clip means you're dealing with the clip context
	if (clip) {
		if (modelStackWithTimelineCounter) {
			modelStackWithParam =
			    getModelStackWithParamForClip(modelStackWithTimelineCounter, clip, soundParamId, globalParamId);
		}
	}

	if (displayError && (!modelStackWithParam || !modelStackWithParam->autoParam)) {
		displayParamControlError(soundParamId, globalParamId);
	}

	return modelStackWithParam;
}

ModelStackWithAutoParam*
MidiFollow::getModelStackWithParamForClip(ModelStackWithTimelineCounter* modelStackWithTimelineCounter, Clip* clip,
                                          int32_t soundParamId, int32_t globalParamId) {
	ModelStackWithAutoParam* modelStackWithParam = nullptr;
	OutputType outputType = clip->output->type;

	switch (outputType) {
	case OutputType::SYNTH:
		modelStackWithParam =
		    getModelStackWithParamForSynthClip(modelStackWithTimelineCounter, clip, soundParamId, globalParamId);
		break;
	case OutputType::KIT:
		modelStackWithParam =
		    getModelStackWithParamForKitClip(modelStackWithTimelineCounter, clip, soundParamId, globalParamId);
		break;
	case OutputType::AUDIO:
		modelStackWithParam =
		    getModelStackWithParamForAudioClip(modelStackWithTimelineCounter, clip, soundParamId, globalParamId);
		break;
	// explicit fallthrough cases
	case OutputType::CV:
	case OutputType::MIDI_OUT:
	case OutputType::NONE:;
	}

	return modelStackWithParam;
}

ModelStackWithAutoParam*
MidiFollow::getModelStackWithParamForSynthClip(ModelStackWithTimelineCounter* modelStackWithTimelineCounter, Clip* clip,
                                               int32_t soundParamId, int32_t globalParamId) {
	ModelStackWithAutoParam* modelStackWithParam = nullptr;
	params::Kind paramKind = params::Kind::NONE;
	int32_t paramID = PARAM_ID_NONE;

	if (soundParamId != PARAM_ID_NONE && soundParamId < params::UNPATCHED_START) {
		paramKind = params::Kind::PATCHED;
		paramID = soundParamId;
	}
	else if (soundParamId != PARAM_ID_NONE && soundParamId >= params::UNPATCHED_START) {
		paramKind = params::Kind::UNPATCHED_SOUND;
		paramID = soundParamId - params::UNPATCHED_START;
	}
	if ((paramKind != params::Kind::NONE) && (paramID != PARAM_ID_NONE)) {
		// Note: useMenuContext parameter will always be false for MidiFollow
		modelStackWithParam =
		    clip->output->getModelStackWithParam(modelStackWithTimelineCounter, clip, paramID, paramKind, true, false);
	}

	return modelStackWithParam;
}

ModelStackWithAutoParam*
MidiFollow::getModelStackWithParamForKitClip(ModelStackWithTimelineCounter* modelStackWithTimelineCounter, Clip* clip,
                                             int32_t soundParamId, int32_t globalParamId) {
	ModelStackWithAutoParam* modelStackWithParam = nullptr;
	params::Kind paramKind = params::Kind::NONE;
	int32_t paramID = PARAM_ID_NONE;
	InstrumentClip* instrumentClip = (InstrumentClip*)clip;

	if (!instrumentClip->affectEntire) {
		if (soundParamId != PARAM_ID_NONE && soundParamId < params::UNPATCHED_START) {
			paramKind = params::Kind::PATCHED;
			paramID = soundParamId;
		}
		else if (soundParamId != PARAM_ID_NONE && soundParamId >= params::UNPATCHED_START) {
			// don't allow control of Portamento in Kit's
			if (soundParamId - params::UNPATCHED_START != params::UNPATCHED_PORTAMENTO) {
				paramKind = params::Kind::UNPATCHED_SOUND;
				paramID = soundParamId - params::UNPATCHED_START;
			}
		}
	}
	else {
		if (globalParamId != PARAM_ID_NONE) {
			paramKind = params::Kind::UNPATCHED_GLOBAL;
			paramID = globalParamId;
		}
	}

	if ((paramKind != params::Kind::NONE) && (paramID != PARAM_ID_NONE)) {
		// Note: useMenuContext parameter will always be false for MidiFollow
		modelStackWithParam = clip->output->getModelStackWithParam(modelStackWithTimelineCounter, clip, paramID,
		                                                           paramKind, instrumentClip->affectEntire, false);
	}

	return modelStackWithParam;
}

ModelStackWithAutoParam*
MidiFollow::getModelStackWithParamForAudioClip(ModelStackWithTimelineCounter* modelStackWithTimelineCounter, Clip* clip,
                                               int32_t soundParamId, int32_t globalParamId) {
	ModelStackWithAutoParam* modelStackWithParam = nullptr;
	params::Kind paramKind = params::Kind::UNPATCHED_GLOBAL;
	int32_t paramID = globalParamId;

	if (paramID != PARAM_ID_NONE) {
		// Note: useMenuContext parameter will always be false for MidiFollow
		modelStackWithParam =
		    clip->output->getModelStackWithParam(modelStackWithTimelineCounter, clip, paramID, paramKind, true, false);
	}

	return modelStackWithParam;
}

/// Minimum gap between "can't control this" popups, in samples. At CC rate an unthrottled popup
/// per message overruns the OLED frame queue; half a second is slow enough for the display and
/// fast enough that the message still tracks what the player is doing.
constexpr uint32_t kParamControlErrorPopupInterval = (kSampleRate / 1000) * 500;

void MidiFollow::displayParamControlError(int32_t soundParamId, int32_t globalParamId) {
	params::Kind paramKind = params::Kind::NONE;
	int32_t paramID = PARAM_ID_NONE;

	if (soundParamId != PARAM_ID_NONE && soundParamId < params::UNPATCHED_START) {
		paramKind = params::Kind::PATCHED;
		paramID = soundParamId;
	}
	else if (soundParamId != PARAM_ID_NONE && soundParamId >= params::UNPATCHED_START) {
		paramKind = params::Kind::UNPATCHED_SOUND;
		paramID = soundParamId - params::UNPATCHED_START;
	}
	else if (globalParamId != PARAM_ID_NONE) {
		paramKind = params::Kind::UNPATCHED_GLOBAL;
		paramID = globalParamId;
	}

	if (paramID != PARAM_ID_NONE) {
		// A knob turn is a continuous stream of CCs, and every one that fails to resolve used to raise
		// its own popup. Each popup marks the display changed, which queues a full frame for DMA, and
		// the frame queue overflows long before the OLED can drain it -- that is FREEZE_WITH_ERROR("FULL")
		// in enqueueOLEDFrame(). Nothing is lost by showing the message once and letting it stand: the
		// player is told what cannot be controlled, and the next distinct failure still gets through.
		static uint32_t lastErrorPopupTime = 0;
		static bool haveShownErrorPopup = false;
		uint32_t now = AudioEngine::audioSampleTimer;
		if (haveShownErrorPopup && (uint32_t)(now - lastErrorPopupTime) < kParamControlErrorPopupInterval) {
			return;
		}
		lastErrorPopupTime = now;
		haveShownErrorPopup = true;

		if (display->haveOLED()) {
			DEF_STACK_STRING_BUF(popupMsg, 40);

			const char* name = getParamDisplayName(paramKind, paramID);
			if (name != l10n::get(l10n::String::STRING_FOR_NONE)) {
				popupMsg.append("Can't control: \n");
				popupMsg.append(name);
			}
			display->displayPopup(popupMsg.c_str());
		}
		else {
			display->displayPopup(l10n::get(l10n::String::STRING_FOR_PARAMETER_NOT_APPLICABLE));
		}
	}
}

/// a parameter can be learned to one cc at a time
/// for a given parameter, find and return the cc that has been learned (if any)
/// for the current midi follow controllable context
/// if no cc is found, then MIDI_CC_NONE (255) is returned
int32_t MidiFollow::getCCFromParam(params::Kind paramKind, int32_t paramID) {
	// a switched-Off Rudement effect has no CC as far as feedback goes (fix #30)
	if ((paramKind == params::Kind::PATCHED && soundParamSwitchedOff(paramID))
	    || ((paramKind == params::Kind::UNPATCHED_SOUND || paramKind == params::Kind::UNPATCHED_GLOBAL)
	        && unpatchedParamSwitchedOff(paramID))) {
		return MIDI_CC_NONE;
	}
	// audio clip or kit with affect entire enabled
	if (isGlobalEffectableContext()) {
		if (paramKind == params::Kind::UNPATCHED_GLOBAL) {
			return globalParamToCC[paramID];
		}
	}
	// synth clip or kit row
	else {
		if (paramKind == params::Kind::PATCHED) {
			return soundParamToCC[paramID];
		}
		else if (paramKind == params::Kind::UNPATCHED_SOUND) {
			return soundParamToCC[params::UNPATCHED_START + paramID];
		}
	}
	return MIDI_CC_NONE;
}

/// Check if midi follow is controlling the global effectable context
/// if so, we should only be controlling the global effectable parameters
bool MidiFollow::isGlobalEffectableContext() {
	// obtain clip for active context (for params that's only for the active mod controllable stack)
	Clip* clip = getSelectedOrActiveClip();
	if (clip != nullptr) {
		// audio clips are always global effectable
		if (clip->output->type == OutputType::AUDIO) {
			return true;
		}
		// kits may be global effectable depending on affect entire status
		else if (clip->output->type == OutputType::KIT) {
			bool affectEntire = ((InstrumentClip*)clip)->affectEntire;
			// if affect entire is enabled, then midi follow controls global effectable params
			if (affectEntire) {
				return true;
			}
		}
	}
	return false;
}

/// used to store the clip's for each note received so that note off's can be sent to the right clip
PLACE_SDRAM_DATA Clip* clipForLastNoteReceived[kMaxMIDIValue + 1] = {0};

/// The same for the per-track channels (Track 1-16): the clip each held note went to, per track channel. A track
/// channel is tied to a column POSITION, and a column can move while a key is down (grid column reorder, a track
/// deleted or losing its last clip), so a note-off sent by position can land on another track and leave the first
/// one stuck (review 6.2). Cleared and pruned exactly like clipForLastNoteReceived. 16 x 128 pointers = 8 KB.
PLACE_SDRAM_BSS Clip* trackClipForLastNoteReceived[kNumMIDIFollowChannelTrackTypes][kMaxMIDIValue + 1];

/// initializes the clipForLastNoteReceived array
/// called when swapping songs to make sure that you aren't using clips from the old song
void MidiFollow::clearStoredClips() {
	for (int32_t i = 0; i <= 127; i++) {
		clipForLastNoteReceived[i] = nullptr;
	}
	for (auto& perTrack : trackClipForLastNoteReceived) {
		for (Clip*& stored : perTrack) {
			stored = nullptr;
		}
	}
	gridSelectedClip = nullptr;
}

/// removes a specific clip pointer from the clipForLastNoteReceived array
/// if a clip is deleted, it should be removed from this array to ensure note off's don't get sent
/// to delete clips
void MidiFollow::removeClip(Clip* clip) {
	for (int32_t i = 0; i <= 127; i++) {
		if (clipForLastNoteReceived[i] == clip) {
			clipForLastNoteReceived[i] = nullptr;
		}
	}
	for (auto& perTrack : trackClipForLastNoteReceived) {
		for (Clip*& stored : perTrack) {
			if (stored == clip) {
				stored = nullptr;
			}
		}
	}
	if (gridSelectedClip == clip) {
		gridSelectedClip = nullptr;
	}
}

/// called from playback handler
/// determines whether a note message received is midi follow relevant
/// and should be routed to the active context or a specific track for further processing
void MidiFollow::noteMessageReceived(MIDICable& cable, bool on, int32_t channel, int32_t note, int32_t velocity,
                                     bool* doingMidiThru, bool shouldRecordNotesNowNow, ModelStack* modelStack) {
	// first try to process note received through regular midi follow channels (A/B/C) against the selected / active
	// clip
	Output* selected_track = noteMessageReceivedForSelectedOrActiveClip(
	    cable, on, channel, note, velocity, doingMidiThru, shouldRecordNotesNowNow, modelStack);

	// logic for forwarding message to specific track
	// get number of tracks
	auto track_count = getTrackCount();

	// Every track channel is looked at, not only those with a column right now: a note-off has to reach the clip its
	// note-on went to even if that column has since moved or gone (review 6.2).
	for (int32_t track_index = 0; track_index < kNumMIDIFollowChannelTrackTypes; ++track_index) {
		Output* track = (track_index < track_count) ? getTrackFromIndex(track_index, track_count) : nullptr;
		// next try to process note received through track midi follow channels (Track1-16)
		noteMessageReceivedForSpecificTrack(cable, on, channel, note, velocity, doingMidiThru, shouldRecordNotesNowNow,
		                                    modelStack, track, track_index, selected_track);
	}
}

/// determines whether a midi note received is midi follow relevant
/// and should be routed to the active context for further processing
Output* MidiFollow::noteMessageReceivedForSelectedOrActiveClip(MIDICable& cable, bool on, int32_t channel, int32_t note,
                                                               int32_t velocity, bool* doingMidiThru,
                                                               bool shouldRecordNotesNowNow, ModelStack* modelStack) {
	Output* selected_track = nullptr;

	MIDIMatchType match = checkMidiFollowMatch(cable, channel);
	if (match != MIDIMatchType::NO_MATCH) {
		if (note >= 0 && note <= 127) {
			Clip* clip;
			if (on) {
				clip = getActiveClip(modelStack);
			}
			else {
				// for note off's, see if a note on message was previously sent so you can
				// direct the note off to the right place
				clip = clipForLastNoteReceived[note];
			}

			selected_track = sendNoteToClip(cable, clip, match, on, channel, note, velocity, doingMidiThru,
			                                shouldRecordNotesNowNow, modelStack);
		}
		// all notes off
		else if (note == ALL_NOTES_OFF) {
			for (int32_t i = 0; i <= 127; i++) {
				if (clipForLastNoteReceived[i]) {
					selected_track = sendNoteToClip(cable, clipForLastNoteReceived[i], match, on, channel, i, velocity,
					                                doingMidiThru, shouldRecordNotesNowNow, modelStack);
				}
			}
		}
	}
	return selected_track;
}

/// determines whether a midi note received is midi follow relevant
/// and should be routed to a specific track for further processing
void MidiFollow::noteMessageReceivedForSpecificTrack(MIDICable& cable, bool on, int32_t channel, int32_t note,
                                                     int32_t velocity, bool* doingMidiThru,
                                                     bool shouldRecordNotesNowNow, ModelStack* modelStack,
                                                     Output* specific_track, int32_t specific_track_index,
                                                     Output* selected_track) {
	if (specific_track_index < 0 || specific_track_index >= kNumMIDIFollowChannelTrackTypes) {
		return;
	}
	MIDIMatchType match = checkMidiFollowMatchForSpecificTrack(cable, channel, specific_track_index);
	if (match == MIDIMatchType::NO_MATCH) {
		return;
	}
	Clip** stored = trackClipForLastNoteReceived[specific_track_index];

	// A note-off goes where its note-on went, whatever column that track is in now (review 6.2)
	if (!on && note >= 0 && note <= 127 && stored[note] != nullptr) {
		Clip* clip = stored[note];
		stored[note] = nullptr;
		sendNoteToClip(cable, clip, match, on, channel, note, velocity, doingMidiThru, shouldRecordNotesNowNow,
		               modelStack, false);
		return;
	}

	// all notes off: first whatever is still held through this track channel, wherever it went
	if (note == ALL_NOTES_OFF) {
		for (int32_t i = 0; i <= 127; i++) {
			if (stored[i] != nullptr) {
				Clip* clip = stored[i];
				stored[i] = nullptr;
				sendNoteToClip(cable, clip, match, on, channel, i, velocity, doingMidiThru, shouldRecordNotesNowNow,
				               modelStack, false);
			}
		}
	}

	// if track is not null and we did not already send message to this track through A/B/C
	if (specific_track == nullptr || specific_track == selected_track) {
		return;
	}

	// obtain active clip for specific track
	Clip* clip = specific_track->getActiveClip();

	if (note >= 0 && note <= 127) {
		Output* sentTo = sendNoteToClip(cable, clip, match, on, channel, note, velocity, doingMidiThru,
		                                shouldRecordNotesNowNow, modelStack, false);
		if (on && sentTo != nullptr && clip != nullptr && clip->type == ClipType::INSTRUMENT) {
			stored[note] = clip;
		}
	}
	// all notes off
	else if (note == ALL_NOTES_OFF) {
		for (int32_t i = 0; i <= 127; i++) {
			sendNoteToClip(cable, clip, match, on, channel, i, velocity, doingMidiThru, shouldRecordNotesNowNow,
			               modelStack, false);
		}
	}
}

Output* MidiFollow::sendNoteToClip(MIDICable& cable, Clip* clip, MIDIMatchType match, bool on, int32_t channel,
                                   int32_t note, int32_t velocity, bool* doingMidiThru, bool shouldRecordNotesNowNow,
                                   ModelStack* modelStack, bool updateClipForLastNoteReceived) {
	Output* selected_track = nullptr;

	// Only send if not muted - but let note-offs through always, for safety
	if (clip && (!on || currentSong->isOutputActiveInArrangement(clip->output))) {
		selected_track = clip->output;

		// ensure output is a kit or melodic instrument
		if (clip->type != ClipType::INSTRUMENT) {
			// if it's an audio clip, return the track so it can be skipped by specific track processing
			return selected_track;
		}

		ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);
		if (modelStackWithTimelineCounter) {
			// Definitely don't record if muted in arrangement
			bool shouldRecordNotes = shouldRecordNotesNowNow && currentSong->isOutputActiveInArrangement(clip->output);
			if (clip->output->type == OutputType::KIT) {
				auto kit = (Kit*)clip->output;
				kit->receivedNoteForKit(modelStackWithTimelineCounter, cable, on, channel,
				                        note - midiEngine.midiFollowKitRootNote, velocity, shouldRecordNotes,
				                        doingMidiThru, (InstrumentClip*)clip);
			}
			else {
				MelodicInstrument* melodicInstrument = (MelodicInstrument*)clip->output;
				melodicInstrument->receivedNote(modelStackWithTimelineCounter, cable, on, channel, match, note,
				                                velocity, shouldRecordNotes, doingMidiThru);
			}
			// don't update if we're sending note to a specific track
			if (updateClipForLastNoteReceived) {
				if (on) {
					clipForLastNoteReceived[note] = clip;
				}
				else {
					if (note >= 0 && note <= 127) {
						clipForLastNoteReceived[note] = nullptr;
					}
				}
			}
		}
	}
	return selected_track;
}

/// called from playback handler
/// determines whether a midi cc received is midi follow relevant
/// and should be routed to the active context or a specific track for further processing
void MidiFollow::midiCCReceived(MIDICable& cable, uint8_t channel, uint8_t ccNumber, uint8_t ccValue,
                                bool* doingMidiThru, ModelStack* modelStack) {
	// first try to process cc received through regular midi follow channels (A/B/C) against the selected / active clip
	Output* selected_track =
	    midiCCReceivedForSelectedOrActiveClip(cable, channel, ccNumber, ccValue, doingMidiThru, modelStack);

	// logic for forwarding message to specific track
	// get number of tracks
	auto track_count = getTrackCount();

	if (track_count != 0) {
		// iterate through all the instruments
		for (int32_t track_index = 0; track_index < track_count; ++track_index) {
			// ignore track outputs > maximum number of midi follow track channels we have
			if (track_index >= kNumMIDIFollowChannelTrackTypes) {
				break;
			}
			Output* track = getTrackFromIndex(track_index, track_count);
			// if track is not null and we did not already send message to this track above
			if (track != nullptr && track != selected_track) {
				// next try to process cc received through track midi follow channels (Track1-16)
				midiCCReceivedForSpecificTrack(cable, channel, ccNumber, ccValue, doingMidiThru, modelStack, track,
				                               track_index);
			}
		}
	}
}

namespace {
/// Which params the card's MIDIFollow.XML actually named, filled while reading it. Indexed like
/// soundParamToCC / globalParamToCC; 256 covers any uint8_t param id.
std::array<bool, 256> soundParamInFile{};
std::array<bool, 256> globalParamInFile{};
} // namespace

namespace {
/// Morph's sweep is a SONG parameter, but MIDI Follow always resolves a clip (in Song view, the
/// active clip of the track under the cursor) and only ever reaches that clip's params, so the
/// default Morph CC could never reach Morph. In the song-level views - Song, Arranger and
/// Performance - the Morph CC goes straight to the song's Morph param instead. In a clip view it
/// stays that clip's CC. The default Morph CC (4) is not a sound param, so this route takes
/// nothing away from stock (fix #22: it used to be 102, upstream's Env 3 attack).
bool morphCCGoesToSong() {
	RootUI* rootUI = getRootUI();
	if (!rootUI || !currentSong) {
		return false;
	}
	switch (rootUI->getUIType()) {
	case UIType::SESSION:
	case UIType::ARRANGER:
	case UIType::PERFORMANCE:
		return true;
	case UIType::AUTOMATION:
		return automationView.onArrangerView;
	default:
		return false;
	}
}

/// Moves the song's Morph param from an incoming CC, the same way a learned param is moved:
/// takeover mode applies, and the popup shows when MIDI Follow's display-param option is on.
/// Morph::apply() reads this param every tick, so setting it is all a sweep needs.
void receivedMorphCC(MIDICable& cable, int32_t ccNumber, int32_t ccValue) {
	Song* song = currentSong;
	char modelStackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, song);
	ModelStackWithThreeMainThings* three = modelStack->addTimelineCounter(song)->addOtherTwoThingsButNoNoteRow(
	    &song->globalEffectable, &song->paramManager);
	if (!three) {
		return;
	}
	ModelStackWithAutoParam* withParam = three->getUnpatchedAutoParamFromId(params::UNPATCHED_MORPH);
	if (!withParam || !withParam->autoParam) {
		return;
	}
	int32_t knobPos =
	    withParam->paramCollection->paramValueToKnobPos(withParam->autoParam->getCurrentValue(), withParam);
	int32_t newKnobPos = MidiTakeover::calculateKnobPos(cable, knobPos, ccValue, nullptr, true, ccNumber, false);
	if (newKnobPos == knobPos) {
		return;
	}
	int32_t newValue = withParam->paramCollection->knobPosToParamValue(newKnobPos, withParam);
	withParam->autoParam->setValuePossiblyForRegion(newValue, withParam, 0, 0);
	if (midiEngine.midiFollowDisplayParam) {
		view.displayModEncoderValuePopup(params::Kind::UNPATCHED_GLOBAL, params::UNPATCHED_MORPH, newKnobPos);
	}
	view.setKnobIndicatorLevels();
}
} // namespace

/// determines whether a midi cc received is midi follow relevant
/// and should be routed to the active context for further processing
Output* MidiFollow::midiCCReceivedForSelectedOrActiveClip(MIDICable& cable, uint8_t channel, uint8_t ccNumber,
                                                          uint8_t ccValue, bool* doingMidiThru,
                                                          ModelStack* modelStack) {
	Output* selected_track = nullptr;

	MIDIMatchType match = checkMidiFollowMatch(cable, channel);
	if (match != MIDIMatchType::NO_MATCH) {
		// Morph's CC drives the song's Morph sweep in the song-level views, not the active clip.
		if ((match == MIDIMatchType::MPE_MASTER || match == MIDIMatchType::CHANNEL)
		    && ccToGlobalParam[ccNumber] == params::UNPATCHED_MORPH && morphCCGoesToSong()) {
			receivedMorphCC(cable, ccNumber, ccValue);
			return nullptr;
		}

		// obtain clip for active context (for params that's only for the active mod controllable stack)
		Clip* clip = getSelectedOrActiveClip();

		bool isMIDIClip = false;
		bool isCVClip = false;
		if (clip) {
			if (clip->output->type == OutputType::MIDI_OUT) {
				isMIDIClip = true;
			}
			if (clip->output->type == OutputType::CV) {
				isCVClip = true;
			}
			selected_track = clip->output;
		}

		// don't offer to handleReceivedCC if it's a MIDI or CV Clip
		// this is because this function is used to control internal deluge parameters only (patched, unpatched)
		// midi/cv clip cc parameters are handled below in the offerReceivedCCToMelodicInstrument function
		if (clip && !isMIDIClip && !isCVClip
		    && (match == MIDIMatchType::MPE_MASTER || match == MIDIMatchType::CHANNEL)) {
			// if midi follow feedback and feedback filter is enabled,
			// check time elapsed since last midi cc was sent with midi feedback for this same ccNumber
			// if it was greater or equal than 1 second ago, allow received midi cc to go through
			// this helps avoid additional processing of midi cc's received
			if (!isFeedbackEnabled()
			    || (isFeedbackEnabled()
			        && (!midiEngine.midiFollowFeedbackFilter
			            || (midiEngine.midiFollowFeedbackFilter
			                && ((AudioEngine::audioSampleTimer - timeLastCCSent[ccNumber]) >= kSampleRate))))) {
				// setup model stack for the active context
				if (modelStack) {
					auto modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

					if (modelStackWithTimelineCounter) {
						// See if it's learned to a parameter
						handleReceivedCC(cable, *modelStackWithTimelineCounter, clip, ccNumber, ccValue);
					}
				}
			}
		}
		// for these cc's, always use the active clip for the output selected
		clip = getActiveClip(modelStack);
		// these cc's are only relevant for instrument clips
		if (clip && clip->type == ClipType::INSTRUMENT) {
			ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);
			if (modelStackWithTimelineCounter) {
				if (clip->output->type == OutputType::KIT) {
					Kit* kit = (Kit*)clip->output;
					kit->receivedCCForKit(modelStackWithTimelineCounter, cable, match, channel, ccNumber, ccValue,
					                      doingMidiThru, clip);
				}
				else {
					MelodicInstrument* melodicInstrument = (MelodicInstrument*)clip->output;
					melodicInstrument->receivedCC(modelStackWithTimelineCounter, cable, match, channel, ccNumber,
					                              ccValue, doingMidiThru);
				}
			}
		}
	}
	return selected_track;
}

/// determines whether a midi cc received is midi follow relevant
/// and should be routed to a specific track for further processing
void MidiFollow::midiCCReceivedForSpecificTrack(MIDICable& cable, uint8_t channel, uint8_t ccNumber, uint8_t ccValue,
                                                bool* doingMidiThru, ModelStack* modelStack, Output* specific_track,
                                                int32_t specific_track_index) {
	MIDIMatchType match = checkMidiFollowMatchForSpecificTrack(cable, channel, specific_track_index);
	if (match != MIDIMatchType::NO_MATCH) {
		// obtain active clip for specific track
		Clip* clip = specific_track->getActiveClip();

		bool isMIDIClip = false;
		bool isCVClip = false;

		if (clip != nullptr) {
			if (ccNumber == MIDI_CC_MUTE) {
				if (ccValue > 0) {
					session.toggleClipStatus(clip, nullptr, Buttons::isShiftButtonPressed(), kMIDIKeyInputLatency);
				}
				return;
			}
			else if (ccNumber == MIDI_CC_SOLO) {
				if (ccValue > 0) {
					session.soloClipAction(clip, Buttons::isShiftButtonPressed(), kMIDIKeyInputLatency);
				}
				return;
			}
			else if (specific_track->type == OutputType::MIDI_OUT) {
				isMIDIClip = true;
			}
			else if (specific_track->type == OutputType::CV) {
				isCVClip = true;
			}

			// don't offer to handleReceivedCC if it's a MIDI or CV Clip
			// this is because this function is used to control internal deluge parameters only (patched, unpatched)
			// midi/cv clip cc parameters are handled below in the offerReceivedCCToMelodicInstrument function
			if (!isMIDIClip && !isCVClip && (match == MIDIMatchType::MPE_MASTER || match == MIDIMatchType::CHANNEL)) {
				// if midi follow feedback and feedback filter is enabled,
				// check time elapsed since last midi cc was sent with midi feedback for this same ccNumber
				// if it was greater or equal than 1 second ago, allow received midi cc to go through
				// this helps avoid additional processing of midi cc's received
				if (!isFeedbackEnabled()
				    || (isFeedbackEnabled()
				        && (!midiEngine.midiFollowFeedbackFilter
				            || (midiEngine.midiFollowFeedbackFilter
				                && ((AudioEngine::audioSampleTimer - timeLastCCSent[ccNumber]) >= kSampleRate))))) {
					// setup model stack for the active context
					if (modelStack) {
						auto modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

						if (modelStackWithTimelineCounter) {
							// See if it's learned to a parameter
							handleReceivedCC(cable, *modelStackWithTimelineCounter, clip, ccNumber, ccValue);
						}
					}
				}
			}
			if (clip->type == ClipType::INSTRUMENT) {
				ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);
				if (modelStackWithTimelineCounter) {
					if (specific_track->type == OutputType::KIT) {
						Kit* kit = (Kit*)specific_track;
						kit->receivedCCForKit(modelStackWithTimelineCounter, cable, match, channel, ccNumber, ccValue,
						                      doingMidiThru, clip);
					}
					else {
						MelodicInstrument* melodicInstrument = (MelodicInstrument*)specific_track;
						melodicInstrument->receivedCC(modelStackWithTimelineCounter, cable, match, channel, ccNumber,
						                              ccValue, doingMidiThru);
					}
				}
			}
		}
	}
}

/// checks if the ccNumber received has been learned to any parameters in midi learning view
/// if the cc has been learned, it sets the new value for that parameter
/// this function works by first checking the active context to see if there is an active clip
/// to determine if the cc intends to control a song level or clip level parameter
void MidiFollow::handleReceivedCC(MIDICable& cable, ModelStackWithTimelineCounter& modelStackWithTimelineCounter,
                                  Clip* clip, int32_t ccNumber, int32_t ccValue) {

	int32_t modPos = 0;
	int32_t modLength = 0;
	bool isStepEditing = false;

	if (modelStackWithTimelineCounter.timelineCounterIsSet()) {
		TimelineCounter* timelineCounter = modelStackWithTimelineCounter.getTimelineCounter();

		// Only if this exact TimelineCounter is having automation step-edited, we can set the value for just a
		// region.
		if (view.modLength && timelineCounter == view.activeModControllableModelStack.getTimelineCounterAllowNull()) {
			modPos = view.modPos;
			modLength = view.modLength;
			isStepEditing = true;
		}

		timelineCounter->possiblyCloneForArrangementRecording(&modelStackWithTimelineCounter);
	}

	// directly access the parameter from the CC number
	uint8_t soundParamId = ccToSoundParam[ccNumber];
	uint8_t globalParamId = ccToGlobalParam[ccNumber];
	if (soundParamId == PARAM_ID_NONE && globalParamId == PARAM_ID_NONE) {
		// Abort
		return;
	}
	// A switched-Off Rudement effect's CC does nothing, as in stock (fix #30)
	if (ccParamSwitchedOff(clip, soundParamId, globalParamId)) {
		return;
	}

	ModelStackWithAutoParam* modelStackWithParam = getModelStackWithParam(
	    &modelStackWithTimelineCounter, clip, soundParamId, globalParamId, midiEngine.midiFollowDisplayParam);
	// check if model stack is valid
	if (modelStackWithParam && modelStackWithParam->autoParam) {
		int32_t currentValue;

		// get current value
		if (isStepEditing) {
			currentValue = modelStackWithParam->autoParam->getValuePossiblyAtPos(modPos, modelStackWithParam);
		}
		else {
			currentValue = modelStackWithParam->autoParam->getCurrentValue();
		}

		// convert current value to knobPos to compare to cc value being received
		int32_t knobPos = modelStackWithParam->paramCollection->paramValueToKnobPos(currentValue, modelStackWithParam);

		// calculate new knob position based on cc value received and deluge current value
		int32_t newKnobPos =
		    MidiTakeover::calculateKnobPos(cable, knobPos, ccValue, nullptr, true, ccNumber, isStepEditing);

		// is the cc being received for the same value as the current knob pos? If so, do nothing
		if (newKnobPos != knobPos) {
			// Convert the New Knob Position to a Parameter Value
			int32_t newValue =
			    modelStackWithParam->paramCollection->knobPosToParamValue(newKnobPos, modelStackWithParam);

			// Set the new Parameter Value for the MIDI Learned Parameter
			modelStackWithParam->autoParam->setValuePossiblyForRegion(newValue, modelStackWithParam, modPos, modLength);

			// check if you're currently editing the same learned param in automation view or
			// performance view if so, you will need to refresh the automation editor grid or the
			// performance view
			bool editingParamInAutomationOrPerformanceView = false;
			RootUI* rootUI = getRootUI();
			if (rootUI == &automationView || rootUI == &performanceView) {
				int32_t id = modelStackWithParam->paramId;
				params::Kind kind = modelStackWithParam->paramCollection->getParamKind();

				if (rootUI == &automationView) {
					// pass the current clip because you want to check that you're editing the param
					// for the same clip active in automation view
					editingParamInAutomationOrPerformanceView =
					    automationView.possiblyRefreshAutomationEditorGrid(clip, kind, id);
				}
				else {
					editingParamInAutomationOrPerformanceView =
					    performanceView.possiblyRefreshPerformanceViewDisplay(kind, id, newKnobPos);
				}
			}

			// check if you should display name of the parameter that was changed and the value that
			// has been set if you're in the automation view editor or performance view non-editing
			// mode don't display popup if you're currently editing the same param
			if (midiEngine.midiFollowDisplayParam && !editingParamInAutomationOrPerformanceView) {
				params::Kind kind = modelStackWithParam->paramCollection->getParamKind();
				view.displayModEncoderValuePopup(kind, modelStackWithParam->paramId, newKnobPos);
			}
		}
	}
}

MIDIFollowChannelType MidiFollow::getChannelTypeForTrackFeedback() {
	// obtain clip for active context
	Clip* clip = getSelectedOrActiveClip();

	// check if clip is valid
	if (clip) {
		// get track
		Output* selected_track = clip->output;

		// get number of tracks
		auto track_count = getTrackCount();

		if (track_count != 0) {
			// iterate through all the instruments
			for (int32_t track_index = 0; track_index < track_count; ++track_index) {
				// ignore track outputs > maximum number of midi follow track channels we have
				if (track_index >= kNumMIDIFollowChannelTrackTypes) {
					break;
				}
				Output* track = getTrackFromIndex(track_index, track_count);
				// if track is not null and track is the selected track
				if (track != nullptr && track == selected_track) {
					auto i = kNumMIDIFollowChannelTypes + track_index;
					if (i < kNumMIDIFollowChannelTypesIncludingTracks) {
						return static_cast<MIDIFollowChannelType>(i);
					}
				}
			}
		}
	}
	return MIDIFollowChannelType::NONE;
}

/// Add a configured MIDI Follow channel type to the feedback target list.
/// Returns false when the type is not a real feedback target, has not been learned, is a duplicate MIDI channel,
/// or would exceed the fixed feedback target list.
bool MidiFollow::addChannelTypeForFeedback(FeedbackChannelTypes& feedbackChannelTypes, size_t& numChannelTypes,
                                           MIDIFollowChannelType feedbackChannelType) {
	// Track feedback returns NONE when the selected clip does not belong to a configured track channel.
	if (feedbackChannelType == MIDIFollowChannelType::NONE) {
		return false;
	}

	auto channelTypeIndex = util::to_underlying(feedbackChannelType);
	// Only A/B/C and Track1-16 have LearnedMIDI slots.
	if (channelTypeIndex >= kNumMIDIFollowChannelTypesIncludingTracks) {
		return false;
	}

	LearnedMIDI& midiInput = midiEngine.midiFollowChannelType[channelTypeIndex];
	// A channel type with no learned MIDI channel cannot receive feedback.
	if (midiInput.channelOrZone == MIDI_CHANNEL_NONE) {
		return false;
	}

	// Combined feedback modes can resolve to the same MIDI channel through Track and A/B/C; send once.
	for (size_t i = 0; i < numChannelTypes; i++) {
		LearnedMIDI& existingMidiInput = midiEngine.midiFollowChannelType[util::to_underlying(feedbackChannelTypes[i])];
		if (existingMidiInput.channelOrZone == midiInput.channelOrZone) {
			return false;
		}
	}

	// Keep writes inside the fixed-size feedback target buffer.
	if (numChannelTypes >= feedbackChannelTypes.size()) {
		return false;
	}

	feedbackChannelTypes[numChannelTypes] = feedbackChannelType;
	numChannelTypes++;
	return true;
}

/// Resolve the configured MIDI Follow feedback mode into one or more learned channel types.
/// Combined Track + A/B/C modes add Track first, then the regular channel, so duplicate gating happens in order.
size_t MidiFollow::getChannelTypesForFeedback(FeedbackChannelTypes& feedbackChannelTypes) {
	feedbackChannelTypes.fill(MIDIFollowChannelType::NONE);

	size_t numChannelTypes = 0;
	MIDIFollowFeedbackChannelType feedbackChannelType = midiEngine.midiFollowFeedbackChannelType;

	switch (feedbackChannelType) {
	case MIDIFollowFeedbackChannelType::A:
		// Feedback is sent only to regular follow channel A when it is configured.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, MIDIFollowChannelType::A);
		break;

	case MIDIFollowFeedbackChannelType::B:
		// Feedback is sent only to regular follow channel B when it is configured.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, MIDIFollowChannelType::B);
		break;

	case MIDIFollowFeedbackChannelType::C:
		// Feedback is sent only to regular follow channel C when it is configured.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, MIDIFollowChannelType::C);
		break;

	case MIDIFollowFeedbackChannelType::Track:
		// Feedback follows the configured track channel for the selected clip.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, getChannelTypeForTrackFeedback());
		break;

	case MIDIFollowFeedbackChannelType::TrackAndA:
		// Track feedback has priority; channel A is added only if configured and not the same MIDI channel.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, getChannelTypeForTrackFeedback());
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, MIDIFollowChannelType::A);
		break;

	case MIDIFollowFeedbackChannelType::TrackAndB:
		// Track feedback has priority; channel B is added only if configured and not the same MIDI channel.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, getChannelTypeForTrackFeedback());
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, MIDIFollowChannelType::B);
		break;

	case MIDIFollowFeedbackChannelType::TrackAndC:
		// Track feedback has priority; channel C is added only if configured and not the same MIDI channel.
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, getChannelTypeForTrackFeedback());
		addChannelTypeForFeedback(feedbackChannelTypes, numChannelTypes, MIDIFollowChannelType::C);
		break;

	case MIDIFollowFeedbackChannelType::NONE:
	case MIDIFollowFeedbackChannelType::INVALID:
		// Feedback is disabled, or the saved setting was not recognized.
		break;
	}

	return numChannelTypes;
}

/// called when updating the context,
/// e.g. switching from song to clip, changing instruments presets, peeking a clip in song view
/// this function:
/// 1) checks the active context
/// 2) sets up the model stack for that context
/// 3) checks what parameters have been learned and obtains the model stack for those params
/// 4) sends midi feedback of the current parameter value to the cc numbers learned to those parameters
void MidiFollow::sendCCWithoutModelStackForMidiFollowFeedback(bool isAutomation) {
	FeedbackChannelTypes feedbackChannelTypes;
	size_t numChannelTypes = getChannelTypesForFeedback(feedbackChannelTypes);
	if (numChannelTypes == 0) {
		return;
	}

	char modelStackMemory[MODEL_STACK_MAX_SIZE];

	ModelStackWithTimelineCounter* modelStackWithTimelineCounter = nullptr;

	// obtain clip for active context
	Clip* clip = getSelectedOrActiveClip();

	// setup model stack for the active context
	if (clip) {
		ModelStack* modelStack = setupModelStackWithSong(modelStackMemory, currentSong);
		if (modelStack) {
			modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);
		}
	}

	// check that model stack is valid
	if (modelStackWithTimelineCounter) {
		int32_t modPos = 0;
		bool isStepEditing = false;

		if (modelStackWithTimelineCounter->timelineCounterIsSet()) {
			TimelineCounter* timelineCounter = modelStackWithTimelineCounter->getTimelineCounter();

			// Only if this exact TimelineCounter is having automation step-edited, we can send the value for just a
			// region.
			if (view.modLength
			    && timelineCounter == view.activeModControllableModelStack.getTimelineCounterAllowNull()) {

				// don't send automation feedback if you're step editing
				if (isAutomation) {
					return;
				}

				modPos = view.modPos;
				isStepEditing = true;
			}
		}

		// loop through all params to see if any parameters have been learned
		for (int32_t ccNumber = 0; ccNumber <= kMaxMIDIValue; ccNumber++) {
			uint8_t soundParamId = ccToSoundParam[ccNumber];
			uint8_t globalParamId = ccToGlobalParam[ccNumber];
			// no feedback for a switched-Off Rudement effect (fix #30)
			if (ccParamSwitchedOff(clip, soundParamId, globalParamId)) {
				continue;
			}
			// obtain the model stack for the parameter that has been learned
			ModelStackWithAutoParam* modelStackWithParam =
			    getModelStackWithParam(modelStackWithTimelineCounter, clip, soundParamId, globalParamId, false);
			// check that model stack is valid
			if (modelStackWithParam && modelStackWithParam->autoParam) {
				if (!isAutomation || (isAutomation && modelStackWithParam->autoParam->isAutomated())) {
					int32_t currentValue;
					// obtain current value of the learned parameter
					if (isStepEditing) {
						currentValue =
						    modelStackWithParam->autoParam->getValuePossiblyAtPos(modPos, modelStackWithParam);
					}
					else {
						currentValue = modelStackWithParam->autoParam->getCurrentValue();
					}

					// convert current value to a knob position
					int32_t knobPos =
					    modelStackWithParam->paramCollection->paramValueToKnobPos(currentValue, modelStackWithParam);

					// send midi feedback to the ccNumber learned to the param with the current knob
					// position
					sendCCForMidiFollowFeedback(feedbackChannelTypes, numChannelTypes, ccNumber, knobPos);
				}
			}
		}
	}
}

/// Resolve the current MIDI Follow feedback configuration, then send this learned CC value to each target.
/// Called when updating parameter values using mod (gold) encoders or the select encoder in the soundEditor menu.
/// Also called when updating the context, e.g. switching from song to clip, changing instruments presets, peeking a
/// clip in song view.
void MidiFollow::sendCCForMidiFollowFeedback(int32_t ccNumber, int32_t knobPos) {
	FeedbackChannelTypes feedbackChannelTypes;
	size_t numChannelTypes = getChannelTypesForFeedback(feedbackChannelTypes);
	sendCCForMidiFollowFeedback(feedbackChannelTypes, numChannelTypes, ccNumber, knobPos);
}

/// Send this learned CC value to each resolved feedback target.
/// The target list is expected to have already been filtered for configured channels and duplicate MIDI channels.
void MidiFollow::sendCCForMidiFollowFeedback(FeedbackChannelTypes const& feedbackChannelTypes, size_t numChannelTypes,
                                             int32_t ccNumber, int32_t knobPos) {
	for (size_t i = 0; i < numChannelTypes; i++) {
		sendCCForMidiFollowFeedback(feedbackChannelTypes[i], ccNumber, knobPos);
	}
}

/// Send this learned CC value to a single MIDI Follow feedback target.
/// MPE zones send on their master channel while keeping the original channel/zone as the output filter.
void MidiFollow::sendCCForMidiFollowFeedback(MIDIFollowChannelType feedbackChannelType, int32_t ccNumber,
                                             int32_t knobPos) {
	LearnedMIDI& midiInput = midiEngine.midiFollowChannelType[util::to_underlying(feedbackChannelType)];

	int32_t channel = midiInput.channelOrZone;
	if (midiInput.isForMPEZone()) {
		channel = midiInput.getMasterChannel();
	}

	int32_t midiOutputFilter = midiInput.channelOrZone;

	midiEngine.sendCC(this, channel, ccNumber, knobPos + kKnobPosOffset, midiOutputFilter);

	timeLastCCSent[ccNumber] = AudioEngine::audioSampleTimer;
}

/// called from playback handler
/// determines whether a pitch bend received is midi follow relevant
/// and should be routed to the active context or a specific track for further processing
void MidiFollow::pitchBendReceived(MIDICable& cable, uint8_t channel, uint8_t data1, uint8_t data2, bool* doingMidiThru,
                                   ModelStack* modelStack) {
	// first try to process pitch bend received through regular midi follow channels (A/B/C) against the selected /
	// active clip
	Output* selected_track =
	    pitchBendReceivedForSelectedOrActiveClip(cable, channel, data1, data2, doingMidiThru, modelStack);

	// logic for forwarding message to specific track
	// get number of tracks
	auto track_count = getTrackCount();

	if (track_count != 0) {
		// iterate through all the instruments
		for (int32_t track_index = 0; track_index < track_count; ++track_index) {
			// ignore track outputs > maximum number of midi follow track channels we have
			if (track_index >= kNumMIDIFollowChannelTrackTypes) {
				break;
			}
			Output* track = getTrackFromIndex(track_index, track_count);
			// if track is not null and we did not already send message to this track above
			if (track != nullptr && track != selected_track) {
				// next try to process pitch bend received through track midi follow channels (Track1-16)
				pitchBendReceivedForSpecificTrack(cable, channel, data1, data2, doingMidiThru, modelStack, track,
				                                  track_index);
			}
		}
	}
}

/// determines whether a pitch bend received is midi follow relevant
/// and should be routed to the active context for further processing
Output* MidiFollow::pitchBendReceivedForSelectedOrActiveClip(MIDICable& cable, uint8_t channel, uint8_t data1,
                                                             uint8_t data2, bool* doingMidiThru,
                                                             ModelStack* modelStack) {
	Output* selected_track = nullptr;

	MIDIMatchType match = checkMidiFollowMatch(cable, channel);
	if (match != MIDIMatchType::NO_MATCH) {
		// obtain clip for active context
		Clip* clip = getActiveClip(modelStack);
		if (clip) {
			selected_track = clip->output;

			// ensure output is a kit or melodic instrument
			if (clip->type != ClipType::INSTRUMENT) {
				// if it's an audio clip, return the track so it can be skipped by specific track processing
				return selected_track;
			}

			ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

			if (modelStackWithTimelineCounter) {
				if (clip->output->type == OutputType::KIT) {
					Kit* kit = (Kit*)clip->output;
					kit->receivedPitchBendForKit(modelStackWithTimelineCounter, cable, match, channel, data1, data2,
					                             doingMidiThru);
				}
				else {
					MelodicInstrument* melodicInstrument = (MelodicInstrument*)clip->output;
					melodicInstrument->receivedPitchBend(modelStackWithTimelineCounter, cable, match, channel, data1,
					                                     data2, doingMidiThru);
				}
			}
		}
	}
	return selected_track;
}

/// determines whether a pitch bend received is midi follow relevant
/// and should be routed to a specific track for further processing
void MidiFollow::pitchBendReceivedForSpecificTrack(MIDICable& cable, uint8_t channel, uint8_t data1, uint8_t data2,
                                                   bool* doingMidiThru, ModelStack* modelStack, Output* specific_track,
                                                   int32_t specific_track_index) {
	MIDIMatchType match = checkMidiFollowMatchForSpecificTrack(cable, channel, specific_track_index);
	if (match != MIDIMatchType::NO_MATCH) {
		// obtain active clip for specific track
		Clip* clip = specific_track->getActiveClip();
		if (clip && clip->type == ClipType::INSTRUMENT) {
			ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

			if (modelStackWithTimelineCounter) {
				if (clip->output->type == OutputType::KIT) {
					Kit* kit = (Kit*)clip->output;
					kit->receivedPitchBendForKit(modelStackWithTimelineCounter, cable, match, channel, data1, data2,
					                             doingMidiThru);
				}
				else {
					MelodicInstrument* melodicInstrument = (MelodicInstrument*)clip->output;
					melodicInstrument->receivedPitchBend(modelStackWithTimelineCounter, cable, match, channel, data1,
					                                     data2, doingMidiThru);
				}
			}
		}
	}
}

/// called from playback handler
/// determines whether aftertouch received is midi follow relevant
/// and should be routed to the active context or a specific track for further processing
void MidiFollow::aftertouchReceived(MIDICable& cable, int32_t channel, int32_t value, int32_t noteCode,
                                    bool* doingMidiThru, ModelStack* modelStack) {
	// first try to process after touch received through regular midi follow channels (A/B/C) against the selected /
	// active clip
	Output* selected_track =
	    aftertouchReceivedForSelectedOrActiveClip(cable, channel, value, noteCode, doingMidiThru, modelStack);

	// logic for forwarding message to specific track
	// get number of tracks
	auto track_count = getTrackCount();

	if (track_count != 0) {
		// iterate through all the instruments
		for (int32_t track_index = 0; track_index < track_count; ++track_index) {
			// ignore track outputs > maximum number of midi follow track channels we have
			if (track_index >= kNumMIDIFollowChannelTrackTypes) {
				break;
			}
			Output* track = getTrackFromIndex(track_index, track_count);
			// if track is not null and we did not already send message to this track above
			if (track != nullptr && track != selected_track) {
				// next try to process after touch received through track midi follow channels (Track1-16)
				aftertouchReceivedForSpecificTrack(cable, channel, value, noteCode, doingMidiThru, modelStack, track,
				                                   track_index);
			}
		}
	}
}

/// determines whether aftertouch received is midi follow relevant
/// and should be routed to the active context for further processing
Output* MidiFollow::aftertouchReceivedForSelectedOrActiveClip(MIDICable& cable, int32_t channel, int32_t value,
                                                              int32_t noteCode, bool* doingMidiThru,
                                                              ModelStack* modelStack) {
	Output* selected_track = nullptr;

	MIDIMatchType match = checkMidiFollowMatch(cable, channel);
	if (match != MIDIMatchType::NO_MATCH) {
		// obtain clip for active context
		Clip* clip = getActiveClip(modelStack);
		if (clip) {
			selected_track = clip->output;

			// ensure output is a kit or melodic instrument
			if (clip->type != ClipType::INSTRUMENT) {
				// if it's an audio clip, return the track so it can be skipped by specific track processing
				return selected_track;
			}

			ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

			if (modelStackWithTimelineCounter) {
				if (clip->output->type == OutputType::KIT) {
					Kit* kit = (Kit*)clip->output;
					kit->receivedAftertouchForKit(modelStackWithTimelineCounter, cable, match, channel, value, noteCode,
					                              doingMidiThru);
				}
				else {
					MelodicInstrument* melodicInstrument = (MelodicInstrument*)clip->output;
					melodicInstrument->receivedAftertouch(modelStackWithTimelineCounter, cable, match, channel, value,
					                                      noteCode, doingMidiThru);
				}
			}
		}
	}
	return selected_track;
}

/// determines whether aftertouch received is midi follow relevant
/// and should be routed to a specific track for further processing
void MidiFollow::aftertouchReceivedForSpecificTrack(MIDICable& cable, int32_t channel, int32_t value, int32_t noteCode,
                                                    bool* doingMidiThru, ModelStack* modelStack, Output* specific_track,
                                                    int32_t specific_track_index) {
	MIDIMatchType match = checkMidiFollowMatchForSpecificTrack(cable, channel, specific_track_index);
	if (match != MIDIMatchType::NO_MATCH) {
		// obtain active clip for specific track
		Clip* clip = specific_track->getActiveClip();
		if (clip && clip->type == ClipType::INSTRUMENT) {
			ModelStackWithTimelineCounter* modelStackWithTimelineCounter = modelStack->addTimelineCounter(clip);

			if (modelStackWithTimelineCounter) {
				if (clip->output->type == OutputType::KIT) {
					Kit* kit = (Kit*)clip->output;
					kit->receivedAftertouchForKit(modelStackWithTimelineCounter, cable, match, channel, value, noteCode,
					                              doingMidiThru);
				}
				else {
					MelodicInstrument* melodicInstrument = (MelodicInstrument*)clip->output;
					melodicInstrument->receivedAftertouch(modelStackWithTimelineCounter, cable, match, channel, value,
					                                      noteCode, doingMidiThru);
				}
			}
		}
	}
}

/// obtain match to check if device is compatible with the midi follow channel
/// a valid match is passed through to the instruments for further evaluation
/// used with regular midi follow channels A/B/C
MIDIMatchType MidiFollow::checkMidiFollowMatch(MIDICable& cable, uint8_t channel) {
	MIDIMatchType m = MIDIMatchType::NO_MATCH;
	for (auto i = 0; i < kNumMIDIFollowChannelTypes; i++) {
		m = midiEngine.midiFollowChannelType[i].checkMatch(&cable, channel);
		if (m != MIDIMatchType::NO_MATCH) {
			return m;
		}
	}
	return m;
}

/// obtain match to check if device is compatible with the midi follow channel
/// a valid match is passed through to the instruments for further evaluation
/// used with midi follow channels for specific tracks 1-16
MIDIMatchType MidiFollow::checkMidiFollowMatchForSpecificTrack(MIDICable& cable, uint8_t channel,
                                                               int32_t specific_track_index) {
	MIDIMatchType m = MIDIMatchType::NO_MATCH;
	auto i = kNumMIDIFollowChannelTypes + specific_track_index;
	if (i < kNumMIDIFollowChannelTypesIncludingTracks) {
		m = midiEngine.midiFollowChannelType[i].checkMatch(&cable, channel);
		if (m != MIDIMatchType::NO_MATCH) {
			return m;
		}
	}
	return m;
}

bool MidiFollow::isFeedbackEnabled() {
	FeedbackChannelTypes feedbackChannelTypes;
	return getChannelTypesForFeedback(feedbackChannelTypes) != 0;
}

/// create default XML file and write defaults
/// I should check if file exists before creating one
bool MidiFollow::writeDefaultsToFile() {
	// MidiFollow.xml
	Error error = StorageManager::createXMLFile(MIDI_FOLLOW_XML, smSerializer, true);
	if (error != Error::NONE) {
		return false;
	}
	Serializer& writer = GetSerializer();

	//<defaults>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_TAG);
	writer.writeOpeningTagEnd();

	// Review MIO-2: which map version wrote this (stock skips the tag). Written first, so it is read before the CCs.
	writer.writeTag(MIDI_DEFAULTS_RUDEMENT_MAP_VERSION_TAG, kRudementMapVersion);

	//<cc_mappings>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_CC_TAG);
	writer.writeOpeningTagEnd();
	writeDefaultMappingsToFile(writer);
	writer.writeClosingTag(MIDI_DEFAULTS_CC_TAG);

	//<settings>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_SETTINGS_TAG);
	writer.writeOpeningTagEnd();
	writeDefaultSettingsToFile(writer);
	writer.writeClosingTag(MIDI_DEFAULTS_SETTINGS_TAG);

	writer.writeClosingTag(MIDI_DEFAULTS_TAG);

	return writer.closeFileAfterWriting() == Error::NONE;
}

/// convert paramID to a paramName to write to XML
void MidiFollow::writeDefaultMappingsToFile(Serializer& writer) {
	for (int32_t ccNumber = 0; ccNumber <= kMaxMIDIValue; ccNumber++) {
		uint8_t soundParamId = ccToSoundParam[ccNumber];
		uint8_t globalParamId = ccToGlobalParam[ccNumber];

		bool writeTag = false;
		char const* paramNameSound = nullptr;
		char const* paramNameGlobal;
		if (soundParamId != PARAM_ID_NONE && soundParamId < params::UNPATCHED_START) {
			paramNameSound = params::paramNameForFile(params::Kind::PATCHED, soundParamId, true);
			writeTag = true;
		}
		else if (soundParamId != PARAM_ID_NONE && soundParamId >= params::UNPATCHED_START) {
			paramNameSound = params::paramNameForFile(params::Kind::UNPATCHED_SOUND, soundParamId, true);
			writeTag = true;
		}
		if (writeTag) {
			char buffer[10];
			intToString(ccNumber, buffer);
			writer.writeTag(paramNameSound, buffer);
		}
		else {
			if (globalParamId != PARAM_ID_NONE) {
				paramNameGlobal = params::paramNameForFile(params::Kind::UNPATCHED_GLOBAL,
				                                           params::UNPATCHED_START + globalParamId, true);
				// Reaching here means no sound param claimed this CC (paramNameSound is still null), so the global
				// mapping should be written. Only compare names when a sound name actually exists, to avoid passing a
				// null pointer to strcmp.
				writeTag = (paramNameSound == nullptr) || strcmp(paramNameGlobal, paramNameSound) != 0;
			}
			if (writeTag) {
				char buffer[10];
				intToString(ccNumber, buffer);
				writer.writeTag(paramNameGlobal, buffer);
			}
		}
	}
}

/// write default settings (channels, kit root note, feedback, display param) to XML
void MidiFollow::writeDefaultSettingsToFile(Serializer& writer) {
	//<channels>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_SETTINGS_CHANNELS_TAG);
	writer.writeOpeningTagEnd();

	writeChannelSettingsToFile(writer);

	writer.writeClosingTag(MIDI_DEFAULTS_SETTINGS_CHANNELS_TAG);

	//<kit_root_note>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_TAG);
	writer.writeOpeningTagEnd();

	writeKitRootNoteSettingToFile(writer);

	writer.writeClosingTag(MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_TAG);

	//<feedback>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_SETTINGS_FEEDBACK_TAG);
	writer.writeOpeningTagEnd();

	writeFeedbackSettingsToFile(writer);

	writer.writeClosingTag(MIDI_DEFAULTS_SETTINGS_FEEDBACK_TAG);

	//<display_param>
	writer.writeOpeningTagBeginning(MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_TAG);
	writer.writeOpeningTagEnd();

	writeDisplayParamSettingToFile(writer);

	writer.writeClosingTag(MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_TAG);
}

/// Write Channel settings to XML
void MidiFollow::writeChannelSettingsToFile(Serializer& writer) {
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::A);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::B);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::C);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track1);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track2);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track3);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track4);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track5);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track6);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track7);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track8);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track9);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track10);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track11);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track12);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track13);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track14);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track15);
	writeSpecificChannelSettingsToFile(writer, MIDIFollowChannelType::Track16);
}

/// Write Specific Channel settings to XML
void MidiFollow::writeSpecificChannelSettingsToFile(Serializer& writer, MIDIFollowChannelType type) {
	char const* tag_name = getNameFromChannelType(type);

	writer.writeOpeningTagBeginning(tag_name);
	writer.writeOpeningTagEnd();

	writer.writeTag(MIDI_DEFAULTS_SETTINGS_CHANNEL_TAG,
	                midiEngine.midiFollowChannelType[util::to_underlying(type)].channelOrZone + 1);

	MIDICable* cable = midiEngine.midiFollowChannelType[util::to_underlying(type)].cable;

	if (cable != nullptr) {
		// write reference inside <device> tag
		cable->writeReferenceToFile(writer, MIDI_DEFAULTS_SETTINGS_DEVICE_TAG);
	}

	writer.writeClosingTag(tag_name);
}

/// Write Kit Root Note setting to XML
void MidiFollow::writeKitRootNoteSettingToFile(Serializer& writer) {
	char note[10];
	intToString(midiEngine.midiFollowKitRootNote, note);
	writer.writeTag(MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_NOTE_TAG, note);
}

/// Write Feedback settings to XML
void MidiFollow::writeFeedbackSettingsToFile(Serializer& writer) {
	writer.writeTag(MIDI_DEFAULTS_SETTINGS_CHANNEL_TAG,
	                getNameFromFeedbackChannelType(midiEngine.midiFollowFeedbackChannelType));
	writer.writeTag(MIDI_DEFAULTS_SETTINGS_FEEDBACK_AUTOMATION_TAG,
	                getNameFromFeedbackAutomationMode(midiEngine.midiFollowFeedbackAutomation));
	writer.writeTag(MIDI_DEFAULTS_SETTINGS_FEEDBACK_FILTER_TAG, getNameFromBool(midiEngine.midiFollowFeedbackFilter));
}

/// Write Display Param setting to XML
void MidiFollow::writeDisplayParamSettingToFile(Serializer& writer) {
	writer.writeTag(MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_POPUP_TAG, getNameFromBool(midiEngine.midiFollowDisplayParam));
}

/// Close out the pre-c1.3 flash migration started by FlashStorage::readSettings().
///
/// Stamping this firmware's version into flash is what stops readSettings() migrating again on the next boot - it is
/// not otherwise written until the user happens to exit the settings menu, so without this the migration would repeat
/// on every boot and keep overwriting the <settings> block of MIDIFollow.XML. That same write zeroes the legacy bytes
/// 126-145, so it must not happen until the recovered values are safely on the card: if the XML write failed (no card,
/// card full, write-protected) we leave both the flash bytes and the pending flag alone and retry next boot.
void MidiFollow::completeLegacyFlashMigration(bool defaultsWereWritten) {
	if (!FlashStorage::areLegacyMidiFollowSettingsPending() || !defaultsWereWritten) {
		return;
	}
	FlashStorage::clearLegacyMidiFollowSettingsPending();
	FlashStorage::writeSettings();
}

/// read defaults from XML

void MidiFollow::readDefaultsFromFile() {
	// no need to keep reading from SD card after first load
	if (successfullyReadDefaultsFromFile) {
		return;
	}

	init();

	FilePointer fp;
	// MIDIFollow.XML
	bool success = StorageManager::fileExists(MIDI_FOLLOW_XML, &fp);
	if (!success) {
		// if file doesn't exist, lets make SETTINGS folder if it doesn't already exist
		FRESULT result = f_mkdir(SETTINGS_FOLDER);
		if (result == FR_OK || result == FR_EXIST) {
			// folder eixsts now, write defaults
			// (this also persists any settings migrated out of flash by FlashStorage::readSettings())
			completeLegacyFlashMigration(writeDefaultsToFile());
			successfullyReadDefaultsFromFile = true;
			return;
		}
	}

	//<defaults>
	Error error = StorageManager::openXMLFile(&fp, smDeserializer, MIDI_DEFAULTS_TAG);
	if (error != Error::NONE) {
		completeLegacyFlashMigration(writeDefaultsToFile());
		successfullyReadDefaultsFromFile = true;
		return;
	}

	// Keep the built-in defaults to hand: a param this file does not mention - because the file
	// was written by an older build, before that param existed - gets its default CC back below,
	// as long as nothing in the file has taken that CC. Without this, every param added since the
	// card's MIDIFollow.XML was first written (Morph, the Gristleator Slicer...) has no CC at all.
	initDefaultMappings();
	const auto defaultSoundParamToCC = soundParamToCC;
	const auto defaultGlobalParamToCC = globalParamToCC;
	soundParamInFile.fill(false);
	globalParamInFile.fill(false);

	// Clear mappings before reading the settings from the file
	clearMappings();

	Deserializer& reader = *activeDeserializer;
	char const* tag_name;
	fileMapVersion = 0;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		if (!strcmp(tag_name, MIDI_DEFAULTS_RUDEMENT_MAP_VERSION_TAG)) {
			fileMapVersion = reader.readTagOrAttributeValueInt();
		}
		// step into the <cc_mappings> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_CC_TAG)) {
			readDefaultMappingsFromFile(reader);
		}
		// step into the <settings> tag
		// (skipped while migrating a pre-c1.3 save - back then these settings lived in flash, so whatever this file
		// says about them is either absent or a default we wrote over the top of the real values)
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_TAG)) {
			if (!FlashStorage::areLegacyMidiFollowSettingsPending()) {
				readDefaultSettingsFromFile(reader);
			}
		}
		reader.exitTag();
	}
	activeDeserializer->closeWriter();
	successfullyReadDefaultsFromFile = true;

	// Review MIO-2 / R8: only a file older than the map-version stamp gets defaults put back, and then only for the
	// params Rudement added (it never knew them). A stock default the user took out of the file stays out, as on
	// stock, and a CC the other map already uses isn't doubled up. The file is then rewritten with the stamp, so this
	// happens once.
	const bool refill = fileMapVersion < kRudementMapVersion;
	if (refill) {
		for (size_t paramId = 0; paramId < defaultSoundParamToCC.size(); paramId++) {
			uint8_t cc = defaultSoundParamToCC[paramId];
			if (!soundParamInFile[paramId] && isRudementSoundParam(paramId) && cc <= kMaxMIDIValue
			    && ccToSoundParam[cc] == PARAM_ID_NONE && ccToGlobalParam[cc] == PARAM_ID_NONE) {
				ccToSoundParam[cc] = static_cast<uint8_t>(paramId);
				soundParamToCC[paramId] = cc;
			}
		}
		for (size_t paramId = 0; paramId < defaultGlobalParamToCC.size(); paramId++) {
			uint8_t cc = defaultGlobalParamToCC[paramId];
			if (!globalParamInFile[paramId] && isRudementUnpatchedParam(static_cast<int32_t>(paramId))
			    && cc <= kMaxMIDIValue && ccToGlobalParam[cc] == PARAM_ID_NONE && ccToSoundParam[cc] == PARAM_ID_NONE) {
				ccToGlobalParam[cc] = static_cast<uint8_t>(paramId);
				globalParamToCC[paramId] = cc;
			}
		}
	}

	// Write the migrated settings back out over the <settings> block we just skipped
	if (FlashStorage::areLegacyMidiFollowSettingsPending()) {
		completeLegacyFlashMigration(writeDefaultsToFile());
	}
	else if (refill) {
		writeDefaultsToFile(); // stamp it (review MIO-2), so the one-time refill and migrations don't repeat
	}
}

/// compares param name tag to the list of params available are midi controllable
/// if param is found, it loads the CC mapping info for that param into the view
void MidiFollow::readDefaultMappingsFromFile(Deserializer& reader) {
	char const* tag_name;
	bool foundParam;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		foundParam = false;
		int32_t value = reader.readTagOrAttributeValueInt();
		// Loop through patched sound params
		for (uint8_t paramId = 0; paramId < params::GLOBAL_NONE; paramId++) {
			if (!strcmp(tag_name, params::paramNameForFile(params::Kind::PATCHED, paramId, true))) {
				soundParamToCC[paramId] = value;
				if (value >= 0 && value <= kMaxMIDIValue) {
					ccToSoundParam[value] = paramId;
				}
				soundParamInFile[paramId] = true;
				foundParam = true;
				break;
			}
		}
		if (!foundParam) {
			// Loop through unpatched sound params (if not found before)
			for (uint8_t paramId = 0; paramId < params::UNPATCHED_SOUND_MAX_NUM; paramId++) {
				if (!strcmp(tag_name, params::paramNameForFile(params::Kind::UNPATCHED_SOUND,
				                                               params::UNPATCHED_START + paramId, true))) {
					soundParamToCC[params::UNPATCHED_START + paramId] = value;
					if (value >= 0 && value <= kMaxMIDIValue) {
						ccToSoundParam[value] = params::UNPATCHED_START + paramId;
					}
					soundParamInFile[params::UNPATCHED_START + paramId] = true;
					foundParam = true;
					break;
				}
			}
		}
		// Loop through global params
		for (uint8_t paramId = 0; paramId < params::UNPATCHED_GLOBAL_MAX_NUM; paramId++) {
			if (!strcmp(tag_name, params::paramNameForFile(params::Kind::UNPATCHED_GLOBAL,
			                                               params::UNPATCHED_START + paramId, true))) {
				globalParamToCC[paramId] = value;
				if (value >= 0 && value <= kMaxMIDIValue) {
					ccToGlobalParam[value] = paramId;
				}
				globalParamInFile[paramId] = true;
				break;
			}
		}
		// exit out of this tag so you can check the next tag
		reader.exitTag();
	}

	// Morph's old defaults were 90 (collides with the Gristleator Pattern) and then 102 (upstream's Env 3
	// attack, taken over in the song-level views). A MIDIFollow.XML written by an older build still says
	// one of them: move Morph to its default, CC 4, as long as nothing in the file has taken CC 4 (fix #22).
	if (fileMapVersion < kRudementMapVersion) { // review MIO-2: a stamped file already had this done
		uint8_t oldCC = globalParamToCC[params::UNPATCHED_MORPH];
		if ((oldCC == 90 || oldCC == 102) && ccToGlobalParam[4] == PARAM_ID_NONE
		    && ccToSoundParam[4] == PARAM_ID_NONE) {
			if (ccToGlobalParam[oldCC] == params::UNPATCHED_MORPH) {
				ccToGlobalParam[oldCC] = PARAM_ID_NONE;
			}
			ccToGlobalParam[4] = params::UNPATCHED_MORPH;
			globalParamToCC[params::UNPATCHED_MORPH] = 4;
		}
	}

	// Fix #22: Gristle On on 89 and the Slicer's Pattern on 90 were this firmware's old defaults, and
	// clash with upstream's per-track mute (89) / solo (90). A file written by an older build still
	// says so; take those two mappings out (they now have no default, so nothing refills them).
	// A stamped file (review MIO-2) already had this done, so a CC learned onto 89/90 by hand since then stays.
	if (fileMapVersion < kRudementMapVersion) {
		dropMappingFromFile(params::UNPATCHED_START + params::UNPATCHED_GRISTLE_ON, params::UNPATCHED_GRISTLE_ON,
		                    MIDI_CC_MUTE);
		dropMappingFromFile(params::UNPATCHED_START + params::UNPATCHED_GRISTLE_PATTERN,
		                    params::UNPATCHED_GRISTLE_PATTERN, MIDI_CC_SOLO);
	}
}

/// Takes one old default out of the mappings just read from MIDIFollow.XML: the sound param
/// (soundParamId) and the global param (globalParamId) lose `cc` if that is what they are on.
void MidiFollow::dropMappingFromFile(int32_t soundParamId, int32_t globalParamId, int32_t cc) {
	if (soundParamToCC[soundParamId] == cc) {
		soundParamToCC[soundParamId] = MIDI_CC_NONE;
		if (ccToSoundParam[cc] == soundParamId) {
			ccToSoundParam[cc] = PARAM_ID_NONE;
		}
	}
	if (globalParamToCC[globalParamId] == cc) {
		globalParamToCC[globalParamId] = MIDI_CC_NONE;
		if (ccToGlobalParam[cc] == globalParamId) {
			ccToGlobalParam[cc] = PARAM_ID_NONE;
		}
	}
}

/// read default settings (channels, kit root note, feedback, display param) from XML
void MidiFollow::readDefaultSettingsFromFile(Deserializer& reader) {
	char const* tag_name;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		// step into <channels> tag
		if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_CHANNELS_TAG)) {
			readChannelSettingsFromFile(reader);
		}
		// step into <kit_root_note> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_TAG)) {
			readKitRootNoteSettingFromFile(reader);
		}
		// step into <feedback> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_FEEDBACK_TAG)) {
			readFeedbackSettingsFromFile(reader);
		}
		// step into <display_param> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_TAG)) {
			readDisplayParamSettingFromFile(reader);
		}
		reader.exitTag();
	}
}

/// Read Channel settings from XML
void MidiFollow::readChannelSettingsFromFile(Deserializer& reader) {
	char const* tag_name;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		// step into first channel type tag
		MIDIFollowChannelType type = getChannelTypeFromName(tag_name);
		if (type != MIDIFollowChannelType::INVALID) {
			readSpecificChannelSettingsFromFile(reader, type);
		}
		// exit so we can step into next tag
		reader.exitTag();
	}
}

/// Read Specific Channel settings from XML
void MidiFollow::readSpecificChannelSettingsFromFile(Deserializer& reader, MIDIFollowChannelType type) {
	char const* tag_name;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		// step into <channel> tag
		if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_CHANNEL_TAG)) {
			int32_t value = reader.readTagOrAttributeValueInt();
			if (value >= 0 && value < NUM_CHANNELS) {
				midiEngine.midiFollowChannelType[util::to_underlying(type)].channelOrZone = value - 1;
			}
		}
		// step into <device> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_DEVICE_TAG)) {
			midiEngine.midiFollowChannelType[util::to_underlying(type)].cable =
			    MIDIDeviceManager::readDeviceReferenceFromFile(reader);
		}
		// exit so we can step into next tag
		reader.exitTag();
	}
}

/// Read Kit Root Note setting from XML
void MidiFollow::readKitRootNoteSettingFromFile(Deserializer& reader) {
	char const* tag_name;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		// step into <note> tag
		if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_KITROOTNOTE_NOTE_TAG)) {
			int32_t value = reader.readTagOrAttributeValueInt();
			if (value >= 0 && value <= kMaxMIDIValue) {
				midiEngine.midiFollowKitRootNote = value;
			}
		}
		// exit so we can step into next tag
		reader.exitTag();
	}
}

/// Read Feedback settings from XML
void MidiFollow::readFeedbackSettingsFromFile(Deserializer& reader) {
	char const* tag_name;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		// step into <channel> tag
		if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_CHANNEL_TAG)) {
			char const* value = reader.readTagOrAttributeValue();
			MIDIFollowFeedbackChannelType type = getFeedbackChannelTypeFromName(value);
			if (type != MIDIFollowFeedbackChannelType::INVALID) {
				midiEngine.midiFollowFeedbackChannelType = type;
			}
		}
		// step into <automation> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_FEEDBACK_AUTOMATION_TAG)) {
			char const* value = reader.readTagOrAttributeValue();
			MIDIFollowFeedbackAutomationMode mode = getFeedbackAutomationModeFromName(value);
			if (mode != MIDIFollowFeedbackAutomationMode::INVALID) {
				midiEngine.midiFollowFeedbackAutomation = mode;
			}
		}
		// step into <filter> tag
		else if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_FEEDBACK_FILTER_TAG)) {
			char const* value = reader.readTagOrAttributeValue();
			midiEngine.midiFollowFeedbackFilter = getBoolFromName(value);
		}
		// exit so we can step into next tag
		reader.exitTag();
	}
}

/// Read Display Param setting from XML
void MidiFollow::readDisplayParamSettingFromFile(Deserializer& reader) {
	char const* tag_name;
	while (*(tag_name = reader.readNextTagOrAttributeName())) {
		// step into <popup> tag
		if (!strcmp(tag_name, MIDI_DEFAULTS_SETTINGS_DISPLAYPARAM_POPUP_TAG)) {
			char const* value = reader.readTagOrAttributeValue();
			midiEngine.midiFollowDisplayParam = getBoolFromName(value);
		}
		// exit so we can step into next tag
		reader.exitTag();
	}
}

/// enum / string lookup functions

char const* MidiFollow::getNameFromChannelType(MIDIFollowChannelType type) {
	return channelTypeMap(type);
}

MIDIFollowChannelType MidiFollow::getChannelTypeFromName(char const* name) {
	return channelTypeMap(name, MIDIFollowChannelType::INVALID);
}

char const* MidiFollow::getNameFromFeedbackChannelType(MIDIFollowFeedbackChannelType type) {
	return feedbackChannelTypeMap(type);
}

MIDIFollowFeedbackChannelType MidiFollow::getFeedbackChannelTypeFromName(char const* name) {
	return feedbackChannelTypeMap(name, MIDIFollowFeedbackChannelType::INVALID);
}

char const* MidiFollow::getNameFromFeedbackAutomationMode(MIDIFollowFeedbackAutomationMode mode) {
	return feedbackAutomationModeMap(mode);
}

MIDIFollowFeedbackAutomationMode MidiFollow::getFeedbackAutomationModeFromName(char const* name) {
	return feedbackAutomationModeMap(name);
}

char const* MidiFollow::getNameFromBool(bool value) {
	return value == true ? "enabled" : "disabled";
}

bool MidiFollow::getBoolFromName(char const* name) {
	return !strcmp(name, "enabled");
}
