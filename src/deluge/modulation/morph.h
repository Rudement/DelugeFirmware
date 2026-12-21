/*
 * Song-wide snapshot morph.
 *
 * Capture stamps the value of every parameter in the song. Capture again and the two are
 * diffed: only the parameters that actually changed between the two stamps are kept, and the
 * MORPH param crossfades that short list.
 *
 * It rolls. Every capture after the first becomes the new B, and the state you stamped
 * previously becomes the A -- so one press always leaves you morphing between the last two
 * things you stamped, and you never have to close a pair before starting the next one.
 *
 * The diff is the whole trick. A song is several thousand parameters across every clip and
 * every kit row, and writing all of them from the audio render path is not viable. What you
 * actually tweaked between two stamps is a few dozen.
 *
 * Phase 2 keeps every capture. Captures fill a bank of 16 numbered slots, and cue() makes any
 * one of them the morph target, sweeping from wherever the song is right now. The rolling pair
 * above is what the bank does on its own: each capture is morphed against the slot captured or
 * cued before it.
 *
 * The bank is one full baseline -- the walk taken at the first capture -- plus, for every slot, only
 * the baseline positions where it differs from that baseline. Sixteen full walks would be 768KB;
 * this is the baseline plus whatever you actually changed.
 *
 * Every baseline position belongs to an OWNER: the song, a clip, a kit row (clip + drum) or one CC
 * of a MIDI clip. Owners are recognised by what they are (clip, instrument, drum, CC), never by
 * where they sit in the song, so moving a clip row or a kit row, adding a track, a kit row or a new
 * MIDI CC moves nothing in the bank. Something new is appended to the baseline at the next capture;
 * slots captured before it simply do not know it, and the morph leaves it alone. A track whose
 * instrument was swapped for another preset is a different owner, so the old values never land on
 * the new sound. Owners are only ever compared, never dereferenced.
 *
 * Nothing here holds a pointer that is followed: every apply() re-walks the live song.
 */

#pragma once

#include <cstdint>

class Clip;
class Deserializer;
class Serializer;
class Song;
class ModControllable;
class NoteRow;
class ParamManager;
class TimelineCounter;

/// What a delta actually points at. Almost everything is a param; saturation is not.
enum class MorphTarget : uint8_t {
	UNPATCHED,
	PATCHED,
	/// A value in a MIDI clip's MIDIParamCollection. The param id is the CC number.
	MIDI_CC,
	/// ModControllableAudio::clippingAmount -- a plain uint8_t member, not a param, so it
	/// lives in no ParamSet and the param walk cannot see it. It is the only *continuous*
	/// value in that position; the other non-param members (lpfMode, hpfMode, filterRoute,
	/// modFXType_) are discrete and have no meaningful halfway point, so they stay out.
	CLIPPING,
};

/// One value that differs between the two ends of the morph. Holds a BASELINE position, never a
/// pointer: apply() re-walks the song, finds the position's owner by identity and takes its pointers
/// live, because clips, kit rows and ParamManagers are freed and moved by ordinary edits while a
/// morph is armed.
struct MorphDelta {
	int32_t index; ///< baseline position
	int32_t valueA;
	int32_t valueB;
};

/// Who a run of baseline positions belongs to. Pointers are identity only: compared, never followed,
/// so a freed clip or instrument can't be reached through them.
struct MorphOwnerKey {
	uintptr_t tc;     ///< the Song or the Clip
	uintptr_t output; ///< the clip's instrument (0 for the song); a preset change makes a new owner
	uintptr_t drum;   ///< kit row's drum, else 0
	uint8_t kind;     ///< 0 song, 1 clip or kit row, 2 one MIDI CC
	uint8_t cc;       ///< the CC for kind 2, else 0
};

struct MorphOwner {
	MorphOwnerKey key;
	int32_t start; ///< first baseline position
	int32_t size;  ///< positions it occupies (a MIDI CC owner is 1)
	/// Its clip, instrument or drum was freed (Morph::forget). A new object at the same address is a
	/// new owner, never this one.
	bool dead = false;
};

/// The deltas of one owner, for apply().
struct MorphDeltaGroup {
	int32_t owner; ///< index into the owner table
	int32_t first; ///< first delta
	int32_t count;
};

constexpr int32_t kMorphNumSlots = 16;

/// The slot selector is an ordinary 0-128 knob param. Sixteen slots sit on every eighth knob
/// position (-64, -56 ... +56), and View steps the knob a whole slot per click, so each detent
/// is exactly one slot. Reading rounds down, so an automated or MIDI value between detents still
/// lands on a slot.
constexpr int32_t kMorphSlotKnobStep = 8;

[[nodiscard]] constexpr int32_t morphSlotFromKnobPos(int32_t knobPos) {
	int32_t slot = (knobPos + 64) / kMorphSlotKnobStep;
	return slot < 0 ? 0 : (slot >= kMorphNumSlots ? kMorphNumSlots - 1 : slot);
}

[[nodiscard]] constexpr int32_t morphSlotToKnobPos(int32_t slot) {
	return -64 + slot * kMorphSlotKnobStep;
}

/// Same conversion ParamCollection::paramValueToKnobPos does, for callers holding a raw value.
[[nodiscard]] constexpr int32_t morphSlotFromValue(int32_t value) {
	int32_t knobPos = (value >= static_cast<int32_t>(0x80000000u - (1u << 24))) ? 64 : ((value + (1 << 24)) >> 25);
	return morphSlotFromKnobPos(knobPos);
}

