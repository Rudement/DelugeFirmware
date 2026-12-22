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

#include "gui/menu_item/elixir/elixir.h"
#include "gui/menu_item/elixir/filter_cycle.h"

#include "dsp/elixir_adapter.h"
#include "gui/l10n/l10n.h"
#include "gui/menu_item/value_scaling.h"
#include "gui/ui/sound_editor.h"
#include "gui/ui/ui.h"
#include "gui/views/view.h"
#include "hid/display/display.h"
#include "io/midi/midi_follow.h"
#include "model/clip/instrument_clip.h"
#include "model/drum/drum.h"
#include "model/instrument/kit.h"
#include "model/model_stack.h"
#include "model/note/note_row.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "modulation/params/param.h"
#include "modulation/params/param_set.h"
#include "processing/sound/sound.h"
#include "processing/sound/sound_drum.h"
#include "processing/sound/sound_instrument.h"

#include <cstring>
#include <initializer_list>

namespace deluge::gui::menu_item::elixir {

namespace params = deluge::modulation::params;
using deluge::dsp::elixir::Model;
using enum l10n::String;

namespace {

// Display names. The stored values are the LXR's, so these lists must never be reordered.
constexpr const char* kModelNames[] = {"Drum", "Snare", "Cymbal", "Hi-hat"};
constexpr const char* kModelNames7Seg[] = {"DRUM", "SNAR", "CYMB", "HHAT"};

constexpr const char* kWaveNames[] = {"Sine", "Triangle", "Saw", "Square", "Noise", "PWM"};
constexpr const char* kWaveNames7Seg[] = {"SINE", "TRI", "SAW", "SQUA", "NOIS", "PWM"};

constexpr const char* kFilterNames[] = {"Low-pass", "High-pass", "Band-pass",  "Unity BP",
                                        "Notch",    "Peak",      "Low-pass 2", "Off"};
constexpr const char* kFilterNames7Seg[] = {"LP", "HP", "BP", "UBP", "NOTC", "PEAK", "LP2", "OFF"};

// Snap and Offset are not samples: Snap is a pitch spike on the oscillator, Offset starts the
// waveform part-way through its cycle. The twelve after them are the LXR's 50 ms one-shots.
constexpr const char* kTransientNames[] = {"Snap", "Offset", "Click", "Click 2", "Tick",  "Kick", "Rim",
                                           "Drip", "Hat",    "Clap",  "Kick 2",  "Snare", "Tom",  "Snap 2"};
constexpr const char* kTransientNames7Seg[] = {"SNAP", "OFST", "CLIK", "CLK2", "TICK", "KICK", "RIM",
                                               "DRIP", "HAT",  "CLAP", "KIK2", "SNAR", "TOM",  "SNP2"};

constexpr const char* kMixModeNames[] = {"FM", "Mix"};
constexpr const char* kMixModeNames7Seg[] = {"FM", "MIX"};
constexpr const char* kOffOnNames[] = {"Off", "On"};
constexpr const char* kOffOnNames7Seg[] = {"OFF", "ON"};

// The LFO page. Target names follow dsp::elixir::Target.
constexpr const char* kTargetNames[] = {
    "Off",         "Osc wave",    "Mod wave",    "Mod 2 wave",   "Pulse width", "Pitch",       "Fine tune",
    "Mod pitch",   "Mod 2 pitch", "Attack",      "Decay",        "Decay curve", "Repeat",      "Pitch decay",
    "Pitch curve", "Pitch mod",   "FM amount",   "Mod 2 amount", "Mix mode",    "Noise freq",  "Noise mix",
    "Transient",   "Trans level", "Trans pitch", "Cutoff",       "Resonance",   "Filter type", "Filter drive",
    "Drive",       "Volume",      "Decimation",  "LXR FX P1",    "LXR FX P2",   "LXR FX P3",   "LXR FX P4",   "Pan"};
constexpr const char* kTargetNames7Seg[] = {"OFF",  "WAVE", "MODW", "M2WA", "PW",   "PTCH", "FINE", "MODP", "M2PI",
                                            "ATAK", "DCAY", "CURV", "REPT", "PDCY", "PCRV", "PMOD", "FM",   "M2AM",
                                            "MODE", "NOIS", "NMIX", "TRAN", "TLVL", "TPIT", "FREQ", "RESO", "FTYP",
                                            "FDRV", "DRIV", "VOL",  "DECI", "FXP1", "FXP2", "FXP3", "FXP4", "PAN"};
constexpr const char* kLfoWaveNames[] = {"Sine",   "Triangle", "Saw up", "Saw down",
                                         "Square", "Random",   "Exp up", "Exp down"};
constexpr const char* kLfoWaveNames7Seg[] = {"SINE", "TRI", "SAWU", "SAWD", "SQR", "RAND", "EXPU", "EXPD"};
constexpr const char* kSyncNames[] = {"Off", "4/1", "2/1", "1/1",  "1/2",  "1/3",
                                      "1/4", "1/6", "1/8", "1/12", "1/16", "1/32"};
constexpr const char* kSyncNames7Seg[] = {"OFF", "4-1", "2-1", "1-1",  "1-2",  "1-3",
                                          "1-4", "1-6", "1-8", "1-12", "1-16", "1-32"};

// The LXR FX slot. Stored values are the LXR's.
constexpr const char* kFxTypeNames[] = {"Off", "Distortion", "Ring mod", "Compressor", "Delay"};
constexpr const char* kFxTypeNames7Seg[] = {"OFF", "DIST", "RING", "COMP", "DLAY"};
constexpr const char* kDistTypeNames[] = {"Tube", "Fold", "Rat"};
constexpr const char* kDistTypeNames7Seg[] = {"TUBE", "FOLD", "RAT"};
constexpr const char* kRatioNames[] = {"1:1", "2:1", "3:1", "4:1", "6:1", "8:1"};
constexpr const char* kRatioNames7Seg[] = {"1-1", "2-1", "3-1", "4-1", "6-1", "8-1"};
// Normal and Ping-pong are the LXR's own. Bounce is Rudement's: ping-pong that bounces centred sounds too.
constexpr const char* kDelayTypeNames[] = {"Normal", "Ping-pong", "Bounce"};
constexpr const char* kDelayTypeNames7Seg[] = {"NORM", "PING", "BNCE"};
static_assert(std::size(kFxTypeNames) == deluge::dsp::elixir::FxSettings::kNumTypes);

static_assert(std::size(kModelNames) == deluge::dsp::elixir::kNumModels);
static_assert(std::size(kTargetNames) == static_cast<size_t>(deluge::dsp::elixir::Target::Count));
static_assert(std::size(kTargetNames7Seg) == std::size(kTargetNames));
static_assert(std::size(kWaveNames) == deluge::dsp::elixir::kNumWaves);
static_assert(std::size(kFilterNames) == deluge::dsp::elixir::kNumFilterTypes);
static_assert(std::size(kTransientNames) == deluge::dsp::elixir::kNumTransientTypes);

Model modelOf(const Sound* sound) {
	const uint8_t m = sound->sources[0].elixirPatch.model;
	return static_cast<Model>(m < deluge::dsp::elixir::kNumModels ? m : 0);
}

bool appliesTo(uint8_t models, const ModControllableAudio* modControllable) {
	const auto* sound = static_cast<const Sound*>(modControllable);
	if (sound == nullptr || sound->sources[0].oscType != OscType::ELIXIR) {
		return false;
	}
	return (models >> static_cast<uint8_t>(modelOf(sound))) & 1;
}

/// Runs `fn(patch, sound)` on the sound being edited -- or, with AFFECT ENTIRE held on a kit row,
/// on every Elixir row in the kit whose model has the setting (`models`).
template <typename Fn>
void forEachEditedPatch(uint8_t models, Fn&& fn) {
	if (currentUIMode == UI_MODE_HOLDING_AFFECT_ENTIRE_IN_SOUND_EDITOR && soundEditor.editingKitRow()) {
		if (Kit* kit = getCurrentKit()) {
			for (Drum* drum = kit->firstDrum; drum != nullptr; drum = drum->next) {
				if (drum->type != DrumType::SOUND) {
					continue;
				}
				auto* sound = static_cast<SoundDrum*>(drum);
				if (appliesTo(models, sound)) {
					fn(sound->sources[0].elixirPatch, static_cast<Sound*>(sound));
				}
			}
			return;
		}
	}
	fn(soundEditor.currentSound->sources[0].elixirPatch, soundEditor.currentSound);
}

/// The gold knob that plays this setting (see Sound::setElixirKnobs), as an unpatched-sound param
/// id, or -1. For those, the knob's param is the setting -- the menu reads and writes it, so the
/// knob and the menu are the same number.
int32_t knobFor(uint8_t Patch::*field) {
	if (field == &Patch::attack) {
		return params::UNPATCHED_SOUND_ELIXIR_ATTACK;
	}
	if (field == &Patch::cutoff) {
		return params::UNPATCHED_SOUND_ELIXIR_CUTOFF;
	}
	if (field == &Patch::resonance) {
		return params::UNPATCHED_SOUND_ELIXIR_RESONANCE;
	}
	if (field == &Patch::drive) {
		return params::UNPATCHED_SOUND_ELIXIR_DRIVE;
	}
	return -1;
}

/// The sound being edited's knob value, 0..127, or `fallback` if the knob is unset.
int32_t readKnob(int32_t knob, int32_t fallback) {
	ParamManager* paramManager = soundEditor.currentParamManager;
	if (knob < 0 || paramManager == nullptr || !paramManager->containsAnyMainParamCollections()) {
		return fallback;
	}
	const int32_t lxr = deluge::dsp::elixir::lxrFromKnobParam(paramManager->getUnpatchedParamSet()->getValue(knob));
	return lxr >= 0 ? lxr : fallback;
}

/// Sets a sound's knob param as a menu edit does (automation, undo and the knob lights follow).
void writeKnob(Sound* sound, int32_t knob, int32_t lxr) {
	if (knob < 0) {
		return;
	}
	char memory[MODEL_STACK_MAX_SIZE];
	ModelStackWithThreeMainThings* modelStack =
	    sound == soundEditor.currentSound ? soundEditor.getCurrentModelStack(memory)
	                                      : getModelStackFromSoundDrum(memory, static_cast<SoundDrum*>(sound));
	if (modelStack == nullptr || modelStack->paramManager == nullptr
	    || !modelStack->paramManager->containsAnyMainParamCollections()) {
		return;
	}
	ModelStackWithAutoParam* withParam = modelStack->getUnpatchedAutoParamFromId(knob);
	if (withParam != nullptr && withParam->autoParam != nullptr) {
		withParam->autoParam->setCurrentValueInResponseToUserInput(deluge::dsp::elixir::knobParamFromLxr(lxr),
		                                                           withParam);
	}
}

deluge::vector<std::string_view> optionsFrom(std::span<const char* const> full, std::span<const char* const> shrt) {
	const auto names = display->haveOLED() ? full : shrt;
	deluge::vector<std::string_view> out;
	for (const char* n : names) {
		out.emplace_back(n);
	}
	return out;
}

} // namespace

Patch& editedPatch() {
	return soundEditor.currentSound->sources[0].elixirPatch;
}

l10n::String toneNameForCurrentSound() {
	if (soundEditor.currentSound == nullptr) {
		return STRING_FOR_ELIXIR_PITCH_MOD;
	}
	switch (modelOf(soundEditor.currentSound)) {
	case Model::SNARE:
		return STRING_FOR_ELIXIR_NOISE_MIX;
	case Model::CYMBAL:
	case Model::HIHAT:
		return STRING_FOR_ELIXIR_MOD_1_AMOUNT;
	default:
		return STRING_FOR_ELIXIR_PITCH_MOD;
	}
}

void applyModelMacroDefaults(Sound& sound, ParamManagerForTimeline& paramManager, Model model, bool onlyIfUntouched) {
	auto* paramSet = paramManager.getPatchedParamSet();
	auto set = [&](int32_t p, int32_t value) {
		AutoParam& param = paramSet->params[p];
		if (param.isAutomated()) {
			return;
		}
		// "Untouched" = still at the Deluge's own default for that param (0 for both).
		if (onlyIfUntouched && param.getCurrentValue() != 0) {
			return;
		}
		param.setCurrentValueBasicForSetup(value);
	};
	set(params::LOCAL_OSC_A_PHASE_WIDTH,
	    deluge::dsp::elixir::decayParamValueFor(deluge::dsp::elixir::defaultDecayFor(model)));
	set(params::LOCAL_OSC_A_WAVE_INDEX,
	    deluge::dsp::elixir::toneParamValueFor(deluge::dsp::elixir::defaultToneFor(model)));
	// The gold knobs' settings: from the patch (a new model's init values, or what the sound had).
	sound.seedElixirKnobs(paramManager, !onlyIfUntouched);
}

// ---- Model ----

deluge::vector<std::string_view> ModelSelect::getOptions(OptType optType) {
	(void)optType;
	return optionsFrom(kModelNames, kModelNames7Seg);
}

void ModelSelect::readCurrentValue() {
	setValue(static_cast<int32_t>(modelOf(soundEditor.currentSound)));
}

void ModelSelect::writeCurrentValue() {
	const auto model = static_cast<Model>(std::clamp<int32_t>(getValue(), 0, deluge::dsp::elixir::kNumModels - 1));
	if (model == modelOf(soundEditor.currentSound)) {
		return;
	}
	// A new model is a new voice: its own init settings, not the last model's numbers reinterpreted.
	// Notes already sounding keep the model they started with.
	editedPatch() = Patch::defaultsFor(model);
	applyModelMacroDefaults(*soundEditor.currentSound, *soundEditor.currentParamManager, model, false);
}

// ---- 0..127 settings ----

void Setting::readCurrentValue() {
	Patch& p = editedPatch();
	if (unsigned_ == nullptr) {
		setValue(static_cast<int32_t>(p.*signed_));
		return;
	}
	setValue(std::clamp<int32_t>(readKnob(knobFor(unsigned_), p.*unsigned_), min_, max_));
}

void Setting::writeCurrentValue() {
	const int32_t v = std::clamp(getValue(), min_, max_);
	forEachEditedPatch(models_, [&](Patch& p, Sound* sound) {
		if (unsigned_ != nullptr) {
			p.*unsigned_ = static_cast<uint8_t>(v);
			writeKnob(sound, knobFor(unsigned_), v); // the gold knob is this setting
		}
		else {
			p.*signed_ = static_cast<int8_t>(v);
		}
	});
	// No killAllVoices(): the voice reads its settings every 64 samples, so a held note follows.
}

bool Setting::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)whichThing;
	if (!appliesTo(models_, modControllable)) {
		return false;
	}
	if (onlyForPwm_) {
		return static_cast<const Sound*>(modControllable)->sources[0].elixirPatch.wave == deluge::dsp::elixir::WAVE_PWM;
	}
	return true;
}

