// Elixir Drums: the LXR-02 voice port. See elixir_voice.h for what changed and what did not.
//
// Copyright (C) 2012-2026 Erica Synths
// Copyright (C) 2026 Rudement (the port)
// SPDX-License-Identifier: GPL-3.0-only
//
// Licensed under the GNU General Public License version 3, with the additional permission and
// terms in dsp/elixir/NOTICE-LXR.md. This is custom firmware based on the LXR-02 sound engine;
// it is not made, approved or supported by Erica Synths.

#include "dsp/elixir/elixir_voice.h"
#include "dsp/elixir/elixir_tables.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#if defined(__ARM_NEON) && !defined(ELIXIR_EXACT_DIVISION)
#include <arm_neon.h>
#define ELIXIR_NEON 1
#endif

#ifdef ELIXIR_TEST_HOOKS
float elixirTestNoteFreq(int32_t lxrNote);
#endif

namespace deluge::dsp::elixir {

namespace {

/// NaN test that survives -ffast-math (the Deluge builds with it, as the LXR does, and a plain
/// `x != x` is then folded to false). Exponent all ones and a non-zero mantissa.
inline bool isNaN(float x) {
	const uint32_t bits = std::bit_cast<uint32_t>(x);
	return (bits & 0x7F800000u) == 0x7F800000u && (bits & 0x007FFFFFu) != 0;
}
inline bool isNaN(double x) {
	const uint64_t bits = std::bit_cast<uint64_t>(x);
	return (bits & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (bits & 0x000FFFFFFFFFFFFFull) != 0;
}

// ---------------------------------------------------------------------------------------------
// The LXR's conversions, written out. On its Cortex-M7 (and on the Deluge's Cortex-A9) a float or
// double converted to an integer truncates toward zero and saturates, and NaN becomes 0; storing
// that into an int16_t then keeps the low 16 bits. In portable C++ the out-of-range cases are
// undefined, so they are spelled out here and the port behaves identically everywhere.
// ---------------------------------------------------------------------------------------------

#if defined(__arm__) && defined(__ARM_FP)
// On ARM the VFP conversions already do exactly this (saturate, truncate, NaN -> 0) in one
// instruction -- it is where the LXR's behaviour comes from. Written as asm so the compiler cannot
// treat an out-of-range value as undefined behaviour. The portable versions below are what the
// native test builds use; the ARM comparison build proves the two agree.
inline int32_t toInt32(float x) {
	float r;
	__asm__("vcvt.s32.f32 %0, %1" : "=t"(r) : "t"(x));
	return std::bit_cast<int32_t>(r);
}
inline int32_t toInt32(double x) {
	float r;
	__asm__("vcvt.s32.f64 %0, %P1" : "=t"(r) : "w"(x));
	return std::bit_cast<int32_t>(r);
}
inline uint32_t toUint32(float x) {
	float r;
	__asm__("vcvt.u32.f32 %0, %1" : "=t"(r) : "t"(x));
	return std::bit_cast<uint32_t>(r);
}
#else
inline int32_t toInt32(float x) {
	if (isNaN(x)) {
		return 0;
	}
	if (x >= 2147483648.0f) {
		return INT32_MAX;
	}
	if (x <= -2147483648.0f) {
		return INT32_MIN;
	}
	return static_cast<int32_t>(x);
}

inline int32_t toInt32(double x) {
	if (isNaN(x)) {
		return 0;
	}
	if (x >= 2147483647.0) {
		return INT32_MAX;
	}
	if (x <= -2147483648.0) {
		return INT32_MIN;
	}
	return static_cast<int32_t>(x);
}

inline uint32_t toUint32(float x) {
	if (isNaN(x) || x <= 0.0f) {
		return 0;
	}
	if (x >= 4294967296.0f) {
		return UINT32_MAX;
	}
	return static_cast<uint32_t>(x);
}
#endif

/// `int16_t y = <float>` as the LXR's compiler does it.
inline int16_t storeI16(float x) {
	return static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint32_t>(toInt32(x))));
}
inline int16_t storeI16(double x) {
	return static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint32_t>(toInt32(x))));
}

// ---- Division ----------------------------------------------------------------------------------
// The Cortex-A9's divider takes about 15 cycles and holds up the FPU while it does, and the LXR's
// filter and waveshapers divide on every sample. On the Deluge these use the NEON reciprocal
// estimate plus two Newton steps instead: the same quotient to within an ulp or two, which after
// the 16-bit store is the same sample nearly always and 1 LSB off when not. ELIXIR_EXACT_DIVISION
// (or a build without NEON) keeps true division, for checking against the LXR bit for bit.
#ifdef ELIXIR_NEON
inline float32x4_t recip4(float32x4_t b) {
	float32x4_t r = vrecpeq_f32(b);
	r = vmulq_f32(r, vrecpsq_f32(b, r));
	r = vmulq_f32(r, vrecpsq_f32(b, r));
	return r;
}
inline float fastDiv(float a, float b) {
	float32x2_t vb = vdup_n_f32(b);
	float32x2_t r = vrecpe_f32(vb);
	r = vmul_f32(r, vrecps_f32(vb, r));
	r = vmul_f32(r, vrecps_f32(vb, r));
	return a * vget_lane_f32(r, 0);
}
#else
inline float fastDiv(float a, float b) {
	return a / b;
}
#endif

/// __SSAT(x, 16)
inline int16_t sat16(int32_t x) {
	return static_cast<int16_t>(std::clamp<int32_t>(x, -32768, 32767));
}

/// __QADD16 / __QSUB16, one lane.
inline int16_t qadd16(int16_t a, int16_t b) {
	return sat16(static_cast<int32_t>(a) + b);
}
inline int16_t qsub16(int16_t a, int16_t b) {
	return sat16(static_cast<int32_t>(a) - b);
}

inline void addSaturating(int16_t* dst, const int16_t* src, int32_t count) {
	for (int32_t i = 0; i < count; i++) {
		dst[i] = qadd16(dst[i], src[i]);
	}
}

#ifndef ELIXIR_SAMPLE_RATE
#define ELIXIR_SAMPLE_RATE 44100.0f // the test harness sets the LXR's 44140 to compare against it
#endif
constexpr float kSampleRate = ELIXIR_SAMPLE_RATE;
constexpr double kPiDouble = 3.14159265358979323846; // M_PI, which the LXR multiplies in double

// LXR filter types (ResonantFilter.h): the stored value is one less.
enum FilterType : uint8_t {
	FILTER_LP = 1,
	FILTER_HP,
	FILTER_BP,
	FILTER_UNITY_BP,
	FILTER_NOTCH,
	FILTER_PEAK,
	FILTER_NAIVE_2_POLE,
	FILTER_OFF,
};

// SlopeEg2 states.
enum EgState : uint8_t {
	EG_STOPPED = 0,
	EG_A,
	EG_D,
	EG_REPEAT,
};

// MIDI note 0 and 127, the LXR's MidiNoteFrequencies range.
constexpr float kLowestNoteHz = 8.1757989156f;
constexpr float kHighestNoteHz = 12543.853951f;

inline float noteRatio(float semitones) {
	return std::exp2(semitones * (1.0f / 12.0f));
}

// --- valueShaper.h ---
inline float valueShaperF2F(float val, float shape) {
	const float k = 2 * shape / (1.0001f - shape);
	return ((1 + k) * val / (1 + k * std::fabs(val)));
}
constexpr float kFilterShaper = -0.9f; // globals.h FILTER_SHAPER

// --- Decay.c ---
float decayEgCalcTime(float data2) {
	constexpr float kTimeK = (2 * 0.99f / (1.f - 0.99f));
	const float val = data2 / 127.f;
	// USE_BIG_SAMPLE_BUFFER: the LXR calls this per 64 samples, hence * 2.
	const float ret = (1.f - ((1.f + kTimeK) * val / (1.f + kTimeK * std::fabs(val)))) * 2.f;
	return ret > 1.f ? 1.f : ret;
}
float decayEgCalcSlope(float data2) {
	float amount = ((data2 / 127.f) - 0.5f) * 2;
	// At 127 the LXR divides by zero here and its pitch envelope turns to NaN. Stop just short.
	amount = std::min(amount, 0.999f);
	return 2 * amount / (1 - amount);
}
inline float decayEgSlopeValue(float val, float slope) {
	return (1 + slope) * val / (1 + slope * std::fabs(val));
}
float decayEgCalc(Voice::DecayEg& eg) {
	float val = eg.value;
	if (val > 0) {
		val -= eg.decay;
	}
	else {
		val = 0;
	}
	eg.value = val;
	return decayEgSlopeValue(val, eg.slope);
}

// --- SlopeEg2.c ---
constexpr double kTimeKAttack = (2 * 0.99 / (1.0 - 0.99));
constexpr double kTimeKDecay = (2 * 0.999 / (1.0 - 0.999));

double slopeEgCalcTime(float data2, double amount) {
	const double val = data2 / 127.0;
	const float ret = (1.0 - ((1.0 + amount) * val / (1.0 + amount * std::fabs(val)))) * 2.f;
	return ret > 1.f ? 1.f : ret;
}
void slopeEgSetSlope(Voice::SlopeEg& eg, float data2) {
	const double amount = ((data2 / 127.f) - 0.5f) * 1.999f;
	const double invAmount = -amount;
	eg.slope = 2 * amount / (1 - amount);
	eg.invSlope = 2 * invAmount / (1 - invAmount);
}
void slopeEgTrigger(Voice::SlopeEg& eg) {
	if (!eg.repeat) {
		eg.state = EG_A;
	}
	else {
		eg.state = EG_REPEAT;
		eg.value = 1.0;
	}
	eg.repeatCnt = eg.repeat;
}
inline double slopeEgSlopeValue(double val, double slope) {
	return (1.0 + slope) * val / (1.0 + slope * std::fabs(val));
}
double slopeEgCalc(Voice::SlopeEg& eg) {
	double val = eg.value;
	switch (eg.state) {
	case EG_STOPPED:
		return 0.0;
	case EG_REPEAT:
		if (val > 0) {
			val -= eg.attack;
		}
		else {
			eg.repeatCnt--;
			if (eg.repeatCnt > 0) {
				val = 1.0;
			}
			else {
				eg.state = EG_D;
				val = 1.0;
			}
		}
		eg.value = val;
		return slopeEgSlopeValue(val, eg.slope);
	case EG_A:
		val += eg.attack;
		if (val >= 1.0) {
			val = 1.0;
			eg.state = EG_D;
		}
		eg.value = val;
		return slopeEgSlopeValue(val, eg.invSlope);
	case EG_D:
		if (val > 0) {
			val -= eg.decay;
			eg.value = val;
			return slopeEgSlopeValue(val, eg.slope);
		}
		eg.value = 0;
		return 0;
	default:
		return 0;
	}
}
/// True once the voice can only ever output zeros from here on, so it can be freed early with no
/// change to the sound. In the decay stage the envelope only falls -- except for one step: the
/// LXR subtracts the decay without clamping, so the step after the last positive value can dip
/// below zero (a small negative gain) before the envelope settles at exactly 0. Every voice
/// truncates its final gain stage to 16 bits, so once |gain| * (largest possible signal) is under
/// 1 for this step and that last one, each remaining sample is exactly 0. The LXR keeps computing
/// that silence; on the Deluge a finished voice gives its CPU back.
///  - Drum, Cymbal, Hi-hat: the signal into the gain stage is saturated to +-32767.
///  - Snare: noise * mix + oscillator * (1 - mix) + transient, at most about 3 * 32767.
constexpr double kSilentBelowDrumMetal = 1.0 / 32768.0;
constexpr double kSilentBelowSnare = 1.0 / 98304.0;
inline bool inaudibleFrom(const Voice::SlopeEg& eg, double gainNow, double threshold) {
	if (eg.state == EG_STOPPED) {
		return true;
	}
	if (eg.state != EG_D || std::fabs(gainNow) >= threshold) {
		return false;
	}
	const double next = eg.value > 0 ? eg.value - eg.decay : 0.0;
	return std::fabs(slopeEgSlopeValue(next, eg.slope)) < threshold;
}

