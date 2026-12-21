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

#include "gui/context_menu/new_kit.h"
#include "dsp/elixir/lxr_kit_import.h"
#include "fatfs/ff.h"
#include "gui/l10n/l10n.h"
#include "gui/ui/load/load_instrument_preset_ui.h"
#include "gui/views/instrument_clip_view.h"
#include "hid/display/display.h"
#include "memory/general_memory_allocator.h"
#include "model/clip/instrument_clip.h"
#include "model/instrument/instrument.h"
#include "model/song/song.h"
#include "storage/storage_manager.h"

#include <cstdio>
#include <cstring>

// Last, after <cstdio>: the firmware's own snprintf (see groove_file.cpp).
#include "lib/printf.h"

namespace deluge::gui::context_menu {

NewKit newKit{};

namespace {

namespace lxrkit = deluge::dsp::elixir::lxrkit;

constexpr const char* kElixirFolder = "KITS/Elixir Drums";
constexpr const char* kImportedFolder = "KITS/Elixir Drums/Imported";
constexpr const char* kInitKitPath = "KITS/Elixir Drums/Elixir Init.XML";
constexpr const char* kLxrFolder = "LXR-02"; // where the .SND files go, at the top of the card

constexpr int32_t kMaxSndBytes = 512; // an LXR kit is 255
constexpr int32_t kMaxKitsPerImport = 512;

bool ensureFolder(const char* path) {
	const FRESULT r = f_mkdir(path);
	return r == FR_OK || r == FR_EXIST;
}

bool writeFile(const char* path, const char* data, int32_t length) {
	FIL fil;
	if (f_open(&fil, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
		return false;
	}
	UINT written = 0;
	const FRESULT r = f_write(&fil, data, length, &written);
	f_close(&fil);
	return r == FR_OK && written == static_cast<UINT>(length);
}

bool hasSndExtension(const char* name) {
	const size_t n = strlen(name);
	if (n < 5) {
		return false;
	}
	const char* e = name + n - 4;
	auto up = [](char ch) { return ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 32) : ch; };
	return e[0] == '.' && up(e[1]) == 'S' && up(e[2]) == 'N' && up(e[3]) == 'D';
}

/// Converts the .SND bytes and writes the kit to `folder`/<kit name>.XML, numbering the name when
/// the folder already got one of that name in this import.
struct Importer {
	char* xml = nullptr;
	uint32_t seen[kMaxKitsPerImport]{};
	int32_t numSeen = 0;
	char usedNames[128][14]{};
	int32_t numUsed = 0;
	int32_t imported = 0;
	bool failed = false;

	bool alreadySeen(const uint8_t* snd, int32_t length) {
		// FNV-1a of the parameters: the same kit saved in several projects is imported once.
		uint32_t h = 2166136261u;
		for (int32_t k = 8; k < length; k++) {
			h = (h ^ snd[k]) * 16777619u;
		}
		for (int32_t k = 0; k < numSeen; k++) {
			if (seen[k] == h) {
				return true;
			}
		}
		if (numSeen < kMaxKitsPerImport) {
			seen[numSeen++] = h;
		}
		return false;
	}

	void startFolder() { numUsed = 0; }

	void importFile(const char* sndPath, const char* folder) {
		FIL fil;
		if (f_open(&fil, sndPath, FA_READ) != FR_OK) {
			return;
		}
		uint8_t snd[kMaxSndBytes];
		UINT got = 0;
		const FRESULT r = f_read(&fil, snd, sizeof(snd), &got);
		f_close(&fil);
		const auto length = static_cast<int32_t>(got);
		if (r != FR_OK || length < 9 || lxrkit::isInitKit(snd, length) || alreadySeen(snd, length)) {
			return;
		}
		const int32_t xmlLength = lxrkit::kitXml(snd, length, xml, lxrkit::kMaxKitXml);
		if (xmlLength == 0) {
			return;
		}
		char base[9];
		lxrkit::kitFileName(snd, length, base);
		if (base[0] == 0) {
			strcpy(base, "KIT");
		}
		char name[14];
		strcpy(name, base);
		for (int32_t n = 2; n < 100; n++) {
			bool clash = false;
			for (int32_t k = 0; k < numUsed; k++) {
				if (strcasecmp(usedNames[k], name) == 0) {
					clash = true;
					break;
				}
			}
			if (!clash) {
				break;
			}
			snprintf(name, sizeof(name), "%s %d", base, static_cast<int>(n));
		}
		if (numUsed < 128) {
			strcpy(usedNames[numUsed++], name);
		}
		char outPath[300];
		snprintf(outPath, sizeof(outPath), "%s/%s.XML", folder, name);
		if (writeFile(outPath, xml, xmlLength)) {
			imported++;
		}
		else {
			failed = true;
		}
	}

