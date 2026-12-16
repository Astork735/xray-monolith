#include "StdAfx.h"
#include "../xrRender/light.h"
#include "../xrRender/FBasicVisual.h"
#include "../../xrEngine/Vr/vr_performance.h"

smapvis::smapvis()
{
	invalidate();
	frame_sleep = 0;
}

namespace
{
	// Every smapvis with a query out (smapvis::set_out).
	xr_vector<smapvis*> g_outstanding;
}

void smapvis::set_out(bool out)
{
	if (query_out == out) return;
	query_out = out;
	if (out) g_outstanding.push_back(this);
	else g_outstanding.erase(std::remove(g_outstanding.begin(), g_outstanding.end(), this), g_outstanding.end());
}

void smapvis::flush_outstanding()
{
	// A copy: reading one takes it off the list.
	const xr_vector<smapvis*> out = g_outstanding;
	for (smapvis* vis : out) vis->flushoccq();
}

void smapvis::reset_outstanding()
{
	const xr_vector<smapvis*> out = g_outstanding;
	for (smapvis* vis : out)
	{
		if (vis->testQ_frame == Device.dwFrame + 1) vis->testQ_frame--;
		vis->flushoccq(true);
		// Still out (issued this frame, or a failed read): its id is the old
		// pool's, never to be read in the new one.
		if (vis->query_out)
		{
			vis->testQ_id = u32(-1);
			vis->testQ_V = 0;
			vis->set_out(false);
		}
	}
	g_outstanding.clear();
}

smapvis::~smapvis()
{
	flushoccq(true);
	set_out(false);
	invalidate();
}

void smapvis::invalidate()
{
	state = state_counting;
	testQ_V = 0;
	frame_sleep = Device.dwFrame + ps_r__LightSleepFrames;
	invisible.clear();
}

void smapvis::begin()
{
	RImplementation.clear_Counters();
	// The light's shadow map rendered again this frame (each VR eye): its
	// query from the first pass is read next frame (flushoccq). Resetting it
	// here lost that query, never returned to the pool; the pool drained and
	// all hardware occlusion stopped until a device reset.
	repeat_pass = state == state_working && query_out;
	if (repeat_pass)
	{
		mark();
		return;
	}
	switch (state)
	{
	case state_counting:
		// do nothing -> we just prepare for testing process
		break;
	case state_working:
		// mark already known to be invisible visuals, set breakpoint
		testQ_V = 0;
		testQ_id = 0;
		mark();
		RImplementation.set_Feedback(this, test_current);
		break;
	case state_usingTC:
		// just mark
		mark();
		break;
	}
}

void smapvis::end()
{
	// Gather stats
	u32 ts, td;
	RImplementation.get_Counters(ts, td);
	RImplementation.stats.ic_total += ts;
	RImplementation.set_Feedback(0, 0);
	if (repeat_pass)
	{
		repeat_pass = false;
		return;
	}

	switch (state)
	{
	case state_counting:
		// switch to 'working'
		if (sleep())
		{
			test_count = ts;
			test_current = 0;
			state = state_working;
		}
		break;
	case state_working:
		// feedback should be called at this time -> clear feedback
		// issue query
		if (testQ_V)
		{
			RImplementation.occq_begin(testQ_id);
			RImplementation.marker += 1;
			RImplementation.r_dsgraph_insert_static(testQ_V);
			RImplementation.r_dsgraph_render_graph(0);
			RImplementation.occq_end(testQ_id);
			testQ_frame = Device.dwFrame + 1; // get result on next frame
			set_out(true);
		}
		break;
	case state_usingTC:
		// nothing to do
		break;
	}
}

void smapvis::flushoccq(bool wait)
{
	// the tough part
	if (!query_out || (!wait && testQ_frame > Device.dwFrame)) return; // read from the next frame on
	u64 fragments = 0;
	// VR: never wait for the GPU here. Not answered yet: keep the query out
	// and ask again at the next flush (the next view or frame, whether or
	// not the light is in view: flush_outstanding); the caster test only
	// advances later, every shadow map stays as drawn.
	if (!wait && g_vr_rendering_eye && !vr::PerfLegacy())
	{
		if (!RImplementation.occq_try_get(testQ_id, fragments)) return;
	}
	else
		fragments = RImplementation.occq_get(testQ_id);
	set_out(false);
	// Invalidated since (the light moved): the answer is for a list that is gone.
	if ((state != state_working) || (!testQ_V)) return;
	if (0 == fragments)
	{
		// this is invisible shadow-caster, register it
		// next time we will not get this caster, so 'test_current' remains the same
		invisible.push_back(testQ_V);
		test_count --;
	}
	else
	{
		// this is visible shadow-caster, advance testing
		test_current ++;
	}

	testQ_V = 0;

	if (test_current == test_count)
	{
		// we are at the end of list
		if (state == state_working) state = state_usingTC;
	}
}

void smapvis::resetoccq()
{
	if (testQ_frame == (Device.dwFrame + 1)) testQ_frame--;
	flushoccq();
}

void smapvis::mark()
{
	RImplementation.stats.ic_culled += invisible.size();
	u32 marker = RImplementation.marker + 1; // we are called befor marker increment
	for (u32 it = 0; it < invisible.size(); it++)
		invisible[it]->vis.marker = marker; // this effectively disables processing
}

void smapvis::rfeedback_static(dxRender_Visual* V)
{
	testQ_V = V;
	RImplementation.set_Feedback(0, 0);
}