// ---- lists ----

deluge::vector<std::string_view> Choice::getOptions(OptType optType) {
	(void)optType;
	return optionsFrom(full_, short_);
}

void Choice::readCurrentValue() {
	const int32_t v = editedPatch().*field_;
	setValue(v < static_cast<int32_t>(full_.size()) ? v : 0);
}

void Choice::writeCurrentValue() {
	const auto v = static_cast<uint8_t>(std::clamp<int32_t>(getValue(), 0, full_.size() - 1));
	forEachEditedPatch(models_, [&](Patch& p, Sound*) { p.*field_ = v; });
}

// ---- LFO (the row's first LFO slot) ----

namespace {

using deluge::dsp::elixir::Mod;
using deluge::dsp::elixir::Target;

/// What a row without an LFO shows, and what one gets when the first LFO setting is changed.
Mod freshLfo() {
	Mod m;
	m.source = Mod::kLfo;
	m.target = static_cast<uint8_t>(Target::Cutoff);
	m.freq = 64;
	return m;
}

/// The patch's first LFO; with `create`, adds one in the first free slot if it has none.
/// nullptr: none (or no free slot).
Mod* lfoOf(Patch& p, bool create) {
	for (Mod& m : p.mods) {
		if (m.source == Mod::kLfo) {
			return &m;
		}
	}
	if (create) {
		for (Mod& m : p.mods) {
			if (m.source == Mod::kOff) {
				m = freshLfo();
				return &m;
			}
		}
	}
	return nullptr;
}

/// The MOD gold knob that plays this LFO setting, or -1.
int32_t lfoKnobFor(uint8_t Mod::*field) {
	if (field == &Mod::freq) {
		return params::UNPATCHED_SOUND_ELIXIR_LFO_RATE;
	}
	if (field == &Mod::amount) {
		return params::UNPATCHED_SOUND_ELIXIR_LFO_AMOUNT;
	}
	return -1;
}

uint8_t readLfo(uint8_t Mod::*field) {
	const Mod* m = lfoOf(editedPatch(), false);
	const Mod fresh = freshLfo();
	const int32_t v = readKnob(lfoKnobFor(field), (m != nullptr ? *m : fresh).*field);
	return static_cast<uint8_t>(std::clamp<int32_t>(v, 0, 127));
}

void writeLfo(uint8_t Mod::*field, uint8_t value) {
	forEachEditedPatch(ALL, [&](Patch& p, Sound* sound) {
		Mod* m = lfoOf(p, true);
		if (m == nullptr) {
			return;
		}
		m->*field = value;
		writeKnob(sound, lfoKnobFor(field), value);
		// A pitch target swings around its own centre (see Mod::orig); a fresh one has none yet.
		if (field == &Mod::target
		    && (value == static_cast<uint8_t>(Target::Coarse) || value == static_cast<uint8_t>(Target::ModCoarse)
		        || value == static_cast<uint8_t>(Target::Mod2Coarse))
		    && m->orig == 0) {
			m->orig = 64;
		}
	});
}

} // namespace

void LfoSetting::readCurrentValue() {
	setValue(readLfo(field_));
}

void LfoSetting::writeCurrentValue() {
	writeLfo(field_, static_cast<uint8_t>(std::clamp<int32_t>(getValue(), 0, 127)));
}

