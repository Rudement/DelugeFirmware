/*
 * Elixir Drums: the LXR-02's FX bus, ported from the LXR firmware (FxBus.c, FX/Distortion.c, FX/Ringmod.c,
 * FX/Compressor.c, FX/Delay.c, 1PoleLp.c).
 *
 * Portions Copyright (C) 2012-2026 Erica Synths (LXR firmware, GPL-3.0-only, with the additional
 * terms in NOTICE-LXR.md). Deluge integration Copyright (C) 2026 the Deluge community.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * What changed for the Deluge: the bus is a class (one per Elixir kit) instead of a global; the
 * delay's memory is allocated when the delay is first used; it always runs stereo; the output
 * routing is the kit's. The arithmetic is the LXR's, step for step -- its float/double mix, its
 * half-float delay memory and its 16-bit wrap-arounds included -- so it sounds the same.
 */

#include "dsp/elixir/elixir_fx.h"
#include "dsp/elixir/elixir_voice.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>

#ifndef ELIXIR_TEST_HOOKS
#include "memory/memory_allocator_interface.h"
#endif

#ifndef ELIXIR_SAMPLE_RATE
#define ELIXIR_SAMPLE_RATE 44100.0f
#endif

namespace deluge::dsp::elixir {

namespace {

constexpr float kFs = ELIXIR_SAMPLE_RATE; // REAL_FS

// ---- the LXR's conversions and saturating ops (see elixir_voice.cpp) ----
#if defined(__arm__) && defined(__ARM_FP)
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
#else
inline int32_t toInt32(double x) {
	if (std::isnan(x)) {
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
inline int32_t toInt32(float x) {
	return toInt32(static_cast<double>(x));
}
#endif
/// `int16_t y = <float or double>`: truncate, saturate to int32, keep the low 16 bits.
template <typename F>
inline int16_t toI16(F x) {
	return static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint32_t>(toInt32(x))));
}
inline int32_t ssat16(int32_t x) {
	return x < -32768 ? -32768 : (x > 32767 ? 32767 : x);
}
/// __SSAT(<float or double>, 16): the argument converts to int32 first.
template <typename F>
inline int32_t ssat16f(F x) {
	return ssat16(toInt32(x));
}
/// The low 16 bits of an int32 (what __PKHBT keeps of each half).
inline int16_t low16(int32_t x) {
	return static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint32_t>(x)));
}
inline int16_t qadd16(int16_t a, int16_t b) {
	return static_cast<int16_t>(ssat16(static_cast<int32_t>(a) + b));
}
/// `*stereoOut = __QADD16(*stereoOut, __PKHBT(l, r, 16))` for one frame.
inline void addFrame(int16_t* out, int32_t l, int32_t r) {
	out[0] = qadd16(out[0], low16(l));
	out[1] = qadd16(out[1], low16(r));
}

// ---- IEEE half floats (the LXR's __fp16 delay memory; round to nearest even, as its FPU does) ----
inline uint16_t toHalf(float f) {
	const uint32_t x = std::bit_cast<uint32_t>(f);
	const uint32_t sign = (x >> 16) & 0x8000u;
	const int32_t exp = static_cast<int32_t>((x >> 23) & 0xFF) - 127 + 15;
	uint32_t mant = x & 0x7FFFFFu;
	if (((x >> 23) & 0xFF) == 0xFF) {
		return static_cast<uint16_t>(sign | 0x7C00u | (mant ? 0x200u : 0));
	}
	if (exp >= 31) {
		return static_cast<uint16_t>(sign | 0x7C00u);
	}
	if (exp <= 0) {
		if (exp < -10) {
			return static_cast<uint16_t>(sign);
		}
		mant |= 0x800000u;
		const uint32_t shift = static_cast<uint32_t>(14 - exp);
		uint32_t h = mant >> shift;
		const uint32_t rem = mant & ((1u << shift) - 1);
		const uint32_t half = 1u << (shift - 1);
		if (rem > half || (rem == half && (h & 1))) {
			h++;
		}
		return static_cast<uint16_t>(sign | h);
	}
	uint32_t h = (static_cast<uint32_t>(exp) << 10) | (mant >> 13);
	const uint32_t rem = mant & 0x1FFFu;
	if (rem > 0x1000u || (rem == 0x1000u && (h & 1))) {
		h++; // may carry into the exponent, which is right
	}
	return static_cast<uint16_t>(sign | h);
}
inline float fromHalf(uint16_t h) {
	const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
	const uint32_t exp = (h >> 10) & 0x1Fu;
	uint32_t mant = h & 0x3FFu;
	if (exp == 0) {
		if (mant == 0) {
			return std::bit_cast<float>(sign);
		}
		int32_t e = -1;
		do {
			e++;
			mant <<= 1;
		} while (!(mant & 0x400u));
		mant &= 0x3FFu;
		return std::bit_cast<float>(sign | (static_cast<uint32_t>(127 - 15 - e) << 23) | (mant << 13));
	}
	if (exp == 31) {
		return std::bit_cast<float>(sign | 0x7F800000u | (mant << 13));
	}
	return std::bit_cast<float>(sign | ((exp + 127 - 15) << 23) | (mant << 13));
}