/// One baseline position where a slot differs from the baseline. With kMorphUnknown set in the index
/// it is instead a run of positions the slot has no value for (their owner wasn't in the song when
/// the slot was captured), and value is the run's length. Only ever in memory: files hold plain entries.
struct MorphSlotEntry {
	int32_t index; ///< baseline position, possibly | kMorphUnknown
	int32_t value; ///< the value, or the run length
};

constexpr uint32_t kMorphUnknown = 0x80000000u;

/// A captured state, stored as its differences from the baseline. Entries are in ascending
/// position order, so a slot is read with a forward merge or a binary search.
struct MorphSlot {
	MorphSlotEntry* entries = nullptr;
	int32_t count = 0;
	/// Baseline positions at or past this were added after the slot was captured: it has no value there.
	int32_t known = 0;
	bool used = false;
};

class Morph {
public:
	/// One press of the capture command: stamp the song into the first empty slot and morph
	/// from the slot captured or cued before it. BANK FULL once all sixteen are used.
	void capture();

	/// Make slot `slot` (0-based) the B end, with the song as it is right now as the A end.
	/// Returns false if the slot is empty or the bank had to be thrown away.
	bool cue(int32_t slot);

	/// Name the slot at one end of the sweep, for when the upper knob lands on 0 (A) or 50 (B).
	/// Does nothing while no morph is armed.
	void showEnd(bool atB);

	/// Say what is in a slot, for the selector knob. Does not change anything.
	void showSlot(int32_t slot);

	/// Stamp the song into slot `slot` (0-based), replacing whatever it held. The deliberate way
	/// to reuse a slot once the bank is full; the other fifteen are untouched.
	void replaceSlot(int32_t slot);

	/// Once per audio render window from Song::renderAudio. Returns immediately unless the
	/// morph position has actually moved.
	void apply();

	/// Drop everything. Called on song load and whenever the pointers could go stale.
	void clear();

	/// A clip, instrument or drum is about to be freed. Whatever the bank holds for it is never
	/// matched again, so something new allocated at the same address can't inherit its values.
	/// Compares only; never follows the pointer.
	void forget(void const* object);

	/// Saving and loading the bank with the song. writeToFile() is called while the current song is
	/// written. Reading happens into the song being loaded, which is not current yet, so the slots are
	/// held as pending and only become the bank in adoptPending(), once that song is current.
	void writeToFile(Serializer& writer);
	void beginReading(Song* song);
	void readSlotFromFile(Deserializer& reader);
	void adoptPending();
	void discardPending();

	[[nodiscard]] bool isArmed() const { return numDeltas > 0; }
	[[nodiscard]] bool hasSnapshot() const { return baseline != nullptr; }
	[[nodiscard]] int32_t getNumDeltas() const { return numDeltas; }
	[[nodiscard]] int32_t getNumSlotsUsed() const { return numSlotsUsed; }
	[[nodiscard]] bool isSlotUsed(int32_t slot) const { return slot >= 0 && slot < kMorphNumSlots && slots[slot].used; }

private:
	/// Park the morph position at one end, so the knob agrees with what is sounding.
	void setPosition(int32_t raw);

	/// Shared body of capture() and replaceSlot(); targetSlot < 0 means the first empty slot.
	void captureInto(int32_t targetSlot);

	void freeBank();
	void freeDeltas();

	/// Owner table lookup. Returns the owner index, or -1.
	[[nodiscard]] int32_t findOwner(MorphOwnerKey const& key, int32_t size) const;
	void rebuildOwnerOrder();
	/// After deltas are set: group them by owner for apply(). False if out of memory (deltas freed).
	bool buildGroups();
	/// A slot's value at a baseline position. False if the slot has no value there.
	bool slotValue(MorphSlot const& slot, int32_t index, int32_t& value) const;
	/// Re-express the baseline and every slot against the song as it is now (what a save and reload
	/// does). `now`/`present` cover the current baseline. False (nothing changed) if out of memory or a
	/// slot would be too large.
	bool rebase(int32_t const* now, uint32_t const* present);

	/// The walk taken at the first capture. A hidden reference, never rewritten: every slot's
	/// entries index into it, so replacing any slot -- including the first -- moves no other.
	int32_t* baseline = nullptr;
	int32_t baselineCount = 0;
	/// One entry per owner, in baseline order (starts ascending).
	MorphOwner* owners = nullptr;
	int32_t numOwners = 0;
	/// Owner indices sorted by key, for lookup.
	int32_t* ownerOrder = nullptr;
	MorphSlot slots[kMorphNumSlots]{};
	int32_t numSlotsUsed = 0;
	/// The slot the next capture morphs FROM: whichever was captured or cued last.
	int32_t referenceSlot = -1;

	MorphDelta* deltas = nullptr;
	int32_t numDeltas = 0;
	/// The deltas grouped by owner, sorted by owner key.
	MorphDeltaGroup* groups = nullptr;
	int32_t numGroups = 0;
	/// The slot numbers shown at each end of the sweep: 0 on the knob is A, 50 is B.
	int32_t endSlotA = -1;
	int32_t endSlotB = -1;
	/// The A end is the previous version of endSlotA (you replaced the slot you were on).
	bool endAIsOld = false;

	/// Slots read from a song file that is still loading. See adoptPending().
	Song* pendingSong = nullptr;
	int32_t pendingWalkCount = -1;
	int32_t pendingEndA = -1; ///< saved upper-knob ends, re-armed on load
	int32_t pendingEndB = -1;
	MorphSlot pendingSlots[kMorphNumSlots]{};
	int32_t lastAppliedPos = 0;
	bool everApplied = false;
	uint8_t applyDivider = 0;
};

extern Morph morph;