bool LfoSetting::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)whichThing;
	return appliesTo(ALL, modControllable);
}

deluge::vector<std::string_view> LfoChoice::getOptions(OptType optType) {
	(void)optType;
	return optionsFrom(full_, short_);
}

void LfoChoice::readCurrentValue() {
	const int32_t v = readLfo(field_);
	setValue(v < static_cast<int32_t>(full_.size()) ? v : 0);
}

void LfoChoice::writeCurrentValue() {
	writeLfo(field_, static_cast<uint8_t>(std::clamp<int32_t>(getValue(), 0, full_.size() - 1)));
}

bool LfoChoice::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)whichThing;
	return appliesTo(ALL, modControllable);
}

bool Choice::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)whichThing;
	return appliesTo(models_, modControllable);
}

// ---- the kit's LXR FX slot ----

namespace {

using deluge::dsp::elixir::FxSettings;

/// The kit whose LXR FX slot the menu edits: the current clip's, if it's a kit with an Elixir row.
Kit* fxKit() {
	Kit* kit = getCurrentKit();
	if (kit == nullptr) {
		return nullptr;
	}
	for (Drum* drum = kit->firstDrum; drum != nullptr; drum = drum->next) {
		if (drum->type == DrumType::SOUND && static_cast<SoundDrum*>(drum)->isElixir()) {
			return kit;
		}
	}
	return nullptr;
}

bool fxRelevant(uint8_t types) {
	const Kit* kit = fxKit();
	return kit != nullptr && (types == 0 || ((types >> kit->lxrFx.type) & 1));
}

} // namespace

void FxSetting::readCurrentValue() {
	Kit* kit = fxKit();
	if (kit == nullptr) {
		setValue(0);
		return;
	}
	setValue(which_ < 0 ? kit->lxrFx.amount : kit->lxrFx.p[which_]);
}

void FxSetting::writeCurrentValue() {
	Kit* kit = fxKit();
	if (kit == nullptr) {
		return;
	}
	const auto v = static_cast<uint8_t>(std::clamp(getValue(), getMinValue(), getMaxValue()));
	(which_ < 0 ? kit->lxrFx.amount : kit->lxrFx.p[which_]) = v;
	kit->applyLxrFx();
}

bool FxSetting::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)modControllable;
	(void)whichThing;
	return fxRelevant(types_);
}

deluge::vector<std::string_view> FxChoice::getOptions(OptType optType) {
	(void)optType;
	return optionsFrom(full_, short_);
}

void FxChoice::readCurrentValue() {
	const Kit* kit = fxKit();
	const int32_t v = kit != nullptr ? kit->lxrFx.*field_ : 0;
	setValue(v < static_cast<int32_t>(full_.size()) ? v : 0);
}

void FxChoice::writeCurrentValue() {
	Kit* kit = fxKit();
	if (kit == nullptr) {
		return;
	}
	kit->lxrFx.*field_ = static_cast<uint8_t>(std::clamp<int32_t>(getValue(), 0, full_.size() - 1));
	kit->applyLxrFx();
}

bool FxChoice::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)modControllable;
	(void)whichThing;
	return fxRelevant(types_);
}

deluge::vector<std::string_view> FxSend::getOptions(OptType optType) {
	(void)optType;
	return optionsFrom(kOffOnNames, kOffOnNames7Seg);
}

void FxSend::readCurrentValue() {
	setValue(soundEditor.currentSound->sources[0].elixirFxSend ? 1 : 0);
}

void FxSend::writeCurrentValue() {
	const bool on = getValue() != 0;
	forEachEditedPatch(ALL, [&](Patch&, Sound* sound) { sound->sources[0].elixirFxSend = on; });
}

bool FxSend::isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const {
	(void)whichThing;
	return soundEditor.editingKitRow() && appliesTo(ALL, modControllable);
}

// ---- Decay / Tone ----

int32_t DecayParam::getFinalValue() {
	return deluge::dsp::elixir::decayParamValueFor(static_cast<float>(this->getValue()));
}

void DecayParam::readCurrentValue() {
	this->setValue(deluge::dsp::elixir::lxrFromMacroParam(
	    soundEditor.currentParamManager->getPatchedParamSet()->getValue(getP())));
}

int32_t ToneParam::getFinalValue() {
	return deluge::dsp::elixir::toneParamValueFor(static_cast<float>(this->getValue()));
}

void ToneParam::readCurrentValue() {
	this->setValue(deluge::dsp::elixir::lxrFromMacroParam(
	    soundEditor.currentParamManager->getPatchedParamSet()->getValue(getP())));
}

std::string_view ToneParam::getName() const {
	return l10n::getView(toneNameForCurrentSound());
}

void ToneParam::getColumnLabel(StringBuf& label) {
	switch (toneNameForCurrentSound()) {
	case STRING_FOR_ELIXIR_NOISE_MIX:
		label.append("NMIX");
		break;
	case STRING_FOR_ELIXIR_MOD_1_AMOUNT:
		label.append("M1AM");
		break;
	default:
		label.append("PMOD");
		break;
	}
}

// ---- the menu ----

ModelSelect elixirModelMenu{STRING_FOR_ELIXIR_MODEL};
DecayParam elixirDecayMenu{STRING_FOR_ELIXIR_DECAY, params::LOCAL_OSC_A_PHASE_WIDTH};
ToneParam elixirToneMenu{STRING_FOR_ELIXIR_PITCH_MOD, params::LOCAL_OSC_A_WAVE_INDEX};
Setting elixirDriveMenu{STRING_FOR_ELIXIR_DRIVE, "DRIV", &Patch::drive, ALL};

// Oscillator
Choice elixirWaveMenu{STRING_FOR_ELIXIR_WAVE, "WAVE", &Patch::wave, ALL, kWaveNames, kWaveNames7Seg};
Setting elixirPwmMenu{STRING_FOR_ELIXIR_PULSE_WIDTH, "PW", &Patch::pwm, ALL, true};
Choice elixirModWaveMenu{STRING_FOR_ELIXIR_MOD_WAVE, "MODW", &Patch::modWave, DRUM, kWaveNames, kWaveNames7Seg};
Setting elixirFmPitchMenu{STRING_FOR_ELIXIR_FM_PITCH, "MODP", &Patch::fmRatio, DRUM, -127, 127};
Setting elixirFmAmountMenu{STRING_FOR_ELIXIR_FM_AMOUNT, "FM", &Patch::fmAmount, DRUM};
Choice elixirMixModeMenu{STRING_FOR_ELIXIR_MIX_MODE, "MODE", &Patch::mixMode, DRUM, kMixModeNames, kMixModeNames7Seg};
Setting elixirNoiseFreqMenu{STRING_FOR_ELIXIR_NOISE_FREQ, "NOIS", &Patch::noiseFreq, SNARE};
Choice elixirMod1WaveMenu{STRING_FOR_ELIXIR_MOD_1_WAVE, "M1WA", &Patch::mod1Wave, METAL, kWaveNames, kWaveNames7Seg};
Setting elixirMod1PitchMenu{STRING_FOR_ELIXIR_MOD_1_PITCH, "M1PI", &Patch::mod1Ratio, METAL, -127, 127};
Choice elixirMod2WaveMenu{STRING_FOR_ELIXIR_MOD_2_WAVE, "M2WA", &Patch::mod2Wave, METAL, kWaveNames, kWaveNames7Seg};
Setting elixirMod2PitchMenu{STRING_FOR_ELIXIR_MOD_2_PITCH, "M2PI", &Patch::mod2Ratio, METAL, -127, 127};
Setting elixirMod2AmountMenu{STRING_FOR_ELIXIR_MOD_2_AMOUNT, "M2AM", &Patch::mod2Gain, METAL};

// Envelope
Setting elixirAttackMenu{STRING_FOR_ELIXIR_ATTACK, "ATAK", &Patch::attack, ALL};
Setting elixirCurveMenu{STRING_FOR_ELIXIR_DECAY_CURVE, "CURV", &Patch::slope, ALL};
Setting elixirRepeatMenu{STRING_FOR_ELIXIR_REPEAT, "REPT", &Patch::repeat, SNARE | CYMBAL};
Setting elixirPitchDecayMenu{STRING_FOR_ELIXIR_PITCH_DECAY, "PDCY", &Patch::pitchDecay, DRUM | SNARE};
Setting elixirPitchCurveMenu{STRING_FOR_ELIXIR_PITCH_CURVE, "PCRV", &Patch::pitchSlope, DRUM | SNARE};
Setting elixirSnarePitchModMenu{STRING_FOR_ELIXIR_PITCH_MOD, "PMOD", &Patch::pitchMod, SNARE};

// Transient
Choice elixirTransientTypeMenu{STRING_FOR_ELIXIR_TYPE, "TYPE", &Patch::transientType, ALL, kTransientNames,
                               kTransientNames7Seg};
Setting elixirTransientLevelMenu{STRING_FOR_ELIXIR_LEVEL, "LEVL", &Patch::transientLevel, ALL};
Setting elixirTransientPitchMenu{STRING_FOR_ELIXIR_PITCH, "PTCH", &Patch::transientPitch, ALL};

