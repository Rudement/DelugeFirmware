// Elixir Drums: table declarations. See elixir_tables.cpp for where the data comes from.
//
// Copyright (C) 2012-2026 Erica Synths
// SPDX-License-Identifier: GPL-3.0-only
//
// Licensed under the GNU General Public License version 3, with the additional permission and
// terms in dsp/elixir/NOTICE-LXR.md.

#pragma once

#include <cstdint>

// The tables live in internal RAM (plain .rodata), not SDRAM: the oscillators read them at random
// on every sample, and an SDRAM cache miss there is what made the first build expensive.

namespace deluge::dsp::elixir {

/// One full cycle of the LXR's sine, plus a guard sample. Index with the top 12 bits of a 32-bit
/// phase. (It actually starts at -32767: it is a -cos table, which is why the LXR's "start at the
/// quarter" puts a fresh note on a rising zero crossing.)
constexpr int32_t kSineTableSize = 4096;
extern const int16_t kSineTable[kSineTableSize + 1];

/// Band-limited saw / square / triangle, one table per octave from MIDI note 0 up. Index with the
/// top 10 bits of a 32-bit phase.
constexpr int32_t kNumBandTables = 11;
constexpr int32_t kBandTableSize = 1024;
extern const int16_t kSawTable[kNumBandTables][kBandTableSize];
extern const int16_t kSquareTable[kNumBandTables][kBandTableSize];
extern const int16_t kTriangleTable[kNumBandTables][kBandTableSize];

/// The twelve 50 ms transient one-shots (8-bit), in the LXR's own order.
constexpr int32_t kNumTransientSamples = 12;
constexpr int32_t kTransientLength = 2205;
extern const int8_t kTransientData[kNumTransientSamples][kTransientLength];

} // namespace deluge::dsp::elixir
