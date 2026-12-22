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

#include "modulation/midi_fx/gate_time_fx.h"
#include "modulation/arpeggiator.h"
#include <algorithm>

namespace deluge::modulation::midi_fx {

namespace {
/// 100% means "leave notes alone", so the effect is inert at its own default.
constexpr uint16_t kGateTimeOff = 100;

/// How much longer than its written length a note must come out before this effect takes over
/// responsibility for releasing it.
///
/// Found on hardware: at 101% a sixteenth note computes to the same number of ticks as at 100%,
/// because ticks are integers. The gate had not changed at all, but the note was now being held by
/// this effect instead of by the sequencer, and the release landed on the same tick as the next
/// note - which on the wrong side of that tick cuts the next note's head off. Sixteenths went
/// quieter and nothing "opened up" until the multiplier was large enough to matter.
///
/// So a sub-tick extension is no extension: leave the note alone and let the sequencer release it
/// exactly as it always did.
constexpr int32_t kMinExtensionTicks = 2;
} // namespace

void GateTimeFx::swallowNoteOffsForHeldNotes(ArpReturnInstruction& instruction) {
	// Compact rather than blank: the dispatch loops stop at the first ARP_NOTE_NONE, so a hole in
	// the middle would silently drop every note-off after it.
	uint32_t write = 0;
	for (uint32_t read = 0; read < ARP_MAX_INSTRUCTION_NOTES; read++) {
		const int16_t noteCode = instruction.noteCodeOffPostArp[read];
		if (noteCode == ARP_NOTE_NONE) {
			break;
		}
		auto held = std::ranges::find_if(pending_, [noteCode](const PendingOff& p) {
			return p.active && p.holdingPastWrittenEnd && p.noteCode == noteCode;
		});
		if (held != pending_.end()) {
			// Swallowed: this effect owes the note a note-off of its own - one per note-off swallowed (fix #31)
			if (held->swallowed < UINT8_MAX) {
				held->swallowed++;
			}
			continue;
		}
		instruction.noteCodeOffPostArp[write] = noteCode;
		instruction.outputMIDIChannelOff[write] = instruction.outputMIDIChannelOff[read];
		write++;
	}
	for (uint32_t n = write; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
		instruction.noteCodeOffPostArp[n] = ARP_NOTE_NONE;
	}
}

bool GateTimeFx::emitOwed(PendingOff& p, ArpReturnInstruction& instruction, uint32_t& emitted) {
	// One note-off, or as many as were swallowed while the note was held (see PendingOff::swallowed).
	do {
		if (emitted >= ARP_MAX_INSTRUCTION_NOTES) {
			return false;
		}
		instruction.noteCodeOffPostArp[emitted] = p.noteCode;
		instruction.outputMIDIChannelOff[emitted] = p.outputMemberChannel;
		emitted++;
		if (p.swallowed > 0) {
			p.swallowed--;
		}
	} while (p.swallowed > 0);
	p.active = false;
	return true;
}

bool GateTimeFx::onNoteEvent(const MidiFxContext& context, ArpReturnInstruction& instruction) {
	// Deliberately first, and deliberately not gated on `enabled`: a note already being held past
	// its written end still has to have the sequencer's note-off suppressed, even if the effect
	// was switched off or set back to 100% while that note was sounding. Otherwise switching the
	// control mid-note releases it early, and worse, leaves this effect's own note-off to fire
	// against a note that has since been retriggered.
	swallowNoteOffsForHeldNotes(instruction);

	ArpNote* arpNote = instruction.arpNoteOn;
	// No length means a live note - a held key has no length until it is released.
	const uint32_t lengthTicks = instruction.sampleSyncLengthOn;

	// Fix #31: the same sequenced note starting again while an earlier one of it is still pending. The earlier one
	// is released now, ahead of the new note-on - the note-on sites send note-offs the chain added before the
	// note-ons. It used to be cancelled and its note-off dropped: a Sound hides that (one note-off releases every
	// voice of the pitch), MIDI gear that stacks same-key note-ons kept the extra note on after Stop. A shortened
	// note's entry is just dropped, as before: the sequencer's own note-off is still coming for it.
	//
	// Before the early returns below (review 2.7): with Gate switched off or set back to 100 % while a note is held,
	// the next same-pitch note still settles the held one, rather than having its own note-off swallowed.
	if (arpNote != nullptr && lengthTicks != 0) {
		uint32_t emitted = 0;
		while (emitted < ARP_MAX_INSTRUCTION_NOTES && instruction.noteCodeOffPostArp[emitted] != ARP_NOTE_NONE) {
			emitted++;
		}
		for (uint32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
			const int16_t noteCode = arpNote->noteCodeOnPostArp[n];
			if (noteCode == ARP_NOTE_NONE) {
				break;
			}
			for (PendingOff& p : pending_) {
				if (!p.active || p.noteCode != noteCode) {
					continue;
				}
				// No room left (a chord of four already releasing): drop it, as this used to for every note.
				if (!p.holdingPastWrittenEnd || !emitOwed(p, instruction, emitted)) {
					p.active = false;
				}
			}
		}
	}

	if (context.settings == nullptr || !context.settings->isOn()) {
		return true;
	}
	if (context.settings->gateTimePercent == kGateTimeOff || context.arpIsOn) {
		return true;
	}
	if (arpNote == nullptr || lengthTicks == 0) {
		return true; // a live note passes through
	}

	// At least one tick. A gate that rounds to zero would emit the note-off in the same pass as
	// the note-on, which on MIDI is a note that never sounds rather than a very short one.
	const int32_t gateTicks =
	    std::max<int32_t>(1, static_cast<int32_t>((lengthTicks * context.settings->gateTimePercent) / kGateTimeOff));
	const bool holding = gateTicks > static_cast<int32_t>(lengthTicks) + kMinExtensionTicks;

	// Over 100% but not by a whole tick or two. Nothing to do, and taking the note over anyway is
	// what made short notes quieter - see kMinExtensionTicks.
	if (context.settings->gateTimePercent > kGateTimeOff && !holding) {
		return true;
	}

	// uint32_t, not int32_t: ARP_MAX_INSTRUCTION_NOTES is unsigned (arpeggiator.h:37) and the
	// surrounding code mixes the two, which is a -Wsign-compare warning under MAINTAINER_MODE.
	for (uint32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
		const int16_t noteCode = arpNote->noteCodeOnPostArp[n];
		if (noteCode == ARP_NOTE_NONE) {
			break;
		}

		// Any earlier entry for this note was settled above (fix #31).
		auto slot = std::ranges::find_if(pending_, [](const PendingOff& p) { return !p.active; });
		if (slot == pending_.end()) {
			// Full. Shortening: the note keeps its written length, which sounds wrong but sounds.
			// Lengthening: fall back to the written length too, by leaving the sequencer's own
			// note-off to do its job - which is why nothing is swallowed for a note with no entry.
			break;
		}
		// The channel is not known yet: the note has not been sent, and MIDIInstrument chooses
		// its MPE member channel while sending it. Copy what is there (MIDI_CHANNEL_NONE for a
		// fresh note) and take the real one in onNoteOnDispatched.
		*slot = PendingOff{.ticksRemaining = gateTicks,
		                   .noteCode = noteCode,
		                   .outputMemberChannel = arpNote->outputMemberChannel[n],
		                   .holdingPastWrittenEnd = holding,
		                   .awaitingChannel = true,
		                   .fresh = true,
		                   .active = true};
	}

	return true;
}

void GateTimeFx::onNoteOnDispatched(const ArpNote& note) {
	for (uint32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
		const int16_t noteCode = note.noteCodeOnPostArp[n];
		if (noteCode == ARP_NOTE_NONE) {
			break;
		}
		// At most one entry per note code can be waiting: onNoteEvent cancels any older entry for
		// the same note before scheduling a new one.
		for (PendingOff& p : pending_) {
			if (p.active && p.awaitingChannel && p.noteCode == noteCode) {
				p.outputMemberChannel = note.outputMemberChannel[n];
				p.awaitingChannel = false;
			}
		}
	}
}

int32_t GateTimeFx::tick(const MidiFxContext& context, uint32_t clipCurrentPos, ArpReturnInstruction& instruction) {
	// Not gated on `enabled` or on `arpIsOn`: notes scheduled before either changed still have to
	// be released. Switching an effect off must not strand its outstanding note-offs.
	bool rewound = false;
	const int32_t elapsed = clock_.advance(clipCurrentPos, context.reversed, rewound, context.songTick);

	bool anyActive = false;
	for (const PendingOff& p : pending_) {
		anyActive |= p.active;
	}
	if (!anyActive) {
		return kNoEvent;
	}

	// Elapsed ticks since the last visit.
	//
	// A rewind - clip loop, or the transport jumping backwards - means the note this was
	// scheduled against is about to be retriggered or has already been cut, so release everything
	// rather than try to be clever about it. An early note-off is a short note; a note-off that
	// never comes is a stuck note, and only one of those two generates a bug report. This matters
	// more now than it did when the effect could only shorten: a note held past the loop point has
	// nothing else in the system that will ever release it.
	//
	// No previous position is NOT a rewind. It means this is the first visit and no time has
	// passed yet, so establish the baseline and leave the queue alone. Firing here would release
	// every note scheduled since the last flush the instant the clock next ran.
	//
	// Entries scheduled since the last visit (`fresh`) are exempt from both: their note started on
	// this very tick - at the loop point itself when this is a rewind - so nothing has elapsed for
	// them. Charging them the gap since the last visit cut every gate short by that gap, and at
	// the loop point the downbeat note's gate fired the instant it started (review 2.3).
	//
	// With the song's tick count (playback), elapsed time is right across a loop point, so a note
	// whose longer gate runs past the loop end keeps its full length and is released when its time
	// is up; a same-pitch note starting at the loop point releases it first (below). Firing
	// everything at the loop point cut those notes there, every pass (review MFX-1). Without a song
	// tick (tests, no clock) a loop point still releases everything, as before.
	const bool fireEverything = rewound && context.songTick < 0;

	// Start at the first free slot, not at zero. With the arp on this instruction may already
	// carry the arp's own note-offs, and overwriting them would strand arpeggiated notes. The
	// dispatch loop stops at the first ARP_NOTE_NONE, so the free slots are the tail.
	uint32_t emitted = 0;
	while (emitted < ARP_MAX_INSTRUCTION_NOTES && instruction.noteCodeOffPostArp[emitted] != ARP_NOTE_NONE) {
		emitted++;
	}

	int32_t soonest = kNoEvent;
	for (PendingOff& p : pending_) {
		if (!p.active) {
			continue;
		}

		// The same note starting again in this very instruction (a Delay echo or Retrig hit of it). Release the held
		// one now: every tick path dispatches an instruction's note-offs before its note-ons, so this goes out ahead
		// of the new note and cannot cut it. It used to be dropped (relying on the new note's own release), which
		// left MIDI gear that stacks same-key note-ons with an extra note on (fix #31).
		if (p.holdingPastWrittenEnd && instruction.arpNoteOn != nullptr) {
			bool retriggered = false;
			for (uint32_t n = 0; n < ARP_MAX_INSTRUCTION_NOTES; n++) {
				if (instruction.arpNoteOn->noteCodeOnPostArp[n] == ARP_NOTE_NONE) {
					break;
				}
				retriggered |= instruction.arpNoteOn->noteCodeOnPostArp[n] == p.noteCode;
			}
			if (retriggered) {
				if (!emitOwed(p, instruction, emitted)) {
					soonest = 0; // out of room: come straight back on this same tick for the rest
				}
				continue;
			}
		}

		if (p.fresh) {
			p.fresh = false;
			if (p.ticksRemaining > 0) {
				soonest = std::min(soonest, p.ticksRemaining);
				continue;
			}
		}
		else {
			p.ticksRemaining -= elapsed;
		}
		if (!fireEverything && p.ticksRemaining > 0) {
			soonest = std::min(soonest, p.ticksRemaining);
			continue;
		}
		if (!emitOwed(p, instruction, emitted)) {
			// The instruction only carries four note-offs. Come straight back for the rest rather
			// than dropping them - returning 0 asks to be actioned again on this same tick.
			soonest = 0;
		}
	}
	return soonest;
}

bool GateTimeFx::flush(const MidiFxContext& /*context*/, ArpReturnInstruction& instruction) {
	// Two kinds of entry, two answers.
	//
	// A shortened note's pending note-off is dropped without emitting. Flush happens when the
	// transport or the clip stops, and those paths already cut every sounding note by other means;
	// emitting here would send note-offs for notes that are already gone.
	//
	// A note held past its written end is the opposite case. Its real note-off was swallowed, so
	// nothing else in the system is going to release it, and the stop path cannot know about it.
	// That one is emitted.
	bool moreToDo = false;
	uint32_t emitted = 0;
	while (emitted < ARP_MAX_INSTRUCTION_NOTES && instruction.noteCodeOffPostArp[emitted] != ARP_NOTE_NONE) {
		emitted++;
	}

	for (PendingOff& p : pending_) {
		if (!p.active) {
			continue;
		}
		if (!p.holdingPastWrittenEnd) {
			p.active = false;
			continue;
		}
		if (!emitOwed(p, instruction, emitted)) {
			moreToDo = true;
		}
	}

	clock_.reset();
	return moreToDo;
}

} // namespace deluge::modulation::midi_fx