// Filter
Choice elixirFilterTypeMenu{STRING_FOR_ELIXIR_TYPE, "TYPE", &Patch::filterType, ALL, kFilterNames, kFilterNames7Seg};
Setting elixirCutoffMenu{STRING_FOR_ELIXIR_CUTOFF, "FREQ", &Patch::cutoff, ALL};
Setting elixirResonanceMenu{STRING_FOR_ELIXIR_RESONANCE, "RESO", &Patch::resonance, ALL};
Setting elixirFilterDriveMenu{STRING_FOR_ELIXIR_DRIVE, "DRIV", &Patch::filterDrive, ALL};

// Mix (what the LXR has on its voice's mixer page; the converted factory kits set these)
Setting elixirVolumeMenu{STRING_FOR_ELIXIR_VOLUME, "VOL", &Patch::level, ALL};
Setting elixirFineMenu{STRING_FOR_ELIXIR_FINE, "FINE", &Patch::fine, ALL};
Setting elixirDecimationMenu{STRING_FOR_ELIXIR_DECIMATION, "DECI", &Patch::decimation, ALL};
Choice elixirVelocityMenu{STRING_FOR_ELIXIR_VELOCITY, "VELO", &Patch::velocityMod, ALL, kOffOnNames, kOffOnNames7Seg};
FxSend elixirFxSendMenu{STRING_FOR_ELIXIR_LXR_FX};

// The kit's LXR FX slot, named as on the LXR's FX page.
FxChoice elixirFxTypeMenu{STRING_FOR_ELIXIR_TYPE, "FX", &FxSettings::type, 0, kFxTypeNames, kFxTypeNames7Seg};
FxSetting elixirFxAmountMenu{STRING_FOR_ELIXIR_FX_AMOUNT, "AMNT", -1, FX_ON};
FxChoice elixirFxDistTypeMenu{
    STRING_FOR_ELIXIR_FX_DIST_TYPE, "DTYP", &FxSettings::distType, FX_DIST, kDistTypeNames, kDistTypeNames7Seg};
FxSetting elixirFxDriveMenu{STRING_FOR_ELIXIR_DRIVE, "DRIV", 0, FX_DIST};
FxSetting elixirFxColorMenu{STRING_FOR_ELIXIR_FX_COLOR, "COLR", 1, FX_DIST};
FxSetting elixirFxToneMenu{STRING_FOR_ELIXIR_FX_TONE, "TONE", 2, FX_DIST | FX_DELAY};
FxSetting elixirFxVolumeMenu{STRING_FOR_ELIXIR_VOLUME, "VOL", 3, FX_DIST};
FxChoice elixirFxWaveMenu{STRING_FOR_ELIXIR_WAVE, "WAVE", &FxSettings::wave, FX_RING, kWaveNames, kWaveNames7Seg};
FxSetting elixirFxFreqMenu{STRING_FOR_ELIXIR_FX_FREQ, "FREQ", 0, FX_RING};
FxChoice elixirFxRatioMenu{
    STRING_FOR_ELIXIR_FX_RATIO, "RATI", &FxSettings::ratio, FX_COMP, kRatioNames, kRatioNames7Seg};
FxSetting elixirFxAttackMenu{STRING_FOR_ELIXIR_ATTACK, "ATAK", 0, FX_COMP};
FxSetting elixirFxReleaseMenu{STRING_FOR_ELIXIR_FX_RELEASE, "REL", 1, FX_COMP};
FxSetting elixirFxThresholdMenu{STRING_FOR_ELIXIR_FX_THRESHOLD, "THRE", 2, FX_COMP};
FxSetting elixirFxGainMenu{STRING_FOR_ELIXIR_FX_GAIN, "GAIN", 3, FX_COMP};
FxChoice elixirFxDelayTypeMenu{
    STRING_FOR_ELIXIR_FX_DELAY_TYPE, "DLYT", &FxSettings::delayType, FX_DELAY, kDelayTypeNames, kDelayTypeNames7Seg};
FxSetting elixirFxTimeMenu{STRING_FOR_ELIXIR_FX_TIME, "TIME", 0, FX_DELAY};
FxSetting elixirFxRangeMenu{STRING_FOR_ELIXIR_FX_RANGE, "RANG", 1, FX_DELAY};
FxSetting elixirFxFeedbackMenu{STRING_FOR_ELIXIR_FX_FEEDBACK, "FEED", 3, FX_DELAY};

// LFO (the row's first; the MOD gold knobs nudge its rate and amount)
LfoChoice elixirLfoTargetMenu{STRING_FOR_ELIXIR_LFO_TARGET, "DEST", &Mod::target, kTargetNames, kTargetNames7Seg};
LfoChoice elixirLfoWaveMenu{STRING_FOR_ELIXIR_LFO_WAVE, "WAVE", &Mod::wave, kLfoWaveNames, kLfoWaveNames7Seg};
LfoSetting elixirLfoRateMenu{STRING_FOR_ELIXIR_LFO_RATE, "RATE", &Mod::freq};
LfoSetting elixirLfoAmountMenu{STRING_FOR_ELIXIR_LFO_AMOUNT, "AMNT", &Mod::amount};
LfoChoice elixirLfoSyncMenu{STRING_FOR_ELIXIR_LFO_SYNC, "SYNC", &Mod::sync, kSyncNames, kSyncNames7Seg};
LfoChoice elixirLfoRetriggerMenu{STRING_FOR_ELIXIR_LFO_RETRIGGER, "RTRG", &Mod::retrigger, kOffOnNames,
                                 kOffOnNames7Seg};
LfoSetting elixirLfoPhaseMenu{STRING_FOR_ELIXIR_LFO_PHASE, "PHAS", &Mod::offset};

// ---- vertical (7-segment, or Horizontal Menus off) ----

Submenu elixirOscillatorMenu{
    STRING_FOR_ELIXIR_OSCILLATOR,
    {&elixirWaveMenu, &elixirPwmMenu, &elixirModWaveMenu, &elixirFmPitchMenu, &elixirFmAmountMenu, &elixirMixModeMenu,
     &elixirNoiseFreqMenu, &elixirMod1WaveMenu, &elixirMod1PitchMenu, &elixirMod2WaveMenu, &elixirMod2PitchMenu,
     &elixirMod2AmountMenu},
};
Submenu elixirEnvelopeMenu{
    STRING_FOR_ELIXIR_ENVELOPE,
    {&elixirAttackMenu, &elixirCurveMenu, &elixirRepeatMenu, &elixirPitchDecayMenu, &elixirPitchCurveMenu,
     &elixirSnarePitchModMenu},
};
Submenu elixirTransientMenu{
    STRING_FOR_ELIXIR_TRANSIENT,
    {&elixirTransientTypeMenu, &elixirTransientLevelMenu, &elixirTransientPitchMenu},
};
Submenu elixirFilterMenu{
    STRING_FOR_ELIXIR_FILTER,
    {&elixirFilterTypeMenu, &elixirCutoffMenu, &elixirResonanceMenu, &elixirFilterDriveMenu},
};
Submenu elixirMixMenu{
    STRING_FOR_ELIXIR_MIX,
    {&elixirVolumeMenu, &elixirFineMenu, &elixirDecimationMenu, &elixirVelocityMenu, &elixirFxSendMenu},
};
Submenu elixirLfoMenu{
    STRING_FOR_ELIXIR_LFO,
    {&elixirLfoTargetMenu, &elixirLfoWaveMenu, &elixirLfoRateMenu, &elixirLfoAmountMenu, &elixirLfoSyncMenu,
     &elixirLfoRetriggerMenu, &elixirLfoPhaseMenu},
};
Submenu elixirMenu{
    STRING_FOR_ELIXIR,
    {&elixirModelMenu, &elixirDecayMenu, &elixirToneMenu, &elixirOscillatorMenu, &elixirEnvelopeMenu,
     &elixirTransientMenu, &elixirFilterMenu, &elixirDriveMenu, &elixirMixMenu, &elixirLfoMenu},
};

// ---- paged (OLED with Horizontal Menus on) ----
//
// The same items, laid out four to a page. SCALE / CROSS SCREEN turn the page, SYNTH / KIT / MIDI /
// CV pick one of the four, the SELECT encoder changes it. Settings the model does not use drop out,
// so a page only ever holds controls that do something (DYNAMIC layout).

HorizontalMenu elixirVoicePage{STRING_FOR_ELIXIR,
                               {&elixirModelMenu, &elixirDecayMenu, &elixirToneMenu, &elixirDriveMenu},
                               HorizontalMenu::Layout::DYNAMIC};
HorizontalMenu elixirOscillatorPage{STRING_FOR_ELIXIR_OSCILLATOR,
                                    {&elixirWaveMenu, &elixirPwmMenu, &elixirModWaveMenu, &elixirFmPitchMenu,
                                     &elixirFmAmountMenu, &elixirMixModeMenu, &elixirNoiseFreqMenu, &elixirMod1WaveMenu,
                                     &elixirMod1PitchMenu, &elixirMod2WaveMenu, &elixirMod2PitchMenu,
                                     &elixirMod2AmountMenu},
                                    HorizontalMenu::Layout::DYNAMIC};
