/*
 * Copyright © 2021-2023 Synthstrom Audible Limited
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

#include "settings.h"
#include "devSysexSetting.h"
#include "emulated_display.h"
#include "hid/display/display.h"
#include "hid/display/oled_canvas/canvas.h"
#include "hid/display/visualizer.h"
#include "io/midi/midi_follow.h"
#include "gui/menu_item/toggle.h"
#include "processing/engines/usb_audio_stream.h"
#include "storage/flash_storage.h"
#include "setting.h"
#include "shift_is_sticky.h"
#include <array>

extern deluge::gui::menu_item::runtime_feature::Setting runtimeFeatureSettingMenuItem;

namespace deluge::gui::menu_item::runtime_feature {

// A SettingToggle that is only relevant (and thus only shown) when an OLED display is
// active — real or emulated. Used for features that have no effect in 7-segment mode.
class OledOnlySettingToggle : public SettingToggle {
public:
	using SettingToggle::SettingToggle;
	bool isRelevant(ModControllableAudio*, int32_t) const override { return display->haveOLED(); }
};

// Only meaningful with a Visualizer mode chosen, so it hides rather than offering a dead switch.
class VisualizerPriorityToggle final : public SettingToggle {
public:
	using SettingToggle::SettingToggle;
	bool isRelevant(ModControllableAudio*, int32_t) const override {
		return display->haveOLED()
		       && runtimeFeatureSettings.get(RuntimeFeatureSettingType::Visualizer)
		              != RuntimeFeatureStateVisualizer::VisualizerOff;
	}
};

// A multi-value Setting that is only shown on an OLED, for the same reason as the toggle above.
class OledOnlySetting : public Setting {
public:
	using Setting::Setting;
	bool isRelevant(ModControllableAudio*, int32_t) const override { return display->haveOLED(); }
};

// The Visualizer mode. Picking one here always wins over a SYNTH / KIT / MIDI / CV hotkey choice (which
// would otherwise keep overriding it), and OFF also drops SHIFT + LEVEL and the CV mode memory, so the
// Visualizer comes back clean when it is turned on again.
class VisualizerSetting final : public OledOnlySetting {
public:
	using OledOnlySetting::OledOnlySetting;
	void writeCurrentValue() override {
		OledOnlySetting::writeCurrentValue();
		if (runtimeFeatureSettings.get(RuntimeFeatureSettingType::Visualizer)
		    == RuntimeFeatureStateVisualizer::VisualizerOff) {
			hid::display::Visualizer::resetSessionMode();
		}
		else {
			hid::display::Visualizer::clearSessionMode();
		}
	}
};

// The RoundedCorners toggle additionally pushes its value into the Canvas drawing flag,
// so the low-level primitives don't have to read runtime feature settings themselves.
class RoundedCornersSettingToggle final : public OledOnlySettingToggle {
public:
	using OledOnlySettingToggle::OledOnlySettingToggle;
	void writeCurrentValue() override {
		OledOnlySettingToggle::writeCurrentValue();
		hid::display::oled_canvas::Canvas::roundedCornersEnabled =
		    runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::RoundedCorners);
	}
};

// Only meaningful with Temp Hold itself on, so it hides otherwise rather than offering a dead switch.
class TempHoldTailsToggle final : public SettingToggle {
public:
	using SettingToggle::SettingToggle;
	bool isRelevant(ModControllableAudio*, int32_t) const override {
		return runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::TempHold);
	}
};

// Turning Grid Follow Lock off drops any lock that is standing, so the grid pulse and MIDI Follow are back to
// stock the moment the switch changes, not at the next read.
class MidiFollowGridLockToggle final : public SettingToggle {
public:
	using SettingToggle::SettingToggle;
	void writeCurrentValue() override {
		SettingToggle::writeCurrentValue();
		if (!runtimeFeatureSettings.isOn(RuntimeFeatureSettingType::MidiFollowGridLock)) {
			midiFollow.gridSelectedClip = nullptr;
		}
	}
};

// A SettingToggle withheld from the Community Features menu entirely, so the build cannot expose or
// re-enable the feature. The feature's code stays in the tree; change HiddenSettingToggle back to
// SettingToggle (and drop the forced Off in RuntimeFeatureSettings::readSettingsFromFile) to bring it back.
class HiddenSettingToggle final : public SettingToggle {
public:
	using SettingToggle::SettingToggle;
	bool isRelevant(ModControllableAudio*, int32_t) const override { return false; }
};

// USB Audio (fix #21). Not a RuntimeFeatureSetting: the card's settings file is read after USB has started, and the
// USB layout has to be picked before that, so the value lives in flash (byte 230) and is saved with the other
// settings when the menu closes. It takes effect at the next power-on; the popup says so whenever the saved value
// differs from what the Deluge is running.
class UsbAudioToggle final : public Toggle {
public:
	using Toggle::Toggle;
	void readCurrentValue() override { this->setValue(FlashStorage::usbAudioEnabled); }
	void writeCurrentValue() override {
		FlashStorage::usbAudioEnabled = this->getValue();
		if (FlashStorage::usbAudioEnabled != processing::engines::USBAudioStream::active()) {
			display->displayPopup(l10n::get(l10n::String::STRING_FOR_RESTART_TO_APPLY));
		}
	}
};

// Generic menu item instances
SettingToggle menuDrumRandomizer(RuntimeFeatureSettingType::DrumRandomizer);
SettingToggle menuFineTempo(RuntimeFeatureSettingType::FineTempoKnob);
SettingToggle menuQuantize(RuntimeFeatureSettingType::Quantize);
SettingToggle menuCatchNotes(RuntimeFeatureSettingType::CatchNotes);
SettingToggle menuDeleteUnusedKitRows(RuntimeFeatureSettingType::DeleteUnusedKitRows);
SettingToggle menuAltGoldenKnobDelayParams(RuntimeFeatureSettingType::AltGoldenKnobDelayParams);
Setting menuSyncScalingAction(RuntimeFeatureSettingType::SyncScalingAction);
DevSysexSetting menuDevSysexAllowed(RuntimeFeatureSettingType::DevSysexAllowed);
SettingToggle menuHighlightIncomingNotes(RuntimeFeatureSettingType::HighlightIncomingNotes);
SettingToggle menuDisplayNornsLayout(RuntimeFeatureSettingType::DisplayNornsLayout);
ShiftIsSticky menuShiftIsSticky{};
SettingToggle menuLightShiftLed(RuntimeFeatureSettingType::LightShiftLed);
SettingToggle menuEnableDX7Engine(RuntimeFeatureSettingType::EnableDX7Engine);
EmulatedDisplay menuEmulatedDisplay{};
SettingToggle menuEnableKeyboardViewSidebarMenuExit(RuntimeFeatureSettingType::EnableKeyboardViewSidebarMenuExit);
SettingToggle menuEnableLaunchEventPlayhead(RuntimeFeatureSettingType::EnableLaunchEventPlayhead);
SettingToggle menuDisplayChordLayout(RuntimeFeatureSettingType::DisplayChordKeyboard);
SettingToggle menuChordBrush(RuntimeFeatureSettingType::ChordBrush);
SettingToggle menuAlternativePlaybackStartBehaviour(RuntimeFeatureSettingType::AlternativePlaybackStartBehaviour);
SettingToggle menuEnableGridViewLoopPads(RuntimeFeatureSettingType::EnableGridViewLoopPads);
SettingToggle menuAlternativeTapTempoBehaviour(RuntimeFeatureSettingType::AlternativeTapTempoBehaviour);
OledOnlySettingToggle menuHorizontalMenus(RuntimeFeatureSettingType::HorizontalMenus);
SettingToggle menuTrimFromStartOfAudioClip(RuntimeFeatureSettingType::TrimFromStartOfAudioClip);
SettingToggle menuShowBatteryLevel(RuntimeFeatureSettingType::ShowBatteryLevel);
RoundedCornersSettingToggle menuRoundedCorners(RuntimeFeatureSettingType::RoundedCorners);
Setting menuShortcutOverlay(RuntimeFeatureSettingType::ShortcutOverlay);
SettingToggle menuKitSplit(RuntimeFeatureSettingType::KitSplit);
SettingToggle menuFourBandEq(RuntimeFeatureSettingType::FourBandEq);
SettingToggle menuEnablePlaitsEngine(RuntimeFeatureSettingType::EnablePlaitsEngine);
HiddenSettingToggle menuEnableElixirDrums(RuntimeFeatureSettingType::EnableElixirDrums); // withheld from the public build 2026-12-22: Elixir Drums
SettingToggle menuEnableCloudsFX(RuntimeFeatureSettingType::EnableCloudsFX);
SettingToggle menuEnableGristleizer(RuntimeFeatureSettingType::EnableGristleizer);
SettingToggle menuEnableSear(RuntimeFeatureSettingType::EnableSear);
SettingToggle menuKeyboardNotePreview(RuntimeFeatureSettingType::KeyboardNotePreview);
SettingToggle menuSceneCapture(RuntimeFeatureSettingType::SceneCapture);
SettingToggle menuGridColumnReorder(RuntimeFeatureSettingType::GridColumnReorder);
SettingToggle menuRetrospectiveCapture(RuntimeFeatureSettingType::RetrospectiveCapture);
SettingToggle menuTempHold(RuntimeFeatureSettingType::TempHold);
TempHoldTailsToggle menuTempHoldTails(RuntimeFeatureSettingType::TempHoldTails);
SettingToggle menuMidiFx(RuntimeFeatureSettingType::MidiFx);
SettingToggle menuHarmonize(RuntimeFeatureSettingType::Harmonize);
SettingToggle menuStrum(RuntimeFeatureSettingType::Strum);
SettingToggle menuDelayFilters(RuntimeFeatureSettingType::DelayFilters);
VisualizerSetting menuVisualizer(RuntimeFeatureSettingType::Visualizer);
VisualizerPriorityToggle menuVisualizerPriority(RuntimeFeatureSettingType::VisualizerPriority);
HiddenSettingToggle menuHoldLoopPad(RuntimeFeatureSettingType::HoldLoopPad); // withheld 2026-10-25: Hold to Loop
SettingToggle menuLoopRemix(RuntimeFeatureSettingType::LoopRemix);
MidiFollowGridLockToggle menuMidiFollowGridLock(RuntimeFeatureSettingType::MidiFollowGridLock);
SettingToggle menuReverbFilterHz(RuntimeFeatureSettingType::ReverbFilterHz);
SettingToggle menuGroove(RuntimeFeatureSettingType::Groove);
SettingToggle menuKitRepeat(RuntimeFeatureSettingType::KitRepeat);
HiddenSettingToggle menuElixirAeFree(RuntimeFeatureSettingType::ElixirAeFree); // withheld with Elixir Drums
SettingToggle menuKnobLayer(RuntimeFeatureSettingType::KnobLayer);
SettingToggle menuMidiRowKnobs(RuntimeFeatureSettingType::MidiRowKnobs);
Setting menuSongTails(RuntimeFeatureSettingType::SongTails);
SettingToggle menuHarmonicLayout(RuntimeFeatureSettingType::HarmonicLayout);
SettingToggle menuChordNames(RuntimeFeatureSettingType::ChordNames);
SettingToggle menuKitRowSolo(RuntimeFeatureSettingType::KitRowSolo);
Setting menuAlteredNoteShading(RuntimeFeatureSettingType::AlteredNoteShading); // Off / Yellow / Pale (A1)
SettingToggle menuTrackEdit(RuntimeFeatureSettingType::TrackEdit);
UsbAudioToggle menuUsbAudio{l10n::String::STRING_FOR_USB_AUDIO, l10n::String::STRING_FOR_USB_AUDIO};

// The fork's own additions, gathered into one folder so the Community Features list stays short.
std::array<MenuItem*, 34> rudementUpgradesEntries{&menuKitSplit,           &menuFourBandEq,
                                                  &menuEnablePlaitsEngine, &menuEnableElixirDrums,
                                                  &menuEnableCloudsFX,     &menuEnableGristleizer,
                                                  &menuEnableSear,         &menuSceneCapture,
                                                  &menuGridColumnReorder,  &menuTempHold,
                                                  &menuTempHoldTails,      &menuMidiFx,
                                                  &menuHarmonize,          &menuStrum,
                                                  &menuDelayFilters,       &menuVisualizer,
                                                  &menuVisualizerPriority, &menuHoldLoopPad,
                                                  &menuLoopRemix,          &menuMidiFollowGridLock,
                                                  &menuReverbFilterHz,     &menuGroove,
                                                  &menuKitRepeat,          &menuElixirAeFree,
                                                  &menuKnobLayer,          &menuMidiRowKnobs,
                                                  &menuSongTails,          &menuKeyboardNotePreview,
                                                  &menuHarmonicLayout,     &menuChordNames,
                                                  &menuTrackEdit,
                                                  &menuAlteredNoteShading,
                                                  &menuKitRowSolo,
                                                  &menuUsbAudio};
Submenu menuRudementUpgrades{l10n::String::STRING_FOR_RUDEMENT_UPGRADES, rudementUpgradesEntries};

// One entry per enum value, and the size comes FROM the enum - so adding a
// RuntimeFeatureSettingType without adding its pointer here leaves a null at the end of the
// array, and scrolling onto it is a hard fault rather than a missing menu line. If you add a
// feature toggle, you add it in three places: the enum, SetupOnOffSetting, and this list.
// The thirty setting entries in the Rudement upgrades folder above (plus USB Audio, which is not a
// RuntimeFeatureSetting; less one, for the folder's own line here) are
// counted by kNonTopLevelSettings (settings.h):
// moving a toggle in or out of the folder means changing that constant too.
std::array<MenuItem*, RuntimeFeatureSettingType::MaxElement - kNonTopLevelSettings> subMenuEntries{
    &menuDrumRandomizer,
    &menuFineTempo,
    &menuQuantize,
    &menuCatchNotes,
    &menuDeleteUnusedKitRows,
    &menuAltGoldenKnobDelayParams,
    &menuDevSysexAllowed,
    &menuSyncScalingAction,
    &menuHighlightIncomingNotes,
    &menuDisplayNornsLayout,
    &menuShiftIsSticky,
    &menuLightShiftLed,
    &menuEnableDX7Engine,
    &menuEmulatedDisplay,
    &menuEnableKeyboardViewSidebarMenuExit,
    &menuEnableLaunchEventPlayhead,
    &menuDisplayChordLayout,
    &menuChordBrush,
    &menuRetrospectiveCapture,
    &menuAlternativePlaybackStartBehaviour,
    &menuEnableGridViewLoopPads,
    &menuAlternativeTapTempoBehaviour,
    &menuHorizontalMenus,
    &menuRoundedCorners,
    &menuTrimFromStartOfAudioClip,
    &menuShowBatteryLevel,
    &menuShortcutOverlay,
    &menuRudementUpgrades};

Settings::Settings(l10n::String name, l10n::String title) : menu_item::Submenu(name, title, subMenuEntries) {
}

} // namespace deluge::gui::menu_item::runtime_feature
