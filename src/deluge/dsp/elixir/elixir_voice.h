// Elixir Drums: the LXR-02's four drum voices as one self-contained, per-note object.
//
// A port of the voice code in the Erica Synths LXR-02 firmware
// (github.com/erica-synths/lxr-desktop-app, Core/Src/Soundengine/DSPAudio: DrumVoice.c, Snare.c,
// CymbalVoice.c, HiHat.c, Oscillator.c, ResonantFilter.c, SlopeEg2.c, Decay.c, snapEg.c,
// transientGenerator.c, distortion.c and the value mappings in MIDI/MidiParser.c).
//
// Copyright (C) 2012-2026 Erica Synths
// Copyright (C) 2026 Rudement (the port: per-instance state, Deluge pitch, block handling)
// SPDX-License-Identifier: GPL-3.0-only
//
// Licensed under the GNU General Public License version 3, with the additional permission and
// terms in dsp/elixir/NOTICE-LXR.md. This is custom firmware based on the LXR-02 sound engine;
// it is not made, approved or supported by Erica Synths.
//
// WHAT CHANGED IN THE PORT, AND WHAT DID NOT
//
// The arithmetic is the LXR's, step for step, including its quirks, because they are part of how
// it sounds: the FM index is cast to an unsigned integer (so on ARM only the positive half of the
// modulator moves the carrier), the 16-bit voice buffers wrap where the LXR's would, the amp
// envelope of the snare/cymbal/hat steps once per 64-sample block, and low notes use the LXR's
// octave-4 band-limited table. Those casts are written out explicitly below so this file gives the
// same numbers on the Deluge's Cortex-A9 and in a native test build.
//
// What changed:
//  - Every voice is an instance. The LXR has six voices in global arrays; a Deluge kit can have as
//    many Elixir rows as it likes, and every note gets its own Voice.
//  - Pitch comes from the Deluge (note, transpose, cents, pitch bend, pitch automation), read every
//    control block. "Coarse" is replaced by a fixed per-model reference note, so a kit row at
//    transpose 0 sounds at the LXR init kit's pitch for that voice.
//  - Triggers are sample-accurate. The LXR can only start a voice on a 64-sample block boundary.
//  - Pan, voice volume, the volume fader, per-voice decimation, the LFO and the velocity
//    modulation targets are gone. The Deluge already has all of those, and they work on Elixir.
//  - The sample rate is the Deluge's 44100 Hz rather than the LXR's 44140 Hz, so it is in tune.

#pragma once

#include <cstdint>