HorizontalMenu elixirEnvelopePage{STRING_FOR_ELIXIR_ENVELOPE,
                                  {&elixirAttackMenu, &elixirCurveMenu, &elixirRepeatMenu, &elixirPitchDecayMenu,
                                   &elixirPitchCurveMenu, &elixirSnarePitchModMenu},
                                  HorizontalMenu::Layout::DYNAMIC};
HorizontalMenu elixirTransientPage{STRING_FOR_ELIXIR_TRANSIENT,
                                   {&elixirTransientTypeMenu, &elixirTransientLevelMenu, &elixirTransientPitchMenu},
                                   HorizontalMenu::Layout::DYNAMIC};
HorizontalMenu elixirFilterPage{
    STRING_FOR_ELIXIR_FILTER,
    {&elixirFilterTypeMenu, &elixirCutoffMenu, &elixirResonanceMenu, &elixirFilterDriveMenu},
    HorizontalMenu::Layout::DYNAMIC};

HorizontalMenu elixirMixPage{
    STRING_FOR_ELIXIR_MIX,
    {&elixirVolumeMenu, &elixirFineMenu, &elixirDecimationMenu, &elixirVelocityMenu, &elixirFxSendMenu},
    HorizontalMenu::Layout::DYNAMIC};

HorizontalMenu elixirLfoPage{STRING_FOR_ELIXIR_LFO,
                             {&elixirLfoTargetMenu, &elixirLfoWaveMenu, &elixirLfoRateMenu, &elixirLfoAmountMenu,
                              &elixirLfoSyncMenu, &elixirLfoRetriggerMenu, &elixirLfoPhaseMenu},
                             HorizontalMenu::Layout::DYNAMIC};

// The order follows the LXR's FX page: type and amount, then each effect's settings as it lists them.
#define ELIXIR_KIT_FX_ITEMS                                                                                            \
	{&elixirFxTypeMenu,      &elixirFxAmountMenu,   &elixirFxDistTypeMenu,  &elixirFxDriveMenu,  &elixirFxColorMenu,   \
	 &elixirFxWaveMenu,      &elixirFxFreqMenu,     &elixirFxRatioMenu,     &elixirFxAttackMenu, &elixirFxReleaseMenu, \
	 &elixirFxThresholdMenu, &elixirFxGainMenu,     &elixirFxDelayTypeMenu, &elixirFxTimeMenu,   &elixirFxRangeMenu,   \
	 &elixirFxToneMenu,      &elixirFxFeedbackMenu, &elixirFxVolumeMenu}
Submenu elixirKitFxMenu{STRING_FOR_ELIXIR_LXR_FX, ELIXIR_KIT_FX_ITEMS};
HorizontalMenu elixirKitFxPage{STRING_FOR_ELIXIR_LXR_FX, ELIXIR_KIT_FX_ITEMS, HorizontalMenu::Layout::DYNAMIC};
#undef ELIXIR_KIT_FX_ITEMS

HorizontalMenuGroup elixirMenuGroup{{&elixirVoicePage, &elixirOscillatorPage, &elixirEnvelopePage, &elixirTransientPage,
                                     &elixirFilterPage, &elixirMixPage, &elixirLfoPage}};

void cycleFilterType(Sound& sound, Kit* kit) {
	constexpr int32_t n = deluge::dsp::elixir::kNumFilterTypes;
	const auto next = static_cast<uint8_t>((sound.sources[0].elixirPatch.filterType + 1) % n);
	if (kit != nullptr) {
		for (Drum* drum = kit->firstDrum; drum != nullptr; drum = drum->next) {
			if (drum->type == DrumType::SOUND && static_cast<SoundDrum*>(drum)->isElixir()) {
				static_cast<SoundDrum*>(drum)->sources[0].elixirPatch.filterType = next;
			}
		}
	}
	sound.sources[0].elixirPatch.filterType = next;
	display->displayPopup(display->have7SEG() ? kFilterNames7Seg[next] : kFilterNames[next]);
}

MenuItem* elixirMenuToOpen() {
	if (display->haveOLED() && runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::HorizontalMenus)) {
		return &elixirMenuGroup;
	}
	return &elixirMenu;
}

// ---- Elixir CCs (the OXI E16's Elixir scene) ----

