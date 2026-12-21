/*
 * Copyright (c) 2026 Rudement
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
#include "gui/menu_item/decimal.h"
#include "gui/menu_item/formatted_title.h"
#include "gui/ui/sound_editor.h"
#include "hid/buttons.h"
#include "model/drum/drum.h"
#include "model/instrument/kit.h"
#include "model/song/song.h"
#include "processing/sound/sound.h"
#include "processing/sound/sound_drum.h"

namespace deluge::gui::menu_item::lfo {

/// LFO start phase in degrees (from the LXR-02 LFO). Where the LFO restarts: note-on for LFO 2/4,
/// clock resync for LFO 1/3. 0 = stock.
class Phase final : public Decimal, FormattedTitle {
public:
	Phase(l10n::String name, l10n::String title, uint8_t lfoId)
	    : Decimal(name), FormattedTitle(title, lfoId + 1), lfoId_(lfoId) {}

	[[nodiscard]] std::string_view getTitle() const override { return FormattedTitle::title(); }

	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return 359; }
	[[nodiscard]] int32_t getNumDecimalPlaces() const override { return 0; }
	[[nodiscard]] int32_t getDefaultEditPos() const override { return 1; }

	void readCurrentValue() override { this->setValue(soundEditor.currentSound->lfoConfig[lfoId_].phaseDegrees); }
	bool usesAffectEntire() override { return true; }
	void writeCurrentValue() override {
		auto value = static_cast<uint16_t>(this->getValue());
		if (currentUIMode == UI_MODE_HOLDING_AFFECT_ENTIRE_IN_SOUND_EDITOR && soundEditor.editingKitRow()) {
			Kit* kit = getCurrentKit();
			for (Drum* thisDrum = kit->firstDrum; thisDrum != nullptr; thisDrum = thisDrum->next) {
				if (thisDrum->type == DrumType::SOUND) {
					auto* soundDrum = static_cast<SoundDrum*>(thisDrum);
					soundDrum->lfoConfig[lfoId_].phaseDegrees = value;
					soundDrum->resyncGlobalLFOs();
				}
			}
		}
		else {
			soundEditor.currentSound->lfoConfig[lfoId_].phaseDegrees = value;
			soundEditor.currentSound->resyncGlobalLFOs();
		}
	}

	int32_t getNumberEditSize() override {
		if (parent != nullptr && parent->renderingStyle() == Submenu::RenderingStyle::HORIZONTAL) {
			// 10 degrees per click, 1 degree with SELECT or SHIFT held
			return Buttons::isAnyOfButtonsPressed({hid::button::SELECT_ENC, hid::button::SHIFT}) ? 1 : 10;
		}
		return soundEditor.numberEditSize;
	}

	void getColumnLabel(StringBuf& label) override {
		label.append(l10n::get(l10n::String::STRING_FOR_RETRIGGER_PHASE_SHORT));
	}

	[[nodiscard]] RenderingStyle getRenderingStyle() const override { return SLIDER; }

private:
	uint8_t lfoId_;
};

} // namespace deluge::gui::menu_item::lfo