// ---- 1PoleLp.c ----
inline float calcOnePole(FxBus::OnePole& f, double input) {
	f.b = std::fma(static_cast<float>(f.r), static_cast<float>(input - f.b), static_cast<float>(f.b)); // fmaf
	return static_cast<float>(f.b);
}

// ---- Distortion.c ----
#include "dsp/elixir/elixir_fx_tables.inc"

inline float clampF(float d, float mn, float mx) {
	const float t = d < mn ? mn : d;
	return t > mx ? mx : t;
}
inline float fnms(float a, float b, float c) {
	return c - a * b;
}
inline float lerpFma(float a, float b, float t) {
	return static_cast<float>(
	    std::fma(static_cast<double>(t), static_cast<double>(b), static_cast<double>(fnms(t, a, a))));
}
inline float diode(float in) {
	in = clampF(in, -1.f, 1.f);
	const auto index = static_cast<float>((in + 1.f) * 128.); // float index = (in+1.f) * 128.;
	// Review ELX-4: at exactly +1.0 the index is 256 and itg + 1 read one past the 257-entry table. Capping at 255
	// gives the same output (frac becomes 1.0, so the result is kDiodeTable[256]).
	const auto itg = std::min<uint16_t>(static_cast<uint16_t>(static_cast<int16_t>(index)), 255);
	const float frac = index - itg;
	return lerpFma(kDiodeTable[itg], kDiodeTable[itg + 1], frac);
}
inline float foldback(float in, float threshold) {
	if (in > threshold || in < -threshold) {
		in = static_cast<float>(
		    std::fabs(std::fabs(std::fmod(static_cast<double>(in - threshold), static_cast<double>(threshold * 4)))
		              - static_cast<double>(threshold * 2))
		    - static_cast<double>(threshold));
	}
	return in;
}

// ---- Compressor.c ----
constexpr double kDcOffset = 1.0E-25;
inline double lin2dB(double lin) {
	return std::log(static_cast<float>(lin)) * 8.6858896380650365530225783783321; // logf(lin) * LOG_2_DB
}
inline double dB2lin(double dB) {
	return std::exp(static_cast<float>(dB * 0.11512925464970228420089957273422)); // expf
}

// ---- Delay.c ----
inline float interpolateF(float a, float b, float x) {
	return a * (1 - x) + b * x;
}
const float kLowMin = static_cast<float>(0.0006 * kFs);
const float kLowMax = static_cast<float>(0.02 * kFs);
const float kHiMin = static_cast<float>(0.02 * kFs);
constexpr float kHiMax = kFxDelaySize;

} // namespace

FxBus::FxBus() = default;

FxBus::~FxBus() {
	if (ringOsc_ != nullptr) {
		static_cast<Voice*>(ringOsc_)->~Voice();
#ifdef ELIXIR_TEST_HOOKS
		std::free(ringOsc_);
#else
		delugeDealloc(ringOsc_);
#endif
	}
	if (delayMem_ != nullptr) {
#ifdef ELIXIR_TEST_HOOKS
		std::free(delayMem_);
#else
		delugeDealloc(delayMem_);
#endif
	}
}

