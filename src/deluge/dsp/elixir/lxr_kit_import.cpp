// Elixir Drums: LXR-02 kit file -> Deluge kit file. See lxr_kit_import.h.
//
// Copyright (C) 2026 Rudement
// SPDX-License-Identifier: GPL-3.0-only

#include "dsp/elixir/lxr_kit_import.h"
#include "dsp/elixir/elixir_voice.h"
#include "dsp/elixir/lxr_kit_tables.h"

#include <cstring>
#include <initializer_list>

namespace deluge::dsp::elixir::lxrkit {

namespace {

constexpr int32_t kFileFormatVersion = 2; // dsp/elixir_adapter.h
constexpr int32_t kNameBytes = 8;
constexpr int32_t kRefNote[4] = {31, 45, 127, 50}; // referenceNoteFor()

/// A growing string in a fixed buffer. Overflow just stops writing; the caller checks ok().
class Out {
public:
	Out(char* buf, int32_t size) : buf_(buf), size_(size) {}
	Out& s(const char* text) {
		while (*text) {
			c(*text++);
		}
		return *this;
	}
	Out& c(char ch) {
		if (len_ + 1 < size_) {
			buf_[len_++] = ch;
		}
		else {
			overflow_ = true;
		}
		return *this;
	}
	Out& i(int32_t v) {
		char tmp[12];
		int32_t n = 0;
		const bool neg = v < 0;
		auto u = neg ? static_cast<uint32_t>(-static_cast<int64_t>(v)) : static_cast<uint32_t>(v);
		do {
			tmp[n++] = static_cast<char>('0' + u % 10);
			u /= 10;
		} while (u);
		if (neg) {
			c('-');
		}
		while (n) {
			c(tmp[--n]);
		}
		return *this;
	}
	Out& hex2(uint8_t v) {
		static constexpr char kDigits[] = "0123456789ABCDEF";
		return c(kDigits[v >> 4]).c(kDigits[v & 15]);
	}
	Out& q31(int32_t v) {
		const auto u = static_cast<uint32_t>(v);
		s("0x");
		for (int32_t k = 3; k >= 0; k--) {
			hex2(static_cast<uint8_t>(u >> (k * 8)));
		}
		return *this;
	}
	[[nodiscard]] bool ok() const { return !overflow_; }
	[[nodiscard]] int32_t length() const { return len_; }
	void terminate() { buf_[len_ < size_ ? len_ : size_ - 1] = 0; }

private:
	char* buf_;
	int32_t size_;
	int32_t len_ = 0;
	bool overflow_ = false;
};

/// read_snd(): the parameters, zero-filled, with out-of-range modulation targets cleared.
void readParams(const uint8_t* snd, int32_t sndLength, uint8_t* params) {
	std::memset(params, 0, kNumParams);
	const int32_t n = sndLength - kNameBytes < kNumParams ? sndLength - kNameBytes : kNumParams;
	if (n > 0) {
		std::memcpy(params, snd + kNameBytes, n);
	}
	for (int32_t v = 0; v < 6; v++) {
		if (params[kVelDestFirst + v] >= kNumModTargets) {
			params[kVelDestFirst + v] = 0;
		}
		if (params[kLfoTargetFirst + v] >= kNumModTargets) {
			params[kLfoTargetFirst + v] = 0;
		}
	}
}

/// The name as the converter has it: up to the first NUL, surrounding whitespace removed.
int32_t rawName(const uint8_t* snd, int32_t sndLength, char* out) {
	int32_t n = 0;
	for (int32_t k = 0; k < kNameBytes && k < sndLength && snd[k]; k++) {
		out[n++] = static_cast<char>(snd[k]);
	}
	int32_t start = 0;
	auto isSpace = [](char ch) {
		return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
	};
	while (start < n && isSpace(out[start])) {
		start++;
	}
	while (n > start && isSpace(out[n - 1])) {
		n--;
	}
	std::memmove(out, out + start, n - start);
	n -= start;
	out[n] = 0;
	return n;
}

int8_t s8(int32_t x) {
	return static_cast<int8_t>(x < -128 ? -128 : x > 127 ? 127 : x);
}

int32_t toneParam(int32_t lxr) { // toneParamValueFor()
	double unit = lxr / 127.0;
	unit = unit < 0 ? 0 : unit > 1 ? 1 : unit;
	const double v = (unit - 0.5) * 4294967296.0;
	return v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(v);
}

int32_t decayParam(int32_t lxr) { // decayParamValueFor(): format 2, full range like Tone
	return toneParam(lxr);
}

int32_t panParam(int32_t lxrPan) {
	const double v = (lxrPan - 63.5) / 63.5 * 2147483647;
	return v >= 2147483647.0 ? 2147483647 : v <= -2147483648.0 ? INT32_MIN : static_cast<int32_t>(v);
}

constexpr int32_t T(Target t) {
	return static_cast<int32_t>(t);
}

bool isPitch(int32_t role) {
	return role == T(Target::Coarse) || role == T(Target::ModCoarse) || role == T(Target::Mod2Coarse);
}

/// Converter.row() and Converter.mods(): the patch bytes for one Deluge row.
void rowPatch(const uint8_t* params, int32_t row, uint8_t* patch, int32_t* decay, int32_t* tone, int32_t* transpose,
              int32_t* pan) {
	const int16_t* roles = kRowParam[row];
	const int32_t voice = kRowVoice[row];
	const int32_t model = kRowModel[row];
	int32_t val[kNumTargets];
	bool has[kNumTargets];
	for (int32_t r = 0; r < kNumTargets; r++) {
		has[r] = roles[r] >= 0;
		val[r] = has[r] ? params[roles[r]] : 0;
	}
	for (Target w : {Target::Wave, Target::ModWave, Target::Mod2Wave}) {
		if (has[T(w)] && val[T(w)] >= 6) {
			val[T(w)] = 0; // an LXR user sample, which the kit file does not hold: a sine instead
		}
	}
	const int32_t coarse = val[T(Target::Coarse)];
	auto g = [&](Target r, int32_t d = 0) { return has[T(r)] ? val[T(r)] : d; };
	auto ratio = [&](Target r) { return has[T(r)] ? s8(g(r) - coarse) : 0; };
	const bool drum = model == 0;
	const bool snare = model == 1;
	const bool metal = model >= 2;

	const int32_t fixed[32] = {
	    model,
	    g(Target::Wave),
	    g(Target::PulseWidth),
	    g(Target::Attack),
	    g(Target::Slope),
	    g(Target::Repeat),
	    g(Target::PitchDecay),
	    g(Target::PitchSlope),
	    snare ? g(Target::PitchMod) : 0,
	    drum ? g(Target::ModWave) : 0,
	    drum ? ratio(Target::ModCoarse) : 0,
	    drum ? g(Target::FmAmount) : 0,
	    g(Target::MixMode) ? 1 : 0,
	    g(Target::NoiseFreq, 127),
	    metal ? g(Target::ModWave) : 0,
	    metal ? ratio(Target::ModCoarse) : 0,
	    g(Target::Mod2Wave),
	    ratio(Target::Mod2Coarse),
	    g(Target::Mod2Gain),
	    g(Target::TransientType),
	    g(Target::TransientLevel),
	    g(Target::TransientPitch),
	    g(Target::FilterType),
	    g(Target::Cutoff),
	    g(Target::Resonance),
	    g(Target::FilterDrive),
	    g(Target::Drive),
	    g(Target::Fine),
	    g(Target::Volume),
	    params[kVolumeModOn[voice]] ? 1 : 0,
	    g(Target::Decimation),
	    params[kDecimationAll],
	};
	for (int32_t k = 0; k < 32; k++) {
		patch[k] = static_cast<uint8_t>(fixed[k] & 0xFF);
	}

	// The modulators on this voice, in the order the LXR applies them: velocity, then the LFOs.
	uint8_t mods[kNumMods][9] = {};
	int32_t numMods = 0;
	const int32_t otherHatDecay = row == 5 ? kHatOpenDecay : row == 6 ? kHatClosedDecay : -1;
	auto add = [&](uint8_t* entry, int32_t targetParam) {
		int32_t role = -1;
		for (int32_t r = 0; r < kNumTargets; r++) {
			if (roles[r] == targetParam) {
				role = r;
				break;
			}
		}
		if (role < 0 || targetParam == otherHatDecay || numMods >= kNumMods) {
			return; // a target Elixir has no setting for (pan, an LFO, ...), or no slot left
		}
		entry[1] = static_cast<uint8_t>(role);
		entry[2] = isPitch(role) ? params[targetParam] : 0;
		std::memcpy(mods[numMods++], entry, 9);
	};
	{
		const int32_t idx = params[kVelDest[voice]];
		const int32_t amt = params[kVelModAmount[voice]];
		if (idx && amt) {
			uint8_t e[9] = {2, 0, 0, static_cast<uint8_t>(amt), 0, 0, 0, 0, 0};
			add(e, kModTargetParam[idx]);
		}
	}
	for (int32_t lfo = 0; lfo < 6; lfo++) {
		const int32_t amt = params[kLfoAmount[lfo]];
		const int32_t idx = params[kLfoTarget[lfo]];
		if (!amt || !idx) {
			continue;
		}
		const int32_t targetParam = kModTargetParam[idx];
		const int32_t retr = params[kLfoRetrigger[lfo]];
		if (targetParam >= kFxRest[0] && targetParam <= kFxRest[3]) {
			// Aimed at the FX bus (P1..P4): it rides on the row that retriggers it, else on its own voice's row.
			const int32_t owner = (retr >= 1 && retr <= 6) ? retr - 1 : lfo;
			if (owner != voice) {
				continue;
			}
		}
		else if (kVoiceOfParam[targetParam] != voice) {
			continue;
		}
		const int32_t sync = params[kLfoSync[lfo]];
		uint8_t e[9] = {1,
		                0,
		                0,
		                static_cast<uint8_t>(amt),
		                static_cast<uint8_t>(params[kLfoWave[lfo]] & 7),
		                params[kLfoFreq[lfo]],
		                static_cast<uint8_t>(sync < 11 ? sync : 11),
		                params[kLfoOffset[lfo]],
		                static_cast<uint8_t>(retr == voice + 1 ? 1 : 0)};
		add(e, targetParam);
	}
	for (int32_t m = 0; m < kNumMods; m++) {
		std::memcpy(patch + 32 + m * 9, mods[m], 9);
	}

	*decay = g(Target::Decay);
	*tone = drum ? g(Target::PitchMod) : snare ? g(Target::Mix) : g(Target::FmAmount);
	*transpose = coarse - kRefNote[model];
	*pan = params[kPan[voice]];
}

void soundXml(Out& o, int32_t row, const uint8_t* patch, int32_t decay, int32_t tone, int32_t transpose, int32_t pan,
              bool fxSend) {
	const bool choke = kRowModel[row] == 3;
	o.s("\t\t<sound\n\t\t\tname=\"").s(kRowName[row]).s("\"\n");
	o.s("\t\t\tpolyphonic=\"").s(choke ? "choke" : "auto").s("\"\n");
	o.s("\t\t\tvoicePriority=\"2\"\n\t\t\tmode=\"subtractive\"\n\t\t\tmaxVoices=\"8\">\n");
	o.s("\t\t\t<osc1\n\t\t\t\ttype=\"elixir\"\n\t\t\t\ttranspose=\"").i(transpose).s("\"\n");
	o.s("\t\t\t\tcents=\"0\"\n\t\t\t\telixir=\"").hex2(kFileFormatVersion);
	for (int32_t k = 0; k < kPatchBytes; k++) {
		o.hex2(patch[k]);
	}
	o.s(fxSend ? "\"\n\t\t\t\telixirFx=\"1\" />\n" : "\" />\n");
	o.s("\t\t\t<osc2\n\t\t\t\ttype=\"square\"\n\t\t\t\ttranspose=\"0\"\n\t\t\t\tcents=\"0\" />\n");
	o.s("\t\t\t<lfo1 type=\"triangle\" syncLevel=\"0\" />\n\t\t\t<lfo2 type=\"triangle\" />\n");
	o.s("\t\t\t<unison num=\"1\" detune=\"8\" />\n");
	o.s("\t\t\t<defaultParams\n\t\t\t\toscAVolume=\"0x7FFFFFFF\"\n");
	o.s("\t\t\t\toscAPulseWidth=\"").q31(decayParam(decay)).s("\"\n");
	o.s("\t\t\t\toscAWavetablePosition=\"").q31(toneParam(tone)).s("\"\n");
	o.s("\t\t\t\toscBVolume=\"0x80000000\"\n\t\t\t\tnoiseVolume=\"0x80000000\"\n");
	o.s("\t\t\t\tpan=\"").q31(panParam(pan)).s("\"\n");
	o.s("\t\t\t\tlpfFrequency=\"0x7FFFFFFF\"\n\t\t\t\tlpfResonance=\"0x80000000\"\n");
	o.s("\t\t\t\thpfFrequency=\"0x80000000\"\n\t\t\t\thpfResonance=\"0x80000000\">\n");
	o.s("\t\t\t\t<envelope1\n\t\t\t\t\tattack=\"0x80000000\"\n\t\t\t\t\tdecay=\"0xE6666654\"\n");
	o.s("\t\t\t\t\tsustain=\"0x7FFFFFFF\"\n\t\t\t\t\trelease=\"0x80000000\" />\n");
	o.s("\t\t\t</defaultParams>\n\t\t</sound>\n");
}

} // namespace

void kitFileName(const uint8_t* snd, int32_t sndLength, char* out) {
	int32_t n = rawName(snd, sndLength, out);
	for (int32_t k = 0; k < n; k++) {
		const char ch = out[k];
		const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == ' '
		                || ch == '_' || ch == '-' || ch == '+' || ch == '!' || ch == '#' || ch == '(' || ch == ')';
		if (!ok) {
			out[k] = '_';
		}
	}
	int32_t start = 0;
	while (start < n && (out[start] == ' ' || out[start] == '_')) {
		start++;
	}
	while (n > start && (out[n - 1] == ' ' || out[n - 1] == '_')) {
		n--;
	}
	std::memmove(out, out + start, n - start);
	out[n - start] = 0;
}

bool isInitKit(const uint8_t* snd, int32_t sndLength) {
	char name[kNameBytes + 1];
	const int32_t n = rawName(snd, sndLength, name);
	if (n == 0) {
		return true;
	}
	if (n < 4) {
		return false;
	}
	auto lower = [](char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch; };
	return lower(name[0]) == 'i' && lower(name[1]) == 'n' && lower(name[2]) == 'i' && lower(name[3]) == 't';
}

int32_t kitXml(const uint8_t* snd, int32_t sndLength, char* out, int32_t outSize) {
	if (sndLength < kNameBytes + 1) {
		return 0;
	}
	uint8_t params[kNumParams];
	readParams(snd, sndLength, params);

	Out o(out, outSize);
	o.s("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
	o.s("<kit\n\tfirmwareVersion=\"c1.3.0\"\n\tearliestCompatibleFirmware=\"4.1.0-alpha\"\n");
	o.s("\tlpfMode=\"24dB\"\n\tmodFXType=\"none\"");
	// The FX bus: the kit's LXR FX slot (Kit "lxrFx"; convert.py lxr_fx_bytes). Reverb is off in the
	// LXR's own firmware, so it plays dry, as Off does here.
	const int32_t fxType = params[kFxType];
	if (fxType >= 1 && fxType <= 4) {
		o.s("\n\tlxrFx=\"").hex2(1).hex2(fxType).hex2(params[kFxDryWet] < 100 ? params[kFxDryWet] : 100);
		for (const int16_t p : kFxRest) {
			o.hex2(params[p]);
		}
		o.s("\"");
	}
	o.s(">\n\t<soundSources>\n");
	for (int32_t row = 0; row < 7; row++) {
		uint8_t patch[kPatchBytes];
		int32_t decay;
		int32_t tone;
		int32_t transpose;
		int32_t pan;
		rowPatch(params, row, patch, &decay, &tone, &transpose, &pan);
		soundXml(o, row, patch, decay, tone, transpose, pan, params[kAudioOut[kRowVoice[row]]] == 6);
	}
	o.s("\t</soundSources>\n\t<selectedDrumIndex>0</selectedDrumIndex>\n");
	o.s("\t<defaultParams\n\t\treverbAmount=\"0x80000000\"\n\t\tvolume=\"0x3851EB64\"\n\t\tpan=\"0x00000000\"\n");
	o.s("\t\tlpfFrequency=\"0x7FFFFFFF\"\n\t\tlpfResonance=\"0x80000000\"\n\t\thpfFrequency=\"0x80000000\"\n");
	o.s("\t\thpfResonance=\"0x80000000\" />\n</kit>\n");
	if (!o.ok()) {
		return 0;
	}
	o.terminate();
	return o.length();
}

const uint8_t* initKit(int32_t* length) {
	*length = sizeof(kInitKit);
	return kInitKit;
}

} // namespace deluge::dsp::elixir::lxrkit
