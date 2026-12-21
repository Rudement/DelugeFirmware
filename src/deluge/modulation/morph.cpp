#include "modulation/morph.h"

#include "definitions_cxx.hpp"
#include "gui/ui_timer_manager.h"
#include "gui/views/view.h"
#include "hid/display/display.h"
#include "memory/general_memory_allocator.h"
#include "model/clip/clip.h"
#include "model/clip/clip_array.h"
#include "model/clip/instrument_clip.h"
#include "model/drum/drum.h"
#include "model/mod_controllable/mod_controllable_audio.h"
#include "model/model_stack.h"
#include "model/note/note_row.h"
#include "model/output.h"
#include "model/song/song.h"
#include "modulation/automation/auto_param.h"
#include "modulation/midi/midi_param.h"
#include "modulation/midi/midi_param_collection.h"
#include "modulation/params/param.h"
#include "modulation/params/param_manager.h"
#include "modulation/params/param_set.h"
#include "storage/storage_manager.h"
#include "util/cfunctions.h"
#include <cstring>
#include <type_traits>

namespace params = deluge::modulation::params;

Morph morph{};

namespace {

/// Popups carry their numbers: the delta count on arm, and both walk counts when the two
/// captures could not be compared. Knowing "armed, 37 values" versus "armed, 2" is the
/// difference between understanding a morph and guessing at it.
char popupBuffer[48];

char const* withNumber(char const* label, int32_t n) {
	strcpy(popupBuffer, label);
	intToString(n, popupBuffer + strlen(popupBuffer), 1);
	return popupBuffer;
}

/// The default popup lasts 800ms, which is not long enough to read a sentence with two
/// numbers in it while your hands are still on the knob. Ask for a persistent popup, then
/// set the dismissal timer by hand so it still clears itself.
void showResult(char const* text) {
	display->displayPopup(text, 0);
	uiTimerManager.setTimer(TimerName::DISPLAY, 3000);
}

/// A sanity cap on one walk, not a working size: every walk buffer is sized to the song it
/// is taken from. Real songs run to tens of thousands of params -- every clip and every kit row
/// carries its own set of around a hundred -- and 12000, the phase 1 figure, refused most of
/// them. 262144 values is 1MB.
constexpr int32_t kMaxSnapshotValues = 262144;

/// If more than this many params changed between two captures, the user did something other
/// than tweak -- loaded a different song, swapped an instrument. Refuse rather than morph
/// two unrelated states into each other.
constexpr int32_t kMaxDeltas = 512;

/// A 7-bit CC cannot produce more than 128 distinct positions across a sweep, so applying on
/// every render window is wasted work.
constexpr uint8_t kApplyEveryNWindows = 8;

/// Visit every param in one ParamManager.
///
/// Guarded the way every param lookup in this tree now has to be: a ParamManager that is
/// missing its collections freezes on E410/E411, and this runs from the audio render path.
template <typename F>
void visitParamManager(TimelineCounter* tc, ModControllable* mc, ParamManager* pm, NoteRow* nr, int32_t noteRowId,
                       bool isSong, bool isMidi, F&& fn) {
	if (!tc || !mc || !pm || !pm->containsAnyMainParamCollections()) {
		return;
	}
	if (isMidi) {
		MIDIParamCollection* midi = pm->getMIDIParamCollection();
		for (int32_t i = 0; i < midi->params.getNumElements(); i++) {
			MIDIParam* param = midi->params.getElement(i);
			fn(tc, mc, pm, nr, noteRowId, MorphTarget::MIDI_CC, param->cc, param->param.getCurrentValue());
		}
		return;
	}

	// Saturation, first, so it keeps a stable position in the walk. Every ModControllable the
	// walk reaches is a ModControllableAudio -- the output-type filter in walkSong() excludes
	// MIDI and CV, which are the only ones that are not.
	fn(tc, mc, pm, nr, noteRowId, MorphTarget::CLIPPING, 0,
	   static_cast<int32_t>(static_cast<ModControllableAudio*>(mc)->clippingAmount));

	UnpatchedParamSet* unpatched = pm->getUnpatchedParamSet();
	if (unpatched) {
		int32_t n = unpatched->getNumParams();
		for (int32_t p = 0; p < n; p++) {
			// The morph position and the slot selector must never be things the morph morphs.
			if (isSong && (p == params::UNPATCHED_MORPH || p == params::UNPATCHED_MORPH_SLOT)) {
				continue;
			}
			fn(tc, mc, pm, nr, noteRowId, MorphTarget::UNPATCHED, p, unpatched->getValue(p));
		}
	}

	if (pm->containsPatchedParamCollections()) {
		PatchedParamSet* patched = pm->getPatchedParamSet();
		if (patched) {
			int32_t n = patched->getNumParams();
			for (int32_t p = 0; p < n; p++) {
				fn(tc, mc, pm, nr, noteRowId, MorphTarget::PATCHED, p, patched->getValue(p));
			}
		}
	}
}

/// Visit every param OWNER in the song -- the song itself, each clip, each Sound kit row -- in a
/// fixed order, with the pointers as they are right now.
template <typename F>
void walkOwners(F&& fn) {
	Song* song = currentSong;
	if (!song) {
		return;
	}

	// The song's own FX.
	fn(song, &song->globalEffectable, &song->paramManager, nullptr, 0, true, false);

	ClipArray* arrays[2] = {&song->sessionClips, &song->arrangementOnlyClips};
	// Keep the original audio-owner walk as an exact prefix. Saved banks from before MIDI CC
	// support use these positions, so inserting MIDI clips among them would reinterpret every
	// later entry. MIDI owners are appended in a second pass below.
	for (ClipArray* array : arrays) {
		for (int32_t i = 0; i < array->getNumElements(); i++) {
			Clip* clip = array->getClipAtIndex(i);
			if (!clip || !clip->output) {
				continue;
			}

			// Sounds and audio clips keep an UnpatchedParamSet in summaries[0].
			// setupMIDI() puts a MIDIParamCollection there instead and sets the SAME
			// expressionParamSetOffset as setupUnpatched(), so containsAnyMainParamCollections()
			// waves a MIDI or CV clip straight through and getUnpatchedParamSet() casts the
			// wrong type. getNumParams() then reads garbage and the loop walks off the end of
			// memory -- a hard fault, with no error code to tell you where.
			OutputType outputType = clip->output->type;
			if (outputType != OutputType::SYNTH && outputType != OutputType::KIT && outputType != OutputType::AUDIO) {
				continue;
			}

			fn(clip, clip->output->toModControllable(), &clip->paramManager, nullptr, 0, false, false);

			// Kit rows carry a ParamManager each -- that is where a drum's own filter,
			// envelopes and FX actually live.
			if (clip->type == ClipType::INSTRUMENT && clip->output->type == OutputType::KIT) {
				auto* instrumentClip = static_cast<InstrumentClip*>(clip);
				for (int32_t j = 0; j < instrumentClip->noteRows.getNumElements(); j++) {
					NoteRow* noteRow = instrumentClip->noteRows.getElement(j);
					// Same trap one level down: a MIDI or gate drum's row has no
					// UnpatchedParamSet either.
					if (!noteRow || !noteRow->drum || noteRow->drum->type != DrumType::SOUND) {
						continue;
					}
					fn(clip, noteRow->drum->toModControllable(), &noteRow->paramManager, noteRow, j, false, false);
				}
			}
		}
	}

	// MIDI CC values form a tail after the unchanged audio walk. MIDIParamVector is ordered by CC,
	// so this stays deterministic across capture, apply, save, and load.
	for (ClipArray* array : arrays) {
		for (int32_t i = 0; i < array->getNumElements(); i++) {
			Clip* clip = array->getClipAtIndex(i);
			if (clip && clip->output && clip->output->type == OutputType::MIDI_OUT) {
				fn(clip, clip->output->toModControllable(), &clip->paramManager, nullptr, 0, false, true);
			}
		}
	}
}

/// Visit every param in the song: walkOwners, one visitParamManager per owner.
///
/// The order is only relied on in the song file, where positions are the order the saved song
/// walks. In memory, values are matched to the bank by owner (walkMapped), so moving a clip row or
/// a kit row changes nothing.
template <typename F>
void walkSong(F&& fn) {
	walkOwners([&](TimelineCounter* tc, ModControllable* mc, ParamManager* pm, NoteRow* nr, int32_t noteRowId,
	               bool isSong, bool isMidi) { visitParamManager(tc, mc, pm, nr, noteRowId, isSong, isMidi, fn); });
}

/// How many walk positions one owner occupies, and which param each one is -- without visiting
/// the params. Must agree exactly with visitParamManager(): CLIPPING first, then the unpatched
/// params (less the two the song skips), then the patched ones. This is what lets apply() jump
/// straight to the handful of positions it writes instead of stepping through every param in
/// the song, which on a big song is tens of thousands of calls on the audio path.
struct OwnerLayout {
	int32_t numUnpatched = 0;        ///< in the set
	int32_t numUnpatchedEmitted = 0; ///< in the walk
	int32_t numPatched = 0;
	bool isSong = false;
	bool isMidi = false;
	MIDIParamCollection* midi = nullptr;
	bool valid = false;

