/*
 * Elixir Drums: the LXR-02's FX bus (distortion, ring mod, compressor, delay), ported from the LXR firmware.
 *
 * Portions Copyright (C) 2012-2026 Erica Synths (LXR firmware, GPL-3.0-only, with the additional
 * terms in NOTICE-LXR.md). Deluge integration Copyright (C) 2026 the Deluge community.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * The LXR has one FX slot shared by the whole kit: each voice's output goes either straight out or
 * to the FX bus, which runs one effect and adds its result (mixed with the dry signal by Amount)
 * to the outputs. This is that slot, for one Elixir kit. The LXR's reverb is switched off in its
 * own firmware (USE_REVERB 0), so it is not here either.
 */

#pragma once

#include <cstdint>

namespace deluge::dsp::elixir {

/// The FX slot's settings, as the LXR kit stores them (its PAR_FX_* parameters).
struct FxSettings {
	enum Type : uint8_t { OFF = 0, DISTORTION, RING_MOD, COMPRESSOR, DELAY, kNumTypes };
	uint8_t type = OFF;
	uint8_t amount = 0;          ///< dry/wet, 0..100 (the LXR's FX amount)
	uint8_t p[4] = {0, 0, 0, 0}; ///< P1..P4, 0..127; what they mean depends on the type
	uint8_t distType = 0;        ///< 0 tube, 1 fold, 2 rat
	uint8_t ratio = 0;           ///< compressor ratio: 1, 2, 3, 4, 6, 8 (:1)
	uint8_t wave = 3;            ///< ring mod carrier: sine, triangle, saw, square, noise, PWM
	uint8_t delayType = 0;       ///< 0 normal (mono), 1 ping-pong (the LXR's), 2 bounce (Rudement: mono in, one side)

	bool operator==(const FxSettings&) const = default;

	/// Review ELX-2: values from a kit file or an imported .SND go through this, so the menu, the DSP and the E16
	/// feedback never see an out-of-range byte (a P value over 127 went to the E16 as a MIDI status byte).
	void sanitise() {
		if (type >= kNumTypes) {
			type = OFF;
		}
		if (amount > 100) {
			amount = 100;
		}
		for (uint8_t& v : p) {
			if (v > 127) {
				v = 127;
			}
		}
		if (distType > 2) {
			distType = 2;
		}
		if (ratio > 5) {
			ratio = 5;
		}
		if (wave > 5) {
			wave = 3;
		}
		if (delayType > 2) {
			delayType = 0;
		}
	}
};

constexpr int32_t kFxDelaySize = 0x7FFF; ///< FX_BUFFER_SIZE: the delay memory is kFxDelaySize + 1 half floats

class FxBus {
public:
	FxBus();
	~FxBus();
	FxBus(const FxBus&) = delete;
	FxBus& operator=(const FxBus&) = delete;

	/// Brings the bus to `s`, applying only what changed, in the LXR's parameter order (so a delay
	/// time change crossfades as it does there).
	void apply(const FxSettings& s);

	/// Sets P1..P4 (index 0..3) to `value` (0..1) the way a modulator does on the LXR (FxBus_setParameter),
	/// overriding the setting until apply() changes that P again or the next call. Does nothing if unchanged.
	void modulate(int32_t index, float value);

	/// `in`: the voices routed to the bus, interleaved stereo LXR-scale int16. Adds the bus's output
	/// (wet/dry mixed) into `out`, the same layout, saturating as the LXR does.
	void process(const int16_t* in, int16_t* out, int32_t frames);

	/// False if the delay's memory couldn't be allocated (the delay then passes the dry signal).
	[[nodiscard]] bool delayReady() const { return delayMem_ != nullptr; }

	// ---- the effects' state (public for the test harness) ----
	struct OnePole {
		double r = 0.01;
		double b = 0.0;
	};
	struct Distortion {
		uint8_t type = 0;
		float drive = 1.0f, p1 = 1.0f, p2 = 0.0f, p3 = 0.0f;
		double hp1[2] = {}, hp2[2] = {}, hp3[2] = {}, lp1[2] = {}, lp2[2] = {}, lp3[2] = {}, slew[2] = {};
		double lastOut[2] = {};
	};
	struct Compressor {
		float tresh = 3, attack = 0.1f, release = 300, ratio = 0, makeup = 1.0f;
		double env = 0.0;
	};
	struct Delay {
		uint32_t oldRead = 0, newRead = 0, write = kFxDelaySize / 20 - 10;
		float fracReadNew = 0, fracReadOld = 0;
		float interpValue = 0, interpStep = 0;
		int16_t tmp[2] = {}, tmp2[2] = {};
		float feedback = 0.7f, range = 0, delayTime = 0, pendingDelayTime = 0;
		uint8_t timePending = 0;
		OnePole tone, tone2;
		uint8_t type = 0;
		// Switching between Normal and Ping-pong/Bounce while the delay runs: fade the wet signal out over
		// kTypeSwitchFade samples on the old type, switch (clearing the memory, whose layout changes), fade back in.
		// switchDir: 0 none, -1 fading out, +1 fading in. switchPos: 0..kTypeSwitchFade, the gain in steps.
		int8_t switchDir = 0;
		uint8_t pendingType = 0;
		int32_t switchPos = 0;
	};

	Distortion dist_;
	Compressor comp_;
	Delay delay_;

private:
	void updateParameters();
	void setDelayTime(float t);
	float calcDelayTime(float timeCv) const;
	void delayRead(uint8_t which);
	void delayReadPingPong(uint8_t which);
	void processDistortion(const int16_t* in, int16_t* out, int32_t frames);
	void processRingMod(const int16_t* in, int16_t* out, int32_t frames);
	void processCompressor(const int16_t* in, int16_t* out, int32_t frames);
	void processDelay(const int16_t* in, int16_t* out, int32_t frames);
	void processDelayPingPong(const int16_t* in, int16_t* out, int32_t frames, bool bounce);
	void runDelay(const int16_t* in, int16_t* out, int32_t frames);
	void switchDelayTypeNow(uint8_t newType);
	float nextTypeSwitchGain();

	FxSettings applied_;
	bool appliedAny_ = false;
	uint8_t type_ = FxSettings::OFF;
	float dryWet_ = 0;
	float param_[4] = {0, 0, 0, 0};
	uint16_t* delayMem_ = nullptr; ///< kFxDelaySize + 1 IEEE half floats
	void* ringOsc_ = nullptr;      ///< the ring mod's carrier (an Elixir voice used as an oscillator)
	float ringFreq_ = 0.5f;
};

} // namespace deluge::dsp::elixir
