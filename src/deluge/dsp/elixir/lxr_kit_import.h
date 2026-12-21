// Elixir Drums: turn an LXR-02 kit file (.SND) into a Deluge kit file, on the Deluge itself.
//
// The same conversion as scripts/elixir/kitconv/convert.py, line for line, and checked against
// it (scripts/elixir/kitconv/check_import.sh): seven rows -- Drum 1-3, Snare, Cymbal, Closed Hat,
// Open Hat -- each an Elixir voice carrying every setting the LXR voice has, its LFOs and velocity
// modulation included. Not carried over: the FX bus, LFOs on pan / other LFOs / the FX, and LXR
// user-sample waveforms (those oscillators play a sine).
//
// Copyright (C) 2026 Rudement
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <cstdint>

namespace deluge::dsp::elixir::lxrkit {

/// Largest kit file kitXml() writes (seven rows of about 1 KB each), with room to spare.
constexpr int32_t kMaxKitXml = 12 * 1024;

/// The kit's name, from its first 8 bytes: trailing spaces gone, and only characters that are safe
/// in a file name (anything else becomes '_'). Empty if the kit has no name. `out` holds 9 bytes.
void kitFileName(const uint8_t* snd, int32_t sndLength, char* out);

/// True for the LXR's "Initkit" and kits named like it, which a pack carries in every project.
bool isInitKit(const uint8_t* snd, int32_t sndLength);

/// Writes the Deluge kit file for the .SND bytes into `out` (kMaxKitXml bytes). Returns its length,
/// or 0 if the file is not an LXR kit (too short).
int32_t kitXml(const uint8_t* snd, int32_t sndLength, char* out, int32_t outSize);

/// The LXR's own init kit, for a fresh Elixir kit.
const uint8_t* initKit(int32_t* length);

} // namespace deluge::dsp::elixir::lxrkit