namespace deluge::dsp::elixir {

/// The four LXR voice types. The LXR's three "drum" voices (kick and two toms) are one model here:
/// they differ only in their settings.
enum class Model : uint8_t {
	DRUM = 0,
	SNARE = 1,
	CYMBAL = 2,
	HIHAT = 3,
};
constexpr int32_t kNumModels = 4;

/// Oscillator waveforms, in the LXR's order (its stored values).
enum Wave : uint8_t {
	WAVE_SINE = 0,
	WAVE_TRIANGLE,
	WAVE_SAW,
	WAVE_SQUARE,
	WAVE_NOISE,
	WAVE_PWM,
};
constexpr int32_t kNumWaves = 6;

/// Filter types, in the LXR's menu order. The stored value is this index; the engine's own enum is
/// one higher (the LXR's "+1 because 0 is filter off").
constexpr int32_t kNumFilterTypes = 8; // LP, HP, BP, Unity BP, Notch, Peak, LP2, Off

/// Transient types: Snap, Offset, then the twelve samples.
constexpr int32_t kNumTransientTypes = 14;

/// What a modulation slot changes. These are the LXR voice parameters, by role, so the same id
/// means the same thing on every model it exists on (e.g. MOD_COARSE is the drum's FM modulator
/// pitch and the cymbal/hat's modulator 1 pitch, as on the LXR's own menu pages).
enum class Target : uint8_t {
	None = 0,
	Wave,     ///< main oscillator waveform
	ModWave,  ///< drum modulator / cymbal-hat modulator 1 waveform
	Mod2Wave, ///< cymbal-hat modulator 2 waveform
	PulseWidth,
	Coarse,     ///< main oscillator pitch (semitones)
	Fine,       ///< main oscillator fine tune
	ModCoarse,  ///< drum modulator / cymbal-hat modulator 1 pitch
	Mod2Coarse, ///< cymbal-hat modulator 2 pitch
	Attack,
	Decay,
	Slope,
	Repeat,
	PitchDecay,
	PitchSlope,
	PitchMod,  ///< pitch envelope amount (the drum's Tone)
	FmAmount,  ///< drum FM amount / cymbal-hat modulator 1 amount (their Tone)
	Mod2Gain,  ///< cymbal-hat modulator 2 amount
	MixMode,   ///< drum FM-or-mix switch
	NoiseFreq, ///< snare
	Mix,       ///< snare noise mix (its Tone)
	TransientType,
	TransientLevel,
	TransientPitch,
	Cutoff,
	Resonance,
	FilterType,
	FilterDrive,
	Drive,
	Volume,
	Decimation,
	// The kit's LXR FX P1..P4 (the LXR's modulators can aim at its FX). A voice ignores these; the kit
	// applies them to its FX bus (Kit::renderGlobalEffectableForClip). Appended, so saved targets keep
	// their numbers.
	FxP1,
	FxP2,
	FxP3,
	FxP4,
	// The row's pan (the LXR's per-voice pan, e.g. the hats' pan LFOs). The voice renders mono; it reports the
	// swing (Voice::panOffset) and the Deluge pans the row's output by it (model/voice/voice.cpp).
	Pan,
	Count
};

/// A modulation target on the kit's LXR FX rather than on the voice.
constexpr bool isFxTarget(uint8_t t) {
	return t >= static_cast<uint8_t>(Target::FxP1) && t <= static_cast<uint8_t>(Target::FxP4);
}

/// One modulation: the LXR's per-voice LFO, or its velocity modulator, aimed at one parameter of
/// this voice. Each field is the LXR kit-file byte for the same thing.
struct Mod {
	enum Source : uint8_t { kOff = 0, kLfo = 1, kVelocity = 2 };
	uint8_t source = kOff;
	uint8_t target = 0;    ///< a Target
	uint8_t orig = 0;      ///< for the pitch targets: the LXR value modulated around (Coarse is the Deluge's)
	uint8_t amount = 0;    ///< LFO amount / velocity modulation amount
	uint8_t wave = 0;      ///< LFO: sine, triangle, saw up, saw down, square, noise, exp up, exp down
	uint8_t freq = 0;      ///< LFO rate (free running)
	uint8_t sync = 0;      ///< LFO: 0 = free, 1..11 = 4/1, 2/1, 1/1, 1/2, 1/3, 1/4, 1/6, 1/8, 1/12, 1/16, 1/32
	uint8_t offset = 0;    ///< LFO start phase on retrigger
	uint8_t retrigger = 0; ///< LFO: 1 = restart on this voice's note, 0 = free running
	bool operator==(const Mod&) const = default;
};
constexpr int32_t kNumMods = 4;

/// Every per-sound setting the Elixir menu stores, on the LXR's own 0..127 scale, so the numbers
/// mean what they mean on an LXR. Decay and the model's "Tone" are NOT here: they live on two of the
/// Deluge's patched params so they can be automated, p-locked and modulated (see Controls).
struct Patch {
	uint8_t model = 0;
	uint8_t wave = WAVE_SINE;     ///< main oscillator
	uint8_t pwm = 0;              ///< pulse width, only heard on the PWM wave
	uint8_t attack = 0;           ///< amp envelope attack
	uint8_t slope = 46;           ///< amp envelope curve
	uint8_t repeat = 0;           ///< amp envelope repeats (snare, cymbal)
	uint8_t pitchDecay = 26;      ///< pitch envelope decay (drum, snare)
	uint8_t pitchSlope = 22;      ///< pitch envelope curve (drum, snare)
	uint8_t pitchMod = 81;        ///< pitch envelope amount (snare; the drum's is its Tone)
	uint8_t modWave = WAVE_SINE;  ///< drum: modulator waveform
	int8_t fmRatio = -31;         ///< drum: modulator pitch, semitones from the main oscillator
	uint8_t fmAmount = 0;         ///< drum: FM amount (or the mix, in Mix mode)
	uint8_t mixMode = 0;          ///< drum: 0 = modulator FMs the main osc, 1 = the two are mixed
	uint8_t noiseFreq = 127;      ///< snare: noise rate
	uint8_t mod1Wave = WAVE_SINE; ///< cymbal/hat: modulator 1
	int8_t mod1Ratio = 6;         ///< cymbal/hat: semitones from the main oscillator
	uint8_t mod2Wave = WAVE_SINE; ///< cymbal/hat: modulator 2
	int8_t mod2Ratio = 77;
	uint8_t mod2Gain = 127; ///< cymbal/hat: modulator 2 amount (modulator 1's is the Tone)
	uint8_t transientType = 0;
	uint8_t transientLevel = 0;
	uint8_t transientPitch = 0;
	uint8_t filterType = 0; ///< index into LP, HP, BP, UBP, Notch, Peak, LP2, Off
	uint8_t cutoff = 127;
	uint8_t resonance = 0;
	uint8_t filterDrive = 0;
	uint8_t drive = 63; ///< the LXR's output waveshaper ("Drive" / "Distortion")
	// --- added for the converted LXR kits (append-only, like everything above) ---
	uint8_t fine = 63;           ///< main oscillator fine tune, LXR scale (63/64 = centre)
	uint8_t level = 127;         ///< the voice's LXR volume
	uint8_t velocityMod = 0;     ///< 1 = velocity scales the voice inside the engine (the LXR's "Volume mod")
	uint8_t decimation = 127;    ///< the voice's sample-rate reduction, 127 = none
	uint8_t decimationAll = 127; ///< the LXR kit's global sample-rate reduction
	Mod mods[kNumMods];

