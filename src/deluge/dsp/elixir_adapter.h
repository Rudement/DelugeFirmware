/*
 * Copyright © 2026 Synthstrom Audible Limited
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

// ============================================================================
// Elixir Drums <-> Deluge adapter.
//
// dsp/elixir/ is the LXR-02 voice port and knows nothing about the Deluge;
// this is the only place that knows both. (The port is GPL-3.0-only, under
// Erica Synths' terms in dsp/elixir/NOTICE-LXR.md.)
//
// HOW ELIXIR SITS IN A SOUND
//
//  - It is an oscillator type for OSC 1 (like Bouls), usable on synths AND
//    kit rows. A kit row is the natural home: one row, one drum voice.
//  - Everything the Elixir menu sets lives in Source::elixirPatch, on the
//    LXR's own 0..127 scale, and is saved with the sound.
//  - Two controls ride on existing patched params so the gold knobs' menu,
//    automation, per-step p-locks, MIDI learn, Morph and the mod matrix all
//    work on them:
//        Decay -> OSC 1 pulse width   (full range, like Tone)
//        Tone  -> OSC 1 wave index    (full range)
//    Both read 0..127 on the knob and in the menu, like every Elixir setting.
//    Tone is the model's main colour control: pitch mod on Drum, noise mix
//    on Snare, modulator 1 amount on Cymbal and Hi-hat.
//  - Each note is one LXR voice, allocated at note-on and freed when its
//    amp envelope ends. Like a one-shot sample, it ignores note-off unless
//    something else in the sound needs tails (see Sound::allowNoteTails).
// ============================================================================

#pragma once

#include "dsp/elixir/elixir_voice.h"
#include <cstdint>

namespace deluge::dsp::elixir {

/// Version byte at the front of the "elixir" hex attribute in a saved sound.
///   1: Decay on pulse width's upper half (0..2^31); read files are converted (Sound::readFromFile).
///   2: Decay on the whole range, like Tone, so its knob sweeps all the way round.
constexpr uint8_t kFileFormatVersion = 2;

/// A format-1 file's Decay (pulse width) param, as format 2 has it.
inline int32_t decayParamFromFormat1(int32_t old) {
	if (old <= 0) {
		return -2147483647 - 1;
	}
	return static_cast<int32_t>(static_cast<int64_t>(old) * 2 - 2147483648LL);
}

/// The two macros from their patched params' final values.
Controls controlsFromParams(int32_t decayFinal, int32_t toneFinal);

/// The gold knobs' six params (attack, cutoff, resonance, drive, LFO rate, LFO amount, in that
/// order, as stored) into `c`.
void applyKnobValues(Controls& c, const int32_t* values);

/// A knob param no Elixir patch has been put on yet: the voice uses the patch's own value.
constexpr int32_t kKnobUnset = -2147483647;

/// A knob param's stored value <-> the LXR's 0..127 (-1 for kKnobUnset). The full param range is
/// 0..127, like the Deluge's own 0..50 params.
int32_t lxrFromKnobParam(int32_t value);
int32_t knobParamFromLxr(int32_t lxr);

/// The (pre-patching) param values that make Decay / Tone read as an LXR 0..127 value.
int32_t decayParamValueFor(float lxrValue);
int32_t toneParamValueFor(float lxrValue);
/// The other way: a Decay / Tone param value as the LXR's 0..127.
int32_t lxrFromMacroParam(int32_t paramValue);

/// Voice allocation. nullptr when out of memory; the caller drops that unison part.
Voice* solicitVoice();
void voiceUnassigned(Voice* voice);

/// Renders into `buffer` at about +-2^25, so a full-scale voice is as loud as a full-scale sample. voice.cpp
/// mixes it the same way as the DX7 and Bouls engines. Returns false once the voice has finished.
/// The shift from the voice's 16-bit output to the Deluge's scale; renderForDeluge() adds x1.414 after it (+21 dB
/// over x1024 in all). The kit's LXR FX bus takes kOutShift - 2 bits each way (see Kit::renderGlobalEffectableForClip).
constexpr int32_t kOutShift = 13;

bool renderForDeluge(Voice& voice, int32_t* buffer, int32_t numSamples, uint32_t phaseIncrement, const Patch& patch,
                     const Controls& controls);

} // namespace deluge::dsp::elixir
