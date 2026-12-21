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

// The Elixir Drums menu: OSC 1 type ELIXIR, then SELECT.
//
//   Model        Drum / Snare / Cymbal / Hi-hat. Choosing one loads that voice's LXR init settings.
//   Decay        } patched params (OSC 1 pulse width and wave index), so they automate, p-lock,
//   <Tone>       } take patch cables and MIDI learn. Tone's name follows the model.
//   Oscillator > the waveforms and the model's modulator / noise settings
//   Envelope   > attack, decay curve, repeats, the pitch envelope
//   Transient  > type, level, pitch
//   Filter     > the LXR's own filter (before the Deluge's)
//   Drive        the LXR's output waveshaper
//   Mix        > volume, fine tune, decimation, velocity (the LXR mixer page's per-voice settings)
//   LFO        > target, wave, rate, amount, sync, retrigger, phase: the row's first LFO (Patch::mods),
//                the one the MOD gold knobs ride. Setting one up on a row without an LFO adds it.
//
// A converted LXR kit can carry up to four LFO / velocity modulations per row; the rest play as
// converted but have no menu.
//
// Holding AFFECT ENTIRE while changing a setting on a kit row sets it on every Elixir row in the kit
// that has it (as AFFECT ENTIRE does for the Deluge's own settings).
//
// Settings that only one model has are hidden for the others. Values are the LXR's own 0..127.

#pragma once

#include "dsp/elixir/elixir_fx.h"
#include "dsp/elixir/elixir_voice.h"
#include "gui/menu_item/horizontal_menu.h"
#include "gui/menu_item/horizontal_menu_group.h"
#include "gui/menu_item/integer.h"
#include "gui/menu_item/patched_param/integer.h"
#include "gui/menu_item/selection.h"
#include "gui/menu_item/submenu.h"

#include <span>

class Sound;
class ParamManagerForTimeline;

namespace deluge::gui::menu_item::elixir {

using deluge::dsp::elixir::Patch;

/// Which models a setting applies to, as a bit mask (bit = Model value).
enum ModelMask : uint8_t {
	DRUM = 1 << 0,
	SNARE = 1 << 1,
	CYMBAL = 1 << 2,
	HIHAT = 1 << 3,
	METAL = CYMBAL | HIHAT,
	ALL = DRUM | SNARE | CYMBAL | HIHAT,
};

/// The patch being edited (the sound editor's sound, OSC 1).
Patch& editedPatch();

/// The model picker. Picking a model loads that LXR voice's init settings, including Decay and Tone.
class ModelSelect final : public Selection {
public:
	using Selection::Selection;
	void getColumnLabel(StringBuf& label) override { label.append("MODL"); }
	deluge::vector<std::string_view> getOptions(OptType optType) override;
	void readCurrentValue() override;
	void writeCurrentValue() override;
};

/// A 0..127 (or signed) setting stored in the Patch.
class Setting final : public Integer {
public:
	/// onlyForPwm: only shown while the main oscillator is on PWM (the pulse-width setting).
	Setting(l10n::String name, const char* label, uint8_t Patch::*field, uint8_t models, bool onlyForPwm = false)
	    : Integer(name), label_(label), onlyForPwm_(onlyForPwm), unsigned_(field), models_(models), min_(0), max_(127) {
	}
	Setting(l10n::String name, const char* label, int8_t Patch::*field, uint8_t models, int32_t minValue,
	        int32_t maxValue)
	    : Integer(name), label_(label), signed_(field), models_(models), min_(minValue), max_(maxValue) {}

	void getColumnLabel(StringBuf& label) override { label.append(label_); }

	void readCurrentValue() override;
	void writeCurrentValue() override;
	[[nodiscard]] int32_t getMinValue() const override { return min_; }
	[[nodiscard]] int32_t getMaxValue() const override { return max_; }
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;
	bool usesAffectEntire() override { return true; }

private:
	const char* label_;
	bool onlyForPwm_ = false;
	uint8_t Patch::*unsigned_ = nullptr;
	int8_t Patch::*signed_ = nullptr;
	uint8_t models_;
	int32_t min_;
	int32_t max_;
};

/// A list setting stored in the Patch (waveforms, filter type, transient type, mix mode).
class Choice final : public Selection {
public:
	Choice(l10n::String name, const char* label, uint8_t Patch::*field, uint8_t models,
	       std::span<const char* const> fullNames, std::span<const char* const> shortNames)
	    : Selection(name), label_(label), field_(field), models_(models), full_(fullNames), short_(shortNames) {}