// --- snapEg.c ---
float snapEgCalc(float& value, float time) {
	constexpr float kSnapMaxValue = 24.f;
	constexpr float kSnapReduction = 0.2f;
	float ret = 0;
	if (value > 0) {
		ret = value * value * kSnapMaxValue;
		value -= kSnapReduction * time;
	}
	return ret;
}

// --- distortion.c ---
float distortionShape(float shape) {
	shape -= 0.0078125f; // to prevent division by 0
	return 2 * (shape) / (1 - (shape));
}
/// (1 + shape) * x / (1 + shape * |x|) on each sample, with one shape per sample (the drum's is
/// smoothed sample by sample) or one for the block (`shapes` null).
void distortionShapes(const float* shapes, float shape, int16_t* buf, int32_t count) {
	int32_t i = 0;
#ifdef ELIXIR_NEON
	const float32x4_t inv = vdupq_n_f32(1.f / 32767.f);
	const float32x4_t one = vdupq_n_f32(1.f);
	const float32x4_t full = vdupq_n_f32(32767.f);
	auto shape4 = [&](float32x4_t sh, int16x4_t in) {
		const float32x4_t x = vmulq_f32(vcvtq_f32_s32(vmovl_s16(in)), inv);
		const float32x4_t num = vmulq_f32(vaddq_f32(one, sh), x);
		const float32x4_t den = vmlaq_f32(one, sh, vabsq_f32(x));
		return vmovn_s32(vcvtq_s32_f32(vmulq_f32(vmulq_f32(num, recip4(den)), full)));
	};
	// Two groups of four per pass, loaded together and stored together: the NEON unit issues in
	// order, so one group's long divide chain runs while the other's waits.
	for (; i + 8 <= count; i += 8) {
		const float32x4_t shA = shapes ? vld1q_f32(shapes + i) : vdupq_n_f32(shape);
		const float32x4_t shB = shapes ? vld1q_f32(shapes + i + 4) : vdupq_n_f32(shape);
		const int16x8_t in = vld1q_s16(buf + i);
		const int16x4_t a = shape4(shA, vget_low_s16(in));
		const int16x4_t b = shape4(shB, vget_high_s16(in));
		vst1q_s16(buf + i, vcombine_s16(a, b));
	}
	for (; i + 4 <= count; i += 4) {
		const float32x4_t sh = shapes ? vld1q_f32(shapes + i) : vdupq_n_f32(shape);
		const float32x4_t x = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vld1_s16(buf + i))), inv);
		const float32x4_t num = vmulq_f32(vaddq_f32(one, sh), x);
		const float32x4_t den = vmlaq_f32(one, sh, vabsq_f32(x));
		const float32x4_t y = vmulq_f32(vmulq_f32(num, recip4(den)), full);
		vst1_s16(buf + i, vmovn_s32(vcvtq_s32_f32(y)));
	}
#endif
	for (; i < count; i++) {
		const float sh = shapes ? shapes[i] : shape;
		float x = buf[i] / 32767.f;
		x = fastDiv((1 + sh) * x, 1 + sh * std::fabs(x));
		buf[i] = storeI16(x * 32767);
	}
}
void distortionBlock(float shape, int16_t* buf, int32_t count) {
	distortionShapes(nullptr, shape, buf, count);
}

// --- ResonantFilter.c ---
inline float fastTanh(float var) {
	if (var < -1.95f) {
		return -1.0f;
	}
	if (var > 1.95f) {
		return 1.0f;
	}
	return 4.15f * var / (4.29f + var * var);
}
inline float fastTan(float x) {
	const float x2 = x * x;
	const float a = -15 * x + x * x2;
	const float b = 3 * (-5 + 2 * x2);
	return a / b;
}
inline float tanhXdX(float x) {
	const float a = x * x;
	return ((a + 105) * a + 945) / ((15 * a + 420) * a + 945);
}
inline float softClipTwo(float in) {
	return in * tanhXdX(0.5 * in);
}
/// softClipTwo, dividing the fast way (see fastDiv).
inline float softClipTwoFast(float in) {
	const float x = 0.5f * in;
	const float a = x * x;
	return in * fastDiv((a + 105) * a + 945, (15 * a + 420) * a + 945);
}
/// The LXR's removeMaliciousSample(), which it compiles at -O0 so the check survives.
inline float removeNaN(float in) {
	return isNaN(in) ? 0.f : in;
}

// --- Oscillator.c ---
/// The LXR picks the band-limited table with an integer log2 of f/440 that underflows below 440 Hz:
/// everything lower lands on table 4 (the one for notes around C3). That is how low LXR saws and
/// squares sound, so it is kept.
uint8_t bandTableFor(float freq) {
	const uint32_t ratio = toUint32(freq / 440.f);
	const uint8_t log2 = (ratio == 0) ? 255 : static_cast<uint8_t>(31 - __builtin_clz(ratio));
	const int32_t note = (12 * log2) + 70;
	const auto index = static_cast<uint8_t>(note / 12);
	return index > 10 ? 10 : index;
}

/// table[offset][index + 1] where index + 1 can be 1024. In the LXR that reads the next table's
/// first sample (they are one contiguous array); past the last table it read whatever followed.
inline int16_t bandSample(const int16_t (*table)[kBandTableSize], uint8_t offset, uint32_t index) {
	if (index < static_cast<uint32_t>(kBandTableSize)) {
		return table[offset][index];
	}
	return (offset + 1 < kNumBandTables) ? table[offset + 1][0] : table[offset][0];
}

inline int16_t interpBand(const int16_t (*table)[kBandTableSize], uint8_t offset, uint32_t phase) {
	const uint32_t itg = phase >> 22;
	int16_t out = table[offset][itg];
	const uint32_t frac = phase & 0x3FFFFF;
	out = out + static_cast<int16_t>((static_cast<int64_t>(bandSample(table, offset, itg + 1) - out) * frac) >> 22);
	return out;
}

inline int16_t interpSine(uint32_t phase) {
	const uint32_t itg = phase >> 20;
	int16_t out = kSineTable[itg];
	const uint32_t frac = phase & 0xFFFFF;
	out = out + static_cast<int16_t>((static_cast<int64_t>(kSineTable[itg + 1] - out) * frac) >> 20);
	return out;
}

const int16_t (*bandTableForWave(uint8_t wave))[kBandTableSize] {
	switch (wave) {
	case WAVE_TRIANGLE:
		return kTriangleTable;
	case WAVE_SQUARE:
		return kSquareTable;
	default:
		return kSawTable;
	}
}

void oscSetFreq(Voice::Osc& osc) {
	const float currentFreq = osc.freq * osc.pitchMod;
	switch (osc.waveform) {
	case WAVE_SINE:
	case WAVE_NOISE:
		osc.phaseInc = toUint32(((4096 * currentFreq) / kSampleRate) * 1048576);
		break;
	default: // the band-limited tables and PWM
		osc.phaseInc = toUint32(((1024 * currentFreq) / kSampleRate) * 4194304);
		osc.tableOffset = bandTableFor(currentFreq);
		break;
	}
}

/// The starting phase the LXR gives a voice's main oscillator. `withSineBias` is the drum's
/// 1024-sample nudge.
uint32_t startPhase(uint8_t wave, float offset, bool withSineBias) {
	if (wave == WAVE_SINE) {
		if (withSineBias) {
			return toUint32(1024 + ((0x3ffu << 20) - 1024) * offset);
		}
		return toUint32((0x3ffu << 20) * offset);
	}
	if (wave > WAVE_SINE && wave <= WAVE_SQUARE) {
		return toUint32((0xffu << 22) * offset);
	}
	return 0;
}

} // namespace

// =============================================================================================
// Settings
// =============================================================================================

int32_t referenceNoteFor(Model model) {
	// The LXR init kit's coarse tuning for each voice (PAR_COARSE1/4/5/6).
	switch (model) {
	case Model::SNARE:
		return 45;
	case Model::CYMBAL:
		return 127;
	case Model::HIHAT:
		return 50;
	default:
		return 31;
	}
}

Patch Patch::defaultsFor(Model model) {
	// The LXR init kit (Core/Src/Preset/initKit.c), voice by voice. Modulator pitches are the init
	// kit's absolute coarse values re-expressed as semitones from the voice's own reference note.
	Patch p;
	p.model = static_cast<uint8_t>(model);
	switch (model) {
	case Model::DRUM:
		break; // the member defaults are the kick
	case Model::SNARE:
		p.wave = WAVE_TRIANGLE;
		p.slope = 10;
		p.pitchDecay = 14;
		p.pitchSlope = 15;
		p.pitchMod = 81;
		p.noiseFreq = 127;
		break;
	case Model::CYMBAL:
		p.wave = WAVE_NOISE;
		p.slope = 0;
		p.mod1Ratio = -64;
		p.mod2Ratio = -64;
		p.mod2Gain = 0;
		p.filterType = 1; // HP
		p.cutoff = 68;
		break;
	case Model::HIHAT:
		p.wave = WAVE_SINE;
		p.slope = 6;
		p.mod1Ratio = 6;
		p.mod2Ratio = 77;
		p.mod2Gain = 127;
		p.filterType = 1; // HP
		p.cutoff = 104;
		break;
	}
	return p;
}