	/// The LXR init kit's settings for this voice type.
	static Patch defaultsFor(Model model);
	/// Clamp everything into range (for values read from a file).
	void sanitise();
	bool operator==(const Patch&) const = default;
};

/// True if any modulator aims at the row's pan, so the Deluge must pan this row's voices one by one.
inline bool hasPanMod(const Patch& p) {
	for (const Mod& m : p.mods) {
		if (m.source != Mod::kOff && m.target == static_cast<uint8_t>(Target::Pan)) {
			return true;
		}
	}
	return false;
}

/// The two automatable macros' LXR init-kit values, 0..127.
float defaultDecayFor(Model model);
float defaultToneFor(Model model);

/// Number of bytes Patch serialises to (see toBytes/fromBytes in elixir_voice.cpp).
constexpr int32_t kPatchBytes = 32 + kNumMods * 9;
void patchToBytes(const Patch& patch, uint8_t* out);
/// Reads as many bytes as given; anything missing keeps the model's default. Returns false if the
/// data was unusable (and the patch was left at defaults).
bool patchFromBytes(Patch& patch, const uint8_t* in, int32_t numBytes);

/// What changes while a note plays: the two macros, 0..127 (fractional values are fine).
struct Mod;
/// The LXR LFO's phase step per 64-sample block (lfo_calcPhaseInc), for this modulator at this tempo.
uint32_t lfoPhaseIncrement(const Mod& m, uint16_t bpm);
/// The LXR LFO's output, 0..1, for a wave at a phase. `cycle` counts whole cycles (picks the noise
/// wave's value, which holds for one cycle).
float lfoShape(uint8_t wave, uint32_t phase, uint32_t cycle);

struct Controls {
	float decay = 21.0f; ///< amp envelope decay (the hi-hat's one decay)
	float tone = 44.0f;  ///< drum: pitch mod; snare: noise mix; cymbal/hat: modulator 1 amount
	uint32_t clock = 0;  ///< the audio engine's sample counter at the start of this render call
	uint16_t bpm = 120;  ///< song tempo, for tempo-synced LFOs (the LXR's whole-number BPM)
	// The gold knobs: these settings as the knobs have them, 0..127, in place of the patch's own.
	// -1 = not on a knob: the patch's value.
	int16_t attack = -1;
	int16_t cutoff = -1;
	int16_t resonance = -1;
	int16_t drive = -1;
	int16_t lfoRate = -1;   ///< the first LFO slot's rate
	int16_t lfoAmount = -1; ///< the first LFO slot's amount (a sound with no LFO gets a sine on cutoff)
};

/// One playing Elixir note.
class Voice {
public:
	Voice();

