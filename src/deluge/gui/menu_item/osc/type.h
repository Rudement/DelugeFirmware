/*
 * Copyright (c) 2014-2023 Synthstrom Audible Limited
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
#include "gui/menu_item/elixir/elixir.h"
#include "gui/menu_item/formatted_title.h"
#include "gui/menu_item/selection.h"
#include "gui/menu_item/submenu.h"
#include "gui/ui/sound_editor.h"
#include "gui/views/view.h"
#include "model/settings/runtime_feature_settings.h"
#include "model/song/song.h"
#include "modulation/params/param.h"
#include "modulation/params/param_set.h"
#include "processing/engines/audio_engine.h"
#include "processing/sound/sound.h"
#include "processing/source.h"
#include "util/comparison.h"

#include <algorithm>
#include <hid/display/oled.h>

extern gui::menu_item::Submenu dxMenu;
extern gui::menu_item::Submenu plaitsMenu;

namespace deluge::gui::menu_item::osc {
class Type final : public Selection, public FormattedTitle {
public:
	bool knobLayerAllowed() override { return false; } // rebuilds the sound: not from the E16
	Type(l10n::String name, l10n::String title_format_str, uint8_t source_id)
	    : Selection(name), FormattedTitle(title_format_str, source_id + 1), sourceId_{source_id} {};
	void beginSession(MenuItem* navigatedBackwardFrom) override { Selection::beginSession(navigatedBackwardFrom); }

	/// DX7 and Plaits are both source-0-only. Kits may use DX7 since community v1.3.0 (#5171); Plaits stays
	/// unavailable in kits.
	bool mayUseDx() const { return sourceId_ == 0; }
	bool mayUsePlaits() const {
		return !soundEditor.editingKit() && sourceId_ == 0
		       && runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::EnablePlaitsEngine);
	}
	/// Elixir is source-0-only too, but unlike DX7 and Bouls it is offered in kits: a kit row is where
	/// a drum voice belongs.
	bool mayUseElixir() const {
		return sourceId_ == 0 && runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::EnableElixirDrums);
	}

	/// The OscTypes currently on offer, in the order getOptions() lists them.
	///
	/// This used to be a fixed +/-2 index shift that assumed DX7 and PLAITS were hidden together, and
	/// said so in a comment warning you not to add a third. Plaits can now be switched off on its own
	/// from Community Features, so the mapping is looked up instead of computed. Add a type in both
	/// this list and getOptions(), in the same position, and nothing else needs touching.
	deluge::vector<OscType> offeredTypes() const {
		deluge::vector<OscType> types = {
		    OscType::SINE,         OscType::TRIANGLE,    OscType::SQUARE,   OscType::ANALOG_SQUARE, OscType::SAW,
		    OscType::ANALOG_SAW_2, OscType::HALF_SINE,   OscType::PARABOLA, OscType::TRAPEZOID,     OscType::SHARK_FIN,
		    OscType::CZ_SAW_PULSE, OscType::CZ_RESONANT, OscType::WAVETABLE};
		if (soundEditor.currentSound->getSynthMode() == SynthMode::RINGMOD) {
			return types;
		}
		types.emplace_back(OscType::SAMPLE);
		if (mayUseDx()) {
			types.emplace_back(OscType::DX7);
		}
		if (mayUsePlaits()) {
			types.emplace_back(OscType::PLAITS);
		}
		if (mayUseElixir()) {
			types.emplace_back(OscType::ELIXIR);
		}
		if (AudioEngine::micPluggedIn || AudioEngine::lineInPluggedIn) {
			types.emplace_back(OscType::INPUT_L);
			types.emplace_back(OscType::INPUT_R);
			types.emplace_back(OscType::INPUT_STEREO);
		}
		else {
			types.emplace_back(OscType::INPUT_STEREO);
		}
		return types;
	}

	void readCurrentValue() override {
		const OscType current = soundEditor.currentSound->sources[sourceId_].oscType;
		const auto types = offeredTypes();
		const auto it = std::ranges::find(types, current);
		// A type that is no longer offered (Plaits switched off under a song already using it) has no row
		// to sit on. Show the first entry rather than an out-of-range index; the sound itself is untouched
		// unless the user actually picks something.
		setValue(it == types.end() ? 0 : static_cast<int32_t>(std::distance(types.begin(), it)));
	}
	void writeCurrentValue() override {
		OscType oldValue = soundEditor.currentSound->sources[sourceId_].oscType;
		const auto types = offeredTypes();
		const int32_t index = getValue();
		if (index < 0 || index >= static_cast<int32_t>(types.size())) {
			return;
		}
		OscType newValue = types[index];

		const auto needs_unassignment = {
		    OscType::INPUT_L,
		    OscType::INPUT_R,
		    OscType::INPUT_STEREO,
		    OscType::SAMPLE,
		    OscType::DX7,
		    OscType::PLAITS,
		    OscType::ELIXIR,

		    // Haven't actually really determined if this needs to be here - maybe not?
		    OscType::WAVETABLE,
		};

		if (util::one_of(oldValue, needs_unassignment) || util::one_of(newValue, needs_unassignment)) {
			soundEditor.currentSound->killAllVoices();
		}

		soundEditor.currentSound->sources[sourceId_].setOscType(newValue);

		if (newValue == OscType::PLAITS && oldValue != OscType::PLAITS) {
			startPlaitsAtNoon();
		}
		if (newValue == OscType::ELIXIR && oldValue != OscType::ELIXIR) {
			// Decay and Tone borrow two params whose Deluge defaults (both 0) would mean "no decay".
			// Give an untouched sound its model's LXR init values; leave set or automated ones alone.
			const auto model = static_cast<dsp::elixir::Model>(soundEditor.currentSound->sources[0].elixirPatch.model
			                                                   % dsp::elixir::kNumModels);
			elixir::applyModelMacroDefaults(*soundEditor.currentSound, *soundEditor.currentParamManager, model, true);
		}
		if (sourceId_ == 0 && (newValue == OscType::ELIXIR) != (oldValue == OscType::ELIXIR)) {
			// The gold knobs follow: Elixir's filter, envelope, LFO, tone and drive, or back to stock.
			soundEditor.currentSound->setElixirKnobs(newValue == OscType::ELIXIR);
			if (newValue == OscType::ELIXIR) {
				// Drum hits first when the CPU runs short: a cut drum is a dropout, a cut pad voice isn't.
				soundEditor.currentSound->voicePriority = VoicePriority::HIGH;
			}
			view.setKnobIndicatorLevels();
		}

		if (oldValue == OscType::SQUARE || newValue == OscType::SQUARE) {
			soundEditor.currentSound->setupPatchingForAllParamManagers(currentSong);
		}
	}

	[[nodiscard]] std::string_view getTitle() const override { return FormattedTitle::title(); }

	deluge::vector<std::string_view> getOptions(OptType optType) override {
		(void)optType;
		using enum l10n::String;
		deluge::vector options = {
		    l10n::getView(STRING_FOR_SINE),          //<
		    l10n::getView(STRING_FOR_TRIANGLE),      //<
		    l10n::getView(STRING_FOR_SQUARE),        //<
		    l10n::getView(STRING_FOR_ANALOG_SQUARE), //<
		    l10n::getView(STRING_FOR_SAW),           //<
		    l10n::getView(STRING_FOR_ANALOG_SAW),    //<
		    l10n::getView(STRING_FOR_HALF_SINE),     //<
		    l10n::getView(STRING_FOR_PARABOLA),      //<
		    l10n::getView(STRING_FOR_TRAPEZOID),     //<
		    l10n::getView(STRING_FOR_SHARK_FIN),     //<
		    l10n::getView(STRING_FOR_CZ_SAW_PULSE),  //<
		    l10n::getView(STRING_FOR_CZ_RESONANT),   //<
		    l10n::getView(STRING_FOR_WAVETABLE),     //<
		};

		if (soundEditor.currentSound->getSynthMode() == SynthMode::RINGMOD) {
			return options;
		}

		options.emplace_back(l10n::getView(STRING_FOR_SAMPLE));

		if (mayUseDx()) {
			options.emplace_back(l10n::getView(STRING_FOR_DX7));
		}

		if (mayUsePlaits()) {
			options.emplace_back(l10n::getView(STRING_FOR_PLAITS));
		}

		if (mayUseElixir()) {
			options.emplace_back(l10n::getView(STRING_FOR_ELIXIR));
		}

		if (AudioEngine::micPluggedIn || AudioEngine::lineInPluggedIn) {
			options.emplace_back(l10n::getView(STRING_FOR_INPUT_LEFT));
			options.emplace_back(l10n::getView(STRING_FOR_INPUT_RIGHT));
			options.emplace_back(l10n::getView(STRING_FOR_INPUT_STEREO));
		}
		else {
			options.emplace_back(l10n::getView(STRING_FOR_INPUT));
		}

		return options;
	}

	bool isRelevant(ModControllableAudio* modControllable, int32_t whichThing) const override {
		Sound* sound = static_cast<Sound*>(modControllable);
		return (sound->getSynthMode() != SynthMode::FM);
	}

	MenuItem* selectButtonPress() override {
		const OscType oscType = soundEditor.currentSound->sources[sourceId_].oscType;
		if (oscType == OscType::DX7) {
			return &dxMenu;
		}
		if (oscType == OscType::PLAITS) {
			return &plaitsMenu;
		}
		if (oscType == OscType::ELIXIR) {
			return elixir::elixirMenuToOpen();
		}
		return nullptr;
	}

	[[nodiscard]] bool showColumnLabel() const override { return false; }

	void renderInHorizontalMenu(const SlotPosition& slot) override {
		oled_canvas::Canvas& image = OLED::main;

		const OscType osc_type = soundEditor.currentSound->sources[sourceId_].oscType;
		if (osc_type == OscType::DX7 || osc_type == OscType::ELIXIR) {
			const auto option = getOptions(OptType::FULL)[getValue()].data();
			return image.drawStringCentered(option, slot.start_x, slot.start_y + kHorizontalMenuSlotYOffset + 5,
			                                kTextTitleSpacingX, kTextTitleSizeY, slot.width);
		}

		const Icon& icon = [&] {
			switch (osc_type) {
			case OscType::SINE:
				return OLED::sineIcon;
			case OscType::TRIANGLE:
				return OLED::triangleIcon;
			case OscType::SQUARE:
			case OscType::ANALOG_SQUARE:
				return OLED::squareIcon;
			case OscType::SAW:
			case OscType::ANALOG_SAW_2:
				return OLED::sawIcon;
			case OscType::HALF_SINE:
				return OLED::halfSineIcon;
			case OscType::PARABOLA:
				return OLED::parabolaIcon;
			case OscType::TRAPEZOID:
				return OLED::trapezoidIcon;
			case OscType::SHARK_FIN:
				return OLED::sharkFinIcon;
			case OscType::CZ_SAW_PULSE:
				return OLED::czSawPulseIcon;
			case OscType::CZ_RESONANT:
				return OLED::czResonantIcon;
			case OscType::SAMPLE:
				return OLED::sampleIcon;
			case OscType::INPUT_STEREO:
			case OscType::INPUT_L:
			case OscType::INPUT_R:
				return AudioEngine::lineInPluggedIn ? OLED::inputIcon : OLED::micIcon;
			case OscType::WAVETABLE:
				return OLED::wavetableIcon;
			default:
				return OLED::sineIcon;
			}
		}();

		image.drawIconCentered(icon, slot.start_x, slot.width, slot.start_y + kHorizontalMenuSlotYOffset + 2);

		if (osc_type == OscType::ANALOG_SQUARE || osc_type == OscType::ANALOG_SAW_2) {
			const int32_t x = slot.start_x + 4;
			constexpr int32_t y = OLED_MAIN_HEIGHT_PIXELS - kTextSpacingY - 8;
			image.clearAreaExact(x - 1, y - 1, x + kTextSpacingX + 1, y + kTextSpacingY + 1);
			image.drawChar('A', x, y, kTextSpacingX, kTextSpacingY);
		}
	}

	bool wrapAround() override {
		return parent != nullptr && parent->renderingStyle() == Submenu::RenderingStyle::HORIZONTAL;
	}

private:
	/// A fresh Plaits starts with Harmonics and Morph at noon, like the module.
	/// They borrow the two pulse-width params, whose Deluge default (0) would
	/// otherwise mean fully counter-clockwise. Only a param still at that
	/// default and not automated is touched, so a sound that was Plaits before,
	/// or has been set by hand, keeps its values. Morph is left alone when OSC 2
	/// is a square, because there it is also OSC 2's pulse width. (Timbre needs
	/// nothing: wave index's default already maps to noon.)
	void startPlaitsAtNoon() {
		namespace params = deluge::modulation::params;
		constexpr int32_t kNoon = 1 << 30; // half-precision menu value 25
		auto* paramSet = soundEditor.currentParamManager->getPatchedParamSet();
		auto setIfDefault = [&](int32_t p) {
			AutoParam& param = paramSet->params[p];
			if (!param.isAutomated() && param.getCurrentValue() == 0) {
				param.setCurrentValueBasicForSetup(kNoon);
			}
		};
		setIfDefault(params::LOCAL_OSC_A_PHASE_WIDTH);
		const OscType osc2 = soundEditor.currentSound->sources[1].oscType;
		if (osc2 != OscType::SQUARE && osc2 != OscType::ANALOG_SQUARE) {
			setIfDefault(params::LOCAL_OSC_B_PHASE_WIDTH);
		}
	}

	uint8_t sourceId_;
};

} // namespace deluge::gui::menu_item::osc
