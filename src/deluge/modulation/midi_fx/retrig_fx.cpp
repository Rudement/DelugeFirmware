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

#include "modulation/midi_fx/retrig_fx.h"
#include "playback/playback_handler.h"
#include <algorithm>

namespace deluge::modulation::midi_fx {

namespace {

/// Velocity below which a repeat is dropped rather than emitted. 1, not 0: velocity 0 is
/// note-off on MIDI, so a "silent" repeat would be a note-off for a note that never started.
constexpr int32_t kMinVelocity = 1;

/// Phase increment per sample for one division, derived from tempo rather than from transport
/// position - which is what lets this run with playback stopped.
///
/// Same arithmetic as ArpeggiatorSettings::getPhaseIncrement (arpeggiator.cpp:1592), minus its
/// syncLevel == 0 branch: a retrigger is always a musical division, never a free rate.
uint32_t retrigPhaseIncrement(const MidiFxSettings& settings) {
	if (settings.retrigSyncLevel == 0) {
		return 0;
	}
	const int32_t rightShiftAmount = 9 - settings.retrigSyncLevel;
	uint32_t phaseIncrement = playbackHandler.getTimePerInternalTickInverse();
	phaseIncrement >>= rightShiftAmount;
	if (settings.retrigSyncType == SYNC_TYPE_TRIPLET) {
		phaseIncrement = phaseIncrement * 3 / 2;
	}
	else if (settings.retrigSyncType == SYNC_TYPE_DOTTED) {
		phaseIncrement = phaseIncrement * 2 / 3;
	}
	return phaseIncrement;
}

} // namespace

bool RetrigFx::anyActive() const {
	return std::ranges::any_of(voices_, [](const Voice& v) { return v.active; });
}

bool RetrigFx::ownsRecord(const ArpNote* note) const {
	if (note == nullptr) {
		return false;
	}
	return std::ranges::any_of(voices_, [note](const Voice& v) { return &v.note == note; });
}

bool RetrigFx::onNoteEvent(const MidiFxContext& context, ArpReturnInstruction& instruction) {
	if (context.settings == nullptr || !context.settings->isOn() || context.settings->retrigRepeats == 0) {
		return true;
	}
	ArpNote* source = instruction.arpNoteOn;
	if (source == nullptr || source->noteCodeOnPostArp[0] == ARP_NOTE_NONE) {
		return true;
	}

	// One of this effect's own repeats, coming back round the same instruction. Arming from it
	// would roll the roll.
	if (ownsRecord(source)) {
		return true;
	}

	auto slot = std::ranges::find_if(voices_, [](const Voice& v) { return !v.active; });
	if (slot == voices_.end()) {
		// All voices busy. Drop the new roll rather than steal one - stealing would leave the
		// stolen note's repeats half-emitted, and a partial roll sounds like a fault.
		return true;
	}

	// Copy the record. From here the repeats do not depend on the arpeggiator's array, which is
	// the whole point: releasing the pad deletes that element while the roll is still running.
	*slot = Voice{.note = *source,
	              .repeatsLeft = context.settings->retrigRepeats,
	              .velocity = source->velocity,
	              .awaitingChannel = true,
	              .active = true};

	// Restart the phase so the first repeat lands a full division after the hit rather than
	// wherever the free-running counter happened to be. A roll that starts mid-division is the
	// difference between a retrigger and a stutter.
	phase_ = 0;
	return true;
}

void RetrigFx::onNoteOnDispatched(const ArpNote& note) {
	for (Voice& v : voices_) {
		if (!v.active || !v.awaitingChannel) {
			continue;
		}
		// One of this effect's own repeats: noteOnPostArp wrote the channel straight into it.
		if (&v.note == &note) {
			v.awaitingChannel = false;
			continue;
		}
		if (v.note.noteCodeOnPostArp[0] == note.noteCodeOnPostArp[0]) {
			v.note.outputMemberChannel = note.outputMemberChannel;
			v.awaitingChannel = false;
		}
	}
}

bool RetrigFx::emitNoteOffs(const Voice& v, ArpReturnInstruction& instruction) {
	uint32_t freeSlot = 0;
	while (freeSlot < ARP_MAX_INSTRUCTION_NOTES && instruction.noteCodeOffPostArp[freeSlot] != ARP_NOTE_NONE) {
		freeSlot++;
	}
	uint32_t notes = 0;
	while (notes < ARP_MAX_INSTRUCTION_NOTES && v.note.noteCodeOnPostArp[notes] != ARP_NOTE_NONE) {
		notes++;
	}
	if (freeSlot + notes > ARP_MAX_INSTRUCTION_NOTES) {
		return false;
	}
	for (uint32_t n = 0; n < notes; n++) {
		instruction.noteCodeOffPostArp[freeSlot + n] = v.note.noteCodeOnPostArp[n];
		instruction.outputMIDIChannelOff[freeSlot + n] = v.note.outputMemberChannel[n];
	}
	return true;
}

void RetrigFx::render(const MidiFxContext& context, int32_t numSamples, ArpReturnInstruction& instruction) {
	if (!anyActive()) {
		return;
	}

	// Deliberately not gated on `enabled` or on repeats being non-zero: a roll already running
	// when the effect is switched off still has to finish or be flushed, not be abandoned mid-way
	// with notes left on.
	if (context.settings == nullptr) {
		return;
	}

	const uint32_t phaseIncrement = retrigPhaseIncrement(*context.settings);
	if (phaseIncrement == 0) {
		// Rate turned to OFF mid-roll. There will be no next division, so nothing would ever send
		// the last hit's note-off (review 2.4). End every roll now; any voice whose note-offs don't
		// fit in this instruction goes on the next block.
		for (Voice& v : voices_) {
			if (v.active && emitNoteOffs(v, instruction)) {
				v.active = false;
			}
		}
		phase_ = 0;
		return;
	}

	const uint32_t advanced = phaseIncrement * static_cast<uint32_t>(numSamples);
	const uint32_t newPhase = phase_ + advanced;
	const bool divisionElapsed = newPhase < phase_; // wrapped past 2^32
	phase_ = newPhase;

	if (divisionElapsed) {
		for (Voice& v : voices_) {
			if (v.active) {
				v.due = true;
			}
		}
	}

	// One note-on per instruction - ArpReturnInstruction carries a single arpNoteOn. With more
	// than one voice due on the same block, the rest wait for the next one, a few milliseconds
	// later. Audible only if you are looking for it, and the alternative is dropping them.
	//
	// A voice waiting its turn keeps its note sounding: its note-off goes out with its own
	// note-on. Before review 2.5 every due voice was released here but only the first got its
	// note-on, and the next block (no division elapsed) never came back for the rest - a held
	// chord kept rolling its first note and lost the others.
	bool emittedNoteOn = false;
	for (Voice& v : voices_) {
		if (!v.active || !v.due) {
			continue;
		}

		const int32_t decayed = (static_cast<int32_t>(v.velocity) * context.settings->retrigDecayPercent) / 100;
		const bool finished = v.repeatsLeft == 0 || decayed < kMinVelocity;
		if (!finished && emittedNoteOn) {
			continue; // catches the next block
		}

		// Release the previous hit before retriggering, so an internal voice restarts cleanly and
		// an external synth does not accumulate held notes. Every note of it: an arp chord step
		// goes out as up to four note-ons (review 2.5).
		if (!emitNoteOffs(v, instruction)) {
			continue; // no room for its note-offs in this instruction - next block
		}
		v.due = false;

		if (finished) {
			v.active = false;
			continue;
		}

		v.velocity = static_cast<uint8_t>(std::clamp<int32_t>(decayed, kMinVelocity, 127));
		v.repeatsLeft--;
		v.note.velocity = v.velocity;
		for (uint32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES && v.note.noteCodeOnPostArp[n] != ARP_NOTE_NONE; n++) {
			v.note.noteStatus[n] = ArpNoteStatus::PENDING;
		}
		instruction.arpNoteOn = &v.note;
		emittedNoteOn = true;
	}
}

bool RetrigFx::flush(const MidiFxContext& /*context*/, ArpReturnInstruction& instruction) {
	bool moreToDo = false;
	for (Voice& v : voices_) {
		if (!v.active) {
			continue;
		}
		// Sent for every armed voice, sounding or not, and for every note of it (review 2.5). A
		// note-off for a note that is already off is harmless on MIDI, CV and a Sound voice alike;
		// tracking which hits are mid-gate to avoid it would cost more than it saves.
		if (!emitNoteOffs(v, instruction)) {
			// Four note-off slots per instruction. Keep the voice and let the caller come back with
			// a fresh one rather than dropping the release.
			moreToDo = true;
			continue;
		}
		v.active = false;
		v.due = false;
	}

	if (!moreToDo) {
		phase_ = 0;
	}
	return moreToDo;
}

} // namespace deluge::modulation::midi_fx