float defaultDecayFor(Model model) {
	switch (model) {
	case Model::SNARE:
		return 10;
	case Model::CYMBAL:
		return 107;
	case Model::HIHAT:
		return 5; // the closed hat; an open one is the same voice with a longer decay
	default:
		return 21;
	}
}

float defaultToneFor(Model model) {
	switch (model) {
	case Model::SNARE:
		return 61; // noise mix
	case Model::CYMBAL:
		return 0; // the init cymbal is noise, unmodulated
	case Model::HIHAT:
		return 127; // modulator 1 amount
	default:
		return 44; // pitch mod
	}
}

void Patch::sanitise() {
	if (model >= kNumModels) {
		model = 0;
	}
	auto clamp127 = [](uint8_t& v) { v = std::min<uint8_t>(v, 127); };
	if (wave >= kNumWaves) {
		wave = WAVE_SINE;
	}
	if (modWave >= kNumWaves) {
		modWave = WAVE_SINE;
	}
	if (mod1Wave >= kNumWaves) {
		mod1Wave = WAVE_SINE;
	}
	if (mod2Wave >= kNumWaves) {
		mod2Wave = WAVE_SINE;
	}
	if (transientType >= kNumTransientTypes) {
		transientType = 0;
	}
	if (filterType >= kNumFilterTypes) {
		filterType = 0;
	}
	mixMode = mixMode ? 1 : 0;
	for (uint8_t* v : {&pwm, &attack, &slope, &repeat, &pitchDecay, &pitchSlope, &pitchMod, &fmAmount, &noiseFreq,
	                   &mod2Gain, &transientLevel, &transientPitch, &cutoff, &resonance, &filterDrive, &drive}) {
		clamp127(*v);
	}
	for (uint8_t* v : {&fine, &level, &decimation, &decimationAll}) {
		clamp127(*v);
	}
	velocityMod = velocityMod ? 1 : 0;
	for (Mod& m : mods) {
		if (m.source > Mod::kVelocity || m.target >= static_cast<uint8_t>(Target::Count)) {
			m = Mod{};
		}
		for (uint8_t* v : {&m.orig, &m.amount, &m.freq, &m.offset}) {
			clamp127(*v);
		}
		m.wave = std::min<uint8_t>(m.wave, 7);
		m.sync = std::min<uint8_t>(m.sync, 11);
		m.retrigger = m.retrigger ? 1 : 0;
	}
}

// The serialised order. Append only: a file written by an older firmware must keep reading.
void patchToBytes(const Patch& p, uint8_t* out) {
	const uint8_t bytes[] = {
	    p.model,
	    p.wave,
	    p.pwm,
	    p.attack,
	    p.slope,
	    p.repeat,
	    p.pitchDecay,
	    p.pitchSlope,
	    p.pitchMod,
	    p.modWave,
	    static_cast<uint8_t>(p.fmRatio),
	    p.fmAmount,
	    p.mixMode,
	    p.noiseFreq,
	    p.mod1Wave,
	    static_cast<uint8_t>(p.mod1Ratio),
	    p.mod2Wave,
	    static_cast<uint8_t>(p.mod2Ratio),
	    p.mod2Gain,
	    p.transientType,
	    p.transientLevel,
	    p.transientPitch,
	    p.filterType,
	    p.cutoff,
	    p.resonance,
	    p.filterDrive,
	    p.drive,
	    p.fine,
	    p.level,
	    p.velocityMod,
	    p.decimation,
	    p.decimationAll,
	};
	constexpr int32_t kFixed = sizeof(bytes);
	static_assert(kFixed + kNumMods * 9 == kPatchBytes);
	std::memcpy(out, bytes, kFixed);
	for (int32_t i = 0; i < kNumMods; i++) {
		const Mod& m = p.mods[i];
		const uint8_t mb[9] = {m.source, m.target, m.orig, m.amount, m.wave, m.freq, m.sync, m.offset, m.retrigger};
		std::memcpy(out + kFixed + i * 9, mb, 9);
	}
}

bool patchFromBytes(Patch& p, const uint8_t* in, int32_t numBytes) {
	if (numBytes < 1 || in[0] >= kNumModels) {
		p = Patch::defaultsFor(Model::DRUM);
		return false;
	}
	p = Patch::defaultsFor(static_cast<Model>(in[0]));
	uint8_t* fields[] = {
	    &p.model,
	    &p.wave,
	    &p.pwm,
	    &p.attack,
	    &p.slope,
	    &p.repeat,
	    &p.pitchDecay,
	    &p.pitchSlope,
	    &p.pitchMod,
	    &p.modWave,
	    reinterpret_cast<uint8_t*>(&p.fmRatio),
	    &p.fmAmount,
	    &p.mixMode,
	    &p.noiseFreq,
	    &p.mod1Wave,
	    reinterpret_cast<uint8_t*>(&p.mod1Ratio),
	    &p.mod2Wave,
	    reinterpret_cast<uint8_t*>(&p.mod2Ratio),
	    &p.mod2Gain,
	    &p.transientType,
	    &p.transientLevel,
	    &p.transientPitch,
	    &p.filterType,
	    &p.cutoff,
	    &p.resonance,
	    &p.filterDrive,
	    &p.drive,
	    &p.fine,
	    &p.level,
	    &p.velocityMod,
	    &p.decimation,
	    &p.decimationAll,
	};
	constexpr int32_t kFixed = sizeof(fields) / sizeof(fields[0]);
	const int32_t n = std::min(numBytes, kPatchBytes);
	for (int32_t i = 0; i < n; i++) {
		if (i < kFixed) {
			*fields[i] = in[i];
		}
		else {
			Mod& m = p.mods[(i - kFixed) / 9];
			uint8_t* mf[9] = {&m.source, &m.target, &m.orig,   &m.amount,   &m.wave,
			                  &m.freq,   &m.sync,   &m.offset, &m.retrigger};
			*mf[(i - kFixed) % 9] = in[i];
		}
	}
	p.sanitise();
	return true;
}

// =============================================================================================
// Voice
// =============================================================================================

Voice::Voice() = default;