	[[nodiscard]] int32_t size() const {
		return valid ? (isMidi ? midi->params.getNumElements() : 1 + numUnpatchedEmitted + numPatched) : 0;
	}

	void locate(int32_t offset, MorphTarget& target, int32_t& paramId) const {
		if (isMidi) {
			target = MorphTarget::MIDI_CC;
			paramId = midi->params.getElement(offset)->cc;
			return;
		}
		if (offset == 0) {
			target = MorphTarget::CLIPPING;
			paramId = 0;
			return;
		}
		offset -= 1;
		if (offset < numUnpatchedEmitted) {
			target = MorphTarget::UNPATCHED;
			paramId = offset;
			if (isSong) {
				// The two skipped ids, ascending, so each shift is seen by the next test.
				if (paramId >= params::UNPATCHED_MORPH) {
					paramId++;
				}
				if (paramId >= params::UNPATCHED_MORPH_SLOT) {
					paramId++;
				}
			}
			return;
		}
		target = MorphTarget::PATCHED;
		paramId = offset - numUnpatchedEmitted;
	}
};

OwnerLayout layoutOf(TimelineCounter* tc, ModControllable* mc, ParamManager* pm, bool isSong, bool isMidi) {
	OwnerLayout layout;
	layout.isSong = isSong;
	layout.isMidi = isMidi;
	if (!tc || !mc || !pm || !pm->containsAnyMainParamCollections()) {
		return layout;
	}
	layout.valid = true;
	if (isMidi) {
		layout.midi = pm->getMIDIParamCollection();
		return layout;
	}
	UnpatchedParamSet* unpatched = pm->getUnpatchedParamSet();
	if (unpatched) {
		layout.numUnpatched = unpatched->getNumParams();
		layout.numUnpatchedEmitted = layout.numUnpatched;
		if (isSong) {
			layout.numUnpatchedEmitted -= (params::UNPATCHED_MORPH < layout.numUnpatched) ? 1 : 0;
			layout.numUnpatchedEmitted -= (params::UNPATCHED_MORPH_SLOT < layout.numUnpatched) ? 1 : 0;
		}
	}
	if (pm->containsPatchedParamCollections()) {
		PatchedParamSet* patched = pm->getPatchedParamSet();
		if (patched) {
			layout.numPatched = patched->getNumParams();
		}
	}
	return layout;
}

/// The number of positions a full walk would produce, at the cost of one call per owner.
int32_t countSong() {
	int32_t total = 0;
	walkOwners([&](TimelineCounter* tc, ModControllable* mc, ParamManager* pm, NoteRow*, int32_t, bool isSong,
	               bool isMidi) { total += layoutOf(tc, mc, pm, isSong, isMidi).size(); });
	return total;
}

/// Number of positions appended by MIDI CC support. Used only to recognize an older saved bank
/// whose walk is the unchanged audio prefix of the current walk.
int32_t countMidiTail() {
	Song* song = currentSong;
	if (!song) {
		return 0;
	}
	int32_t total = 0;
	ClipArray* arrays[2] = {&song->sessionClips, &song->arrangementOnlyClips};
	for (ClipArray* array : arrays) {
		for (int32_t i = 0; i < array->getNumElements(); i++) {
			Clip* clip = array->getClipAtIndex(i);
			if (clip && clip->output && clip->output->type == OutputType::MIDI_OUT
			    && clip->paramManager.containsAnyMainParamCollections()) {
				total += clip->paramManager.getMIDIParamCollection()->params.getNumElements();
			}
		}
	}
	return total;
}

/// A slot is sparse, so it can differ from the baseline in more places than one morph can
/// carry: you drift further from slot 1 with every capture. 2048 entries is 16KB. Past this a
/// capture re-bases the bank on the song as it is now (Morph::rebase), which is what a save and
/// reload does anyway.
constexpr int32_t kMaxSlotEntries = 2048;

/// A slot can differ from the current baseline in more places once the bank has been re-based or
/// saved and reloaded. 8192 entries is 64KB in memory, 128KB of hex in the file.
constexpr int32_t kMaxSavedEntries = 8192;

[[nodiscard]] int32_t entryPos(MorphSlotEntry const& e) {
	return static_cast<int32_t>(static_cast<uint32_t>(e.index) & ~kMorphUnknown);
}

[[nodiscard]] bool entryUnknown(MorphSlotEntry const& e) {
	return (static_cast<uint32_t>(e.index) & kMorphUnknown) != 0;
}

/// One past the last position an entry covers. A "no value" entry covers a run: its value is the length.
[[nodiscard]] int32_t entryEnd(MorphSlotEntry const& e) {
	return entryPos(e) + (entryUnknown(e) ? e.value : 1);
}

/// Build a slot's entries over positions [0, n): a value wherever get() gives one that differs from
/// base, and one "no value" run for each stretch where get() gives none. Returns the entry count;
/// with out == nullptr it only counts. get() is called once per position, in ascending order.
template <typename Get>
int32_t buildSlotEntries(int32_t n, int32_t const* base, Get&& get, MorphSlotEntry* out) {
	int32_t e = 0;
	int32_t runEnd = -1; // one past the "no value" run being extended, or -1
	for (int32_t i = 0; i < n; i++) {
		int32_t v = 0;
		if (!get(i, v)) {
			if (runEnd == i) {
				if (out) {
					out[e - 1].value++;
				}
			}
			else {
				if (out) {
					out[e] = MorphSlotEntry{static_cast<int32_t>(static_cast<uint32_t>(i) | kMorphUnknown), 1};
				}
				e++;
			}
			runEnd = i + 1;
			continue;
		}
		if (v != base[i]) {
			if (out) {
				out[e] = MorphSlotEntry{i, v};
			}
			e++;
		}
	}
	return e;
}

[[nodiscard]] bool keyLess(MorphOwnerKey const& a, MorphOwnerKey const& b) {
	if (a.tc != b.tc) {
		return a.tc < b.tc;
	}
	if (a.output != b.output) {
		return a.output < b.output;
	}
	if (a.drum != b.drum) {
		return a.drum < b.drum;
	}
	if (a.kind != b.kind) {
		return a.kind < b.kind;
	}
	return a.cc < b.cc;
}

/// Same owner, ignoring which CC: all of one MIDI clip's CC owners.
[[nodiscard]] bool sameOwnerAnyCc(MorphOwnerKey const& a, MorphOwnerKey const& b) {
	return a.tc == b.tc && a.output == b.output && a.drum == b.drum && a.kind == b.kind;
}

[[nodiscard]] bool keyEqual(MorphOwnerKey const& a, MorphOwnerKey const& b) {
	return sameOwnerAnyCc(a, b) && a.cc == b.cc;
}

/// Who an owner the walk is visiting is. Identity only -- the pointers are never followed later.
/// For a MIDI owner the cc is filled in per value.
MorphOwnerKey keyOf(TimelineCounter* tc, NoteRow* nr, bool isSong, bool isMidi) {
	MorphOwnerKey key{};
	key.tc = reinterpret_cast<uintptr_t>(tc);
	if (!isSong) {
		key.output = reinterpret_cast<uintptr_t>(static_cast<Clip*>(tc)->output);
	}
	key.drum = nr ? reinterpret_cast<uintptr_t>(nr->drum) : 0;
	key.kind = isSong ? 0 : (isMidi ? 2 : 1);
	return key;
}

/// How many owner-table entries the live song would need: one per param owner, one per MIDI CC.
int32_t countOwnerRecords() {
	int32_t total = 0;
	walkOwners(
	    [&](TimelineCounter* tc, ModControllable* mc, ParamManager* pm, NoteRow*, int32_t, bool isSong, bool isMidi) {
		    OwnerLayout layout = layoutOf(tc, mc, pm, isSong, isMidi);
		    if (layout.valid) {
			    total += isMidi ? layout.size() : 1;
		    }
	    });
	return total;
}

/// A non-owning reference to a callable. Lets walkMapped be compiled once instead of once per caller:
/// the firmware image has only a few KB to spare before the bootloader can no longer load it.
template <typename Sig>
class FnRef;
template <typename R, typename... A>
class FnRef<R(A...)> {
public:
	template <typename F>
	FnRef(F&& f) // NOLINT: implicit on purpose, so callers pass lambdas directly
	    : obj_(const_cast<void*>(static_cast<void const*>(&f))),
	      call_([](void* o, A... a) -> R { return (*static_cast<std::remove_reference_t<F>*>(o))(a...); }) {}
	R operator()(A... a) const { return call_(obj_, a...); }

private:
	void* obj_;
	R (*call_)(void*, A...);
};

/// Sort records of `size` bytes (at most 16) with `less`. One small shell sort for every list Morph
/// sorts (owner index, delta groups, deltas), in place of a std::sort instantiation per list --
/// again for the image size. Runs on the UI thread only; lists are at most a few thousand long.
void sortRecords(void* base, int32_t n, int32_t size, bool (*less)(void const*, void const*, void const*),
                 void const* ctx) {
	auto* b = static_cast<uint8_t*>(base);
	uint8_t tmp[16];
	for (int32_t gap = n >> 1; gap > 0; gap >>= 1) {
		for (int32_t i = gap; i < n; i++) {
			memcpy(tmp, b + i * size, size);
			int32_t j = i;
			while (j >= gap && less(tmp, b + (j - gap) * size, ctx)) {
				memcpy(b + j * size, b + (j - gap) * size, size);
				j -= gap;
			}
			memcpy(b + j * size, tmp, size);
		}
	}
}

static_assert(sizeof(MorphDelta) <= 16 && sizeof(MorphDeltaGroup) <= 16, "sortRecords buffer");

/// Walk the live song against an owner table, in walk order. For every live value:
/// onValue(baseline position, or -1 if the table doesn't have it, value). Before the values of an
/// owner the table doesn't have: onNewOwner(key, size). find(key, size) returns the owner's first
/// baseline position, or -1.
[[gnu::noinline]] void walkMapped(FnRef<int32_t(MorphOwnerKey const&, int32_t)> find,
                                  FnRef<void(MorphOwnerKey const&, int32_t)> onNewOwner,
                                  FnRef<void(int32_t, int32_t)> onValue) {
	walkOwners([&](TimelineCounter* tc, ModControllable* mc, ParamManager* pm, NoteRow* nr, int32_t noteRowId,
	               bool isSong, bool isMidi) {
		OwnerLayout layout = layoutOf(tc, mc, pm, isSong, isMidi);
		if (!layout.valid) {
			return;
		}
		MorphOwnerKey key = keyOf(tc, nr, isSong, isMidi);
		if (isMidi) {
			for (int32_t i = 0; i < layout.midi->params.getNumElements(); i++) {
				MIDIParam* param = layout.midi->params.getElement(i);
				key.cc = param->cc;
				int32_t pos = find(key, 1);
				if (pos < 0) {
					onNewOwner(key, 1);
				}
				onValue(pos, param->param.getCurrentValue());
			}
			return;
		}
		const int32_t start = find(key, layout.size());
		if (start < 0) {
			onNewOwner(key, layout.size());
		}
		int32_t k = 0;
		visitParamManager(tc, mc, pm, nr, noteRowId, isSong, false,
		                  [&](TimelineCounter*, ModControllable*, ParamManager*, NoteRow*, int32_t, MorphTarget,
		                      int32_t, int32_t value) {
			                  onValue(start >= 0 ? start + k : -1, value);
			                  k++;
		                  });
	});
}

/// Reads one slot's values at ascending baseline positions: one forward merge, never a search.
struct SlotCursor {
	MorphSlot const* slot;
	int32_t const* baseline;
	int32_t next = 0;