namespace {

using deluge::dsp::elixir::FxSettings;

enum class CcKind : uint8_t {
	NONE,
	U8,         ///< a 0..127 patch setting
	S8,         ///< a -127..127 patch setting
	LIST,       ///< a list patch setting
	DECAY,      ///< the Decay macro (a patched param)
	TONE,       ///< the Tone macro (a patched param)
	LFO_U8,     ///< a 0..127 setting on the row's first LFO
	LFO_LIST,   ///< a list setting on the row's first LFO
	FX_SEND,    ///< the row's LXR FX switch
	FX_TYPE,    ///< the kit's LXR FX type
	FX_AMOUNT,  ///< the kit's LXR FX amount, 0..100
	FX_VARIANT, ///< the list the current FX type has: distortion type, ring wave, ratio or delay type
	FX_P,       ///< the kit's LXR FX P1..P4
	MODEL,      ///< the row's drum type (loads that type's starting settings)
};

struct CcSlot {
	CcKind kind = CcKind::NONE;
	uint8_t models = ALL;
	uint8_t Patch::*u8 = nullptr;
	int8_t Patch::*s8 = nullptr;
	uint8_t Mod::*mod = nullptr;
	uint8_t count = 0; ///< LIST / LFO_LIST: number of entries; FX_P: which (0..3)
};

constexpr CcSlot u8Slot(uint8_t Patch::*f, uint8_t models) {
	return CcSlot{CcKind::U8, models, f, nullptr, nullptr, 0};
}
constexpr CcSlot s8Slot(int8_t Patch::*f, uint8_t models) {
	return CcSlot{CcKind::S8, models, nullptr, f, nullptr, 0};
}
constexpr CcSlot listSlot(uint8_t Patch::*f, uint8_t models, size_t count) {
	return CcSlot{CcKind::LIST, models, f, nullptr, nullptr, static_cast<uint8_t>(count)};
}
constexpr CcSlot lfoSlot(uint8_t Mod::*f) {
	return CcSlot{CcKind::LFO_U8, ALL, nullptr, nullptr, f, 0};
}
constexpr CcSlot lfoListSlot(uint8_t Mod::*f, size_t count) {
	return CcSlot{CcKind::LFO_LIST, ALL, nullptr, nullptr, f, static_cast<uint8_t>(count)};
}
constexpr CcSlot kindSlot(CcKind kind, uint8_t which = 0) {
	return CcSlot{kind, ALL, nullptr, nullptr, nullptr, which};
}

constexpr int32_t kNumSettings = 48;

// Every Elixir setting the E16 can reach (index = setting id). Where each one sits on the E16 is decided
// by the layout below, per row (its drum type) and the kit's FX type.
const CcSlot kSettings[kNumSettings] = {
    // Page 1 "Voice" (CC 20-35)
    u8Slot(&Patch::level, ALL),
    kindSlot(CcKind::DECAY),
    kindSlot(CcKind::TONE),
    u8Slot(&Patch::drive, ALL),
    u8Slot(&Patch::attack, ALL),
    u8Slot(&Patch::slope, ALL),
    u8Slot(&Patch::pitchDecay, DRUM | SNARE),
    u8Slot(&Patch::pitchSlope, DRUM | SNARE),
    listSlot(&Patch::filterType, ALL, std::size(kFilterNames)),
    u8Slot(&Patch::cutoff, ALL),
    u8Slot(&Patch::resonance, ALL),
    u8Slot(&Patch::filterDrive, ALL),
    listSlot(&Patch::transientType, ALL, std::size(kTransientNames)),
    u8Slot(&Patch::transientLevel, ALL),
    u8Slot(&Patch::transientPitch, ALL),
    u8Slot(&Patch::decimation, ALL),
    // Page 2 "Osc" (CC 36-51)
    listSlot(&Patch::wave, ALL, std::size(kWaveNames)),
    u8Slot(&Patch::pwm, ALL),
    u8Slot(&Patch::fine, ALL),
    listSlot(&Patch::velocityMod, ALL, std::size(kOffOnNames)),
    listSlot(&Patch::modWave, DRUM, std::size(kWaveNames)),
    s8Slot(&Patch::fmRatio, DRUM),
    u8Slot(&Patch::fmAmount, DRUM),
    listSlot(&Patch::mixMode, DRUM, std::size(kMixModeNames)),
    listSlot(&Patch::mod1Wave, METAL, std::size(kWaveNames)),
    s8Slot(&Patch::mod1Ratio, METAL),
    listSlot(&Patch::mod2Wave, METAL, std::size(kWaveNames)),
    s8Slot(&Patch::mod2Ratio, METAL),
    u8Slot(&Patch::mod2Gain, METAL),
    u8Slot(&Patch::noiseFreq, SNARE),
    u8Slot(&Patch::repeat, SNARE | CYMBAL),
    u8Slot(&Patch::pitchMod, SNARE),
    // Page 3 "LFO + FX" (CC 52-67)
    lfoListSlot(&Mod::target, std::size(kTargetNames)),
    lfoListSlot(&Mod::wave, std::size(kLfoWaveNames)),
    lfoSlot(&Mod::freq),
    lfoSlot(&Mod::amount),
    lfoListSlot(&Mod::sync, std::size(kSyncNames)),
    lfoListSlot(&Mod::retrigger, std::size(kOffOnNames)),
    lfoSlot(&Mod::offset),
    kindSlot(CcKind::FX_SEND),
    kindSlot(CcKind::FX_TYPE),
    kindSlot(CcKind::FX_AMOUNT),
    kindSlot(CcKind::FX_VARIANT),
    kindSlot(CcKind::MODEL),
    kindSlot(CcKind::FX_P, 0),
    kindSlot(CcKind::FX_P, 1),
    kindSlot(CcKind::FX_P, 2),
    kindSlot(CcKind::FX_P, 3),
};

// 0..127 <-> a list entry: equal bands; a list entry shows at the middle of its band.
int32_t listFromCc(int32_t v, int32_t count) {
	return std::clamp<int32_t>(v * count / 128, 0, count - 1);
}
int32_t ccFromList(int32_t i, int32_t count) {
	return count <= 0 ? 0 : std::clamp<int32_t>((i * 128 + 64) / count, 0, 127);
}
// 0..127 <-> -127..127
int32_t signedFromCc(int32_t v) {
	return std::clamp<int32_t>((v * 254 + 63) / 127 - 127, -127, 127);
}
int32_t ccFromSigned(int32_t s) {
	return std::clamp<int32_t>(((s + 127) * 127 + 127) / 254, 0, 127);
}

/// What the Elixir CCs act on.
struct CcTarget {
	Sound* sound = nullptr; ///< the row whose values are shown (and set, unless `clip` + `all`)
	ModelStackWithThreeMainThings* modelStack = nullptr; ///< `sound`'s
	InstrumentClip* clip = nullptr;                      ///< a kit clip in a clip view (for AFFECT ENTIRE)
	bool all = false;                                    ///< every Elixir row in the kit
	bool inEditor = false;
	Kit* kit = nullptr; ///< the kit, when the row is a kit row
};

/// The clip the Elixir CCs act on: the one MIDI Follow controls (so they keep working off-screen, with the Grid
/// Follow Lock too).
Clip* ccClip() {
	Clip* clip = midiFollow.clipForControl();
	if (clip == nullptr || clip->type != ClipType::INSTRUMENT || clip->output == nullptr) {
		return nullptr;
	}
	return clip;
}

bool kitHasElixirRow(const Kit* kit) {
	for (Drum* drum = kit->firstDrum; drum != nullptr; drum = drum->next) {
		if (drum->type == DrumType::SOUND && static_cast<SoundDrum*>(drum)->isElixir()) {
			return true;
		}
	}
	return false;
}

/// The kit whose LXR FX slot the CCs edit: the sound editor's kit, else the MIDI Follow clip's, if it has an Elixir
/// row.
Kit* ccFxKit() {
	Kit* kit = nullptr;
	if (getCurrentUI() == &soundEditor && soundEditor.editingKitRow()) {
		kit = getCurrentKit();
	}
	else if (Clip* clip = ccClip(); clip != nullptr && clip->output->type == OutputType::KIT) {
		kit = static_cast<Kit*>(clip->output);
	}
	return (kit != nullptr && kitHasElixirRow(kit)) ? kit : nullptr;
}

ModelStackWithThreeMainThings* rowModelStack(char* memory, InstrumentClip* clip, SoundDrum* drum) {
	int32_t index = -1;
	NoteRow* noteRow = clip->getNoteRowForDrum(drum, &index);
	if (noteRow == nullptr) {
		return nullptr;
	}
	return setupModelStackWithThreeMainThingsIncludingNoteRow(memory, currentSong, clip, index, noteRow, drum,
	                                                          &noteRow->paramManager);
}

bool resolveTarget(char* memory, CcTarget& t) {
	// An Elixir sound open in the sound editor.
	if (getCurrentUI() == &soundEditor) {
		Sound* s = soundEditor.currentSound;
		if (s != nullptr && s->isElixir() && soundEditor.currentParamManager != nullptr) {
			t.sound = s;
			t.inEditor = true;
			t.modelStack = soundEditor.getCurrentModelStack(memory);
			if (soundEditor.editingKitRow()) {
				t.kit = getCurrentKit();
				t.clip = getCurrentInstrumentClip();
				t.all = currentUIMode == UI_MODE_HOLDING_AFFECT_ENTIRE_IN_SOUND_EDITOR;
			}
			return t.modelStack != nullptr && t.modelStack->paramManager != nullptr;
		}
	}
	// Otherwise the clip MIDI Follow controls, wherever the Deluge is.
	Clip* clip = ccClip();
	if (clip == nullptr) {
		return false;
	}
	if (clip->output->type == OutputType::KIT) {
		auto* kit = static_cast<Kit*>(clip->output);
		auto* instrumentClip = static_cast<InstrumentClip*>(clip);
		SoundDrum* row = nullptr;
		Drum* selected = kit->selectedDrum;
		if (selected != nullptr && selected->type == DrumType::SOUND && static_cast<SoundDrum*>(selected)->isElixir()) {
			row = static_cast<SoundDrum*>(selected);
		}
		if (instrumentClip->affectEntire) {
			t.all = true;
			for (int32_t i = 0; row == nullptr && i < instrumentClip->noteRows.getNumElements(); i++) {
				Drum* d = instrumentClip->noteRows.getElement(i)->drum;
				if (d != nullptr && d->type == DrumType::SOUND && static_cast<SoundDrum*>(d)->isElixir()) {
					row = static_cast<SoundDrum*>(d);
				}
			}
		}
		if (row == nullptr) {
			return false;
		}
		t.sound = row;
		t.clip = instrumentClip;
		t.kit = kit;
		t.modelStack = rowModelStack(memory, instrumentClip, row);
		return t.modelStack != nullptr;
	}
	if (clip->output->type == OutputType::SYNTH) {
		auto* s = static_cast<Sound*>(static_cast<SoundInstrument*>(clip->output));
		if (!s->isElixir()) {
			return false;
		}
		t.sound = s;
		t.modelStack = setupModelStackWithSong(memory, currentSong)
		                   ->addTimelineCounter(clip)
		                   ->addOtherTwoThingsButNoNoteRow(s, &clip->paramManager);
		return true;
	}
	return false;
}

/// Runs fn(sound, modelStack) on each row the target covers whose model has `models`.
template <typename Fn>
void forEachTargetRow(const CcTarget& t, uint8_t models, Fn&& fn) {
	if (t.all) {
		Kit* kit = t.kit;
		InstrumentClip* clip = t.clip;
		if (kit != nullptr && clip != nullptr) {
			for (Drum* drum = kit->firstDrum; drum != nullptr; drum = drum->next) {
				if (drum->type != DrumType::SOUND) {
					continue;
				}
				auto* sd = static_cast<SoundDrum*>(drum);
				if (!appliesTo(models, sd)) {
					continue;
				}
				char memory[MODEL_STACK_MAX_SIZE];
				ModelStackWithThreeMainThings* ms = (sd == t.sound) ? t.modelStack : rowModelStack(memory, clip, sd);
				if (ms != nullptr) {
					fn(static_cast<Sound*>(sd), ms);
				}
			}
			return;
		}
	}
	if (appliesTo(models, t.sound)) {
		fn(t.sound, t.modelStack);
	}
}

void setUnpatched(ModelStackWithThreeMainThings* ms, int32_t knob, int32_t lxr) {
	if (knob < 0 || ms->paramManager == nullptr || !ms->paramManager->containsAnyMainParamCollections()) {
		return;
	}
	ModelStackWithAutoParam* withParam = ms->getUnpatchedAutoParamFromId(knob);
	if (withParam != nullptr && withParam->autoParam != nullptr) {
		withParam->autoParam->setCurrentValueInResponseToUserInput(deluge::dsp::elixir::knobParamFromLxr(lxr),
		                                                           withParam);
	}
}

int32_t getUnpatched(ModelStackWithThreeMainThings* ms, int32_t knob, int32_t fallback) {
	if (knob < 0 || ms->paramManager == nullptr || !ms->paramManager->containsAnyMainParamCollections()) {
		return fallback;
	}
	const int32_t lxr = deluge::dsp::elixir::lxrFromKnobParam(ms->paramManager->getUnpatchedParamSet()->getValue(knob));
	return lxr >= 0 ? lxr : fallback;
}

void setMacro(ModelStackWithThreeMainThings* ms, int32_t p, int32_t paramValue) {
	if (ms->paramManager == nullptr || !ms->paramManager->containsAnyMainParamCollections()) {
		return;
	}
	ModelStackWithAutoParam* withParam = ms->getPatchedAutoParamFromId(p);
	if (withParam != nullptr && withParam->autoParam != nullptr) {
		withParam->autoParam->setCurrentValueInResponseToUserInput(paramValue, withParam);
	}
}

int32_t getMacro(ModelStackWithThreeMainThings* ms, int32_t p) {
	if (ms->paramManager == nullptr || !ms->paramManager->containsAnyMainParamCollections()) {
		return -1;
	}
	return deluge::dsp::elixir::lxrFromMacroParam(ms->paramManager->getPatchedParamSet()->getValue(p));
}

uint8_t FxSettings::*fxVariantField(uint8_t type, int32_t& count) {
	switch (type) {
	case FxSettings::DISTORTION:
		count = std::size(kDistTypeNames);
		return &FxSettings::distType;
	case FxSettings::RING_MOD:
		count = std::size(kWaveNames);
		return &FxSettings::wave;
	case FxSettings::COMPRESSOR:
		count = std::size(kRatioNames);
		return &FxSettings::ratio;
	case FxSettings::DELAY:
		count = std::size(kDelayTypeNames);
		return &FxSettings::delayType;
	default:
		count = 0;
		return nullptr;
	}
}

/// Kit FX CCs: they need only a kit with an Elixir row, not a selected row.
bool fxCc(const CcSlot& slot, int32_t value) {
	Kit* kit = ccFxKit();
	if (kit == nullptr) {
		return false;
	}
	FxSettings& fx = kit->lxrFx;
	switch (slot.kind) {
	case CcKind::FX_TYPE:
		fx.type = static_cast<uint8_t>(listFromCc(value, FxSettings::kNumTypes));
		break;
	case CcKind::FX_AMOUNT:
		fx.amount = static_cast<uint8_t>((value * 100 + 63) / 127);
		break;
	case CcKind::FX_VARIANT: {
		int32_t count = 0;
		uint8_t FxSettings::*field = fxVariantField(fx.type, count);
		if (field == nullptr) {
			return true;
		}
		fx.*field = static_cast<uint8_t>(listFromCc(value, count));
		break;
	}
	case CcKind::FX_P:
		fx.p[slot.count & 3] = static_cast<uint8_t>(value);
		break;
	default:
		return false;
	}
	kit->applyLxrFx();
	return true;
}

int32_t fxCcValue(const CcSlot& slot) {
	const Kit* kit = ccFxKit();
	if (kit == nullptr) {
		return -1;
	}
	const FxSettings& fx = kit->lxrFx;
	switch (slot.kind) {
	case CcKind::FX_TYPE:
		return ccFromList(fx.type, FxSettings::kNumTypes);
	case CcKind::FX_AMOUNT:
		return std::clamp<int32_t>((fx.amount * 127 + 50) / 100, 0, 127);
	case CcKind::FX_VARIANT: {
		int32_t count = 0;
		uint8_t FxSettings::*field = fxVariantField(fx.type, count);
		return field == nullptr ? 0 : ccFromList(fx.*field, count);
	}
	case CcKind::FX_P:
		return std::min<int32_t>(fx.p[slot.count & 3], 127); // review ELX-2: never a status byte to the E16
	default:
		return -1;
	}
}

bool isFxKind(CcKind k) {
	return k == CcKind::FX_TYPE || k == CcKind::FX_AMOUNT || k == CcKind::FX_VARIANT || k == CcKind::FX_P;
}

/// The value one row shows for a slot, 0..127, or -1.
int32_t slotValue(const CcSlot& slot, Sound* sound, ModelStackWithThreeMainThings* ms) {
	const Patch& p = sound->sources[0].elixirPatch;
	switch (slot.kind) {
	case CcKind::U8:
		return std::clamp<int32_t>(getUnpatched(ms, knobFor(slot.u8), p.*slot.u8), 0, 127);
	case CcKind::S8:
		return ccFromSigned(p.*slot.s8);
	case CcKind::LIST:
		return ccFromList(p.*slot.u8, slot.count);
	case CcKind::DECAY:
		return getMacro(ms, params::LOCAL_OSC_A_PHASE_WIDTH);
	case CcKind::TONE:
		return getMacro(ms, params::LOCAL_OSC_A_WAVE_INDEX);
	case CcKind::LFO_U8:
	case CcKind::LFO_LIST: {
		Mod* m = lfoOf(sound->sources[0].elixirPatch, false);
		const Mod fresh = freshLfo();
		int32_t v = (m != nullptr ? *m : fresh).*slot.mod;
		if (slot.kind == CcKind::LFO_LIST) {
			return ccFromList(v, slot.count);
		}
		return std::clamp<int32_t>(getUnpatched(ms, lfoKnobFor(slot.mod), v), 0, 127);
	}
	case CcKind::FX_SEND:
		return ccFromList(sound->sources[0].elixirFxSend ? 1 : 0, 2);
	case CcKind::MODEL:
		return ccFromList(static_cast<int32_t>(modelOf(sound)), deluge::dsp::elixir::kNumModels);
	default:
		return -1;
	}
}

} // namespace