// FxBus_updateParameter: the four shared parameters go to whichever effect is selected.
void FxBus::updateParameters() {
	switch (type_) {
	case FxSettings::DISTORTION:
		dist_.drive = param_[0];
		dist_.p1 = param_[1];
		dist_.p2 = param_[2];
		dist_.p3 = param_[3];
		break;
	case FxSettings::RING_MOD:
		ringFreq_ = param_[0];
		if (ringOsc_ != nullptr) {
			auto& osc = *reinterpret_cast<Voice::Osc*>(static_cast<char*>(ringOsc_) + sizeof(Voice));
			osc.freq = param_[0] * 880.f;
			Voice::setOscFreq(osc);
		}
		break;
	case FxSettings::COMPRESSOR:
		comp_.attack = 0.03f + param_[0] * 100.f;
		comp_.attack = static_cast<float>(std::exp(-1000.0 / (comp_.attack * kFs)));
		comp_.release = 25 + param_[1] * 175.f;
		comp_.release = static_cast<float>(std::exp(-1000.0 / (comp_.release * kFs)));
		comp_.tresh = -96 + param_[2] * 96;
		comp_.makeup = 1.f + param_[3] * 2;
		break;
	case FxSettings::DELAY:
		delay_.range = param_[1]; // Delay_setRange ...
		setDelayTime(delay_.delayTime);
		setDelayTime(param_[0]);                                    // Delay_setDelayTime
		delay_.tone.r = static_cast<double>(param_[2] * param_[2]); // Delay_setFilter
		delay_.tone2.r = static_cast<double>(param_[2] * param_[2]);
		delay_.feedback = param_[3];
		break;
	default:
		break;
	}
}

namespace {
constexpr int32_t kTypeSwitchFade = 256; ///< delay type switch: samples each way, ~6 ms
} // namespace

void FxBus::apply(const FxSettings& s) {
	if (appliedAny_ && s == applied_) {
		return;
	}
	const FxSettings old = applied_;
	const bool all = !appliedAny_;
	appliedAny_ = true;
	applied_ = s;

	// What each parameter does when it arrives, in the LXR's parameter order (MidiParser.c).
	if (all || s.type != old.type) {
		type_ = s.type < FxSettings::kNumTypes ? s.type : FxSettings::OFF;
		if (type_ == FxSettings::DELAY && delayMem_ == nullptr) {
			const uint32_t bytes = (kFxDelaySize + 1) * sizeof(uint16_t);
#ifdef ELIXIR_TEST_HOOKS
			delayMem_ = static_cast<uint16_t*>(std::malloc(bytes));
#else
			delayMem_ = static_cast<uint16_t*>(allocLowSpeed(bytes));
#endif
			if (delayMem_ != nullptr) {
				std::memset(delayMem_, 0, bytes);
			}
		}
		if (type_ == FxSettings::RING_MOD && ringOsc_ == nullptr) {
			// An Elixir voice to borrow the LXR oscillator from, with the ring mod's own Osc after it.
			const uint32_t bytes = sizeof(Voice) + sizeof(Voice::Osc);
#ifdef ELIXIR_TEST_HOOKS
			void* mem = std::malloc(bytes);
#else
			void* mem = allocLowSpeed(bytes);
#endif
			if (mem != nullptr) {
				new (mem) Voice();
				auto* osc = new (static_cast<char*>(mem) + sizeof(Voice)) Voice::Osc();
				// Ringmod_init
				osc->freq = 100;
				osc->waveform = WAVE_SQUARE;
				osc->fmMod = 0;
				osc->pitchMod = 1.0f;
				Voice::setOscFreq(*osc);
				ringOsc_ = mem;
			}
		}
		updateParameters();
	}
	if (all || s.amount != old.amount) {
		dryWet_ = s.amount / 100.f;
	}
	if (all || s.distType != old.distType) {
		dist_.type = s.distType;
	}
	for (int32_t i = 0; i < 4; i++) {
		if (all || s.p[i] != old.p[i]) {
			param_[i] = s.p[i] / 127.f;
			updateParameters();
		}
	}
	if (all || s.ratio != old.ratio) {
		static constexpr float kRatios[] = {1.0f, 0.5f, 1.f / 3.f, 0.25f, 1.f / 6.f, 0.125f};
		comp_.ratio = s.ratio < 6 ? kRatios[s.ratio] : 1.0f;
	}
	if (all || s.wave != old.wave) {
		if (ringOsc_ != nullptr) {
			reinterpret_cast<Voice::Osc*>(static_cast<char*>(ringOsc_) + sizeof(Voice))->waveform =
			    s.wave; // Ringmod_setWave
		}
	}
	if (all || s.delayType != old.delayType) {
		auto& d = delay_;
		const bool running = !all && type_ == FxSettings::DELAY && delayMem_ != nullptr;
		// While the delay runs, a type switch clicked (George, Dec 11, switching quickly): Normal <-> Ping-pong/Bounce
		// changes how the buffer is read, so the output jumped mid-wave, and every switch left a seam in the buffer
		// (new feedback wiring, or cleared memory refilled mid-wave) that clicked again one delay later when it came
		// round. So: fade out on the old type, switch (clearing the memory if its layout changes), fade back in - and
		// fade what is written into the buffer as well as what is heard, so the seam is a smooth dip, not a step.
		// A change arriving mid-fade just retargets it.
		if (running) {
			if (d.switchDir == 0) {
				d.switchPos = kTypeSwitchFade; // start the fade from full level
			}
			d.pendingType = s.delayType;
			d.switchDir = -1;
		}
		else {
			// Review ELX-3: a fade still pending from before the delay stopped would otherwise resume when Delay comes
			// back and switch to that older type. Clear it: the type picked now is the one that plays.
			d.switchDir = 0;
			d.switchPos = kTypeSwitchFade;
			d.pendingType = s.delayType;
			switchDelayTypeNow(s.delayType);
		}
	}
}

