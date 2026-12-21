/*
 * Copyright © 2026 Rudement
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

#include "gui/context_menu/context_menu.h"

namespace deluge::gui::context_menu {

/// SHIFT + KIT in clip view, with Elixir Drums on: what kind of new kit.
///
///   Sample kit       what SHIFT + KIT always did: a new, empty sample kit
///   Elixir kit       the kit browser, opened in KITS/Elixir Drums (with an "Elixir Init" kit, the
///                    LXR's own init kit, written there the first time). Turn SELECT to hear each kit
///                    on the clip, pattern playing; SELECT keeps it, BACK goes back.
///   Import LXR kits  every LXR-02 kit (.SND) in the card's LXR-02 folder, and in the folders inside it
///                    (copy an LXR card's PROJ folders straight in), converted to Elixir kits in
///                    KITS/Elixir Drums/Imported, then the browser opens there.
class NewKit final : public ContextMenu {
public:
	NewKit() = default;

	char const* getTitle() override;
	std::span<char const*> getOptions() override;
	bool acceptCurrentOption() override;
	bool canSeeViewUnderneath() override { return true; }
};

extern NewKit newKit;

} // namespace deluge::gui::context_menu