#ifdef ELIXIR_TEST_HOOKS
} // namespace deluge::dsp::elixir
#include <cstdio>
namespace deluge::dsp::elixir {
void Voice::debugDump() const {
	std::printf("osc phase %u inc %u fmMod %.9g pitchMod %.9g freq %.9g | mod phase %u inc %u freq %.9g | fmAmt %.9g\n",
	            osc_.phase, osc_.phaseInc, osc_.fmMod, osc_.pitchMod, osc_.freq, mod1_.phase, mod1_.phaseInc,
	            mod1_.freq, fmAmount_);
}
#endif

float Voice::nextLfoRandom() {
	// Its own generator, so the noise oscillators keep drawing the same sequence as the LXR's.
	lfoRng_ = lfoRng_ * 1664525u + 1013904223u;
	return static_cast<float>(lfoRng_ >> 8) * (1.f / 16777216.f);
}

uint32_t Voice::nextRandom() {
	// The LXR reads its hardware RNG. Any decent 32-bit source sounds the same as noise.
	uint32_t x = rng_;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	rng_ = x;
	return x;
}

void Voice::trigger(const Patch& patch, const Controls& controls, uint8_t velocity) {
	const bool fresh = !triggered_;
	model_ = static_cast<Model>(patch.model < kNumModels ? patch.model : 0);
	triggered_ = true;
	finished_ = false;
	velocity_ = velocity / 127.f;

	// The LFOs that restart on this voice's note go back to their start phase (lfo_retrigger).
	for (int32_t i = 0; i < kNumMods; i++) {
		const Mod& m = patch.mods[i];
		if (m.source == Mod::kLfo && m.retrigger) {
			lfoPhase_[i] = toUint32((m.offset / 127.f) * static_cast<float>(0xffffffff));
		}
		if (fresh) {
			lfoRnd_[i] = nextLfoRandom();
		}
	}

	// Settings first: the trigger reads the transient and the waveforms. phaseIncrement 0 is fine
	// here; frequencies are recomputed at the top of the first block.
	controlTick(patch, controls, 0, controls.clock, true);

	if (fresh) {
		// On the LXR these smoothers have been sitting at the current values since power-on.
		distShapeSmoothed_ = distShape_;
		volSmoothed_ = vol_;
		decimationCnt_ = 0;
		decimationHeld_ = 0;
	}

	float offset = 1;
	if (transient_.waveform == 1) { // "offset" mode starts the waveform part-way in
		offset -= transient_.volume;
	}

	switch (model_) {
	case Model::DRUM:
		osc_.phase = startPhase(osc_.waveform, offset, true);
		mod1_.phase = startPhase(mod1_.waveform, 1, true);
		pitchEg_.value = 1.f;
		// reset filter state to prevent a wrong transient
		filter_.s1 = filter_.s2 = filter_.a = filter_.b = 0;
		break;
	case Model::SNARE:
		osc_.phase = startPhase(osc_.waveform, offset, false);
		pitchEg_.value = 1.f;
		break;
	case Model::CYMBAL:
	case Model::HIHAT:
		osc_.phase = startPhase(osc_.waveform, offset, false);
		mod1_.phase = 0;
		mod2_.phase = 0;
		break;
	}

	slopeEgTrigger(ampEg_);
	transient_.phase = 0;
	snap_ = 1;

	// Start a fresh control block, so the trigger lands on this sample rather than the next
	// block boundary.
	blockPos_ = 0;
}

namespace {
constexpr int32_t T(Target t) {
	return static_cast<int32_t>(t);
}
inline bool isPitchTarget(uint8_t t) {
	return t == T(Target::Coarse) || t == T(Target::ModCoarse) || t == T(Target::Mod2Coarse);
}
// MidiParser.c: midiParser_calcDetune, +/- 50 cents
inline float calcDetune(float value) {
	constexpr float kSemitoneUp = 1.0594630943592952645618252949463f;
	const float frac = (value / 127.f - 0.5f);
	return 1 + frac * (kSemitoneUp - 1);
}
// lfo.c: lfo_setFreq / lfo_calcPhaseInc
uint32_t lfoPhaseIncImpl(const Mod& m, uint16_t bpm) {
	constexpr float kLfoRate = kSampleRate / 64.f;
	float freq;
	if (m.sync >= 1 && m.sync <= 11) {
		static constexpr float kScalers[12] = {0, 0.25f, 0.5f, 1, 2, 3, 4, 6, 8, 12, 16, 32};
		const float b = bpm;
		const float tempoAsFrequency = b > 0.0 ? b / 60.f / 4 : 0.0f;
		freq = tempoAsFrequency * kScalers[m.sync];
	}
	else {
		float f = m.freq / 127.f;
		f = 0.0078125f + f * (1.f - 0.0078125f);
		f = f * f * f;
		freq = f * 200;
	}
	return toUint32(freq / kLfoRate * static_cast<float>(0xffffffff));
}
} // namespace

uint32_t lfoPhaseIncrement(const Mod& m, uint16_t bpm) {
	return toUint32(static_cast<float>(lfoPhaseIncImpl(m, bpm)) * 1.f);
}

float lfoShape(uint8_t wave, uint32_t phase, uint32_t cycle) {
	const auto full = static_cast<float>(0xffffffff);
	switch (wave) {
	case 0:
		return ((kSineTable[phase >> 20] / 32767.f) + 1) / 2.f;
	case 1:
		return (1.f - std::fabs((phase / full) * 2 - 1));
	case 2:
		return phase / full;
	case 3:
		return (0xffffffff - phase) / full;
	case 4:
		return phase > 0x7fffffff ? 1.f : 0.f;
	case 5: { // noise: a new value each cycle
		uint32_t x = cycle * 2654435761u + 0x9e3779b9u;
		x ^= x >> 15;
		x *= 2246822519u;
		x ^= x >> 13;
		return static_cast<float>(x >> 8) * (1.f / 16777216.f);
	}
	case 6: {
		const float x = phase / full;
		return x * x * x;
	}
	case 7: {
		const float x = (0xffffffff - phase) / full;
		return x * x * x;
	}
	default:
		return 0;
	}
}

float Voice::lfoValue(int32_t slot, const Mod& m, uint32_t blockClock, uint16_t bpm, bool advance) {
	const uint32_t inc = lfoPhaseIncrement(m, bpm);
	const uint32_t oldPhase = lfoLastPhase_[slot];
	uint32_t phase;
	if (m.retrigger) {
		if (advance) {
			lfoPhase_[slot] += inc;
		}
		phase = lfoPhase_[slot];
	}
	else {
		// Free running since power-on: the LXR's LFO has moved on once per 64-sample block.
		phase = (blockClock / static_cast<uint32_t>(kControlBlock) + (advance ? 1u : 0u)) * inc;
		lfoPhase_[slot] = phase;
	}
	lfoLastPhase_[slot] = phase;
	const auto full = static_cast<float>(0xffffffff);
	switch (m.wave) {
	case 0: // sine
		return ((kSineTable[phase >> 20] / 32767.f) + 1) / 2.f;
	case 1: // triangle
		return (1.f - std::fabs((phase / full) * 2 - 1));
	case 2: // saw up
		return phase / full;
	case 3: // saw down
		return (0xffffffff - phase) / full;
	case 4: // square
		return phase > 0x7fffffff ? 1.f : 0.f;
	case 5: // noise: a new random value each cycle
		if (advance && oldPhase > phase) {
			lfoRnd_[slot] = nextLfoRandom();
		}
		return lfoRnd_[slot];
	case 6: { // exp up
		const float x = phase / full;
		return x * x * x;
	}
	case 7: { // exp down
		const float x = (0xffffffff - phase) / full;
		return x * x * x;
	}
	default:
		return 0;
	}
}

int32_t Voice::knobLfoSlot(const Patch& p, const Controls& c) {
	if (c.lfoRate < 0 && c.lfoAmount < 0) {
		return -1;
	}
	for (int32_t i = 0; i < kNumMods; i++) {
		if (p.mods[i].source == Mod::kLfo) {
			return i;
		}
	}
	if (c.lfoAmount > 0) {
		for (int32_t i = 0; i < kNumMods; i++) {
			if (p.mods[i].source == Mod::kOff) {
				return i;
			}
		}
	}
	return -1;
}

void Voice::gatherValues(const Patch& p, const Controls& c, uint32_t blockClock, bool atTrigger) {
	// The kit's own value for every parameter (the LXR's activeParameters)...
	float base[T(Target::Count)] = {};
	const float decay = std::clamp(c.decay, 0.f, 127.f);
	const float tone = std::clamp(c.tone, 0.f, 127.f);
	const bool metal = model_ == Model::CYMBAL || model_ == Model::HIHAT;
	base[T(Target::Wave)] = p.wave;
	base[T(Target::ModWave)] = metal ? p.mod1Wave : p.modWave;
	base[T(Target::Mod2Wave)] = p.mod2Wave;
	base[T(Target::PulseWidth)] = p.pwm;
	base[T(Target::Fine)] = p.fine;
	base[T(Target::Attack)] = p.attack;
	base[T(Target::Decay)] = decay;
	base[T(Target::Slope)] = p.slope;
	base[T(Target::Repeat)] = p.repeat;
	base[T(Target::PitchDecay)] = p.pitchDecay;
	base[T(Target::PitchSlope)] = p.pitchSlope;
	base[T(Target::PitchMod)] = model_ == Model::DRUM ? tone : p.pitchMod;
	base[T(Target::FmAmount)] = metal ? tone : p.fmAmount;
	base[T(Target::Mod2Gain)] = p.mod2Gain;
	base[T(Target::MixMode)] = p.mixMode;
	base[T(Target::NoiseFreq)] = p.noiseFreq;
	base[T(Target::Mix)] = tone;
	base[T(Target::TransientType)] = p.transientType;
	base[T(Target::TransientLevel)] = p.transientLevel;
	base[T(Target::TransientPitch)] = p.transientPitch;
	base[T(Target::Cutoff)] = p.cutoff;
	base[T(Target::Resonance)] = p.resonance;
	base[T(Target::FilterType)] = p.filterType;
	base[T(Target::FilterDrive)] = p.filterDrive;
	base[T(Target::Drive)] = p.drive;
	base[T(Target::Volume)] = p.level;
	base[T(Target::Decimation)] = p.decimation;
	// The gold knobs' values, where the sound has them (a converted kit starts them at its own).
	auto knob = [&](Target t, int16_t v) {
		if (v >= 0) {
			base[T(t)] = static_cast<float>(std::min<int16_t>(v, 127));
		}
	};
	knob(Target::Attack, c.attack);
	knob(Target::Cutoff, c.cutoff);
	knob(Target::Resonance, c.resonance);
	knob(Target::Drive, c.drive);
	for (int32_t i = 0; i < T(Target::Count); i++) {
		values_[i] = {base[i], base[i] / 127.f, false};
	}
	// (pitch targets hold a semitone offset, 0 when unmodulated)
	values_[T(Target::Coarse)] = values_[T(Target::ModCoarse)] = values_[T(Target::Mod2Coarse)] = {0, 0, false};

	// ...then the modulators, in the LXR's order (the converter stores them that way): each one
	// re-sends its target through the MIDI parser as orig + amount * (bipolar value), so the last
	// one on a parameter wins (modNode_updateValue).
	const int32_t knobSlot = knobLfoSlot(p, c);
	panOffset_ = 0;
	for (int32_t i = 0; i < kNumMods; i++) {
		Mod m = p.mods[i];
		if (i == knobSlot) {
			if (m.source != Mod::kLfo) {
				// No LFO of its own: turning the amount up brings one in, a free-running sine on the cutoff.
				m = Mod{};
				m.source = Mod::kLfo;
				m.target = T(Target::Cutoff);
				m.freq = 64;
			}
			if (c.lfoRate >= 0) {
				m.freq = static_cast<uint8_t>(std::min<int16_t>(c.lfoRate, 127));
			}
			if (c.lfoAmount >= 0) {
				m.amount = static_cast<uint8_t>(std::min<int16_t>(c.lfoAmount, 127));
			}
		}
		if (m.source == Mod::kOff || m.target == 0 || m.target >= T(Target::Count) || isFxTarget(m.target)) {
			continue; // (the LXR FX targets are the kit's)
		}
		float val;
		if (m.source == Mod::kVelocity) {
			val = velocity_;
		}
		else {
			val = lfoValue(i, m, blockClock, c.bpm, !atTrigger);
		}
		if (m.target == T(Target::Pan)) {
			// The row's pan is the Deluge's; report the swing and let it pan (orig + amount * bipolar, as for the
			// rest -- the clamp to the pan range happens where the row's own pan is added).
			panOffset_ = (m.amount / 127.f) * (val * 2.f - 1.f);
			continue;
		}
		const bool pitch = isPitchTarget(m.target);
		const float orig = (pitch ? m.orig : base[m.target]) / 127.f;
		float nv = orig + (m.amount / 127.f) * (val * 2.f - 1.f);
		nv = nv < 0.f ? 0 : nv > 1.f ? 1.f : nv;
		const auto itg = static_cast<float>(static_cast<uint8_t>(nv * 127));
		values_[m.target] = {pitch ? itg - m.orig : itg, nv, true};
	}
}

void Voice::controlTick(const Patch& p, const Controls& c, uint32_t phaseIncrement, uint32_t blockClock,
                        bool atTrigger) {
	gatherValues(p, c, blockClock, atTrigger);
	const Value* v = values_;
	auto waveOf = [&](Target t) -> uint8_t {
		const Value& x = v[T(t)];
		if (x.mod) {
			const auto w = static_cast<uint8_t>(kNumWaves * x.flt);
			return w >= kNumWaves ? kNumWaves - 1 : w;
		}
		return x.itg < kNumWaves ? static_cast<uint8_t>(x.itg) : WAVE_SINE;
	};

	// ---- settings (what the LXR's MIDI parser does when a knob moves) ----
	osc_.waveform = waveOf(Target::Wave);
	pwm_ = v[T(Target::PulseWidth)].flt;

	{
		const Value& x = v[T(Target::TransientType)];
		uint8_t w;
		if (x.mod) {
			w = static_cast<uint8_t>(kNumTransientSamples * x.flt);
			w = w >= kNumTransientSamples ? kNumTransientSamples - 1 : w;
		}
		else {
			w = x.itg < kNumTransientTypes ? static_cast<uint8_t>(x.itg) : 0;
		}
		transient_.waveform = w;
	}
	transient_.volume = v[T(Target::TransientLevel)].flt;
	transient_.pitch = 1.f + ((v[T(Target::TransientPitch)].itg / 33.9f) - 0.75f); // about 0.25 to 4

	filter_.f = cache_.cutoff.get(v[T(Target::Cutoff)].flt,
	                              [](float x) { return valueShaperF2F(x, kFilterShaper) * (0.5f * 0.90f); });
	filter_.q = 1 - v[T(Target::Resonance)].flt;
	if (filter_.q < 0.1f) {
		filter_.q = 0.02f;
	}
	const float d = v[T(Target::FilterDrive)].flt;
	filter_.drive = 0.4f + d * d * 6;
	{
		const Value& x = v[T(Target::FilterType)];
		if (x.mod) {
			auto type = static_cast<uint8_t>(static_cast<float>(FILTER_NAIVE_2_POLE) * x.flt + 1);
			filter_.type = type >= FILTER_OFF ? FILTER_OFF - 1 : type;
		}
		else {
			filter_.type = static_cast<uint8_t>((x.itg < kNumFilterTypes ? static_cast<uint8_t>(x.itg) : 0) + 1);
		}
	}

	distShape_ = cache_.drive.get(v[T(Target::Drive)].flt, distortionShape);
	vol_ = v[T(Target::Volume)].flt;
	velocityMod_ = p.velocityMod != 0;
	decimationRate_ = cache_.decimation.get(v[T(Target::Decimation)].flt, [](float x) {
		return valueShaperF2F(x, -0.7f);
	}) * cache_.decimationAll.get(p.decimationAll / 127.f, [](float x) { return valueShaperF2F(x, -0.7f); });

	// These only change when their knob does; the double divisions are redone only then.
	{
		const auto a = static_cast<float>(static_cast<uint8_t>(v[T(Target::Attack)].itg));
		if (a != cache_.attackIn) {
			cache_.attackIn = a;
			cache_.attack = slopeEgCalcTime(a, kTimeKAttack);
		}
		ampEg_.attack = cache_.attack;
	}
	if (model_ != Model::HIHAT || atTrigger) {
		// The hi-hat takes its decay (closed or open) when it is struck, not while it rings.
		const auto d = static_cast<float>(v[T(Target::Decay)].itg);
		if (d != cache_.decayIn) {
			cache_.decayIn = d;
			cache_.decay = slopeEgCalcTime(d, kTimeKDecay);
		}
		ampEg_.decay = cache_.decay;
	}
	{
		const auto sl = static_cast<float>(static_cast<uint8_t>(v[T(Target::Slope)].itg));
		if (sl != cache_.slopeIn) {
			cache_.slopeIn = sl;
			SlopeEg tmp{};
			slopeEgSetSlope(tmp, sl);
			cache_.slope = tmp.slope;
			cache_.invSlope = tmp.invSlope;
		}
		ampEg_.slope = cache_.slope;
		ampEg_.invSlope = cache_.invSlope;
	}
	ampEg_.repeat =
	    (model_ == Model::SNARE || model_ == Model::CYMBAL) ? static_cast<uint8_t>(v[T(Target::Repeat)].itg) : 0;

	const float base = static_cast<float>(phaseIncrement) * (kSampleRate / 4294967296.f);
	const int32_t ref = referenceNoteFor(model_);
	// exp2 is slow and the same few notes come round every block: remember the last three.
	auto noteRatioCached = [&](int32_t semis) {
		for (auto& e : cache_.notes) {
			if (e.semis == semis) {
				return e.ratio;
			}
		}
		auto& e = cache_.notes[cache_.nextNote];
		cache_.nextNote = (cache_.nextNote + 1) % 3;
		e.semis = semis;
		e.ratio = noteRatio(static_cast<float>(semis));
		return e.ratio;
	};
	auto noteFreq = [&](float lxrNote) {
		const auto note = static_cast<int32_t>(lxrNote);
#ifdef ELIXIR_TEST_HOOKS
		// The comparison harness feeds the LXR's own note table so both sides start from the same floats.
		return elixirTestNoteFreq(note);
#endif
		return std::clamp(base * noteRatioCached(note - 60), kLowestNoteHz, kHighestNoteHz);
	};
	// The main oscillator has the kit's fine tune; the modulators keep the LXR's power-on 64.
	mainDetune_ = calcDetune(v[T(Target::Fine)].itg);
	const float modDetune = calcDetune(64);
	const float coarse = v[T(Target::Coarse)].itg;

	switch (model_) {
	case Model::DRUM: {
		mod1_.waveform = waveOf(Target::ModWave);
		fmAmount_ = v[T(Target::FmAmount)].flt;
		mixOscs_ = v[T(Target::MixMode)].itg != 0;
		pitchEg_.decay = cache_.pitchDecay.get(static_cast<uint8_t>(v[T(Target::PitchDecay)].itg), decayEgCalcTime);
		pitchEg_.slope = cache_.pitchSlope.get(static_cast<uint8_t>(v[T(Target::PitchSlope)].itg), decayEgCalcSlope);
		const float t = static_cast<uint8_t>(v[T(Target::PitchMod)].itg) / 127.f;
		pitchModAmount_ = t * t * 32; // PITCH_AMOUNT_FACTOR
		osc_.freq = noteFreq(ref + coarse) * mainDetune_;
		mod1_.freq = noteFreq(ref + p.fmRatio + v[T(Target::ModCoarse)].itg) * modDetune;
		break;
	}
	case Model::SNARE: {
		pitchEg_.decay = cache_.pitchDecay.get(static_cast<uint8_t>(v[T(Target::PitchDecay)].itg), decayEgCalcTime);
		pitchEg_.slope = cache_.pitchSlope.get(static_cast<uint8_t>(v[T(Target::PitchSlope)].itg), decayEgCalcSlope);
		const float m = static_cast<uint8_t>(v[T(Target::PitchMod)].itg) / 127.f;
		pitchModAmount_ = m * m * 32;
		mix_ = v[T(Target::Mix)].flt;
		osc_.freq = noteFreq(ref + coarse) * mainDetune_;
		mod1_.waveform = WAVE_TRIANGLE; // the noise osc is rated like a table osc; it only plays noise
		mod1_.freq = v[T(Target::NoiseFreq)].flt * 22000;
		break;
	}
	case Model::CYMBAL:
	case Model::HIHAT:
		mod1_.waveform = waveOf(Target::ModWave);
		mod2_.waveform = waveOf(Target::Mod2Wave);
		fmAmount_ = v[T(Target::FmAmount)].flt;
		fmAmount2_ = v[T(Target::Mod2Gain)].flt;
		osc_.fmMod = 1;
		osc_.freq = noteFreq(ref + coarse) * mainDetune_;
		mod1_.freq = noteFreq(ref + p.mod1Ratio + v[T(Target::ModCoarse)].itg) * modDetune;
		mod2_.freq = noteFreq(ref + p.mod2Ratio + v[T(Target::Mod2Coarse)].itg) * modDetune;
		break;
	}

	if (phaseIncrement == 0) {
		return; // called from trigger(): settings only
	}

	// ---- what the LXR's mixer does at the top of each block ----
	filter_.g =
	    cache_.tan.get(filter_.f, [](float f) { return fastTan(static_cast<float>(kPiDouble * f)); }); // SVF_recalcFreq

	switch (model_) {
	case Model::DRUM: {
		const float egPitchVal = decayEgCalc(pitchEg_);
		osc_.pitchMod = 1 + egPitchVal * pitchModAmount_;
		if (transient_.waveform == 0) { // snap: a pitch spike instead of a sample
			osc_.pitchMod += snapEgCalc(snap_, transient_.pitch) * transient_.volume;
		}
		osc_.fmMod = fmAmount_ * egPitchVal; // the pitch envelope also sweeps the FM index
		// AMP_EG_SYNC == 0: one envelope value per block, interpolated across it -- except during a
		// zero-length attack, where the first block jumps straight to full.
		if (ampEg_.attack == 1 && (ampEg_.state == EG_A || ampEg_.state == EG_REPEAT)) {
			ampNow_ = slopeEgCalc(ampEg_);
			ampLast_ = ampNow_;
		}
		else {
			ampLast_ = ampNow_;
			ampNow_ = slopeEgCalc(ampEg_);
		}
		oscSetFreq(osc_);
		oscSetFreq(mod1_);
		finished_ =
		    inaudibleFrom(ampEg_, ampNow_, kSilentBelowDrumMetal) && std::fabs(ampLast_) < kSilentBelowDrumMetal;
		break;
	}
	case Model::SNARE: {
		const float egPitchVal = decayEgCalc(pitchEg_);
		osc_.pitchMod = 1 + egPitchVal * pitchModAmount_;
		ampEgVolume_ = slopeEgCalc(ampEg_);
		if (transient_.waveform == 0) {
			osc_.pitchMod += snapEgCalc(snap_, transient_.pitch) * transient_.volume;
		}
		oscSetFreq(osc_);
		oscSetFreq(mod1_);
		finished_ = inaudibleFrom(ampEg_, ampEgVolume_, kSilentBelowSnare);
		break;
	}
	case Model::CYMBAL:
	case Model::HIHAT:
		ampEgVolume_ = slopeEgCalc(ampEg_);
		if (transient_.waveform == 0) {
			osc_.pitchMod = 1 + snapEgCalc(snap_, transient_.pitch) * transient_.volume;
		}
		oscSetFreq(osc_);
		oscSetFreq(mod1_);
		oscSetFreq(mod2_);
		finished_ = inaudibleFrom(ampEg_, ampEgVolume_, kSilentBelowDrumMetal);
		break;
	}
}

namespace {
/// buf[i] = storeI16(buf[i] * gain): an oscillator's level, applied after its raw samples are in.
/// Four at a time on NEON; the same conversions (truncate, saturate, keep the low 16 bits), so the
/// same samples -- it only saves moving each one between the integer and float registers.
void scaleBlock(int16_t* buf, int32_t count, float gain) {
	if (gain == 1.f) {
		return; // x * 1 truncates back to x: nothing to do (the drum's and cymbal's carrier)
	}
	int32_t i = 0;
#ifdef ELIXIR_NEON
	for (; i + 8 <= count; i += 8) { // two groups at once (see distortionShapes)
		const int16x8_t in = vld1q_s16(buf + i);
		const float32x4_t a = vcvtq_f32_s32(vmovl_s16(vget_low_s16(in)));
		const float32x4_t b = vcvtq_f32_s32(vmovl_s16(vget_high_s16(in)));
		const int16x4_t ya = vmovn_s32(vcvtq_s32_f32(vmulq_n_f32(a, gain)));
		const int16x4_t yb = vmovn_s32(vcvtq_s32_f32(vmulq_n_f32(b, gain)));
		vst1q_s16(buf + i, vcombine_s16(ya, yb));
	}
	for (; i + 4 <= count; i += 4) {
		const float32x4_t x = vcvtq_f32_s32(vmovl_s16(vld1_s16(buf + i)));
		vst1_s16(buf + i, vmovn_s32(vcvtq_s32_f32(vmulq_n_f32(x, gain))));
	}
#endif
	for (; i < count; i++) {
		buf[i] = storeI16(buf[i] * gain);
	}
}

/// out[i] = buf[i] << shift: the block copied out to the caller's int32s, scaled on the way.
inline void copyOut(int32_t* out, const int16_t* buf, int32_t count, int32_t shift) {
	int32_t i = 0;
#ifdef ELIXIR_NEON
	const int32x4_t sh = vdupq_n_s32(shift);
	for (; i + 8 <= count; i += 8) {
		const int16x8_t in = vld1q_s16(buf + i);
		const int32x4_t a = vshlq_s32(vmovl_s16(vget_low_s16(in)), sh);
		const int32x4_t b = vshlq_s32(vmovl_s16(vget_high_s16(in)), sh);
		vst1q_s32(out + i, a);
		vst1q_s32(out + i + 4, b);
	}
	for (; i + 4 <= count; i += 4) {
		vst1q_s32(out + i, vshlq_s32(vmovl_s16(vld1_s16(buf + i)), sh));
	}
#endif
	for (; i < count; i++) {
		out[i] = static_cast<int32_t>(buf[i]) << shift;
	}
}
} // namespace

bool Voice::neverEnds() const {
	if (!triggered_ || finished_) {
		return false;
	}
	switch (ampEg_.state) {
	case EG_A:      // Attack 127: never rises
	case EG_REPEAT: // Repeat uses Attack as its decay: at 127 it holds at full
		return ampEg_.attack <= 0.0;
	case EG_D: // Decay 127: holds at full
		return ampEg_.decay <= 0.0 && ampEg_.value > 0.0;
	default:
		return false;
	}
}

bool Voice::render(int32_t* out, int32_t numSamples, uint32_t phaseIncrement, const Patch& patch,
                   const Controls& controls, int32_t outShift) {
	int16_t block[kControlBlock];
	int32_t done = 0;
	while (done < numSamples) {
		if (blockPos_ == 0) {
			if (!triggered_) {
				finished_ = true;
			}
			else {
				controlTick(patch, controls, phaseIncrement ? phaseIncrement : 1,
				            controls.clock + static_cast<uint32_t>(done), false);
			}
			if (finished_) {
				if (decimationRate_ < 1.f && decimationHeld_ != 0) {
					// The sample-and-hold still holds the voice's last sample until its next step.
					while (done < numSamples) {
						const int32_t n = std::min(kControlBlock, numSamples - done);
						std::fill(block, block + n, 0);
						decimateBlock(block, n);
						copyOut(out + done, block, n, outShift);
						done += n;
					}
					return true;
				}
				std::fill(out + done, out + numSamples, 0);
				return false;
			}
		}
		const int32_t count = std::min(kControlBlock - blockPos_, numSamples - done);
		renderChunk(block, blockPos_, count);
		if (decimationRate_ < 1.f) {
			decimateBlock(block, count);
		}
		copyOut(out + done, block, count, outShift);
		done += count;
		blockPos_ += count;
		if (blockPos_ >= kControlBlock) {
			blockPos_ = 0;
		}
	}
	return true;
}

void Voice::renderChunk(int16_t* buf, int32_t start, int32_t count) {
	switch (model_) {
	case Model::DRUM:
		renderDrum(buf, start, count);
		break;
	case Model::SNARE:
		renderSnare(buf, start, count);
		break;
	case Model::CYMBAL:
		renderMetal(buf, start, count, 1.f);
		break;
	case Model::HIHAT:
		renderMetal(buf, start, count, 0.5f);
		break;
	}
}

// --- DrumVoice.c: calcDrumVoiceSyncBlock ---
void Voice::renderDrum(int16_t* buf, int32_t start, int32_t count) {
	int16_t modBuf[kControlBlock];

	if (!mixOscs_ && osc_.fmMod == 0.f && osc_.waveform == WAVE_SINE && mod1_.waveform != WAVE_NOISE) {
		// FM with no depth: the modulator's samples go nowhere (oscFmBlock ignores them), so just move
		// its phase on. Not for noise, whose random draws must stay in step with the LXR's.
		mod1_.phase += mod1_.phaseInc * static_cast<uint32_t>(count);
	}
	else {
		oscBlock(mod1_, modBuf, count, fmAmount_);
	}
	if (mixOscs_) {
		oscBlock(osc_, buf, count, (1.f - fmAmount_));
		addSaturating(buf, modBuf, count);
	}
	else {
		oscFmBlock(osc_, modBuf, buf, count, 1.0f);
	}

	if (transientBlock(modBuf, count)) { // adding a block of zeros changes nothing
		addSaturating(buf, modBuf, count);
	}

	filterBlock(buf, count);

	// Amp envelope, interpolated across the 64-sample block from last block's value to this one's.
	const auto gain = static_cast<float>(ampNow_);
	const auto lastGain = static_cast<float>(ampLast_);
#ifdef ELIXIR_NEON
	// In single precision, four at a time (the LXR ramps in double; the difference is below an LSB).
	{
		const float step = (gain - lastGain) / (kControlBlock - 1.f);
		int32_t i = 0;
		float32x4_t g = {lastGain + step * static_cast<float>(start), lastGain + step * static_cast<float>(start + 1),
		                 lastGain + step * static_cast<float>(start + 2),
		                 lastGain + step * static_cast<float>(start + 3)};
		const float32x4_t step4 = vdupq_n_f32(step * 4);
		for (; i + 8 <= count; i += 8) { // two groups at once (see distortionShapes); same gain steps
			const float32x4_t g2 = vaddq_f32(g, step4);
			const int16x8_t in = vld1q_s16(buf + i);
			const float32x4_t a = vcvtq_f32_s32(vmovl_s16(vget_low_s16(in)));
			const float32x4_t b = vcvtq_f32_s32(vmovl_s16(vget_high_s16(in)));
			const int16x4_t ya = vmovn_s32(vcvtq_s32_f32(vmulq_f32(a, g)));
			const int16x4_t yb = vmovn_s32(vcvtq_s32_f32(vmulq_f32(b, g2)));
			vst1q_s16(buf + i, vcombine_s16(ya, yb));
			g = vaddq_f32(g2, step4);
		}
		for (; i + 4 <= count; i += 4) {
			const float32x4_t x = vcvtq_f32_s32(vmovl_s16(vld1_s16(buf + i)));
			vst1_s16(buf + i, vmovn_s32(vcvtq_s32_f32(vmulq_f32(x, g))));
			g = vaddq_f32(g, step4);
		}
		for (; i < count; i++) {
			buf[i] = storeI16(buf[i] * (lastGain + step * static_cast<float>(start + i)));
		}
	}
#else
	for (int32_t i = 0; i < count; i++) {
		const double frac = static_cast<float>(start + i) / (kControlBlock - 1.f);
		const double currentGain = lastGain + frac * (gain - lastGain);
		buf[i] = storeI16(buf[i] * currentGain);
	}
#endif

	if (velocityMod_) { // MIDI velocity
		scaleBlock(buf, count, velocity_);
	}

	// Drive, with the drum's smoothed shape (calcDistBlockFiltered).
	{
		// Once a step of the smoother leaves it where it is, every later step does too (same inputs,
		// same result): one shape for the whole block, the same samples without the per-sample work.
		if (std::fma(0.01f, distShape_ - distShapeSmoothed_, distShapeSmoothed_) == distShapeSmoothed_) {
			distortionShapes(nullptr, distShapeSmoothed_, buf, count);
		}
		else {
			float shapes[kControlBlock];
			for (int32_t i = 0; i < count; i++) {
				distShapeSmoothed_ = std::fma(0.01f, distShape_ - distShapeSmoothed_, distShapeSmoothed_);
				shapes[i] = distShapeSmoothed_;
			}
			distortionShapes(shapes, 0, buf, count);
		}
	}

	// Channel volume, smoothed (the LXR's MixerPageFilter).
	if (vol_ != 1.f || volSmoothed_ != 1.f) {
		if (std::fma(0.01f, vol_ - volSmoothed_, volSmoothed_) == volSmoothed_) {
			scaleBlock(buf, count, volSmoothed_); // settled (see the drive above)
		}
		else {
			for (int32_t i = 0; i < count; i++) {
				volSmoothed_ = std::fma(0.01f, vol_ - volSmoothed_, volSmoothed_);
				buf[i] = storeI16(buf[i] * volSmoothed_);
			}
		}
	}
}

// --- mixer.c: mixer_decimateBlock (the per-voice sample rate reduction) ---
void Voice::decimateBlock(int16_t* buf, int32_t count) {
	for (int32_t i = 0; i < count; i++) {
		decimationCnt_ += decimationRate_;
		if (decimationCnt_ >= 1.f) {
			decimationCnt_ -= 1.f;
			decimationHeld_ = buf[i];
		}
		buf[i] = decimationHeld_;
	}
}

// --- Snare.c: Snare_calcSyncBlock ---
void Voice::renderSnare(int16_t* buf, int32_t start, int32_t count) {
	(void)start;
	int16_t transBuf[kControlBlock];
	int16_t oscBuf[kControlBlock];

	noiseBlock(mod1_, buf, count, 0.9f);
	filterBlock(buf, count); // the snare filters the noise only

	oscBlock(osc_, oscBuf, count, (1.f - mix_));
	transientBlock(transBuf, count);

	const float combinedVolume = (velocityMod_ ? vol_ * velocity_ : vol_) * static_cast<float>(ampEgVolume_);
	int32_t j = 0;
#if defined(ELIXIR_NEON) && defined(__ARM_FEATURE_FMA)
	// Four at a time: the same fused multiply-add, add, multiply and conversions as below.
	for (; j + 4 <= count; j += 4) {
		const float32x4_t noise = vcvtq_f32_s32(vmovl_s16(vld1_s16(buf + j)));
		const float32x4_t osc = vcvtq_f32_s32(vmovl_s16(vld1_s16(oscBuf + j)));
		const float32x4_t trans = vcvtq_f32_s32(vmovl_s16(vld1_s16(transBuf + j)));
		const float32x4_t tmp = vaddq_f32(vfmaq_f32(osc, noise, vdupq_n_f32(mix_)), trans);
		vst1_s16(buf + j, vmovn_s32(vcvtq_s32_f32(vmulq_n_f32(tmp, combinedVolume))));
	}
#endif
	for (; j < count; j++) {
		float tmp = std::fma(static_cast<float>(buf[j]), mix_, static_cast<float>(oscBuf[j]));
		tmp += transBuf[j];
		buf[j] = storeI16(combinedVolume * tmp);
	}

	distortionBlock(distShape_, buf, count);
}

// --- CymbalVoice.c / HiHat.c: *_calcSyncBlock (identical apart from the carrier gain) ---
void Voice::renderMetal(int16_t* buf, int32_t start, int32_t count, float carrierGain) {
	(void)start;
	int16_t mod[kControlBlock];
	int16_t mod2[kControlBlock];

	oscBlock(mod1_, mod, count, fmAmount_);
	oscBlock(mod2_, mod2, count, fmAmount2_);
	addSaturating(mod, mod2, count);

	oscFmBlock(osc_, mod, buf, count, carrierGain);
	filterBlock(buf, count);

	if (transientBlock(mod, count)) {
		addSaturating(buf, mod, count);
	}

	const float combinedVolume = (velocityMod_ ? vol_ * velocity_ : vol_) * static_cast<float>(ampEgVolume_);
	scaleBlock(buf, count, combinedVolume);

	distortionBlock(distShape_, buf, count);
}

// --- Oscillator.c: calcNextOscSampleBlock ---
namespace {
/// out[i] = toUint32(mod[i] * fmMod): the FM phase offsets for a block, four at a time on NEON
/// (vcvt.u32 saturates and sends negatives and NaN to 0, exactly as the scalar conversion does).
void fmOffsets(const int16_t* mod, float fmMod, uint32_t* out, int32_t count) {
	int32_t i = 0;
#ifdef ELIXIR_NEON
	for (; i + 8 <= count; i += 8) { // two groups at once (see distortionShapes)
		const int16x8_t in = vld1q_s16(mod + i);
		const float32x4_t a = vcvtq_f32_s32(vmovl_s16(vget_low_s16(in)));
		const float32x4_t b = vcvtq_f32_s32(vmovl_s16(vget_high_s16(in)));
		const uint32x4_t ya = vcvtq_u32_f32(vmulq_n_f32(a, fmMod));
		const uint32x4_t yb = vcvtq_u32_f32(vmulq_n_f32(b, fmMod));
		vst1q_u32(out + i, ya);
		vst1q_u32(out + i + 4, yb);
	}
	for (; i + 4 <= count; i += 4) {
		const float32x4_t x = vcvtq_f32_s32(vmovl_s16(vld1_s16(mod + i)));
		vst1q_u32(out + i, vcvtq_u32_f32(vmulq_n_f32(x, fmMod)));
	}
#endif
	for (; i < count; i++) {
		out[i] = toUint32(mod[i] * fmMod);
	}
}
} // namespace

void Voice::oscBlock(Osc& osc, int16_t* buf, int32_t count, float gain) {
	// A table oscillator at zero gain only produces zeros (every sample is out * 0), so just move its
	// phase on: identical output, none of the table reads. Not for noise, whose random draws must
	// happen in the same order as the LXR's.
	if (gain == 0.0f && osc.waveform != WAVE_NOISE) {
		osc.phase += osc.phaseInc * static_cast<uint32_t>(count);
		std::fill(buf, buf + count, 0);
		return;
	}
	switch (osc.waveform) {
	case WAVE_SINE:
		for (int32_t i = 0; i < count; i++) {
			buf[i] = interpSine(osc.phase);
			osc.phase += osc.phaseInc;
		}
		scaleBlock(buf, count, gain);
		break;
	case WAVE_SAW:
	case WAVE_TRIANGLE:
	case WAVE_SQUARE: {
		const auto* table = bandTableForWave(osc.waveform);
		for (int32_t i = 0; i < count; i++) {
			buf[i] = interpBand(table, osc.tableOffset, osc.phase);
			osc.phase += osc.phaseInc;
		}
		scaleBlock(buf, count, gain);
		break;
	}
	case WAVE_NOISE:
		noiseBlock(osc, buf, count, gain);
		break;
	case WAVE_PWM:
		for (int32_t i = 0; i < count; i++) {
			const uint32_t phase = osc.phase;
			// float arithmetic and a saturating cast, exactly as the LXR has it
			const uint32_t phase2 = toUint32(static_cast<float>(phase) + pwm_ * static_cast<float>(UINT32_MAX / 2));
			int16_t out = interpBand(kSawTable, osc.tableOffset, phase);
			const int16_t out2 = interpBand(kSawTable, osc.tableOffset, phase2);
			out = qsub16(out, out2);
			osc.phase = phase + osc.phaseInc;
			osc.output = out;
			buf[i] = out;
		}
		scaleBlock(buf, count, gain);
		break;
	default:
		std::fill(buf, buf + count, 0);
		break;
	}
}

// --- Oscillator.c: calcNextOscSampleFmBlock ---
void Voice::oscFmBlock(Osc& osc, const int16_t* mod, int16_t* buf, int32_t count, float gain) {
	uint32_t fm[kControlBlock];
	if (osc.fmMod == 0.f && osc.waveform == WAVE_SINE) {
		// No FM depth (the drum's pitch envelope has run out, or FM is off): every offset is 0, so
		// the plain oscillator gives the same samples without the offsets.
		for (int32_t i = 0; i < count; i++) {
			buf[i] = interpSine(osc.phase);
			osc.phase += osc.phaseInc;
		}
		scaleBlock(buf, count, gain);
		return;
	}
	if (osc.waveform != WAVE_NOISE) {
		// (uint32_t)(float): only the positive half of the modulator moves the phase.
		fmOffsets(mod, osc.fmMod, fm, count);
	}
	switch (osc.waveform) {
	case WAVE_SINE:
		for (int32_t i = 0; i < count; i++) {
			buf[i] = interpSine(osc.phase + (fm[i] << 17));
			osc.phase += osc.phaseInc;
		}
		scaleBlock(buf, count, gain);
		break;
	case WAVE_SAW:
	case WAVE_TRIANGLE:
	case WAVE_SQUARE: {
		const auto* table = bandTableForWave(osc.waveform);
		for (int32_t i = 0; i < count; i++) {
			const int16_t out = interpBand(table, osc.tableOffset, osc.phase + (fm[i] << 19));
			osc.phase += osc.phaseInc;
			osc.output = out;
			buf[i] = out;
		}
		scaleBlock(buf, count, gain);
		break;
	}
	case WAVE_NOISE:
		noiseBlock(osc, buf, count, gain);
		break;
	case WAVE_PWM:
		for (int32_t i = 0; i < count; i++) {
			const uint32_t index = osc.phase + (fm[i] << 19);
			const uint32_t index2 = toUint32(static_cast<float>(index) + pwm_ * static_cast<float>(UINT32_MAX / 2));
			int16_t out = interpBand(kSawTable, osc.tableOffset, index);
			const int16_t out2 = interpBand(kSawTable, osc.tableOffset, index2);
			out = qsub16(out, out2);
			osc.phase += osc.phaseInc;
			osc.output = out;
			buf[i] = out;
		}
		scaleBlock(buf, count, gain);
		break;
	default:
		std::fill(buf, buf + count, 0);
		break;
	}
}

void Voice::renderOsc(Osc& osc, int16_t* buf, int32_t count, float gain, float pwm) {
	pwm_ = pwm;
	oscBlock(osc, buf, count, gain);
}

void Voice::setOscFreq(Osc& osc) {
	oscSetFreq(osc);
}

// --- Oscillator.c: calcNoiseBlock (sample-and-hold noise at the oscillator's rate) ---
void Voice::noiseBlock(Osc& osc, int16_t* buf, int32_t count, float gain) {
	for (int32_t i = 0; i < count; i++) {
		const uint32_t lastPhase = osc.phase;
		osc.phase += osc.phaseInc;
		if (lastPhase > osc.phase) {
			osc.output = static_cast<int16_t>(nextRandom());
		}
		buf[i] = osc.output;
	}
	scaleBlock(buf, count, gain);
}

// --- transientGenerator.c: transient_calcBlock ---
bool Voice::transientBlock(int16_t* buf, int32_t count) {
	constexpr uint32_t kEnd = 2311061504u; // 2204 << 20
	if (transient_.waveform <= 1 || transient_.phase >= kEnd) {
		std::fill(buf, buf + count, 0); // snap and offset have no sample
		return false;
	}
	const int8_t* data = kTransientData[transient_.waveform - 2];
#if defined(ELIXIR_NEON) && defined(__arm__) && defined(__ARM_FP)
	// The same samples in three passes. The phase goes through float and back on every sample;
	// in a pass of its own that stays in the FPU's registers rather than crossing to the integer
	// side and back each time, which stalls the Cortex-A9. Then the table reads, then the level,
	// four at a time. The phase only rises (pitch > 0), so once it passes the end it stays past it:
	// the samples from there on are 0 and the stored phase is the first one past the end.
	{
		uint32_t phases[kControlBlock + 1];
		const float step = transient_.pitch * (1 << 20);
		float bits = std::bit_cast<float>(transient_.phase); // a uint32, held in an FPU register
		for (int32_t i = 0; i <= count; i++) {
			phases[i] = std::bit_cast<uint32_t>(bits);
			float f;
			__asm__("vcvt.f32.u32 %0, %1" : "=t"(f) : "t"(bits));
			f = f + step;
			__asm__("vcvt.u32.f32 %0, %1" : "=t"(bits) : "t"(f));
		}
		uint32_t endPhase = phases[count];
		for (int32_t i = 0; i < count; i++) {
			const uint32_t phase = phases[i];
			if (phase >= kEnd) {
				endPhase = phase;
				std::fill(buf + i, buf + count, 0);
				break;
			}
			const uint32_t index = phase >> 20;
			buf[i] = index < static_cast<uint32_t>(kTransientLength) ? static_cast<int16_t>(data[index] * 256) : 0;
		}
		transient_.phase = endPhase;
		scaleBlock(buf, count, transient_.volume);
		return true;
	}
#endif
	for (int32_t i = 0; i < count; i++) {
		if (transient_.phase < kEnd) {
			const uint32_t index = transient_.phase >> 20;
			buf[i] = storeI16(transient_.volume * static_cast<float>(data[index] * 256)
			                  * static_cast<float>(index < static_cast<uint32_t>(kTransientLength)));
			// uint32 += float: the LXR goes through float here, rounding and all
			transient_.phase = toUint32(static_cast<float>(transient_.phase) + transient_.pitch * (1 << 20));
		}
		else {
			buf[i] = 0;
		}
	}
	return true;
}

#ifdef ELIXIR_NEON
namespace {
struct SvfCoeffs {
	float f, R, g0, f1, invF1, fg0;
};
/// The ZDF SVF's per-sample recursion (see filterBlock), for one filter type. ys gets y1 for the
/// low pass (its tanh is done afterwards, four at a time) and y * 0x7fff for the others.
template <uint8_t kType>
void svfSerial(const SvfCoeffs& k, const float* xs, float* ys, int32_t count, float& s1io, float& s2io) {
	const float twoR = 2 * k.R;
	const float A = 1 - 2 * k.f * twoR * k.g0; // s1' = A * clip(s1) + B * xx
	const float B = 2 * k.f * (1 - twoR * k.g0 * k.f);
	const float C = 2 * k.f * k.g0; // s2' = s2 + C * clip(s1) + D * xx
	const float D = C * k.f;
	const float gf = k.g0 * k.f; // y0 = g0 * clip(s1) + gf * xx
	float s1 = s1io;
	float s2 = s2io;
	for (int32_t i = 0; i < count; i++) {
		const float x = xs[i];
		// clip(s1) = s1 * N / D, the LXR's tanh(x)/x Pade with x = s1 / 2, written in b = s1^2.
		const float b = s1 * s1;
		const float num = s1 * ((0.0625f * b + 26.25f) * b + 945.f);
		const float den = (0.9375f * b + 105.f) * b + 945.f;
		const float y1 = (k.f1 * x + s2 + k.fg0 * s1) * k.invF1; // alongside the divide
		const float xx = x - y1;
		const float q = num / den;
		s1 = A * q + B * xx;
		s2 = s2 + C * q + D * xx;
		if constexpr (kType == FILTER_LP) {
			ys[i] = y1;
		}
		else {
			const float y0 = k.g0 * q + gf * xx;
			float y;
			if constexpr (kType == FILTER_HP) {
				y = x - twoR * y0 - y1;
			}
			else if constexpr (kType == FILTER_BP) {
				y = y0;
			}
			else if constexpr (kType == FILTER_UNITY_BP) {
				y = twoR * y0;
			}
			else if constexpr (kType == FILTER_NOTCH) {
				y = x - twoR * y0;
			}
			else { // FILTER_PEAK
				y = y1 - (x - twoR * y0 - y1);
			}
			ys[i] = y * 0x7fff;
		}
	}
	s1io = s1;
	s2io = s2;
}
} // namespace
#endif

// --- ResonantFilter.c: SVF_calcBlockZDF (ENABLE_NONLINEAR_INTEGRATORS 0, USE_SHAPER_NONLINEARITY 0) ---
void Voice::filterBlock(int16_t* buf, int32_t count) {
	constexpr float kFilterGain = 0x7fff;
	Filter& filter = filter_;
	const uint8_t type = filter.type;
	if (type == FILTER_OFF) {
		return;
	}
	const float f = filter.g;
	const float R = filter.f >= 0.4499f ? 1 : filter.q;
	const float ff = f * f;

	if (type == FILTER_NAIVE_2_POLE) {
		// "alternative 2 pole LP filter to fix the kick transient problems with the nonlinear ZDF LP"
		const float fLp2 = filter.f * 2.21f;
		for (int32_t i = 0; i < count; i++) {
			const float x = softClipTwo((buf[i] / static_cast<float>(0x7fff)) * filter.drive);
			const float q = (1 - filter.q) * 1.4 + (1 - filter.q) / (1.0 - fLp2);
			filter.a += fLp2 * ((x - filter.a) + q * (filter.a - filter.b));
			filter.a = std::clamp(filter.a, -1.f, 1.f);
			filter.b += fLp2 * (filter.a - filter.b);
			filter.b = std::clamp(filter.b, -1.f, 1.f);
			buf[i] = sat16(toInt32(filter.b * kFilterGain));
		}
		return;
	}

	filter.s1 = removeNaN(filter.s1);
	filter.s2 = removeNaN(filter.s2);
	if (type > FILTER_PEAK) {
		return;
	}
#ifdef ELIXIR_NEON
	// The per-sample divisions that do not depend on the filter's state -- the input clip and the
	// LP's output tanh -- are done four at a time, before and after the recursive part.
	float xs[kControlBlock];
	float ys[kControlBlock];
	{
		const float32x4_t scale = vdupq_n_f32(filter.drive / static_cast<float>(0x7fff));
		int32_t i = 0;
		auto clip4 = [&](int16x4_t raw) {
			const float32x4_t in = vmulq_f32(vcvtq_f32_s32(vmovl_s16(raw)), scale);
			const float32x4_t h = vmulq_n_f32(in, 0.5f);
			const float32x4_t a = vmulq_f32(h, h);
			const float32x4_t num = vmlaq_f32(vdupq_n_f32(945), vaddq_f32(a, vdupq_n_f32(105)), a);
			const float32x4_t den = vmlaq_f32(vdupq_n_f32(945), vmlaq_f32(vdupq_n_f32(420), a, vdupq_n_f32(15)), a);
			return vmulq_f32(in, vmulq_f32(num, recip4(den)));
		};
		for (; i + 8 <= count; i += 8) { // two groups at once (see distortionShapes)
			const int16x8_t raw = vld1q_s16(buf + i);
			const float32x4_t a = clip4(vget_low_s16(raw));
			const float32x4_t b = clip4(vget_high_s16(raw));
			vst1q_f32(xs + i, a);
			vst1q_f32(xs + i + 4, b);
		}
		for (; i + 4 <= count; i += 4) {
			const float32x4_t in = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vld1_s16(buf + i))), scale);
			const float32x4_t h = vmulq_n_f32(in, 0.5f);
			const float32x4_t a = vmulq_f32(h, h);
			const float32x4_t num = vmlaq_f32(vdupq_n_f32(945), vaddq_f32(a, vdupq_n_f32(105)), a);
			const float32x4_t den = vmlaq_f32(vdupq_n_f32(945), vmlaq_f32(vdupq_n_f32(420), a, vdupq_n_f32(15)), a);
			vst1q_f32(xs + i, vmulq_f32(in, vmulq_f32(num, recip4(den))));
		}
		for (; i < count; i++) {
			xs[i] = softClipTwoFast((buf[i] / static_cast<float>(0x7fff)) * filter.drive);
		}
	}