// Takes effect at once: kit load, a type picked while the delay isn't running, Ping-pong <-> Bounce, and the bottom
// of a fade-out in process().
void FxBus::switchDelayTypeNow(uint8_t newType) {
	{
		delay_.type = newType;
		// Normal mode runs its positions over the whole buffer (mask kFxDelaySize); ping-pong over half of it (mask
		// kFxDelaySize >> 1), writing the left channel at halfsize + write. Switching Normal -> Ping-pong left write
		// and the read positions anywhere up to 32767, so ping-pong wrote delayMem_[halfsize + write] up to 32 KB past
		// the end of the buffer (heap corruption, freeze later; review 11.2). The same happened at kit load with a
		// ping-pong delay: setDelayTime() above ran while the type was still Normal. Bring every position into the
		// new mode's range, then re-aim the read position for the new mode's time range.
		const uint32_t mask = delay_.type == 0 ? kFxDelaySize : (kFxDelaySize >> 1);
		delay_.write &= mask;
		delay_.oldRead &= mask;
		delay_.newRead &= mask;
		if (type_ == FxSettings::DELAY) {
			setDelayTime(delay_.delayTime);
		}
	}
}

float FxBus::nextTypeSwitchGain() {
	auto& d = delay_;
	if (d.switchDir == 0) {
		return 1.f;
	}
	const float g = static_cast<float>(d.switchPos) * (1.f / kTypeSwitchFade);
	if (d.switchDir < 0) {
		if (d.switchPos > 0) {
			d.switchPos--;
		}
	}
	else if (++d.switchPos >= kTypeSwitchFade) {
		d.switchPos = kTypeSwitchFade;
		d.switchDir = 0;
	}
	return g;
}

void FxBus::runDelay(const int16_t* in, int16_t* out, int32_t frames) {
	if (delay_.type == 0) {
		processDelay(in, out, frames);
	}
	else {
		processDelayPingPong(in, out, frames, delay_.type == 2);
	}
}

void FxBus::modulate(int32_t index, float value) {
	if (index < 0 || index > 3 || param_[index] == value) {
		return;
	}
	param_[index] = value; // FxBus_setParameter
	updateParameters();
}

