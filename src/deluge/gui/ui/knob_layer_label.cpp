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

#include "gui/ui/knob_layer_label.h"
#include "gui/l10n/l10n.h"
#include "gui/l10n/language.h"
#include "gui/l10n/strings.h"
#include "gui/menu_item/menu_item.h"
#include "util/d_stringbuf.h"

#include <algorithm>
#include <cstring>
#include <string_view>

namespace deluge::gui::knob_layer {

namespace {

char upper(char c) {
	return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
}
char lower(char c) {
	return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}
bool isLetter(char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool isDigit(char c) {
	return c >= '0' && c <= '9';
}

/// Short enough, and only characters the E16 draws.
bool fits(std::string_view s) {
	if (s.empty() || s.size() > static_cast<size_t>(kLabelLength)) {
		return false;
	}
	for (char c : s) {
		if (c < 0x20 || c > 0x7E) {
			return false;
		}
	}
	return true;
}

void copyUpper(std::string_view s, char out[kLabelLength + 1]) {
	int n = 0;
	for (char c : s) {
		if (n == kLabelLength) {
			break;
		}
		out[n++] = upper(c);
	}
	out[n] = '\0';
}

/// The seven-segment display's name for this string, if it has one that fits.
bool sevenSegmentName(l10n::String s, char out[kLabelLength + 1]) {
	if (s == l10n::String::EMPTY_STRING) {
		return false;
	}
	auto name = l10n::built_in::seven_segment.get(s);
	if (!name.has_value() || !fits(*name)) {
		return false;
	}
	copyUpper(*name, out);
	return true;
}

/// Which l10n string this text is (the same pointer), so its seven-segment name can be used.
l10n::String stringOf(const char* text) {
	for (size_t i = 1; i < l10n::kNumStrings; i++) {
		const auto s = static_cast<l10n::String>(i);
		if (l10n::get(s) == text) {
			return s;
		}
	}
	return l10n::String::EMPTY_STRING;
}

/// Whole names that read better shortened as a unit than word by word.
struct Phrase {
	const char* name; ///< lower case
	const char* label;
};
constexpr Phrase kPhrases[] = {
    {"master level", "VOL"},     {"master pan", "PAN"},       {"master pitch", "PTCH"},  {"lpf frequency", "LPF"},
    {"hpf frequency", "HPF"},    {"lpf resonance", "LRES"},   {"hpf resonance", "HRES"}, {"lpf morph", "LMRF"},
    {"hpf morph", "HMRF"},       {"lpf drive", "LDRV"},       {"hpf fm", "HPFM"},        {"stutter rate", "STUT"},
    {"delay amount", "DLY"},     {"delay rate", "DLRT"},      {"reverb amount", "REVB"}, {"sidechain level", "SIDE"},
    {"sidechain shape", "SCSH"}, {"mod-fx rate", "MFXR"},     {"mod fx rate", "MFXR"},   {"mod-fx depth", "MFXD"},
    {"mod fx depth", "MFXD"},    {"mod-fx offset", "MFXO"},   {"mod-fx feedback", "MFXF"}, {"noise level", "NOIS"},
    {"arp rate", "ARPR"},        {"arp gate", "ARPG"},        {"pitch bend", "BEND"},
    // Envelope 1 is the amp envelope, the one the gold knobs show as attack and release.
    {"env1 attack", "ATK"},      {"env1 decay", "DCY"},       {"env1 sustain", "SUS"},   {"env1 release", "REL"},
};

/// Words: the label when the word is the whole name, and a two-letter form for names of several words.
struct Word {
	const char* word; ///< lower case
	const char* alone;
	const char* part;
};
constexpr Word kWords[] = {
    {"level", "LVL", "LV"},     {"volume", "VOL", "VL"},     {"frequency", "FREQ", "FQ"}, {"freq", "FREQ", "FQ"},
    {"resonance", "RES", "RS"}, {"reso", "RES", "RS"},       {"attack", "ATK", "AT"},     {"decay", "DCY", "DC"},
    {"sustain", "SUS", "SU"},   {"release", "REL", "RL"},    {"delay", "DLY", "DL"},      {"reverb", "REVB", "RV"},
    {"rate", "RATE", "RT"},     {"amount", "AMNT", "AM"},    {"depth", "DPTH", "DP"},     {"feedback", "FDBK", "FB"},
    {"stutter", "STUT", "ST"},  {"sidechain", "SIDE", "SC"}, {"pitch", "PTCH", "PT"},     {"wave", "WAVE", "WV"},
    {"noise", "NOIS", "NZ"},    {"morph", "MRPH", "MR"},     {"drive", "DRIV", "DR"},     {"cutoff", "CUT", "CT"},
    {"filter", "FILT", "FL"},   {"pan", "PAN", "PN"},        {"time", "TIME", "TM"},      {"mix", "MIX", "MX"},
    {"gain", "GAIN", "GN"},     {"shape", "SHAP", "SH"},     {"width", "WDTH", "WD"},     {"pulse", "PULS", "PW"},
    {"size", "SIZE", "SZ"},     {"bass", "BASS", "BS"},      {"treble", "TREB", "TR"},    {"threshold", "THRS", "TH"},
    {"ratio", "RATO", "RA"},    {"portamento", "PORT", "PO"}, {"gate", "GATE", "GT"},    {"wavefolder", "FOLD", "FO"},
    {"position", "POS", "PS"},  {"density", "DENS", "DN"},   {"texture", "TEXT", "TX"},   {"blend", "BLND", "BL"},
    {"spread", "SPRD", "SP"},   {"tempo", "BPM", "BP"},      {"offset", "OFST", "OF"},    {"bitcrush", "CRSH", "CR"},
    {"decimation", "DECI", "DE"}, {"probability", "PROB", "PR"}, {"prob", "PROB", "PR"},  {"swing", "SWNG", "SW"},
};

constexpr int kMaxWords = 4;
constexpr int kMaxWordLength = 15;

/// Builds the label from the words of the name.
void fromWords(const char* name, char out[kLabelLength + 1]) {
	char words[kMaxWords][kMaxWordLength + 1];
	int numWords = 0;
	for (const char* p = name; *p != '\0' && numWords < kMaxWords;) {
		if (!isLetter(*p) && !isDigit(*p)) {
			p++;
			continue;
		}
		int n = 0;
		while (isLetter(*p) || isDigit(*p)) {
			if (n < kMaxWordLength) {
				words[numWords][n++] = lower(*p);
			}
			p++;
		}
		words[numWords][n] = '\0';
		// "FM mod1 level": the FM says nothing a four-letter label has room for.
		if (std::strcmp(words[numWords], "fm") == 0 || std::strcmp(words[numWords], "of") == 0
		    || std::strcmp(words[numWords], "the") == 0) {
			continue;
		}
		numWords++;
	}
	out[0] = '\0';
	if (numWords == 0) {
		return;
	}

	// One word's two forms. "osc1", "env2", "lfo3", "mod1" -> "O1", "E2", "L3", "M1".
	auto forms = [](const char* w, char alone[kLabelLength + 1], char part[3]) {
		for (const Word& word : kWords) {
			if (std::strcmp(w, word.word) == 0) {
				std::strcpy(alone, word.alone);
				std::strcpy(part, word.part);
				return;
			}
		}
		const char* digits = w;
		while (*digits != '\0' && !isDigit(*digits)) {
			digits++;
		}
		if (*digits != '\0' && digits != w) {
			part[0] = upper(w[0]);
			part[1] = digits[0];
			part[2] = '\0';
			copyUpper(w, alone); // "osc1" -> "OSC1"
			return;
		}
		copyUpper(w, alone);
		part[0] = upper(w[0]);
		part[1] = (w[1] != '\0') ? upper(w[1]) : '\0';
		part[2] = '\0';
	};

	char alone[kLabelLength + 1];
	char part[3];
	if (numWords == 1) {
		forms(words[0], alone, part);
		std::strcpy(out, alone);
		return;
	}
	forms(words[0], alone, part);
	std::strcpy(out, part);
	forms(words[1], alone, part);
	std::strncat(out, part, kLabelLength - std::strlen(out));
}

} // namespace

void labelFromName(const char* name, char out[kLabelLength + 1]) {
	out[0] = '\0';
	if (name == nullptr || name[0] == '\0') {
		return;
	}
	if (sevenSegmentName(stringOf(name), out)) {
		return;
	}
	char lowered[32];
	size_t n = 0;
	for (; name[n] != '\0' && n < sizeof(lowered) - 1; n++) {
		lowered[n] = lower(name[n]);
	}
	lowered[n] = '\0';
	for (const Phrase& phrase : kPhrases) {
		if (std::strcmp(lowered, phrase.name) == 0) {
			std::strcpy(out, phrase.label);
			return;
		}
	}
	if (fits(name)) {
		copyUpper(name, out);
		return;
	}
	fromWords(name, out);
}

void labelFromMenuItem(MenuItem* item, char out[kLabelLength + 1]) {
	out[0] = '\0';
	if (item == nullptr) {
		return;
	}
	DEF_STACK_STRING_BUF(column, 40);
	item->getColumnLabel(column);
	if (fits(column.c_str())) {
		copyUpper(column.c_str(), out);
		return;
	}
	if (sevenSegmentName(item->name, out)) {
		return;
	}
	const std::string_view name = item->getName();
	char text[32];
	const size_t n = std::min(name.size(), sizeof(text) - 1);
	std::memcpy(text, name.data(), n);
	text[n] = '\0';
	labelFromName(text, out);
}

} // namespace deluge::gui::knob_layer