#endif
	const float g0 = fastDiv(1.f, 1.f + f * 2 * R);
	const float f1 = ff * g0;
	const float invF1 = fastDiv(1.f, f1 + 1);
	const float fg0 = f * g0;
#ifdef ELIXIR_NEON
	// The same filter with the algebra rearranged so less of it waits on the previous sample: the
	// soft clip's divide starts straight from the state, and the new state is one multiply-add after
	// it (s1' = A * clip(s1) + B * xx) instead of five dependent steps. And one loop per filter type,
	// rather than a switch on every sample. Different rounding, so within an LSB rather than bit
	// for bit -- the same footing as the rest of the NEON build.
	{
		const SvfCoeffs k{f, R, g0, f1, invF1, fg0};
		switch (type) {
		case FILTER_LP:
			svfSerial<FILTER_LP>(k, xs, ys, count, filter.s1, filter.s2);
			break;
		case FILTER_HP:
			svfSerial<FILTER_HP>(k, xs, ys, count, filter.s1, filter.s2);
			break;
		case FILTER_BP:
			svfSerial<FILTER_BP>(k, xs, ys, count, filter.s1, filter.s2);
			break;
		case FILTER_UNITY_BP:
			svfSerial<FILTER_UNITY_BP>(k, xs, ys, count, filter.s1, filter.s2);
			break;
		case FILTER_NOTCH:
			svfSerial<FILTER_NOTCH>(k, xs, ys, count, filter.s1, filter.s2);
			break;
		default:
			svfSerial<FILTER_PEAK>(k, xs, ys, count, filter.s1, filter.s2);
			break;
		}
	}