void FxBus::process(const int16_t* in, int16_t* out, int32_t frames) {
	switch (type_) {
	case FxSettings::DISTORTION:
		processDistortion(in, out, frames);
		return;
	case FxSettings::RING_MOD:
		if (ringOsc_ != nullptr) {
			processRingMod(in, out, frames);
			return;
		}
		break;
	case FxSettings::COMPRESSOR:
		processCompressor(in, out, frames);
		return;
	case FxSettings::DELAY:
		if (delayMem_ != nullptr) {
			auto& d = delay_;
			int32_t done = 0;
			while (done < frames) {
				if (d.switchDir < 0 && d.switchPos == 0) {
					// Faded out: switch. When the layout changes the old contents would play back through the new
					// one as misplaced fragments, so clear them (silent now anyway); the echoes restart from here.
					const bool layoutChanges = (d.pendingType == 0) != (d.type == 0);
					if (d.pendingType != d.type) {
						if (layoutChanges) {
							std::memset(delayMem_, 0, (kFxDelaySize + 1) * sizeof(uint16_t));
						}
						switchDelayTypeNow(d.pendingType);
					}
					d.switchDir = 1;
				}
				int32_t n = frames - done;
				if (d.switchDir < 0) {
					n = std::min(n, d.switchPos); // stop exactly at the bottom of the fade
				}
				runDelay(in + 2 * done, out + 2 * done, n);
				done += n;
			}
			return;
		}
		break;
	default:
		break;
	}
	// FX_OFF (or no memory for the effect): the voices go straight through.
	for (int32_t i = 0; i < frames; i++) {
		addFrame(out + 2 * i, in[2 * i], in[2 * i + 1]);
	}
}

// ---- Distortion.c: Distortion_process (stereo) ----
void FxBus::processDistortion(const int16_t* in, int16_t* out, int32_t frames) {
	auto& d = dist_;
	const float dryWet = dryWet_;
	if (d.type == 0) { // tube
		const double coff = 0.06537948995454451662 + d.p2 * 0.92410701734426630737;
		const auto outputModifier = static_cast<float>((1.0 + 0.55 * d.p1) + 0.55 * d.p1);
		for (int32_t i = 0; i < frames; i++) {
			const int16_t a = in[2 * i];
			const int16_t b = in[2 * i + 1];
			const int32_t input1 = toInt32(a * (1.f + d.drive * 4));
			const int32_t input2 = toInt32(b * (1.f + d.drive * 4));
			const auto itg1 = static_cast<uint8_t>((ssat16(input1) >> 9) + 64);
			const auto itg2 = static_cast<uint8_t>((ssat16(input2) >> 9) + 64);
			const float frac1 = (input1 & 0b111111111) / 512.f;
			const float frac2 = (input2 & 0b111111111) / 512.f;
			double val1 = kTubeTable[itg1] + (kTubeTable[itg1 + 1] - kTubeTable[itg1]) * frac1;
			double val2 = kTubeTable[itg2] + (kTubeTable[itg2 + 1] - kTubeTable[itg2]) * frac2;
			d.lp3[0] += coff * (val1 - d.lp3[0]);
			d.lp3[1] += coff * (val2 - d.lp3[1]);
			val1 = d.lp3[0] * outputModifier * d.p3;
			val2 = d.lp3[1] * outputModifier * d.p3;
			const auto wet = static_cast<int16_t>(ssat16(toInt32(val1 * 32768.0f)));
			const auto wet2 = static_cast<int16_t>(ssat16(toInt32(val2 * 32768.0f)));
			addFrame(out + 2 * i, a + ssat16f((wet - a) * dryWet), b + ssat16f((wet2 - b) * dryWet));
		}
	}
	else if (d.type == 1) { // fold
		const double coff = 0.06537948995454451662 + d.p2 * 0.92410701734426630737;
		for (int32_t i = 0; i < frames; i++) {
			const int16_t a = in[2 * i];
			const int16_t b = in[2 * i + 1];
			const float input1 = a / 32768.f;
			const float input2 = b / 32768.f;
			float val1 = input1 * (1.f + d.drive * 4.f) + d.p1;
			float val2 = input2 * (1.f + d.drive * 4.f) + d.p1;
			d.lp3[0] += coff * (val1 - d.lp3[0]);
			d.lp3[1] += coff * (val2 - d.lp3[1]);
			val1 = foldback(static_cast<float>(d.lp3[0]), 1.f) * d.p3;
			val2 = foldback(static_cast<float>(d.lp3[1]), 1.f) * d.p3;
			const auto wet = static_cast<int16_t>(ssat16(toInt32(val1 * 32768.0f)));
			const auto wet2 = static_cast<int16_t>(ssat16(toInt32(val2 * 32768.0f)));
			addFrame(out + 2 * i, a + ssat16f((wet - a) * dryWet), b + ssat16f((wet2 - b) * dryWet));
		}
	}
	else { // rat
		const double coff = 0.06537948995454451662 + d.p2 * 0.92410701734426630737;
		const double gain = 1 + d.drive * 2304;
		constexpr double kSlew = 6.79655641141821477118;
		for (int32_t i = 0; i < frames; i++) {
			const int16_t a = in[2 * i];
			const int16_t b = in[2 * i + 1];
			double s[2] = {a / 32768., b / 32768.};
			for (int32_t c = 0; c < 2; c++) {
				s[c] += d.lastOut[c] * d.p1 * 0.125;
				d.hp1[c] += 0.64116641920131193922 * (s[c] - d.hp1[c]);
				s[c] = s[c] - d.hp1[c];
				d.lp1[c] += (1. - 0.1025353241628911807) * (s[c] - d.lp1[c]);
				s[c] = d.lp1[c];
				d.hp3[c] += (1. - 0.99149556438154282898) * (s[c] - d.hp3[c]);
				s[c] = s[c] - d.hp3[c];
				d.lp2[c] += (1. - 0.93130041642945205043) * (s[c] - d.lp2[c]);
				s[c] = d.lp2[c];
				s[c] *= gain;
				double diff = s[c] - d.slew[c];
				const double sign = diff > 0 ? 1. : -1.;
				if (std::fabs(diff) > kSlew) {
					diff = kSlew * sign;
				}
				d.slew[c] += diff;
				if (d.slew[c] > 4.2) {
					d.slew[c] = 4.2;
				}
				else if (d.slew[c] < -4.2) {
					d.slew[c] = -4.2;
				}
				s[c] = diode(static_cast<float>(d.slew[c]));
				d.lp3[c] += coff * (s[c] - d.lp3[c]);
				d.lastOut[c] = d.lp3[c] * d.p3;
			}
			const auto wet = static_cast<int16_t>(ssat16(toInt32(d.lastOut[0] * 32768.0f)));
			const auto wet2 = static_cast<int16_t>(ssat16(toInt32(d.lastOut[1] * 32768.0f)));
			addFrame(out + 2 * i, a + ssat16f((wet - a) * dryWet), b + ssat16f((wet2 - b) * dryWet));
		}
	}
}