namespace {

// ---- where each setting sits on the E16: the Deluge's Elixir menu order, a menu page to an E16 row ----

// Setting ids (index into kSettings).
enum SettingId : int8_t {
	S_VOL,
	S_DCAY,
	S_TONE,
	S_DRIV,
	S_ATAK,
	S_CURV,
	S_PDCY,
	S_PCRV,
	S_FTYP,
	S_FREQ,
	S_RESO,
	S_FDRV,
	S_TTYP,
	S_TLVL,
	S_TPCH,
	S_DECI,
	S_WAVE,
	S_PW,
	S_FINE,
	S_VELO,
	S_MODW,
	S_MODP,
	S_FM,
	S_MODE,
	S_M1WA,
	S_M1PI,
	S_M2WA,
	S_M2PI,
	S_M2AM,
	S_NOIS,
	S_REPT,
	S_PMOD,
	S_DEST,
	S_LWAV,
	S_RATE,
	S_AMNT,
	S_SYNC,
	S_RTRG,
	S_PHAS,
	S_LXRF,
	S_FX,
	S_FXAM,
	S_FXVR,
	S_MODL,
	S_P1,
	S_P2,
	S_P3,
	S_P4,
};

/// A run of settings (one Deluge menu page) and the E16 knobs it fills, in order. Settings the row doesn't
/// have drop out and the rest close up, as the Deluge's own horizontal menus do. Knob = page * 16 + 0..15;
/// knob 13 of each page (index 12) is the E16's Random and is never used.
struct Region {
	std::initializer_list<int8_t> settings;
	std::initializer_list<int8_t> knobs;
};

const Region kRegions[] = {
    // Page 1: Voice (Model, Decay, Tone, Drive), Oscillator (two rows), Transient
    {{S_MODL, S_DCAY, S_TONE, S_DRIV}, {0, 1, 2, 3}},
    {{S_WAVE, S_PW, S_MODW, S_MODP, S_FM, S_MODE, S_NOIS, S_M1WA, S_M1PI, S_M2WA, S_M2PI, S_M2AM},
     {4, 5, 6, 7, 8, 9, 10, 11}},
    {{S_TTYP, S_TLVL, S_TPCH}, {13, 14, 15}},
    // Page 2: Envelope (two rows), Filter
    {{S_ATAK, S_CURV, S_REPT, S_PDCY, S_PCRV, S_PMOD}, {16, 17, 18, 19, 20, 21, 22, 23}},
    {{S_FTYP, S_FREQ, S_RESO, S_FDRV}, {24, 25, 26, 27}},
    // Page 3: Mix (two rows), LFO (row 3 and the three knobs next to Random)
    {{S_VOL, S_FINE, S_DECI, S_VELO, S_LXRF}, {32, 33, 34, 35, 36, 37, 38, 39}},
    {{S_DEST, S_LWAV, S_RATE, S_AMNT, S_SYNC, S_RTRG, S_PHAS}, {40, 41, 42, 43, 45, 46, 47}},
    // Page 4: the kit's LXR FX
    {{S_FX, S_FXAM, S_FXVR, S_P1, S_P2, S_P3, S_P4}, {48, 49, 50, 51, 52, 53, 54, 55}},
};

/// The Deluge's own column label for each setting (some depend on the drum type or FX type: see labelFor).
constexpr const char* kLabels[kNumSettings] = {
    "VOL",  "DCAY", "TONE", "DRIV", "ATAK", "CURV", "PDCY", "PCRV", "TYPE", "FREQ", "RESO", "DRIV",
    "TYPE", "LEVL", "PTCH", "DECI", "WAVE", "PW",   "FINE", "VELO", "MODW", "MODP", "FM",   "MODE",
    "M1WA", "M1PI", "M2WA", "M2PI", "M2AM", "NOIS", "REPT", "PMOD", "DEST", "WAVE", "RATE", "AMNT",
    "SYNC", "RTRG", "PHAS", "LXRF", "FX",   "AMNT", "",     "MODL", "P1",   "P2",   "P3",   "P4",
};

const char* labelFor(int32_t id, const Sound* sound, const Kit* kit) {
	switch (id) {
	case S_TONE:
		if (sound != nullptr) {
			switch (modelOf(sound)) {
			case Model::SNARE:
				return "NMIX";
			case Model::CYMBAL:
			case Model::HIHAT:
				return "M1AM";
			default:
				return "PMOD";
			}
		}
		return "TONE";
	case S_FXVR: {
		const uint8_t type = kit != nullptr ? kit->lxrFx.type : 0;
		constexpr const char* names[] = {"", "DTYP", "WAVE", "RATI", "DLYT"};
		return type < std::size(names) ? names[type] : "";
	}
	case S_P1:
	case S_P2:
	case S_P3:
	case S_P4: {
		const uint8_t type = kit != nullptr ? kit->lxrFx.type : 0;
		constexpr const char* names[5][4] = {{"", "", "", ""},
		                                     {"DRIV", "COLR", "TONE", "VOL"},
		                                     {"FREQ", "", "", ""},
		                                     {"ATAK", "REL", "THRE", "GAIN"},
		                                     {"TIME", "RANG", "TONE", "FEED"}};
		return type < 5 ? names[type][id - S_P1] : "";
	}
	default:
		return kLabels[id];
	}
}

/// Whether the row / kit has this setting right now (the same rules as the Deluge's menu).
bool settingShown(int32_t id, const CcTarget* t, const Kit* fxKitNow) {
	const CcSlot& slot = kSettings[id];
	if (slot.kind == CcKind::NONE) {
		return false;
	}
	if (isFxKind(slot.kind)) {
		if (fxKitNow == nullptr) {
			return false;
		}
		const uint8_t type = fxKitNow->lxrFx.type;
		if (slot.kind == CcKind::FX_TYPE) {
			return true;
		}
		if (type == FxSettings::OFF || type >= FxSettings::kNumTypes) {
			return false;
		}
		if (slot.kind == CcKind::FX_P) {
			return type != FxSettings::RING_MOD || slot.count == 0;
		}
		return true;
	}
	if (t == nullptr || t->sound == nullptr || !appliesTo(slot.models, t->sound)) {
		return false;
	}
	if (id == S_PW) {
		return t->sound->sources[0].elixirPatch.wave == deluge::dsp::elixir::WAVE_PWM;
	}
	if (id == S_LXRF) {
		return t->clip != nullptr || (t->inEditor && soundEditor.editingKitRow());
	}
	return true;
}

/// Which setting each of the E16's 64 knobs has (-1: none). Returns a signature of the layout and its labels.
uint32_t buildLayout(int8_t* layout, const CcTarget* t, const Kit* fxKitNow) {
	for (int32_t i = 0; i < kNumCcs; i++) {
		layout[i] = -1;
	}
	for (const Region& region : kRegions) {
		const int8_t* knob = region.knobs.begin();
		for (int8_t id : region.settings) {
			if (knob == region.knobs.end()) {
				break;
			}
			if (settingShown(id, t, fxKitNow)) {
				layout[*knob++] = id;
			}
		}
	}
	uint32_t h = 2166136261u;
	for (int32_t i = 0; i < kNumCcs; i++) {
		h = (h ^ static_cast<uint8_t>(layout[i])) * 16777619u;
	}
	const uint32_t model = (t != nullptr && t->sound != nullptr) ? static_cast<uint32_t>(modelOf(t->sound)) : 7u;
	const uint32_t fxType = fxKitNow != nullptr ? fxKitNow->lxrFx.type : 7u;
	h = (h ^ model) * 16777619u;
	h = (h ^ fxType) * 16777619u;
	return h;
}

/// Sets one setting from an absolute 0..127.
void applySetting(int32_t id, int32_t value, const CcTarget& t) {
	const CcSlot& slot = kSettings[id];
	switch (slot.kind) {
	case CcKind::U8:
		forEachTargetRow(t, slot.models, [&](Sound* s, ModelStackWithThreeMainThings* ms) {
			s->sources[0].elixirPatch.*slot.u8 = static_cast<uint8_t>(value);
			setUnpatched(ms, knobFor(slot.u8), value); // the gold knob is this setting
		});
		break;
	case CcKind::S8:
		forEachTargetRow(t, slot.models, [&](Sound* s, ModelStackWithThreeMainThings*) {
			s->sources[0].elixirPatch.*slot.s8 = static_cast<int8_t>(signedFromCc(value));
		});
		break;
	case CcKind::LIST:
		forEachTargetRow(t, slot.models, [&](Sound* s, ModelStackWithThreeMainThings*) {
			s->sources[0].elixirPatch.*slot.u8 = static_cast<uint8_t>(listFromCc(value, slot.count));
		});
		break;
	case CcKind::DECAY:
		forEachTargetRow(t, ALL, [&](Sound*, ModelStackWithThreeMainThings* ms) {
			setMacro(ms, params::LOCAL_OSC_A_PHASE_WIDTH,
			         deluge::dsp::elixir::decayParamValueFor(static_cast<float>(value)));
		});
		break;
	case CcKind::TONE:
		forEachTargetRow(t, ALL, [&](Sound*, ModelStackWithThreeMainThings* ms) {
			setMacro(ms, params::LOCAL_OSC_A_WAVE_INDEX,
			         deluge::dsp::elixir::toneParamValueFor(static_cast<float>(value)));
		});
		break;
	case CcKind::LFO_U8:
	case CcKind::LFO_LIST: {
		const auto v = static_cast<uint8_t>(slot.kind == CcKind::LFO_LIST ? listFromCc(value, slot.count) : value);
		forEachTargetRow(t, ALL, [&](Sound* s, ModelStackWithThreeMainThings* ms) {
			Mod* m = lfoOf(s->sources[0].elixirPatch, true);
			if (m == nullptr) {
				return;
			}
			m->*slot.mod = v;
			setUnpatched(ms, lfoKnobFor(slot.mod), v);
			if (slot.mod == &Mod::target
			    && (v == static_cast<uint8_t>(Target::Coarse) || v == static_cast<uint8_t>(Target::ModCoarse)
			        || v == static_cast<uint8_t>(Target::Mod2Coarse))
			    && m->orig == 0) {
				m->orig = 64;
			}
		});
		break;
	}
	case CcKind::FX_SEND:
		forEachTargetRow(t, ALL, [&](Sound* s, ModelStackWithThreeMainThings*) {
			s->sources[0].elixirFxSend = listFromCc(value, 2) != 0;
		});
		break;
	case CcKind::MODEL: {
		// Only the row on show, even with AFFECT ENTIRE: a new model is a new voice (its own starting settings), as
		// picking it in the menu is.
		const auto model = static_cast<Model>(listFromCc(value, deluge::dsp::elixir::kNumModels));
		if (model == modelOf(t.sound) || t.modelStack == nullptr || t.modelStack->paramManager == nullptr) {
			break;
		}
		t.sound->sources[0].elixirPatch = Patch::defaultsFor(model);
		applyModelMacroDefaults(*t.sound, *static_cast<ParamManagerForTimeline*>(t.modelStack->paramManager), model,
		                        false);
		break;
	}
	default:
		break;
	}
}

} // namespace

