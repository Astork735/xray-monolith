// HOM.h: interface for the CHOM class.
//
//////////////////////////////////////////////////////////////////////
#pragma once

#include "../../xrEngine/IGame_Persistent.h"

class occTri;

class CHOM
#ifdef DEBUG
	: public pureRender
#endif
{
private:
	xrXRC xrc;
	CDB::MODEL* m_pModel;
	occTri* m_pTris;
	BOOL bEnabled;
	Fmatrix m_xform;
	Fmatrix m_xform_01;
#ifdef DEBUG
	u32						tris_in_frame_visible	;
	u32						tris_in_frame			;
#endif

	xrCriticalSection MT;
	volatile u32 MT_frame_rendered;

	void Render_DB(CFrustum& base);
public:
	void Load();
	void Unload();
	void Render(CFrustum& base);
	void Render_ZB();
	//	void					Debug		();

	void occlude(Fbox2& space)
	{
	}

	void Disable();
	void Enable();

	void __stdcall MT_RENDER();
	ICF void MT_SYNC()
	{
		if (g_pGamePersistent->m_pMainMenu && g_pGamePersistent->m_pMainMenu->IsActive())
			return;

		MT_RENDER();
	}

	BOOL visible(vis_data& vis);
	BOOL visible(Fbox3& B);
	BOOL visible(sPoly& P);
	BOOL visible(Fbox2& B, float depth); // viewport-space (0..1)

	// VR culling capture (vr_perf_capture start cull): the eyes skip the
	// occlusion raster; in such a capture it is drawn per eye only to count
	// what it would hide. Everything is still drawn.
	void vr_dry_count(Fbox& box);
private:
	bool vr_dry = false;
public:

	CHOM();
	~CHOM();

#ifdef DEBUG
	virtual void			OnRender	();
			void			stats		();
#endif
};