// ---- Ringmod.c: Ringmod_process (stereo) ----
void FxBus::processRingMod(const int16_t* in, int16_t* out, int32_t frames) {
	auto* voice = static_cast<Voice*>(ringOsc_);
	auto& osc = *reinterpret_cast<Voice::Osc*>(static_cast<char*>(ringOsc_) + sizeof(Voice));
	int16_t buf[Voice::kControlBlock];
	int32_t done = 0;
	while (done < frames) {
		const int32_t n = std::min<int32_t>(Voice::kControlBlock, frames - done);
		voice->renderOsc(osc, buf, n, 1.f, 0.3f);
		for (int32_t i = 0; i < n; i++) {
			const int16_t a = in[2 * (done + i)];
			const int16_t b = in[2 * (done + i) + 1];
			const auto wet = static_cast<int16_t>((static_cast<int32_t>(a) * buf[i]) >> 16);
			const auto wet2 = static_cast<int16_t>((static_cast<int32_t>(b) * buf[i]) >> 16);
			addFrame(out + 2 * (done + i), a + ssat16f((wet - a) * dryWet_), b + ssat16f((wet2 - b) * dryWet_));
		}
		done += n;
	}
}

// ---- Compressor.c: Compressor_process (stereo) ----
void FxBus::processCompressor(const int16_t* in, int16_t* out, int32_t frames) {
	auto& c = comp_;
	for (int32_t i = 0; i < frames; i++) {
		const int16_t a = in[2 * i];
		const int16_t b = in[2 * i + 1];
		const auto x = static_cast<float>(0.5 * (a / 32768.f) + 0.5 * (b / 32768.f));
		double peak = std::fabs(static_cast<double>(x));
		peak += kDcOffset;
		const double peakdB = lin2dB(peak);
		double overdB = peakdB - c.tresh;
		if (overdB < 0.0) {
			overdB = 0.0;
		}
		const double coeff = overdB > c.env ? c.attack : c.release;
		c.env = overdB + coeff * (c.env - overdB);
		double gr = c.env * (c.ratio - 1.0);
		gr = dB2lin(gr);
		const auto left = static_cast<int16_t>(ssat16f(a * gr * c.makeup));
		const auto right = static_cast<int16_t>(ssat16f(b * gr * c.makeup));
		addFrame(out + 2 * i, a + ssat16f((left - a) * dryWet_), b + ssat16f((right - b) * dryWet_));
	}
}

