#pragma once
#include <cstdint>

namespace vr
{
// Half-rate pacing (vr_half_rate): every frame is shown for exactly two of
// the headset's display periods, a steady 45 fps at 90 Hz, instead of a mix
// of 1, 2 and 3 periods as the frame's cost varies. Times are in one clock's
// ticks (the engine uses QueryPerformanceCounter).
//
// It works whether the runtime's xrWaitFrame blocks until its next display
// slot or returns at once:
// - Blocking: the wait returns on a slot, so the next frame is aimed two
//   periods after that return, and the loop calls xrWaitFrame a little early
//   (margin); the runtime's own wait lands it on the slot.
// - Not blocking: the targets advance by exactly two periods from the last
//   one, so the early margin never shortens the cadence.
// A frame that ran late (its wait returned over half a period after its
// target) starts the cadence again from its own return: it is not hurried to
// catch up.
struct HalfRatePacer
{
    // When to call xrWaitFrame next: sleep until then (0: at once, no target yet).
    std::int64_t WakeTime(std::int64_t margin) const { return target ? target - margin : 0; }
    // xrWaitFrame was called at `called` and returned at `returned`; `period`
    // is the runtime's display period. Sets the next frame's target.
    void Waited(std::int64_t called, std::int64_t returned, std::int64_t period)
    {
        if (period <= 0) { target = 0; return; }
        // The runtime held the frame for its slot (more than a twentieth of a
        // period): its return is on the display's phase.
        const bool blocked = returned - called > period / 20;
        const bool late = target && returned > target + period / 2;
        if (!target || blocked || late) target = returned + 2 * period;
        else target += 2 * period;
    }
    void Reset() { target = 0; }
    std::int64_t target = 0;
};
}