	/// False if the slot has no value at `index`.
	bool at(int32_t index, int32_t& value) {
		if (index >= slot->known) {
			return false;
		}
		while (next < slot->count && entryEnd(slot->entries[next]) <= index) {
			next++;
		}
		if (next < slot->count && entryPos(slot->entries[next]) <= index) {
			if (entryUnknown(slot->entries[next])) {
				return false; // inside a "no value" run
			}
			value = slot->entries[next].value;
			return true;
		}
		value = baseline[index];
		return true;
	}
};

[[nodiscard]] bool isPresent(uint32_t const* present, int32_t i) {
	return (present[i >> 5] >> (i & 31)) & 1u;
}

/// "SLOT 8", "SLOT 8  moved 12" -- slot numbers are shown one-based, as on the knob.
char const* slotMessage(char const* label, int32_t slot, char const* tail = nullptr, int32_t n = -1) {
	strcpy(popupBuffer, label);
	intToString(slot + 1, popupBuffer + strlen(popupBuffer), 1);
	if (tail) {
		strcat(popupBuffer, tail);
	}
	if (n >= 0) {
		intToString(n, popupBuffer + strlen(popupBuffer), 1);
	}
	return popupBuffer;
}

/// "3 TO 4  moved 12", "3 TO 7  no change" -- names both ends of the morph, so
/// after a press you know what the upper knob sweeps between. fromSlot < 0 means the live song.
char const* fromToMessage(int32_t fromSlot, int32_t toSlot, char const* tail = nullptr, int32_t n = -1,
                          bool fromOld = false) {
	popupBuffer[0] = 0;
	if (fromOld && fromSlot >= 0) {
		strcat(popupBuffer, "OLD "); // replacing the slot you were on: A is its previous version
	}
	if (fromSlot < 0) {
		strcat(popupBuffer, "SLOT "); // nothing to come from: just name the slot
	}
	else {
		intToString(fromSlot + 1, popupBuffer + strlen(popupBuffer), 1);
		strcat(popupBuffer, " TO ");
	}
	intToString(toSlot + 1, popupBuffer + strlen(popupBuffer), 1);
	if (tail) {
		strcat(popupBuffer, tail);
	}
	if (n >= 0) {
		intToString(n, popupBuffer + strlen(popupBuffer), 1);
	}
	return popupBuffer;
}

} // namespace

// Everything Morph does from a button, a menu or the card is compiled for size: none of it is on the
// audio path, and the firmware image has only a few KB to spare before the bootloader can no longer
// load it (fix #17 went 2.8 KB over and hung on the logo). apply() below stays at full speed.
#pragma GCC push_options
#pragma GCC optimize("Os")

void Morph::setPosition(int32_t raw) {
	Song* song = currentSong;
	if (!song) {
		return;
	}

	char stackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(stackMemory, song);
	ModelStackWithThreeMainThings* three = modelStack->addTimelineCounter(song)->addOtherTwoThingsButNoNoteRow(
	    &song->globalEffectable, &song->paramManager);
	if (!three) {
		return;
	}

	ModelStackWithAutoParam* withParam = three->getUnpatchedAutoParamFromId(params::UNPATCHED_MORPH);
	if (!withParam || !withParam->autoParam) {
		return;
	}

	withParam->autoParam->setCurrentValueWithNoReversionOrRecording(withParam, raw);

	// Tell apply() this position is already reflected in the song, so it does not immediately
	// write the whole delta list again for a value nothing actually moved to.
	lastAppliedPos = raw;
	everApplied = true;

	view.setKnobIndicatorLevels();
}

void Morph::freeBank() {
	if (baseline) {
		delugeDealloc(baseline);
		baseline = nullptr;
	}
	baselineCount = 0;
	if (owners) {
		delugeDealloc(owners);
		owners = nullptr;
	}
	if (ownerOrder) {
		delugeDealloc(ownerOrder);
		ownerOrder = nullptr;
	}
	numOwners = 0;
	for (MorphSlot& slot : slots) {
		if (slot.entries) {
			delugeDealloc(slot.entries);
		}
		slot = MorphSlot{};
	}
	numSlotsUsed = 0;
	referenceSlot = -1;
}

