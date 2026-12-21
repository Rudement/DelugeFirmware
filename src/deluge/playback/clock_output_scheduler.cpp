#include "playback/clock_output_scheduler.h"

ClockSchedulingResult computeExternalClockSchedule(int64_t lastTickDone, int64_t lastInputTickReceived,
                                                   uint32_t internalTicksPer, uint32_t outTicksPer,
                                                   uint32_t inputTicksPer, uint32_t internalTicksPerInput,
                                                   uint32_t timePerInputTickMovingAverage, uint32_t inputTickTime) {
	ClockSchedulingResult result;

	int64_t currentInternalTick = lastInputTickReceived * internalTicksPerInput / inputTicksPer;

	int64_t nextOutTick = lastTickDone + 1;
	int64_t internalTickForNextOut = nextOutTick * internalTicksPer / outTicksPer;

	bool shouldEmit = (internalTickForNextOut <= currentInternalTick);

	if (shouldEmit) {
		// Look one tick past the one we're about to emit (see header comment for + 2 rationale).
		int64_t tickAfterEmit = lastTickDone + 2;
		int64_t internalTickForTickAfterEmit = tickAfterEmit * internalTicksPer / outTicksPer;

		if (internalTickForTickAfterEmit < currentInternalTick) {
			result.action = ClockScheduleAction::EmitAndResync;
			return result;
		}

		// Update for scheduling calculation below.
		nextOutTick = tickAfterEmit;
		internalTickForNextOut = internalTickForTickAfterEmit;
	}

	int64_t internalTicksUntilNext = internalTickForNextOut - currentInternalTick;

	if (internalTicksUntilNext >= 0 && timePerInputTickMovingAverage > 0) {
		uint32_t timeUntilNext = (uint32_t)((uint64_t)internalTicksUntilNext * timePerInputTickMovingAverage
		                                    * inputTicksPer / internalTicksPerInput);
		result.action = shouldEmit ? ClockScheduleAction::EmitAndSchedule : ClockScheduleAction::Schedule;
		result.scheduledTime = inputTickTime + timeUntilNext;
	}
	else if (shouldEmit) {
		// Emitted a tick but can't compute a schedule (e.g. zero tempo) -- treat as resync.
		result.action = ClockScheduleAction::EmitAndResync;
	}

	return result;
}

ClockSchedulingResult computeExternalClockScheduleWithOffset(int64_t lastTickDone, int64_t lastInputTickReceived,
                                                             uint32_t internalTicksPer, uint32_t outTicksPer,
                                                             uint32_t inputTicksPer, uint32_t internalTicksPerInput,
                                                             uint32_t timePerInputTickMovingAverage,
                                                             uint32_t inputTickTime, int32_t offsetSamples,
                                                             uint32_t now) {
	if (offsetSamples == 0 || timePerInputTickMovingAverage == 0 || lastInputTickReceived < 0 || outTicksPer == 0
	    || internalTicksPerInput == 0) {
		return computeExternalClockSchedule(lastTickDone, lastInputTickReceived, internalTicksPer, outTicksPer,
		                                    inputTicksPer, internalTicksPerInput, timePerInputTickMovingAverage,
		                                    inputTickTime);
	}

	ClockSchedulingResult result;
	const int64_t timePerInput = timePerInputTickMovingAverage;

	// Time from the last input tick to where an output tick falls, on the incoming clock's tempo. Kept in units of
	// 1/inputTicksPer internal ticks so nothing is lost to integer division.
	auto timeFromLastInput = [&](int64_t outTick) -> int64_t {
		int64_t internalTickScaled = (outTick * (int64_t)internalTicksPer / (int64_t)outTicksPer) * (int64_t)inputTicksPer;
		int64_t lastInputScaled = lastInputTickReceived * (int64_t)internalTicksPerInput;
		return (internalTickScaled - lastInputScaled) * timePerInput / (int64_t)internalTicksPerInput;
	};
	// Real time between output ticks at this tempo.
	int64_t timePerOut = timePerInput * (int64_t)inputTicksPer * (int64_t)internalTicksPer
	                     / ((int64_t)internalTicksPerInput * (int64_t)outTicksPer);
	if (timePerOut < 2) {
		timePerOut = 2;
	}
	const int64_t lastInputRelNow = (int64_t)(int32_t)(inputTickTime - now);
	const int64_t horizon = 2 * (timePerInput > timePerOut ? timePerInput : timePerOut);

	int64_t nextOutTick = lastTickDone + 1;
	int64_t due = timeFromLastInput(nextOutTick) + offsetSamples; // relative to the last input tick
	int64_t dueRelNow = lastInputRelNow + due;

	// Don't run on more than about two ticks past the last one heard: if the incoming clock pauses, so do we.
	if (due > horizon) {
		return result; // None
	}

	if (dueRelNow > 0) {
		result.action = ClockScheduleAction::Schedule;
		result.scheduledTime = now + (uint32_t)dueRelNow;
		return result;
	}

	// This tick is due (or late). Badly behind - e.g. after a stall - gets the stock resync. An earlier offset keeps
	// the counter ahead of the input, so behind is measured from where it should be, not from the input.
	if (dueRelNow < -(horizon + (offsetSamples < 0 ? -(int64_t)offsetSamples : 0))) {
		result.action = ClockScheduleAction::EmitAndResync;
		return result;
	}

	// Emit it now, and time the next one. If that one is already due too, we're catching up (start of playback with
	// an earlier offset, or after a resync): space it half a tick on, so the follower sees a quick run, not a burst.
	int64_t followingDue = timeFromLastInput(nextOutTick + 1) + offsetSamples;
	int64_t followingRelNow = lastInputRelNow + followingDue;
	if (followingRelNow < (timePerOut >> 1)) {
		followingRelNow = timePerOut >> 1;
	}
	result.action = ClockScheduleAction::EmitAndSchedule;
	result.scheduledTime = now + (uint32_t)followingRelNow;
	return result;
}