	void getColumnLabel(StringBuf& label) override { label.append(label_); }
	deluge::vector<std::string_view> getOptions(OptType optType) override;
	void readCurrentValue() override;
	void writeCurrentValue() override;
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;
	bool usesAffectEntire() override { return true; }

private:
	const char* label_;
	uint8_t Patch::*field_;
	uint8_t models_;
	std::span<const char* const> full_;
	std::span<const char* const> short_;
};

/// A number on the row's first LFO (Patch::mods). Writing one adds the LFO if the row has none.
class LfoSetting final : public Integer {
public:
	LfoSetting(l10n::String name, const char* label, uint8_t dsp::elixir::Mod::*field)
	    : Integer(name), label_(label), field_(field) {}
	void getColumnLabel(StringBuf& label) override { label.append(label_); }
	void readCurrentValue() override;
	void writeCurrentValue() override;
	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return 127; }
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;
	bool usesAffectEntire() override { return true; }

private:
	const char* label_;
	uint8_t dsp::elixir::Mod::*field_;
};

/// A list setting on the row's first LFO (target, wave, sync, retrigger).
class LfoChoice final : public Selection {
public:
	LfoChoice(l10n::String name, const char* label, uint8_t dsp::elixir::Mod::*field,
	          std::span<const char* const> fullNames, std::span<const char* const> shortNames)
	    : Selection(name), label_(label), field_(field), full_(fullNames), short_(shortNames) {}
	void getColumnLabel(StringBuf& label) override { label.append(label_); }
	deluge::vector<std::string_view> getOptions(OptType optType) override;
	void readCurrentValue() override;
	void writeCurrentValue() override;
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;
	bool usesAffectEntire() override { return true; }

private:
	const char* label_;
	uint8_t dsp::elixir::Mod::*field_;
	std::span<const char* const> full_;
	std::span<const char* const> short_;
};

// ---- the kit's LXR FX slot (Kit::lxrFx) ----

/// Which FX types a setting belongs to, as a bit mask (bit = FxSettings::Type).
enum FxMask : uint8_t {
	FX_DIST = 1 << 1,
	FX_RING = 1 << 2,
	FX_COMP = 1 << 3,
	FX_DELAY = 1 << 4,
	FX_ON = FX_DIST | FX_RING | FX_COMP | FX_DELAY,
};

/// A 0..127 (Amount: 0..100) number in the kit's LXR FX slot. which: 0..3 = P1..P4, -1 = Amount.
class FxSetting final : public Integer {
public:
	FxSetting(l10n::String name, const char* label, int8_t which, uint8_t types)
	    : Integer(name), label_(label), which_(which), types_(types) {}
	void getColumnLabel(StringBuf& label) override { label.append(label_); }
	void readCurrentValue() override;
	void writeCurrentValue() override;
	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return which_ < 0 ? 100 : 127; }
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;

private:
	const char* label_;
	int8_t which_;
	uint8_t types_;
};

/// A list in the kit's LXR FX slot (FX type, distortion type, ratio, ring mod wave, delay type).
class FxChoice final : public Selection {
public:
	FxChoice(l10n::String name, const char* label, uint8_t dsp::elixir::FxSettings::* field, uint8_t types,
	         std::span<const char* const> fullNames, std::span<const char* const> shortNames)
	    : Selection(name), label_(label), field_(field), types_(types), full_(fullNames), short_(shortNames) {}
	void getColumnLabel(StringBuf& label) override { label.append(label_); }
	deluge::vector<std::string_view> getOptions(OptType optType) override;
	void readCurrentValue() override;
	void writeCurrentValue() override;
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;

private:
	const char* label_;
	uint8_t dsp::elixir::FxSettings::* field_;
	uint8_t types_; ///< 0: always shown (the FX type itself)
	std::span<const char* const> full_;
	std::span<const char* const> short_;
};