// ---- Delay.c ----
float FxBus::calcDelayTime(float timeCv) const {
	if (delay_.type == 0) {
		const float mn = interpolateF(kLowMin, kHiMin, delay_.range);
		const float mx = interpolateF(kLowMax, kHiMax, delay_.range);
		return interpolateF(mn, mx, timeCv);
	}
	const float mn = interpolateF(kLowMin, kHiMin, delay_.range);
	const float mx = interpolateF(kLowMax, kHiMax * 0.48f, delay_.range);
	return interpolateF(mn, mx, timeCv);
}

void FxBus::setDelayTime(float t) {
	auto& d = delay_;
	if (d.interpValue <= 0) {
		d.delayTime = t;
		const float offset = calcDelayTime(d.delayTime * d.range);
		const auto offItg = static_cast<uint32_t>(offset);
		d.fracReadNew = offset - offItg;
		d.newRead = d.write - 1 - offItg;
		d.newRead &= d.type == 0 ? kFxDelaySize : (kFxDelaySize >> 1);
		d.interpValue = 1.f;
		const float fadeInSamps = kFs * 0.01f;
		d.interpStep = 1.0f / fadeInSamps;
	}
	else {
		d.pendingDelayTime = t;
		d.timePending = 1;
	}
}

void FxBus::delayRead(uint8_t which) {
	auto& d = delay_;
	const uint16_t* buf = delayMem_;
	uint32_t& rd = which == 0 ? d.oldRead : d.newRead;
	const float frac = which == 0 ? d.fracReadOld : d.fracReadNew;
	const uint32_t pos2 = (rd + 1) & kFxDelaySize;
	d.tmp[which] = toI16(interpolateF(fromHalf(buf[rd]), fromHalf(buf[pos2]), frac) * 32767.f);
	rd = (rd + 1) & kFxDelaySize;
}

// Ping-pong / Bounce split the buffer in two: positions run 0..halfsize (0x3FFF, 16384 slots) in each half. The
// first half is delayMem_[0..16383]; the second half must start at 16384 (kSecondHalf). The LXR code put it at
// halfsize (16383), so slot 16383 was the last of one half and the first of the other: once per buffer lap one side
// played a sample the other side had written, a click several times a second on Ping-pong (panned) and Bounce
// (George, Dec 11: "crackle on the right on bounce and ping pong only").
constexpr uint32_t kSecondHalf = (kFxDelaySize >> 1) + 1;
static_assert(kSecondHalf + (kFxDelaySize >> 1) == kFxDelaySize, "second half must end at the buffer's last slot");

void FxBus::delayReadPingPong(uint8_t which) {
	auto& d = delay_;
	const uint16_t* buf = delayMem_;
	constexpr uint32_t halfsize = kFxDelaySize >> 1;
	uint32_t& rd = which == 0 ? d.oldRead : d.newRead;
	const float frac = which == 0 ? d.fracReadOld : d.fracReadNew;
	const uint32_t pos2 = (rd + 1) & halfsize;
	d.tmp[which] = toI16(interpolateF(fromHalf(buf[rd]), fromHalf(buf[pos2]), frac) * 32767.f);
	d.tmp2[which] =
	    toI16(interpolateF(fromHalf(buf[kSecondHalf + rd]), fromHalf(buf[kSecondHalf + pos2]), frac) * 32767.f);
	rd = (rd + 1) & halfsize;
}

