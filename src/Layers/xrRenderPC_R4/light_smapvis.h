#pragma	once

class smapvis : public R_feedback
{
public:
	enum
	{
		state_counting = 0,
		state_working = 1,
		state_usingTC = 3,
	} state;

	xr_vector<dxRender_Visual*> invisible;

	u32 frame_sleep;
	u32 test_count;
	u32 test_current;
	dxRender_Visual* testQ_V;
	u32 testQ_id;
	u32 testQ_frame;
	// A second pass this frame (the other VR eye) whose query is already
	// out: it only marks, and issues none.
	bool repeat_pass = false;
	// A caster query was issued (end) and not read yet (flushoccq). Every
	// issued query is read exactly once, even after invalidate, so none is
	// lost to the pool. While one is out, passes only mark (repeat_pass). In
	// VR it is read without waiting: until the GPU answers, it stays out.
	bool query_out = false;
public:
	smapvis();
	~smapvis();

	void invalidate();
	void begin(); // should be called before 'marker++' and before graph-build
	void end();
	void mark();
	// wait: read it even if the GPU has not answered yet (a reset, the
	// light destroyed): no query outlives the pool or the light.
	void flushoccq(bool wait = false); // should be called when no rendering of light is supposed

	void resetoccq();

	// Queries are read whether or not their light is still in view: a VR
	// read that found no answer yet keeps its query out, and a light that
	// then left the view was in no list that reads it again. A device reset
	// destroyed the pool under it, and the light, seen again, read its old
	// id in the new pool (out of range, or another light's query).
	// Every outstanding query: read each frame (flush_outstanding) and before
	// the pool goes (reset_outstanding: read, waiting, so none is left).
	static void flush_outstanding();
	static void reset_outstanding();
private:
	void set_out(bool out);

	IC bool sleep() { return Device.dwFrame > frame_sleep; }

	virtual void rfeedback_static(dxRender_Visual* V);
};
