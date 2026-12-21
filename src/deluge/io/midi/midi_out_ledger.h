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

#pragma once

#include <array>
#include <cstdint>

class Clip;

/// Rudement stop sweep. Records, per note, how many sequenced note-ons one MIDI-out source (a MIDI track, a synth or
/// kit row with SOUND > MIDI > CHANNEL set, a kit MIDI row) has sent without a matching note-off, the clip that sent
/// them, and the channel they went out on. When the transport stops, or that clip stops or is muted, whatever is
/// still on is released - exactly that many note-offs, so a synth that counted a doubled note-on lets go too.
///
/// Live notes (a controller through MIDI Follow, the Deluge's own pads) are never recorded: the player releases them.
/// A live note-on on a code the sequencer had left on takes that code over, so the sweep can't cut the live note.
///
/// Clip pointers are only ever compared, never dereferenced, so a clip deleted meanwhile does no harm.
class MidiOutLedger {
public:
	/// owner == nullptr marks a live note.
	void noteOn(int32_t note, int32_t channel, Clip const* owner) {
		if (note < 0 || note > 127) {
			return;
		}
		if (owner == nullptr) {
			count_[note] = 0;
			owner_[note] = nullptr;
			return;
		}
		owner_[note] = owner;
		channel_[note] = static_cast<uint8_t>(channel);
		if (count_[note] < 255) {
			count_[note]++;
		}
	}

	void noteOff(int32_t note) {
		if (note < 0 || note > 127 || count_[note] == 0) {
			return;
		}
		if (--count_[note] == 0) {
			owner_[note] = nullptr;
		}
	}

	void clear() {
		count_.fill(0);
		owner_.fill(nullptr);
	}

	/// sendOff(note, channel) is called once per note-off owed. onlyClip == nullptr: every clip's notes.
	/// Returns how many note-offs were sent.
	template <typename SendOff>
	int32_t release(Clip const* onlyClip, SendOff&& sendOff) {
		int32_t sent = 0;
		for (int32_t note = 0; note < 128; note++) {
			if (count_[note] == 0 || owner_[note] == nullptr || (onlyClip != nullptr && owner_[note] != onlyClip)) {
				continue;
			}
			// A runaway count is still one held key on any real synth; a handful of offs covers the ones that count.
			int32_t offs = count_[note] < kMaxOffsPerNote ? count_[note] : kMaxOffsPerNote;
			count_[note] = 0;
			owner_[note] = nullptr;
			for (int32_t i = 0; i < offs; i++) {
				sendOff(note, channel_[note]);
				sent++;
			}
		}
		return sent;
	}

private:
	static constexpr int32_t kMaxOffsPerNote = 8;
	std::array<uint8_t, 128> count_{};
	std::array<uint8_t, 128> channel_{};
	std::array<Clip const*, 128> owner_{};
};