	/// The .SND files directly in `dir`, into `outFolder`.
	void importFolder(const char* dir, const char* outFolder) {
		DIR d;
		if (f_opendir(&d, dir) != FR_OK) {
			return;
		}
		bool madeFolder = false;
		startFolder();
		FILINFO fno;
		while (f_readdir(&d, &fno) == FR_OK && fno.fname[0] != 0) {
			if ((fno.fattrib & (AM_DIR | AM_HID | AM_SYS)) || fno.fname[0] == '.' || !hasSndExtension(fno.fname)) {
				continue;
			}
			if (!madeFolder) {
				madeFolder = ensureFolder(outFolder);
				if (!madeFolder) {
					failed = true;
					break;
				}
			}
			char path[300];
			snprintf(path, sizeof(path), "%s/%s", dir, fno.fname);
			importFile(path, outFolder);
		}
		f_closedir(&d);
	}
};

/// Every kit in LXR-02 (and one folder level inside it). Returns how many were written, -1 if there
/// is no LXR-02 folder.
int32_t importLxrKits() {
	DIR root;
	if (f_opendir(&root, kLxrFolder) != FR_OK) {
		return -1;
	}
	f_closedir(&root);
	if (!ensureFolder("KITS") || !ensureFolder(kElixirFolder) || !ensureFolder(kImportedFolder)) {
		return 0;
	}

	auto* importer = static_cast<Importer*>(GeneralMemoryAllocator::get().allocLowSpeed(sizeof(Importer)));
	if (importer == nullptr) {
		return 0;
	}
	new (importer) Importer();
	importer->xml = static_cast<char*>(GeneralMemoryAllocator::get().allocLowSpeed(lxrkit::kMaxKitXml));
	if (importer->xml == nullptr) {
		delugeDealloc(importer);
		return 0;
	}

	importer->importFolder(kLxrFolder, kImportedFolder);

	// One level of folders inside it: an LXR card's PROJ00, PROJ01 ... each become a folder.
	DIR d;
	if (f_opendir(&d, kLxrFolder) == FR_OK) {
		FILINFO fno;
		while (f_readdir(&d, &fno) == FR_OK && fno.fname[0] != 0) {
			if (!(fno.fattrib & AM_DIR) || (fno.fattrib & (AM_HID | AM_SYS)) || fno.fname[0] == '.') {
				continue;
			}
			char dir[300];
			char out[300];
			snprintf(dir, sizeof(dir), "%s/%s", kLxrFolder, fno.fname);
			snprintf(out, sizeof(out), "%s/%s", kImportedFolder, fno.fname);
			importer->importFolder(dir, out);
		}
		f_closedir(&d);
	}

	const int32_t n = importer->imported;
	delugeDealloc(importer->xml);
	delugeDealloc(importer);
	return n;
}

/// Writes KITS/Elixir Drums/Elixir Init.XML (the LXR's init kit) unless it is there already.
void ensureInitKit() {
	FILINFO fno;
	if (f_stat(kInitKitPath, &fno) == FR_OK) {
		return;
	}
	if (!ensureFolder("KITS") || !ensureFolder(kElixirFolder)) {
		return;
	}
	char* xml = static_cast<char*>(GeneralMemoryAllocator::get().allocLowSpeed(lxrkit::kMaxKitXml));
	if (xml == nullptr) {
		return;
	}
	int32_t length = 0;
	const uint8_t* init = lxrkit::initKit(&length);
	const int32_t xmlLength = lxrkit::kitXml(init, length, xml, lxrkit::kMaxKitXml);
	if (xmlLength > 0) {
		writeFile(kInitKitPath, xml, xmlLength);
	}
	delugeDealloc(xml);
}

/// The kit browser, on the current clip, starting in `folder`. False if the clip can't take a kit.
bool openKitBrowser(const char* folder) {
	InstrumentClip* clip = getCurrentInstrumentClip();
	if (clip == nullptr) {
		return false;
	}
	Output* output = clip->output;
	// As LOAD + KIT: a clip with notes can't change between kit and not-kit.
	if (output->type != OutputType::KIT && (!clip->isEmpty() || !output->isEmpty())) {
		display->displayPopup(l10n::get(l10n::String::STRING_FOR_CLIP_NOT_EMPTY));
		return false;
	}
	loadInstrumentPresetUI.setupLoadInstrument(OutputType::KIT, static_cast<Instrument*>(output), clip);
	loadInstrumentPresetUI.startInFolder(folder);
	return openUI(&loadInstrumentPresetUI);
}

} // namespace

char const* NewKit::getTitle() {
	return l10n::get(l10n::String::STRING_FOR_ELIXIR_NEW_KIT);
}

std::span<char const*> NewKit::getOptions() {
	using enum l10n::String;
	static char const* options[3];
	options[0] = l10n::get(STRING_FOR_ELIXIR_SAMPLE_KIT);
	options[1] = l10n::get(STRING_FOR_ELIXIR_KIT);
	options[2] = l10n::get(STRING_FOR_ELIXIR_IMPORT_LXR);
	return {options, 3};
}

bool NewKit::acceptCurrentOption() {
	using enum l10n::String;
	switch (currentOption) {
	case 0: // what SHIFT + KIT always did
		close();
		instrumentClipView.createNewInstrument(OutputType::KIT);
		return true;

	case 1:
		if (!isCardReady()) {
			return false;
		}
		ensureInitKit();
		close();
		openKitBrowser(kElixirFolder);
		return true;

	default: {
		if (!isCardReady()) {
			return false;
		}
		display->displayLoadingAnimationText(l10n::get(STRING_FOR_ELIXIR_IMPORT_LXR));
		const int32_t n = importLxrKits();
		display->removeWorkingAnimation();
		if (n < 0) {
			display->displayPopup(l10n::get(STRING_FOR_ELIXIR_NO_LXR_FOLDER));
			return true; // stay on the menu
		}
		if (n == 0) {
			display->displayPopup(l10n::get(STRING_FOR_ELIXIR_NOTHING_IMPORTED));
			return true;
		}
		static char message[40];
		snprintf(message, sizeof(message), "%d %s", static_cast<int>(n), l10n::get(STRING_FOR_ELIXIR_IMPORTED));
		display->displayPopup(display->haveOLED() ? message : l10n::get(STRING_FOR_ELIXIR_IMPORTED));
		close();
		openKitBrowser(kImportedFolder);
		return true;
	}
	}
}

} // namespace deluge::gui::context_menu