void Morph::freeDeltas() {
	// Groups first: apply() reads them to find the deltas.
	numGroups = 0;
	numDeltas = 0;
	if (groups) {
		delugeDealloc(groups);
		groups = nullptr;
	}
	if (deltas) {
		delugeDealloc(deltas);
		deltas = nullptr;
	}
	everApplied = false;
	endSlotA = -1;
	endSlotB = -1;
	endAIsOld = false;
}

int32_t Morph::findOwner(MorphOwnerKey const& key, int32_t size) const {
	int32_t lo = 0;
	int32_t hi = numOwners;
	while (lo < hi) {
		int32_t mid = (lo + hi) >> 1;
		if (keyLess(owners[ownerOrder[mid]].key, key)) {
			lo = mid + 1;
		}
		else {
			hi = mid;
		}
	}
	for (; lo < numOwners && keyEqual(owners[ownerOrder[lo]].key, key); lo++) {
		if (!owners[ownerOrder[lo]].dead && owners[ownerOrder[lo]].size == size) {
			return ownerOrder[lo];
		}
	}
	return -1;
}

void Morph::forget(void const* object) {
	if (!object || numOwners <= 0) {
		return;
	}
	const auto p = reinterpret_cast<uintptr_t>(object);
	for (int32_t i = 0; i < numOwners; i++) {
		MorphOwnerKey const& key = owners[i].key;
		if (key.tc == p || key.output == p || key.drum == p) {
			owners[i].dead = true;
		}
	}
}

void Morph::rebuildOwnerOrder() {
	for (int32_t i = 0; i < numOwners; i++) {
		ownerOrder[i] = i;
	}
	sortRecords(
	    ownerOrder, numOwners, sizeof(int32_t),
	    [](void const* a, void const* b, void const* ctx) {
		    auto const* table = static_cast<MorphOwner const*>(ctx);
		    return keyLess(table[*static_cast<int32_t const*>(a)].key, table[*static_cast<int32_t const*>(b)].key);
	    },
	    owners);
}

bool Morph::buildGroups() {
	numGroups = 0;
	if (groups) {
		delugeDealloc(groups);
		groups = nullptr;
	}
	if (numDeltas <= 0) {
		return true;
	}
	auto* fresh =
	    static_cast<MorphDeltaGroup*>(GeneralMemoryAllocator::get().allocLowSpeed(numDeltas * sizeof(MorphDeltaGroup)));
	if (!fresh) {
		freeDeltas();
		return false;
	}
	// Deltas are in ascending position order and owners tile the baseline in that order, so one
	// forward pass puts each delta with its owner.
	int32_t n = 0;
	int32_t o = 0;
	int32_t lastOwner = -1;
	for (int32_t d = 0; d < numDeltas; d++) {
		const int32_t index = deltas[d].index;
		while (o < numOwners && owners[o].start + owners[o].size <= index) {
			o++;
		}
		if (o >= numOwners || index < owners[o].start) {
			lastOwner = -1; // can't happen: owners cover the whole baseline. Never write what can't be placed.
			continue;
		}
		if (o == lastOwner) {
			fresh[n - 1].count++;
		}
		else {
			fresh[n++] = MorphDeltaGroup{o, d, 1};
			lastOwner = o;
		}
	}
	sortRecords(
	    fresh, n, sizeof(MorphDeltaGroup),
	    [](void const* a, void const* b, void const* ctx) {
		    auto const* table = static_cast<MorphOwner const*>(ctx);
		    return keyLess(table[static_cast<MorphDeltaGroup const*>(a)->owner].key,
		                   table[static_cast<MorphDeltaGroup const*>(b)->owner].key);
	    },
	    owners);
	groups = fresh;
	numGroups = n;
	return true;
}

bool Morph::slotValue(MorphSlot const& slot, int32_t index, int32_t& value) const {
	if (index < 0 || index >= slot.known || index >= baselineCount) {
		return false;
	}
	// The first entry that ends past `index`; it covers `index` if it starts at or before it.
	int32_t lo = 0;
	int32_t hi = slot.count;
	while (lo < hi) {
		int32_t mid = (lo + hi) >> 1;
		if (entryEnd(slot.entries[mid]) <= index) {
			lo = mid + 1;
		}
		else {
			hi = mid;
		}
	}
	if (lo < slot.count && entryPos(slot.entries[lo]) <= index) {
		if (entryUnknown(slot.entries[lo])) {
			return false;
		}
		value = slot.entries[lo].value;
		return true;
	}
	value = baseline[index];
	return true;
}

bool Morph::rebase(int32_t const* now, uint32_t const* present) {
	auto& allocator = GeneralMemoryAllocator::get();
	const int32_t n = baselineCount;
	auto* newBase = static_cast<int32_t*>(allocator.allocLowSpeed((n > 0 ? n : 1) * sizeof(int32_t)));
	if (!newBase) {
		return false;
	}
	// The song as it is now, and the old baseline wherever the song no longer has that owner.
	for (int32_t i = 0; i < n; i++) {
		newBase[i] = isPresent(present, i) ? now[i] : baseline[i];
	}

	// Count first, so nothing changes unless every slot fits.
	int32_t counts[kMorphNumSlots] = {};
	for (int32_t s = 0; s < kMorphNumSlots; s++) {
		if (!slots[s].used) {
			continue;
		}
		SlotCursor cursor{&slots[s], baseline};
		counts[s] =
		    buildSlotEntries(slots[s].known, newBase, [&](int32_t i, int32_t& v) { return cursor.at(i, v); }, nullptr);
		if (counts[s] > kMaxSavedEntries) {
			delugeDealloc(newBase);
			return false;
		}
	}

	MorphSlotEntry* fresh[kMorphNumSlots] = {};
	for (int32_t s = 0; s < kMorphNumSlots; s++) {
		if (counts[s] <= 0) {
			continue;
		}
		fresh[s] = static_cast<MorphSlotEntry*>(allocator.allocLowSpeed(counts[s] * sizeof(MorphSlotEntry)));
		if (!fresh[s]) {
			for (MorphSlotEntry* f : fresh) {
				if (f) {
					delugeDealloc(f);
				}
			}
			delugeDealloc(newBase);
			return false;
		}
		SlotCursor cursor{&slots[s], baseline};
		buildSlotEntries(slots[s].known, newBase, [&](int32_t i, int32_t& v) { return cursor.at(i, v); }, fresh[s]);
	}

	// Every slot keeps exactly the values it had; only what they are stored against changes.
	for (int32_t s = 0; s < kMorphNumSlots; s++) {
		if (!slots[s].used) {
			continue;
		}
		if (slots[s].entries) {
			delugeDealloc(slots[s].entries);
		}
		slots[s].entries = fresh[s];
		slots[s].count = counts[s];
	}
	delugeDealloc(baseline);
	baseline = newBase;
	return true;
}

void Morph::showEnd(bool atB) {
	int32_t slot = atB ? endSlotB : endSlotA;
	if (numDeltas <= 0 || slot < 0) {
		return;
	}
	showResult(slotMessage((!atB && endAIsOld) ? "OLD SLOT " : "SLOT ", slot));
}

void Morph::clear() {
	freeDeltas();
	freeBank();
}

void Morph::showSlot(int32_t slot) {
	if (slot < 0 || slot >= kMorphNumSlots) {
		return;
	}
	showResult(slots[slot].used ? slotMessage("SLOT ", slot) : slotMessage("SLOT ", slot, " empty"));
}

void Morph::capture() {
	captureInto(-1);
}

void Morph::replaceSlot(int32_t slot) {
	if (slot < 0 || slot >= kMorphNumSlots) {
		return;
	}
	captureInto(slot);
}