/// A kit row's "LXR FX" switch: the row plays through the kit's LXR FX slot (Source::elixirFxSend).
class FxSend final : public Selection {
public:
	using Selection::Selection;
	void getColumnLabel(StringBuf& label) override { label.append("LXRF"); }
	deluge::vector<std::string_view> getOptions(OptType optType) override;
	void readCurrentValue() override;
	void writeCurrentValue() override;
	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override;
	bool usesAffectEntire() override { return true; }
};

/// Decay: OSC 1 pulse width, shown on the LXR's 0..127 (its gold knob reads the same).
class DecayParam final : public patched_param::Integer {
public:
	using patched_param::Integer::Integer;
	int32_t getFinalValue() override;
	void readCurrentValue() override;
	[[nodiscard]] int32_t getMaxValue() const override { return 127; }
	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	void getColumnLabel(StringBuf& label) override { label.append("DCAY"); }
};

/// Tone: OSC 1 wave index, named for what it does on the current model, shown 0..127.
class ToneParam final : public patched_param::Integer {
public:
	using patched_param::Integer::Integer;
	int32_t getFinalValue() override;
	void readCurrentValue() override;
	[[nodiscard]] int32_t getMaxValue() const override { return 127; }
	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] std::string_view getName() const override;
	[[nodiscard]] std::string_view getTitle() const override { return getName(); }
	void getColumnLabel(StringBuf& label) override;
};

/// What Tone is called on this sound's current model.
l10n::String toneNameForCurrentSound();

/// Vertical list (7-segment, or Horizontal Menus switched off).
extern Submenu elixirMenu;
/// Paged view: Voice, Oscillator, Envelope, Transient, Filter, four controls a page.
extern HorizontalMenuGroup elixirMenuGroup;
/// Which of the two to open right now.
MenuItem* elixirMenuToOpen();
extern DecayParam elixirDecayMenu;
/// The kit's LXR FX slot: KIT FX menu list, and its page in the kit's horizontal menus.
extern Submenu elixirKitFxMenu;
extern HorizontalMenu elixirKitFxPage;
extern ToneParam elixirToneMenu;

/// Puts Decay and Tone at the model's LXR init values, unless they are automated (an automated
/// param is the user's, not a default).
void applyModelMacroDefaults(Sound& sound, ParamManagerForTimeline& paramManager, dsp::elixir::Model model,
                             bool onlyIfUntouched);

// ---- Elixir CCs: the OXI E16's Elixir scene ----
//
// The scene's four pages of 16 knobs send CC kCcFirst + page * 16 + knob (CC 20-83) on MIDI channel 16 (the
// Knob Layer channel). Like the Knob Layer, what each knob does follows what is on the Deluge: the Elixir
// settings of the row the gold knobs are on (or the row open in the sound editor), laid out in the order of the
// Deluge's Elixir menu, a menu page to an E16 row, with settings the row's drum type doesn't have left out (and
// the LXR FX knobs following the kit's FX type). Values are absolute 0..127; lists are split into equal bands.
// With AFFECT ENTIRE, every Elixir row in the kit that has the setting follows. Knob 13 of each page is the
// E16's own Random and is never used. The values go back out on the same CCs so the rings follow, and the knob
// names (the Deluge's own column labels) go out as SysEx: F0 00 21 7B 01 4B 04, page 0-3, 16 x 4 chars, F7.
constexpr int32_t kCcFirst = 20;
constexpr int32_t kNumCcs = 64;

/// Sets whatever the knob on `ccNumber` has right now (absolute value 0..127). False if the CC isn't one of ours.
bool ccReceived(int32_t ccNumber, int32_t value);
/// Every knob's value, 0..127 (-1: leave the ring alone) and 4-character name. Returns a signature that changes
/// when the layout, the names or the row change.
uint32_t ccValues(int16_t* out, char (*names)[4]);
} // namespace deluge::gui::menu_item::elixir
