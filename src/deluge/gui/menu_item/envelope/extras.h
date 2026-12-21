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
#include "gui/menu_item/formatted_title.h"
#include "gui/menu_item/integer.h"
#include "gui/ui/sound_editor.h"
#include "model/drum/drum.h"
#include "model/instrument/kit.h"
#include "model/song/song.h"
#include "processing/sound/sound.h"
#include "processing/sound/sound_drum.h"

// Rudement: envelope Shape and Repeat, from the Erica Synths LXR-02 envelope.
namespace deluge::gui::menu_item::envelope {

/// Sets a per-envelope Sound field on the current sound, or every kit row with AFFECT ENTIRE held.
template <typename Field>
inline void writeEnvelopeField(Field field, int32_t value) {
	if (currentUIMode == UI_MODE_HOLDING_AFFECT_ENTIRE_IN_SOUND_EDITOR && soundEditor.editingKitRow()) {
		Kit* kit = getCurrentKit();
		for (Drum* thisDrum = kit->firstDrum; thisDrum != nullptr; thisDrum = thisDrum->next) {
			if (thisDrum->type == DrumType::SOUND) {
				field(*static_cast<SoundDrum*>(thisDrum), value);
			}
		}
	}
	else {
		field(*soundEditor.currentSound, value);
	}
}

/// -50..+50. 0 = the stock Deluge curves. + = snappier, - = rounder / held.
class Shape final : public Integer, FormattedTitle {
public:
	Shape(l10n::String name, l10n::String title, uint8_t envIndex)
	    : Integer(name, title), FormattedTitle(title, envIndex + 1), env_(envIndex) {}

	[[nodiscard]] std::string_view getTitle() const override { return FormattedTitle::title(); }
	[[nodiscard]] int32_t getMinValue() const override { return -50; }
	[[nodiscard]] int32_t getMaxValue() const override { return 50; }
	bool usesAffectEntire() override { return true; }

	void readCurrentValue() override { this->setValue(soundEditor.currentSound->envelopeShape[env_]); }
	void writeCurrentValue() override {
		const uint8_t e = env_;
		writeEnvelopeField([e](Sound& s, int32_t v) { s.envelopeShape[e] = static_cast<int8_t>(v); }, this->getValue());
	}

	[[nodiscard]] RenderingStyle getRenderingStyle() const override { return BAR; }

private:
	uint8_t env_;
};

/// Number of short LXR-style bursts before the real decay (claps). Each burst falls at the attack rate.
class Repeat final : public IntegerWithOff, FormattedTitle {
public:
	Repeat(l10n::String name, l10n::String title, uint8_t envIndex)
	    : IntegerWithOff(name, title), FormattedTitle(title, envIndex + 1), env_(envIndex) {}

	[[nodiscard]] std::string_view getTitle() const override { return FormattedTitle::title(); }
	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return 8; }
	bool usesAffectEntire() override { return true; }

	void readCurrentValue() override { this->setValue(soundEditor.currentSound->envelopeRepeat[env_]); }
	void writeCurrentValue() override {
		const uint8_t e = env_;
		writeEnvelopeField([e](Sound& s, int32_t v) { s.envelopeRepeat[e] = static_cast<uint8_t>(v); },
		                   this->getValue());
	}

	void renderInHorizontalMenu(const SlotPosition& slot) override {
		DEF_STACK_STRING_BUF(text, 8);
		if (getValue() == 0) {
			text.append(l10n::get(l10n::String::STRING_FOR_OFF));
		}
		else {
			text.appendInt(getValue());
		}
		OLED::main.drawStringCentered(text, slot.start_x, slot.start_y + kHorizontalMenuSlotYOffset, kTextTitleSpacingX,
		                              kTextTitleSizeY, slot.width);
	}

private:
	uint8_t env_;
};

} // namespace deluge::gui::menu_item::envelope