void Morph::captureInto(int32_t targetSlot) {
	// Capture is reached from a gold-knob press, and the knob's own value popup is throttled
	// and replayed on a timer -- without this, every message below is overwritten by a stale
	// "MORPH: n" a fraction of a second after it appears.
	view.cancelPendingModEncoderValuePopup();

	static char const* kMsgMem[2] = {"MEM", "Out of memory"};
	static char const* kMsgFull[2] = {"FULL", "Song too large to snapshot"};

	// A plain capture takes the first empty slot and never overwrites; a full bank stays full.
	// Replacing is the deliberate gesture for reusing a slot.
	const bool replacing = (targetSlot >= 0);
	int32_t slot = targetSlot;
	if (!replacing) {
		for (int32_t s = 0; s < kMorphNumSlots; s++) {
			if (!slots[s].used) {
				slot = s;
				break;
			}
		}
		if (slot < 0) {
			showResult("BANK FULL");
			return;
		}
	}

	// Size the buffers to this song. The counts are one call per owner, so they cost nothing.
	const int32_t capacity = countSong();
	if (capacity > kMaxSnapshotValues) {
		display->displayPopup(kMsgFull);
		return;
	}
	const int32_t liveOwners = countOwnerRecords();
	const int32_t oldCount = (baseline != nullptr) ? baselineCount : 0;
	const bool havePrev = (baseline != nullptr) && referenceSlot >= 0 && slots[referenceSlot].used;

	auto& allocator = GeneralMemoryAllocator::get();
	// The live value at every baseline position, which positions the song still has, and
	// everything the bank has not seen yet (appended to the baseline if this capture is kept).
	auto* now = static_cast<int32_t*>(allocator.allocLowSpeed((oldCount > 0 ? oldCount : 1) * sizeof(int32_t)));
	auto* present =
	    static_cast<uint32_t*>(allocator.allocLowSpeed(((oldCount + 31) / 32 > 0 ? (oldCount + 31) / 32 : 1) * 4));
	auto* newVals = static_cast<int32_t*>(allocator.allocLowSpeed((capacity > 0 ? capacity : 1) * sizeof(int32_t)));
	auto* newOwners =
	    static_cast<MorphOwner*>(allocator.allocLowSpeed((liveOwners > 0 ? liveOwners : 1) * sizeof(MorphOwner)));
	MorphDelta* newDeltas =
	    havePrev ? static_cast<MorphDelta*>(allocator.allocLowSpeed(kMaxDeltas * sizeof(MorphDelta))) : nullptr;

	auto discard = [&]() {
		for (void* p : {static_cast<void*>(now), static_cast<void*>(present), static_cast<void*>(newVals),
		                static_cast<void*>(newOwners), static_cast<void*>(newDeltas)}) {
			if (p) {
				delugeDealloc(p);
			}
		}
	};
	if (!now || !present || !newVals || !newOwners || (havePrev && !newDeltas)) {
		discard();
		display->displayPopup(kMsgMem);
		return;
	}
	memset(present, 0, ((oldCount + 31) / 32 > 0 ? (oldCount + 31) / 32 : 1) * 4);

	// One walk records the state by owner identity: values the bank already has go to their
	// baseline position wherever the owner now sits in the song; new owners are collected.
	int32_t walked = 0;
	int32_t numNew = 0;
	int32_t numNewOwners = 0;
	bool shapeOk = true;
	walkMapped(
	    [this](MorphOwnerKey const& key, int32_t size) -> int32_t {
		    int32_t o = findOwner(key, size);
		    return (o >= 0) ? owners[o].start : -1;
	    },
	    [&](MorphOwnerKey const& key, int32_t size) {
		    if (numNewOwners < liveOwners) {
			    newOwners[numNewOwners++] = MorphOwner{key, oldCount + numNew, size};
		    }
		    else {
			    shapeOk = false;
		    }
	    },
	    [&](int32_t pos, int32_t value) {
		    walked++;
		    if (pos >= 0) {
			    if (pos < oldCount) {
				    now[pos] = value;
				    present[pos >> 5] |= 1u << (pos & 31);
			    }
		    }
		    else if (numNew < capacity) {
			    newVals[numNew++] = value;
		    }
		    else {
			    shapeOk = false;
		    }
	    });

	// The counts and the walk disagree only if the song changed between them, which it cannot on
	// this thread -- but never trust a buffer size you did not check.
	if (walked != capacity || !shapeOk) {
		discard();
		display->displayPopup(kMsgFull);
		return;
	}

	// First capture: this walk becomes the baseline, and the slot it went into matches it exactly.
	// Nothing to morph from yet.
	if (!baseline) {
		auto* order =
		    static_cast<int32_t*>(allocator.allocLowSpeed((numNewOwners > 0 ? numNewOwners : 1) * sizeof(int32_t)));
		if (!order) {
			discard();
			display->displayPopup(kMsgMem);
			return;
		}
		delugeDealloc(now);
		delugeDealloc(present);
		freeDeltas();
		freeBank();
		// The buffers were sized for the whole song; keep only what this one used.
		if (numNew > 0) {
			allocator.shortenRight(newVals, numNew * sizeof(int32_t));
		}
		if (numNewOwners > 0) {
			allocator.shortenRight(newOwners, numNewOwners * sizeof(MorphOwner));
		}
		baseline = newVals;
		baselineCount = numNew;
		owners = newOwners;
		numOwners = numNewOwners;
		ownerOrder = order;
		rebuildOwnerOrder();
		slots[slot].used = true;
		slots[slot].known = baselineCount;
		numSlotsUsed = 1;
		referenceSlot = slot;
		setPosition(params::kMorphDefault);
		showResult(slotMessage("SLOT ", slot));
		return;
	}

	// The morph from the slot captured or cued last: every value both it and the song have that
	// differs. Something the earlier slot never saw (a track added since) is not part of it.
	int32_t found = 0;
	bool overflowed = false;
	if (havePrev) {
		SlotCursor prev{&slots[referenceSlot], baseline};
		for (int32_t i = 0; i < oldCount; i++) {
			if (!isPresent(present, i)) {
				continue;
			}
			int32_t from;
			if (!prev.at(i, from) || from == now[i]) {
				continue;
			}
			if (found < kMaxDeltas) {
				newDeltas[found++] = MorphDelta{i, from, now[i]};
			}
			else {
				overflowed = true;
			}
		}
	}

	// Too much changed to morph. Refuse and leave the bank and the current morph exactly as they were.
	if (overflowed) {
		discard();
		showResult(withNumber("TOO MANY  moved ", found));
		return;
	}

	// A plain capture identical to the slot it would morph from would only fill the bank with a
	// duplicate, and the current morph is still valid, so leave it armed. Something new in the song
	// (a track, a kit row, a MIDI CC) is worth a slot even with nothing else moved. A replace goes
	// ahead regardless: you asked for that slot to hold this state.
	if (found == 0 && numNew == 0 && !replacing) {
		discard();
		showResult(slotMessage("NO CHANGE  from slot ", referenceSlot));
		return;
	}

	// The new slot: where the song now differs from the baseline, plus one "no value" run wherever
	// owners the bank knows are gone from the song (a deleted track, a swapped preset).
	auto liveValue = [&](int32_t i, int32_t& v) {
		if (!isPresent(present, i)) {
			return false;
		}
		v = now[i];
		return true;
	};
	int32_t differs = buildSlotEntries(oldCount, baseline, liveValue, nullptr);
	if (differs > kMaxSlotEntries) {
		// Drifted far from the first capture: store every slot against the song as it is now instead
		// (what a save and reload does). The slots' values do not change.
		if (!rebase(now, present)) {
			discard();
			showResult(withNumber("TOO MANY  moved ", differs));
			return;
		}
		differs = buildSlotEntries(oldCount, baseline, liveValue, nullptr);
		if (differs > kMaxSlotEntries) {
			discard(); // only "no value" runs left: can't happen short of hundreds of deleted tracks
			showResult(withNumber("TOO MANY  moved ", differs));
			return;
		}
	}

	MorphSlotEntry* entries = nullptr;
	if (differs > 0) {
		entries = static_cast<MorphSlotEntry*>(allocator.allocLowSpeed(differs * sizeof(MorphSlotEntry)));
		if (!entries) {
			discard();
			display->displayPopup(kMsgMem);
			return;
		}
		buildSlotEntries(oldCount, baseline, liveValue, entries);
	}

	// Whatever is new joins the baseline. Allocate before letting anything go, so running out of
	// memory leaves the bank and the morph as they were.
	int32_t* grownBase = nullptr;
	MorphOwner* grownOwners = nullptr;
	int32_t* grownOrder = nullptr;
	if (numNew > 0) {
		grownBase = static_cast<int32_t*>(allocator.allocLowSpeed((oldCount + numNew) * sizeof(int32_t)));
		grownOwners =
		    static_cast<MorphOwner*>(allocator.allocLowSpeed((numOwners + numNewOwners) * sizeof(MorphOwner)));
		grownOrder = static_cast<int32_t*>(allocator.allocLowSpeed((numOwners + numNewOwners) * sizeof(int32_t)));
		if (!grownBase || !grownOwners || !grownOrder) {
			for (void* p : {static_cast<void*>(grownBase), static_cast<void*>(grownOwners),
			                static_cast<void*>(grownOrder), static_cast<void*>(entries)}) {
				if (p) {
					delugeDealloc(p);
				}
			}
			discard();
			display->displayPopup(kMsgMem);
			return;
		}
	}

	// From here on nothing can fail. Disarm first: apply() reads the owner table through the groups.
	const int32_t fromSlot = referenceSlot;
	MorphSlot& dest = slots[slot];
	const bool wasUsed = dest.used;
	// Replacing the slot you are on: the sweep runs from its old version to its new one.
	const bool fromOld = replacing && (fromSlot == slot) && dest.used;
	freeDeltas();

	if (numNew > 0) {
		memcpy(grownBase, baseline, oldCount * sizeof(int32_t));
		memcpy(grownBase + oldCount, newVals, numNew * sizeof(int32_t));
		memcpy(grownOwners, owners, numOwners * sizeof(MorphOwner));
		memcpy(grownOwners + numOwners, newOwners, numNewOwners * sizeof(MorphOwner));
		delugeDealloc(baseline);
		delugeDealloc(owners);
		delugeDealloc(ownerOrder);
		baseline = grownBase;
		baselineCount = oldCount + numNew;
		owners = grownOwners;
		numOwners += numNewOwners;
		ownerOrder = grownOrder;
		rebuildOwnerOrder();
	}
	delugeDealloc(now);
	delugeDealloc(present);
	delugeDealloc(newVals);
	delugeDealloc(newOwners);

	// Only now is the old content let go: the walk above read it through `prev` if this slot was
	// also the one being morphed from.
	if (dest.entries) {
		delugeDealloc(dest.entries);
	}
	dest.entries = entries;
	dest.count = differs;
	dest.known = baselineCount;
	dest.used = true;
	if (!wasUsed) {
		numSlotsUsed++;
	}
	referenceSlot = slot;

	if (found > 0) {
		deltas = newDeltas;
		numDeltas = found;
		if (buildGroups()) {
			endSlotA = fromSlot;
			endSlotB = slot;
			endAIsOld = fromOld;
			// B is the state the song is in right now -- you just stamped it. Parking the position
			// at the B end means capturing changes nothing you can hear, and turning sweeps back
			// toward A.
			setPosition(2147483647);
		}
	}
	else if (newDeltas) {
		delugeDealloc(newDeltas);
	}
	// Name both ends. A replace also says so, since the slot number alone looks like a capture.
	if (numDeltas > 0) {
		showResult(
		    fromToMessage(fromSlot, slot, (replacing && wasUsed) ? "  REPLACED  moved " : "  moved ", found, fromOld));
	}
	else {
		showResult(fromToMessage(fromSlot, slot, (replacing && wasUsed) ? "  REPLACED  no change" : "  no change", -1,
		                         fromOld));
	}
}