bool ccReceived(int32_t ccNumber, int32_t value) {
	const int32_t knob = ccNumber - kCcFirst;
	if (knob < 0 || knob >= kNumCcs) {
		return false;
	}
	value = std::clamp<int32_t>(value, 0, 127);
	char memory[MODEL_STACK_MAX_SIZE];
	CcTarget t;
	const bool haveRow = resolveTarget(memory, t);
	int8_t layout[kNumCcs];
	buildLayout(layout, haveRow ? &t : nullptr, ccFxKit());
	const int32_t id = layout[knob];
	if (id < 0) {
		return true;
	}
	if (isFxKind(kSettings[id].kind)) {
		fxCc(kSettings[id], value);
	}
	else if (haveRow) {
		applySetting(id, value, t);
	}
	// An Elixir menu on screen shows the new number.
	if (getCurrentUI() == &soundEditor) {
		if (MenuItem* item = soundEditor.getCurrentMenuItem()) {
			item->readValueAgain();
		}
	}
	return true;
}

uint32_t ccValues(int16_t* out, char (*names)[4]) {
	char memory[MODEL_STACK_MAX_SIZE];
	CcTarget t;
	const bool haveRow = resolveTarget(memory, t);
	Kit* kit = ccFxKit();
	int8_t layout[kNumCcs];
	uint32_t signature = buildLayout(layout, haveRow ? &t : nullptr, kit);
	if (haveRow) {
		signature ^= static_cast<uint32_t>(reinterpret_cast<uintptr_t>(t.sound)) ^ (t.all ? 0x80000000u : 0u);
	}
	for (int32_t i = 0; i < kNumCcs; i++) {
		const int32_t id = layout[i];
		int32_t v = -1;
		const char* label = "";
		if (id >= 0) {
			const CcSlot& slot = kSettings[id];
			v = isFxKind(slot.kind) ? fxCcValue(slot) : slotValue(slot, t.sound, t.modelStack);
			label = labelFor(id, haveRow ? t.sound : nullptr, kit);
		}
		else if (i % 16 != 12) {
			v = 0; // an unused knob's ring sits at zero
		}
		out[i] = static_cast<int16_t>(v);
		const size_t n = std::min<size_t>(std::strlen(label), 4);
		std::memset(names[i], ' ', 4);
		std::memcpy(names[i], label, n);
	}
	return signature;
}

} // namespace deluge::gui::menu_item::elixir
