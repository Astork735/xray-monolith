#pragma once
namespace vr
{
template<class Queue, class Frame> void RunFrameWork(Queue& parallel, Frame frame)
{
    for (unsigned task = 0; task < parallel.size(); ++task) parallel[task]();
    parallel.clear_not_free();
    frame();
}
// Time-dependent state (easing, smoothing, a noise pattern's change)
// advanced once a frame. A frame draws several views (each eye, the scope)
// and can solve a pose again for a later head: each takes the frame's time
// only the first time, so the state moves at the frame's pace and every
// view samples the same state with its own geometry.
struct FrameStep
{
    unsigned frame = ~0u;
    float Take(unsigned now, float dt)
    {
        if (now == frame) return 0.f;
        frame = now;
        return dt;
    }
};
}