bool Morph::cue(int32_t slot) {
	view.cancelPendingModEncoderValuePopup();

	static char const* kMsgMem[2] = {"MEM", "Out of memory"};

	if (!isSlotUsed(slot) || !baseline) {
		showSlot(slot); // "SLOT 7 empty"
		return false;
	}

	auto* newDeltas =
	    static_cast<MorphDelta*>(GeneralMemoryAllocator::get().allocLowSpeed(kMaxDeltas * sizeof(MorphDelta)));
	if (!newDeltas) {
		display->displayPopup(kMsgMem);
		return false;
	}

	// A is the song as it is right now, B is the slot. No stored state is needed for A: the walk
	// reads it live, which is what makes a cue mean "take me there from here". Each live value is
	// matched to the slot by its owner, wherever that owner now sits; anything the slot has no value
	// for (added since, or a different preset) is left alone.
	MorphSlot const& target = slots[slot];
	int32_t found = 0;
	bool overflowed = false;
	walkMapped(
	    [this](MorphOwnerKey const& key, int32_t size) -> int32_t {
		    int32_t o = findOwner(key, size);
		    return (o >= 0) ? owners[o].start : -1;
	    },
	    [](MorphOwnerKey const&, int32_t) {},
	    [&](int32_t pos, int32_t value) {
		    int32_t to;
		    if (pos < 0 || !slotValue(target, pos, to) || to == value) {
			    return;
		    }
		    if (found < kMaxDeltas) {
			    newDeltas[found++] = MorphDelta{pos, value, to};
		    }
		    else {
			    overflowed = true;
		    }
	    });

	if (overflowed) {
		delugeDealloc(newDeltas);
		showResult(withNumber("TOO MANY  moved ", found));
		return false;
	}

	// The walk visits owners in song order, which can differ from bank order once rows have moved.
	sortRecords(
	    newDeltas, found, sizeof(MorphDelta),
	    [](void const* a, void const* b, void const*) {
		    return static_cast<MorphDelta const*>(a)->index < static_cast<MorphDelta const*>(b)->index;
	    },
	    nullptr);

	freeDeltas();
	// Show where you were -- the slot captured or cued last -- not "NOW", which does not say.
	const int32_t cameFrom = referenceSlot;
	referenceSlot = slot;

	if (found == 0) {
		delugeDealloc(newDeltas);
		showResult(fromToMessage(cameFrom, slot, "  no change"));
		return true;
	}

	deltas = newDeltas;
	numDeltas = found;
	if (!buildGroups()) {
		display->displayPopup(kMsgMem);
		return false;
	}
	endSlotA = cameFrom;
	endSlotB = slot;
	endAIsOld = false;

	// Park at the A end: A is what is sounding, so cueing changes nothing you hear until the
	// upper knob is turned.
	setPosition(params::kMorphDefault);
	showResult(fromToMessage(cameFrom, slot, "  moved ", found));
	return true;
}

#pragma GCC pop_options