void FxBus::processDelay(const int16_t* in, int16_t* out, int32_t frames) {
	auto& d = delay_;
	for (int32_t i = 0; i < frames; i++) {
		const int16_t a = in[2 * i];
		const int16_t b = in[2 * i + 1];
		int16_t o;
		if (d.interpValue <= 0.f) {
			delayRead(0);
			o = d.tmp[0];
			if (d.timePending) {
				d.timePending = 0;
				setDelayTime(d.pendingDelayTime);
			}
		}
		else {
			delayRead(0);
			delayRead(1);
			o = toI16(d.tmp[0] * d.interpValue + d.tmp[1] * (1.0 - d.interpValue));
			d.interpValue -= d.interpStep;
			if (d.interpValue <= 0.0) {
				d.oldRead = d.newRead;
				d.fracReadOld = d.fracReadNew;
			}
		}
		o = toI16(calcOnePole(d.tone, o));
		const float switchGain = nextTypeSwitchGain();
		const int16_t itg = qadd16(qadd16(a, b), toI16(o * d.feedback));
		float val = itg / 32767.f * switchGain;
		if (val > 1.f) {
			val = 1.f;
		}
		else if (val < -1.f) {
			val = -1.f;
		}
		delayMem_[d.write++] = toHalf(val);
		d.write &= kFxDelaySize;
		// a + (o*g - a)*dryWet = a*(1 - dryWet) + o*g*dryWet: only the echo fades during a type switch, the dry
		// part stays where Amount puts it. Fading dryWet itself brought the dry back up to full for the fade - about
		// +14 dB at Amount 80 for ~12 ms, a blip at every switch (George, Dec 11: click on fast switching).
		addFrame(out + 2 * i, ssat16(a + ssat16f((o * switchGain - a) * dryWet_)),
		         ssat16(b + ssat16f((o * switchGain - b) * dryWet_)));
	}
}

// bounce (delay type 2, Rudement's own, not on the LXR): the LXR's ping-pong feeds each input side into its own
// half, so a centred sound comes back identical on both sides at every repeat and nothing audibly bounces. Bounce
// feeds the input, summed to mono, into the half the right output reads only; the other half gets only the
// cross-fed echo. Repeats then go right, left, right... whatever the source's pan. Positions, time range and the
// buffer layout are exactly ping-pong's.
//
// Levels: the echoes come in equal pairs, right then left at the same level, each pair quieter than the last. With
// feedback on both crossings (as ping-pong has) every left echo was `feedback` times the right one before it, so the
// whole left side sat that far below the right - about half at mid feedback (George, Dec 11). So the right-to-left
// crossing is at unity and the left-to-right crossing carries feedback squared: one round trip still loses
// feedback^2, as it does in ping-pong, so the tail lasts as long for the same Feedback setting.
void FxBus::processDelayPingPong(const int16_t* in, int16_t* out, int32_t frames, bool bounce) {
	auto& d = delay_;
	constexpr uint32_t halfsize = kFxDelaySize >> 1;
	for (int32_t i = 0; i < frames; i++) {
		const int16_t a = in[2 * i];
		const int16_t b = in[2 * i + 1];
		int16_t oL;
		int16_t oR;
		if (d.interpValue <= 0.f) {
			delayReadPingPong(0);
			oL = d.tmp[0];
			oR = d.tmp2[0];
			if (d.timePending) {
				d.timePending = 0;
				setDelayTime(d.pendingDelayTime);
			}
		}
		else {
			delayReadPingPong(0);
			delayReadPingPong(1);
			oL = toI16(d.tmp[0] * d.interpValue + d.tmp[1] * (1.0 - d.interpValue));
			oR = toI16(d.tmp2[0] * d.interpValue + d.tmp2[1] * (1.0 - d.interpValue));
			d.interpValue -= d.interpStep;
			if (d.interpValue <= 0.0) {
				d.oldRead = d.newRead;
				d.fracReadOld = d.fracReadNew;
			}
		}
		oL = toI16(calcOnePole(d.tone, oL));
		oR = toI16(calcOnePole(d.tone2, oR));
		const float switchGain = nextTypeSwitchGain();
		int16_t itg = qadd16(bounce ? qadd16(a, b) : a, toI16(oL * (bounce ? d.feedback * d.feedback : d.feedback)));
		float val = itg / 32767.f * switchGain;
		val = val > 1.f ? 1.f : (val < -1.f ? -1.f : val);
		delayMem_[kSecondHalf + d.write] = toHalf(val);
		itg = qadd16(bounce ? int16_t{0} : b, bounce ? oR : toI16(oR * d.feedback));
		val = itg / 32767.f * switchGain;
		val = val > 1.f ? 1.f : (val < -1.f ? -1.f : val);
		delayMem_[d.write++] = toHalf(val);
		d.write &= halfsize;
		// Only the echo fades during a type switch; the dry part stays put (see processDelay).
		addFrame(out + 2 * i, ssat16(a + ssat16f((oL * switchGain - a) * dryWet_)),
		         ssat16(b + ssat16f((oR * switchGain - b) * dryWet_)));
	}
}

} // namespace deluge::dsp::elixir