#else
	for (int32_t i = 0; i < count; i++) {
		const float x = softClipTwo((buf[i] / static_cast<float>(0x7fff)) * filter.drive);
		const float y1 = (f1 * x + filter.s2 + fg0 * filter.s1) / (f1 + 1);
		const float cs1 = softClipTwo(filter.s1);
		const float xx = x - y1;
		const float y0 = (cs1 + f * xx) * g0;
		filter.s1 = cs1 + 2 * f * (xx - 2 * R * y0);
		filter.s2 = filter.s2 + 2 * f * y0;

		float y;
		switch (type) {
		case FILTER_LP:
			buf[i] = sat16(toInt32(fastTanh(y1) * 0x7fff));
			continue;
		case FILTER_HP:
			y = x - 2 * R * y0 - y1;
			break;
		case FILTER_BP:
			y = y0;
			break;
		case FILTER_UNITY_BP:
			y = 2 * R * y0;
			break;
		case FILTER_NOTCH:
			y = x - 2 * R * y0;
			break;
		default: { // FILTER_PEAK
			const float h = x - 2 * R * y0 - y1;
			y = y1 - h;
			break;
		}
		}
		buf[i] = sat16(toInt32(y * kFilterGain));
	}
#endif
#ifdef ELIXIR_NEON
	int32_t i = 0;
	if (type == FILTER_LP) {
		auto tanh4 = [](float32x4_t v) {
			const float32x4_t t = vmulq_f32(vmulq_n_f32(v, 4.15f), recip4(vmlaq_f32(vdupq_n_f32(4.29f), v, v)));
			float32x4_t out = vbslq_f32(vcgtq_f32(v, vdupq_n_f32(1.95f)), vdupq_n_f32(1.f), t);
			out = vbslq_f32(vcltq_f32(v, vdupq_n_f32(-1.95f)), vdupq_n_f32(-1.f), out);
			return vqmovn_s32(vcvtq_s32_f32(vmulq_n_f32(out, 0x7fff)));
		};
		for (; i + 8 <= count; i += 8) { // two groups at once (see distortionShapes)
			const float32x4_t va = vld1q_f32(ys + i);
			const float32x4_t vb = vld1q_f32(ys + i + 4);
			const int16x4_t a = tanh4(va);
			const int16x4_t b = tanh4(vb);
			vst1q_s16(buf + i, vcombine_s16(a, b));
		}
		for (; i + 4 <= count; i += 4) {
			const float32x4_t v = vld1q_f32(ys + i);
			const float32x4_t t = vmulq_f32(vmulq_n_f32(v, 4.15f), recip4(vmlaq_f32(vdupq_n_f32(4.29f), v, v)));
			float32x4_t out = vbslq_f32(vcgtq_f32(v, vdupq_n_f32(1.95f)), vdupq_n_f32(1.f), t);
			out = vbslq_f32(vcltq_f32(v, vdupq_n_f32(-1.95f)), vdupq_n_f32(-1.f), out);
			vst1_s16(buf + i, vqmovn_s32(vcvtq_s32_f32(vmulq_n_f32(out, 0x7fff))));
		}
		for (; i < count; i++) {
			const float v = ys[i];
			const float t = v < -1.95f ? -1.f : v > 1.95f ? 1.f : fastDiv(4.15f * v, 4.29f + v * v);
			buf[i] = sat16(toInt32(t * 0x7fff));
		}
	}
	else {
		for (; i + 4 <= count; i += 4) {
			vst1_s16(buf + i, vqmovn_s32(vcvtq_s32_f32(vld1q_f32(ys + i))));
		}
		for (; i < count; i++) {
			buf[i] = sat16(toInt32(ys[i]));
		}
	}
#endif
}

} // namespace deluge::dsp::elixir