void Morph::apply() {
	if (numDeltas <= 0 || numGroups <= 0) {
		return;
	}

	Song* song = currentSong;
	if (!song) {
		return;
	}

	UnpatchedParamSet* songUnpatched = song->paramManager.getUnpatchedParamSet();
	if (!songUnpatched) {
		return;
	}

	int32_t raw = songUnpatched->getValue(params::UNPATCHED_MORPH);
	if (everApplied && raw == lastAppliedPos) {
		return;
	}

	if (++applyDivider < kApplyEveryNWindows) {
		return;
	}
	applyDivider = 0;

	lastAppliedPos = raw;
	everApplied = true;

	// 0 at the A end, 65536 at the B end.
	int32_t frac = static_cast<int32_t>((static_cast<int64_t>(raw) + 2147483648LL) >> 16);

	auto interpolate = [frac](int32_t a, int32_t b) -> int32_t {
		if (frac <= 0) {
			return a;
		}
		if (frac >= 65535) {
			return b;
		}
		return a + static_cast<int32_t>(((static_cast<int64_t>(b) - a) * frac) >> 16);
	};

	// Static, not on the stack: this runs inside the audio render path. Never re-entered.
	static char stackMemory[MODEL_STACK_MAX_SIZE];
	ModelStack* modelStack = setupModelStackWithSong(stackMemory, song);

	// The deltas hold baseline positions, never pointers. Clips, kit rows and ParamManagers are
	// freed and moved by ordinary edits -- adding a drum reallocates every NoteRow in the kit,
	// deleting a clip frees its ParamManager -- and a delta list of raw pointers kept writing
	// through them from the render path: the hard fault of 2026-09-26. So every apply re-walks the
	// live song's owners, takes its pointers fresh, and finds each owner's deltas by what the owner
	// IS (clip, instrument, drum, CC), not where it sits. An owner that is gone is simply not found.
	// Cost is one lookup per owner plus one step per delta.
	walkOwners([&](TimelineCounter* tc, ModControllable* mc, ParamManager* pm, NoteRow* nr, int32_t noteRowId,
	               bool isSong, bool isMidi) {
		OwnerLayout layout = layoutOf(tc, mc, pm, isSong, isMidi);
		if (!layout.valid) {
			return;
		}
		// For a MIDI owner the key's cc is 0, so this lands on the first of its CC owners.
		MorphOwnerKey key = keyOf(tc, nr, isSong, isMidi);
		int32_t lo = 0;
		int32_t hi = numGroups;
		while (lo < hi) {
			int32_t mid = (lo + hi) >> 1;
			if (keyLess(owners[groups[mid].owner].key, key)) {
				lo = mid + 1;
			}
			else {
				hi = mid;
			}
		}

		ModelStackWithThreeMainThings* three = nullptr;
		for (int32_t g = lo; g < numGroups; g++) {
			MorphOwner const& owner = owners[groups[g].owner];
			if (isMidi ? !sameOwnerAnyCc(owner.key, key) : !keyEqual(owner.key, key)) {
				break;
			}
			if (owner.dead || (!isMidi && owner.size != layout.size())) {
				continue; // freed since, or same identity with a different shape: not what these values belong to
			}

			for (int32_t i = 0; i < groups[g].count; i++) {
				MorphDelta const& d = deltas[groups[g].first + i];

				if (isMidi) {
					const int32_t cc = owner.key.cc;
					MIDIParamCollection* midi = layout.midi;
					MIDIParam* midiParam = midi->params.getParamFromCC(cc);
					if (!midiParam || midiParam->param.isAutomated()) {
						continue;
					}
					if (!three) {
						ModelStackWithTimelineCounter* withCounter = modelStack->addTimelineCounter(tc);
						three = withCounter->addOtherTwoThingsButNoNoteRow(mc, pm);
						if (!three) {
							return;
						}
					}
					ParamCollectionSummary* summary = pm->getMIDIParamCollectionSummary();
					ModelStackWithParamCollection* withCollection = three->addParamCollection(midi, summary);
					ModelStackWithAutoParam* withParam = withCollection->addAutoParam(cc, &midiParam->param);
					int32_t oldValue = midiParam->param.getCurrentValue();
					midiParam->param.setCurrentValueWithNoReversionOrRecording(withParam,
					                                                           interpolate(d.valueA, d.valueB));
					midi->notifyParamModifiedInSomeWay(withParam, oldValue, false, false, false);
					continue;
				}

				MorphTarget target;
				int32_t paramId;
				layout.locate(d.index - owner.start, target, paramId);

				// Saturation is not a param -- write the member directly, interpolated like the rest.
				if (target == MorphTarget::CLIPPING) {
					int32_t v = interpolate(d.valueA, d.valueB);
					v = (v < 0) ? 0 : ((v > 255) ? 255 : v);
					static_cast<ModControllableAudio*>(mc)->clippingAmount = static_cast<uint8_t>(v);
					continue;
				}

				if (!three) {
					ModelStackWithTimelineCounter* withCounter = modelStack->addTimelineCounter(tc);
					three = nr ? withCounter->addNoteRow(noteRowId, nr)->addOtherTwoThings(mc, pm)
					           : withCounter->addOtherTwoThingsButNoNoteRow(mc, pm);
					if (!three) {
						return; // the rest of this owner is skipped, not carried
					}
				}

				ModelStackWithAutoParam* withParam = (target == MorphTarget::PATCHED)
				                                         ? three->getPatchedAutoParamFromId(paramId)
				                                         : three->getUnpatchedAutoParamFromId(paramId);
				if (!withParam || !withParam->autoParam) {
					continue;
				}

				// An automated param writes its own value from its nodes on every tick, so a morph
				// write would be overwritten and the control would go dead under the hand.
				if (withParam->autoParam->isAutomated()) {
					continue;
				}

				withParam->autoParam->setCurrentValueWithNoReversionOrRecording(withParam,
				                                                                interpolate(d.valueA, d.valueB));
			}
		}
	});
}

#pragma GCC push_options
#pragma GCC optimize("Os")

// ------------------------------------------------------------------------------------------------
// Saving the bank with the song.
//
// The song file already holds every param at the moment of saving, so that state is the reference:
// each slot is written as only the walk positions where it differs from the song as saved. On load
// the song as loaded IS that state, so it becomes the new baseline and each slot's entries apply on
// top of it unchanged. Nothing baseline-sized is ever written.
//
// In the file, positions are in the order the saved song walks, so every slot carries the walk
// count. If the loaded song does not walk to the same count, the bank is dropped rather than applied
// to the wrong params. In memory the bank is matched to the song by owner, so saving maps each live
// position to its owner's baseline position. A value a slot has none for is written as the song's.
// ------------------------------------------------------------------------------------------------

void Morph::writeToFile(Serializer& writer) {
	if (!baseline || numSlotsUsed <= 0 || !currentSong) {
		return;
	}
	const int32_t capacity = countSong();
	if (capacity <= 0) {
		return;
	}
	auto& allocator = GeneralMemoryAllocator::get();
	auto* liveValue = static_cast<int32_t*>(allocator.allocLowSpeed(capacity * sizeof(int32_t)));
	auto* livePos = static_cast<int32_t*>(allocator.allocLowSpeed(capacity * sizeof(int32_t)));
	if (!liveValue || !livePos) {
		if (liveValue) {
			delugeDealloc(liveValue);
		}
		if (livePos) {
			delugeDealloc(livePos);
		}
		return;
	}
	int32_t count = 0;
	walkMapped(
	    [this](MorphOwnerKey const& key, int32_t size) -> int32_t {
		    int32_t o = findOwner(key, size);
		    return (o >= 0) ? owners[o].start : -1;
	    },
	    [](MorphOwnerKey const&, int32_t) {},
	    [&](int32_t pos, int32_t value) {
		    if (count < capacity) {
			    liveValue[count] = value;
			    livePos[count] = pos;
		    }
		    count++;
	    });
	if (count != capacity) {
		delugeDealloc(liveValue);
		delugeDealloc(livePos);
		return;
	}

	// Which two slots the upper knob sweeps between, so it comes back armed. An "OLD" end (the
	// previous version of a replaced slot) exists nowhere once replaced, so that pair is not saved.
	int32_t endA = (numDeltas > 0 && !endAIsOld) ? endSlotA : -1;
	int32_t endB = (numDeltas > 0) ? endSlotB : -1;
	if (endA < 0 || endB < 0 || endA == endB) {
		endA = endB = -1;
	}

	writer.writeArrayStart("morphBank");
	for (int32_t s = 0; s < kMorphNumSlots; s++) {
		if (!slots[s].used) {
			continue;
		}
		// Two passes: count, then fill an exact-size buffer.
		int32_t n = 0;
		for (int32_t i = 0; i < count; i++) {
			int32_t v;
			if (slotValue(slots[s], livePos[i], v) && v != liveValue[i]) {
				n++;
			}
		}
		if (n > kMaxSavedEntries) {
			continue;
		}
		MorphSlotEntry* entries = nullptr;
		if (n > 0) {
			entries = static_cast<MorphSlotEntry*>(allocator.allocLowSpeed(n * sizeof(MorphSlotEntry)));
			if (!entries) {
				continue;
			}
			int32_t e = 0;
			for (int32_t i = 0; i < count && e < n; i++) {
				int32_t v;
				if (slotValue(slots[s], livePos[i], v) && v != liveValue[i]) {
					entries[e].index = i;
					entries[e].value = v;
					e++;
				}
			}
		}
		writer.writeOpeningTagBeginning("morphSlot", true);
		writer.writeAttribute("n", s, false);
		writer.writeAttribute("walk", count, false);
		writer.writeAttribute("entries", n, false);
		if (s == endA) {
			writer.writeAttribute("end", 1, false);
		}
		else if (s == endB) {
			writer.writeAttribute("end", 2, false);
		}
		if (entries) {
			writer.writeAttributeHexBytes("data", reinterpret_cast<uint8_t*>(entries), n * sizeof(MorphSlotEntry),
			                              false);
			delugeDealloc(entries);
		}
		writer.closeTag(true);
	}
	writer.writeArrayEnding("morphBank");
	delugeDealloc(liveValue);
	delugeDealloc(livePos);
}