	/// How far the row's pan modulators swing it, -1..1 of the whole pan range (0 when none). Set each control
	/// tick; the Deluge adds it to the row's pan when it pans this voice.
	float panOffset() const { return panOffset_; }

	/// True while the amp envelope is stuck the way the LXR leaves it at Attack or Decay 127: the step is exactly
	/// 0, so the envelope holds where it is (full level in decay or repeat, any level - often silence - in attack)
	/// until the voice is struck again or the knob comes down. The sound itself is unchanged; the Deluge uses this
	/// to end such voices on Stop, which the LXR has no equivalent for.
	[[nodiscard]] bool neverEnds() const;

	/// Note-on. Also used to restart a voice without a note-off in between, which (as on the LXR)
	/// lets the amp envelope attack from wherever it is rather than from silence.
	void trigger(const Patch& patch, const Controls& controls, uint8_t velocity = 100);

	/// Renders numSamples (any count) as signed 16-bit-range values in int32s, the LXR's own output
	/// scale. phaseIncrement is the Deluge's pitch for this note (2^32 = one cycle per sample).
	/// Returns false once the amp envelope has finished: the voice is silent and can be freed.
	/// outShift scales the output by 2^outShift on the way out (the Deluge uses x2048, see elixir_adapter.cpp).
	bool render(int32_t* out, int32_t numSamples, uint32_t phaseIncrement, const Patch& patch, const Controls& controls,
	            int32_t outShift = 0);

	/// The voice output's full scale in render()'s units.
	static constexpr int32_t kFullScale = 32767;

	static constexpr int32_t kControlBlock = 64; ///< the LXR's block: envelopes step once per block

	// --- the LXR building blocks (public so the test harness can poke them) ---

	struct Osc {
		uint32_t phase = 0;
		uint32_t phaseInc = 0;
		float freq = 440.0f;
		float pitchMod = 1.0f;
		float fmMod = 0.0f;
		uint8_t waveform = WAVE_SINE;
		uint8_t tableOffset = 0;
		int16_t output = 0;
	};

	struct Filter {
		float f = 0.2f;
		float g = 0.0f;
		float q = 0.9f;
		float s1 = 0.0f;
		float s2 = 0.0f;
		float a = 0.0f;
		float b = 0.0f;
		float drive = 0.4f;
		uint8_t type = 1;
	};

	struct DecayEg {
		float decay = 0.01f;
		float slope = 0.0f;
		float value = 0.0f;
	};

	struct SlopeEg {
		double attack = 0.01;
		double decay = 0.01;
		double slope = 0.0;
		double invSlope = 0.0;
		uint8_t repeat = 0;
		uint8_t repeatCnt = 0;
		double value = 0.0;
		uint8_t state = 0;
	};

	struct Transient {
		uint32_t phase = 0;
		float pitch = 1.0f;
		uint8_t waveform = 0;
		float volume = 1.0f;
	};

#ifdef ELIXIR_TEST_HOOKS
	void debugDump() const;
#endif

	/// For the FX bus's ring modulator: this voice's oscillator code run on `osc` at `gain` (PWM
	/// width `pwm`), and the LXR's osc_setFreq.
	void renderOsc(Osc& osc, int16_t* buf, int32_t count, float gain, float pwm);
	static void setOscFreq(Osc& osc);

private:
	void controlTick(const Patch& patch, const Controls& controls, uint32_t phaseIncrement, uint32_t blockClock,
	                 bool atTrigger);
	void renderChunk(int16_t* buf, int32_t start, int32_t count);
	void renderDrum(int16_t* buf, int32_t start, int32_t count);
	void renderSnare(int16_t* buf, int32_t start, int32_t count);
	void renderMetal(int16_t* buf, int32_t start, int32_t count, float carrierGain);

	void oscBlock(Osc& osc, int16_t* buf, int32_t count, float gain);
	void oscFmBlock(Osc& osc, const int16_t* mod, int16_t* buf, int32_t count, float gain);
	void noiseBlock(Osc& osc, int16_t* buf, int32_t count, float gain);
	bool transientBlock(int16_t* buf, int32_t count); ///< false = it wrote only zeros
	void filterBlock(int16_t* buf, int32_t count);
	void decimateBlock(int16_t* buf, int32_t count);
	uint32_t nextRandom();
	float nextLfoRandom();
	uint32_t lfoRng_ = 0x9E3779B9u;