void Morph::discardPending() {
	for (MorphSlot& slot : pendingSlots) {
		if (slot.entries) {
			delugeDealloc(slot.entries);
		}
		slot = MorphSlot{};
	}
	pendingWalkCount = -1;
	pendingSong = nullptr;
	pendingEndA = -1;
	pendingEndB = -1;
}

void Morph::beginReading(Song* song) {
	discardPending();
	pendingSong = song;
}

void Morph::readSlotFromFile(Deserializer& reader) {
	int32_t n = -1;
	int32_t walk = -1;
	int32_t numEntries = 0;
	MorphSlotEntry* entries = nullptr;
	int32_t bytesRead = 0;
	int32_t end = 0;

	reader.match('{');
	char const* tagName;
	while (*(tagName = reader.readNextTagOrAttributeName())) {
		if (!strcmp(tagName, "n")) {
			n = reader.readTagOrAttributeValueInt();
		}
		else if (!strcmp(tagName, "end")) {
			end = reader.readTagOrAttributeValueInt();
		}
		else if (!strcmp(tagName, "walk")) {
			walk = reader.readTagOrAttributeValueInt();
		}
		else if (!strcmp(tagName, "entries")) {
			numEntries = reader.readTagOrAttributeValueInt();
			if (numEntries < 0 || numEntries > kMaxSavedEntries) {
				numEntries = -1; // poison: the slot is rejected below
			}
		}
		else if (!strcmp(tagName, "data") && numEntries > 0 && !entries) {
			entries = static_cast<MorphSlotEntry*>(
			    GeneralMemoryAllocator::get().allocLowSpeed(numEntries * sizeof(MorphSlotEntry)));
			if (entries) {
				bytesRead = reader.readTagOrAttributeValueHexBytes(reinterpret_cast<uint8_t*>(entries),
				                                                   numEntries * sizeof(MorphSlotEntry));
			}
		}
		reader.exitTag(tagName);
	}
	reader.match('}');

	// Keep the slot only if it is whole and self-consistent: in range, same walk as the others,
	// every byte present, indices strictly ascending and inside the walk.
	bool ok = pendingSong != nullptr && n >= 0 && n < kMorphNumSlots && walk > 0 && numEntries >= 0
	          && !pendingSlots[n].used && (pendingWalkCount < 0 || pendingWalkCount == walk);
	if (ok && numEntries > 0) {
		ok = entries && bytesRead == numEntries * static_cast<int32_t>(sizeof(MorphSlotEntry));
		for (int32_t i = 0; ok && i < numEntries; i++) {
			if (entries[i].index < 0 || entries[i].index >= walk
			    || (i > 0 && entries[i].index <= entries[i - 1].index)) {
				ok = false;
			}
		}
	}
	if (!ok) {
		if (entries) {
			delugeDealloc(entries);
		}
		return;
	}
	pendingWalkCount = walk;
	pendingSlots[n].entries = (numEntries > 0) ? entries : nullptr;
	pendingSlots[n].count = numEntries;
	pendingSlots[n].used = true;
	if (end == 1) {
		pendingEndA = n;
	}
	else if (end == 2) {
		pendingEndB = n;
	}
}

void Morph::adoptPending() {
	Song* song = pendingSong;
	bool any = false;
	for (MorphSlot const& slot : pendingSlots) {
		any = any || slot.used;
	}
	if (!song || song != currentSong || !any || pendingWalkCount <= 0) {
		discardPending();
		return;
	}

	const int32_t capacity = countSong();
	const bool legacyAudioOnlyWalk = pendingWalkCount + countMidiTail() == capacity;
	if (capacity != pendingWalkCount && !legacyAudioOnlyWalk) {
		discardPending();
		showResult("BANK RESET  song changed");
		return;
	}
	auto& allocator = GeneralMemoryAllocator::get();
	const int32_t liveOwners = countOwnerRecords();
	auto* walkNow = static_cast<int32_t*>(allocator.allocLowSpeed(capacity * sizeof(int32_t)));
	auto* newOwners =
	    static_cast<MorphOwner*>(allocator.allocLowSpeed((liveOwners > 0 ? liveOwners : 1) * sizeof(MorphOwner)));
	auto* order = static_cast<int32_t*>(allocator.allocLowSpeed((liveOwners > 0 ? liveOwners : 1) * sizeof(int32_t)));
	auto freeTemps = [&]() {
		for (void* p : {static_cast<void*>(walkNow), static_cast<void*>(newOwners), static_cast<void*>(order)}) {
			if (p) {
				delugeDealloc(p);
			}
		}
	};
	if (!walkNow || !newOwners || !order) {
		freeTemps();
		discardPending();
		return;
	}
	// The loaded song in file order: positions here are the positions the slots were saved against.
	// Every owner is new to the (empty) table, so this also builds the owner table.
	int32_t count = 0;
	int32_t numNewOwners = 0;
	bool shapeOk = true;
	walkMapped([](MorphOwnerKey const&, int32_t) -> int32_t { return -1; },
	           [&](MorphOwnerKey const& key, int32_t size) {
		           if (numNewOwners < liveOwners) {
			           newOwners[numNewOwners++] = MorphOwner{key, count, size};
		           }
		           else {
			           shapeOk = false;
		           }
	           },
	           [&](int32_t, int32_t value) {
		           if (count < capacity) {
			           walkNow[count] = value;
		           }
		           count++;
	           });
	if (count != capacity || !shapeOk) {
		freeTemps();
		discardPending();
		return;
	}

	// The loaded song is the state every saved slot was written against: it is the baseline.
	clear();
	baseline = walkNow;
	baselineCount = count;
	owners = newOwners;
	numOwners = numNewOwners;
	ownerOrder = order;
	rebuildOwnerOrder();
	numSlotsUsed = 0;
	for (int32_t s = 0; s < kMorphNumSlots; s++) {
		slots[s] = pendingSlots[s];
		pendingSlots[s] = MorphSlot{}; // ownership moved, do not free
		if (slots[s].used) {
			slots[s].known = count;
			numSlotsUsed++;
		}
	}
	pendingWalkCount = -1;
	pendingSong = nullptr;

	// Morph from the slot the selector points at if it holds something, else the first one.
	referenceSlot = -1;
	UnpatchedParamSet* songUnpatched = currentSong->paramManager.getUnpatchedParamSet();
	if (songUnpatched) {
		int32_t selected = morphSlotFromValue(songUnpatched->getValue(params::UNPATCHED_MORPH_SLOT));
		if (slots[selected].used) {
			referenceSlot = selected;
		}
	}
	for (int32_t s = 0; referenceSlot < 0 && s < kMorphNumSlots; s++) {
		if (slots[s].used) {
			referenceSlot = s;
		}
	}

	// Re-arm the upper knob between the two slots it was saved between. The song was saved with the
	// knob wherever it was, so that position counts as already applied: nothing moves on load, and
	// the next turn of the knob carries on from there.
	const int32_t a = pendingEndA;
	const int32_t b = pendingEndB;
	pendingEndA = -1;
	pendingEndB = -1;
	if (a < 0 || b < 0 || a == b || a >= kMorphNumSlots || b >= kMorphNumSlots || !slots[a].used || !slots[b].used) {
		return;
	}
	auto* newDeltas = static_cast<MorphDelta*>(allocator.allocLowSpeed(kMaxDeltas * sizeof(MorphDelta)));
	if (!newDeltas) {
		return;
	}
	SlotCursor readA{&slots[a], baseline};
	SlotCursor readB{&slots[b], baseline};
	int32_t found = 0;
	for (int32_t i = 0; i < count; i++) {
		int32_t va;
		int32_t vb;
		const bool haveA = readA.at(i, va);
		const bool haveB = readB.at(i, vb);
		if (haveA && haveB && va != vb) {
			if (found >= kMaxDeltas) {
				found = -1;
				break;
			}
			newDeltas[found++] = MorphDelta{i, va, vb};
		}
	}
	if (found <= 0) {
		delugeDealloc(newDeltas);
		return;
	}
	deltas = newDeltas;
	numDeltas = found;
	if (!buildGroups()) {
		return;
	}
	endSlotA = a;
	endSlotB = b;
	endAIsOld = false;
	referenceSlot = b;
	if (songUnpatched) {
		lastAppliedPos = songUnpatched->getValue(params::UNPATCHED_MORPH);
		everApplied = true;
	}
}

#pragma GCC pop_options