	/// One parameter as the LXR's MIDI parser receives it: the byte (or, for Decay/Tone, the
	/// Deluge's continuous value) and its /127 float, and whether it came from a modulator -- the
	/// parser maps a few parameters differently when it does.
	struct Value {
		float itg = 0;
		float flt = 0;
		bool mod = false;
	};
	/// The mod slot the LFO knobs act on: the first LFO, or (amount turned up, no LFO) a free slot. -1: none.
	static int32_t knobLfoSlot(const Patch& p, const Controls& c);
	void gatherValues(const Patch& p, const Controls& c, uint32_t blockClock, bool atTrigger);
	float lfoValue(int32_t slot, const Mod& m, uint32_t blockClock, uint16_t bpm, bool advance);
	Value values_[static_cast<int32_t>(Target::Count)];
	float panOffset_ = 0; ///< pan modulation, -1..1 of the whole pan range, from the last control tick
	uint32_t lfoPhase_[kNumMods] = {};
	uint32_t lfoLastPhase_[kNumMods] = {};
	float lfoRnd_[kNumMods] = {};
	float velocity_ = 100.f / 127.f;

	Model model_ = Model::DRUM; ///< latched at trigger
	bool triggered_ = false;
	bool finished_ = false;
	int32_t blockPos_ = 0; ///< samples already rendered in the current 64-sample control block

	Osc osc_;  ///< main / carrier
	Osc mod1_; ///< drum modulator, cymbal/hat modulator 1, snare noise
	Osc mod2_; ///< cymbal/hat modulator 2

	Filter filter_;
	DecayEg pitchEg_;
	SlopeEg ampEg_;
	float snap_ = 0.0f;
	Transient transient_;

	float pitchModAmount_ = 0.0f; ///< drum/snare pitch envelope depth
	float fmAmount_ = 0.0f;       ///< drum FM amount / mix; cymbal/hat modulator 1 gain
	float fmAmount2_ = 0.0f;      ///< cymbal/hat modulator 2 gain
	float mix_ = 0.5f;            ///< snare noise mix
	float pwm_ = 0.0f;
	bool mixOscs_ = false;
	float distShape_ = 0.0f;
	float distShapeSmoothed_ = 0.0f; ///< the drum's smoothed drive (the LXR's DriveParamFilter)

	double ampNow_ = 0.0;      ///< drum: this block's amp envelope value
	double ampLast_ = 0.0;     ///< drum: last block's, interpolated from
	double ampEgVolume_ = 0.0; ///< snare/cymbal/hat: this block's amp envelope value
	float vol_ = 1.0f;         ///< the voice's LXR volume (smoothed for the drum, as on the LXR)
	float volSmoothed_ = 1.0f;
	bool velocityMod_ = false;
	float decimationRate_ = 1.0f;
	float decimationCnt_ = 0.0f;
	int16_t decimationHeld_ = 0;
	float mainDetune_ = 1.0f; ///< the main oscillator's fine tune, as a ratio

	uint32_t rng_ = 0x2545F491u;

	/// controlTick's last inputs and results for the envelope maths (-1e30 = not computed yet).
	struct {
		float attackIn = -1.0e30f;
		float decayIn = -1.0e30f;
		float slopeIn = -1.0e30f;
		double attack = 0;
		double decay = 0;
		double slope = 0;
		double invSlope = 0;
		/// One input -> output pair, recomputed only when the input changes.
		struct Memo {
			float in = -1.0e30f;
			float out = 0;
			template <typename F>
			float get(float x, F&& f) {
				if (x != in) {
					in = x;
					out = f(x);
				}
				return out;
			}
		};
		Memo cutoff, tan, drive, decimation, decimationAll, pitchDecay, pitchSlope;
		struct Note {
			int32_t semis = INT32_MIN;
			float ratio = 0;
		} notes[3];
		int32_t nextNote = 0;
	} cache_;
};

/// The per-model reference note: at transpose 0 a kit row (note 60) plays this LXR note.
int32_t referenceNoteFor(Model model);

} // namespace deluge::dsp::elixir
