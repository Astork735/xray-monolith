#include "stdafx.h"
#if defined(USE_DX11)
#include "../../xrEngine/Vr/vr_night_vision.h"
extern Fvector4 ps_dev_param_7, ps_dev_param_8;
// dxRenderDeviceRender.cpp: an eye's tubes cut from Beef's circle by angle.
void vr_night_vision_tubes(ID3D11RenderTargetView* target, const vr::NightVisionEyePlan& plan);

// Night-vision goggles in a VR render (vr_night_vision.h). Beef's shaders
// write the night-vision image wherever their tube circle is, in every stage
// from lighting on, so its values are this render's for all of it: set when
// the render starts (CRender::Render), the console's restored when it ends.
namespace
{
vr::NightVisionEyePlan vr_night_vision_plan;
Fvector4 vr_night_vision_console_7, vr_night_vision_console_8;
bool vr_night_vision_replaced = false;
}
void vr_night_vision_begin()
{
	vr_night_vision_plan = {};
	if (!g_vr_rendering_eye || ps_r2_nightvision <= 0) return;
	const vr::NightVisionProjection projection{Device.mProject._11, Device.mProject._22,
		Device.mProject._31, Device.mProject._32};
	vr_night_vision_plan = vr::NightVisionPlan(&ps_dev_param_7.x, &ps_dev_param_8.x, g_vr_eye_index, projection);
	if (!vr_night_vision_plan.replace) return;
	vr_night_vision_console_7 = ps_dev_param_7; vr_night_vision_console_8 = ps_dev_param_8;
	vr_night_vision_replaced = true;
	const float* p7 = vr_night_vision_plan.p7;
	const float* p8 = vr_night_vision_plan.p8;
	ps_dev_param_7.set(p7[0], p7[1], p7[2], p7[3]);
	ps_dev_param_8.set(p8[0], p8[1], p8[2], p8[3]);
	// Once per change and eye: what the eye shows.
	static int reported[2] = {-1, -1};
	if (g_vr_eye_index >= 0 && g_vr_eye_index < 2)
	{
		const auto& plan = vr_night_vision_plan;
		const int signature = plan.count * 100000 + int(plan.pass) * 10000 + int(p7[0]) * 1000 + int(plan.circle * 999.f);
		if (reported[g_vr_eye_index] != signature)
		{
			reported[g_vr_eye_index] = signature;
			Msg("* [VR] night vision, eye %d: %d tube(s) of %.0f degrees%s, Beef's circle %.3f at %.2f",
				g_vr_eye_index, plan.count, rad2deg(2.f * plan.radius), plan.pass ? "" : " (flipping or none)",
				plan.circle, plan.centre);
		}
	}
}
void vr_night_vision_end()
{
	if (vr_night_vision_replaced)
	{
		ps_dev_param_7 = vr_night_vision_console_7;
		ps_dev_param_8 = vr_night_vision_console_8;
		vr_night_vision_replaced = false;
	}
	vr_night_vision_plan = {};
}
#endif

static u32 HVFrameLimit;

void CRenderTarget::phase_nightvision()
{
    //Constants
    u32 Offset = 0;
    u32 C = color_rgba(0, 0, 0, 255);

    float d_Z = EPS_S;
    float d_W = 1.0f;
    float w = float(Device.dwWidth);
    float h = float(Device.dwHeight);

    Fvector2 p0, p1;
#if defined(USE_DX10) || defined(USE_DX11)	
    p0.set(0.0f, 0.0f);
    p1.set(1.0f, 1.0f);
#else
    p0.set(0.5f / w, 0.5f / h);
    p1.set((w + 0.5f) / w, (h + 0.5f) / h);
#endif

    //////////////////////////////////////////////////////////////////////////
    //Set MSAA/NonMSAA rendertarget
#if defined(USE_DX10) || defined(USE_DX11)
    ref_rt& dest_rt = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;
    if (RImplementation.o.ssfx_core)
        u_setrt(rt_sceneFinal, nullptr, nullptr, nullptr);
    else
        u_setrt(dest_rt, nullptr, nullptr, nullptr);
#else
    u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
#endif		

    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(FALSE);

    //Fill vertex buffer
    FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
    pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
    pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
    pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
    pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
    RCache.Vertex.Unlock(4, g_combine->vb_stride);

    //Set pass
    RCache.set_Element(s_nightvision->E[ps_r2_nightvision]);

    //Set geometry
    RCache.set_Geometry(g_combine);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

#if defined(USE_DX11)
	// A VR eye with the goggles down: its tubes on the eye's axis, all else
	// black (vr_night_vision_begin), in the target this pass drew.
	if (g_vr_rendering_eye && vr_night_vision_plan.pass)
		vr_night_vision_tubes((RImplementation.o.ssfx_core ? rt_sceneFinal : dest_rt)->pRT, vr_night_vision_plan);
#endif
#if defined(USE_DX10) || defined(USE_DX11)
    if (RImplementation.o.ssfx_core)
        HW.pContext->CopyResource(rt_sceneAA->pSurface, rt_sceneFinal->pSurface);
    else
        HW.pContext->CopyResource(rt_Generic_0->pSurface, dest_rt->pSurface);
#endif
};


//crookr
void CRenderTarget::phase_fakescope()
{
    //Constants
    u32 Offset = 0;
    u32 C = color_rgba(0, 0, 0, 255);

    float d_Z = EPS_S;
    float d_W = 1.0f;
    float w = float(Device.dwWidth);
    float h = float(Device.dwHeight);

    Fvector2 p0, p1;
#if defined(USE_DX10) || defined(USE_DX11)	
    p0.set(0.0f, 0.0f);
    p1.set(1.0f, 1.0f);
#else
    p0.set(0.5f / w, 0.5f / h);
    p1.set((w + 0.5f) / w, (h + 0.5f) / h);
#endif

    //////////////////////////////////////////////////////////////////////////
    //Set MSAA/NonMSAA rendertarget
#if defined(USE_DX10) || defined(USE_DX11)
    ref_rt& dest_rt = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;
    if (RImplementation.o.ssfx_core)
        u_setrt(rt_sceneFinal, nullptr, nullptr, nullptr);
    else
        u_setrt(dest_rt, nullptr, nullptr, nullptr);

    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(FALSE);

    //Fill vertex buffer
    FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
    pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
    pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
    pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
    pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
    RCache.Vertex.Unlock(4, g_combine->vb_stride);

    //Set pass
    RCache.set_Element(s_fakescope->E[ps_r2_nightvision]);

    //Set geometry
    RCache.set_Geometry(g_combine);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

    if (RImplementation.o.ssfx_core)
        HW.pContext->CopyResource(rt_sceneAA->pSurface, rt_sceneFinal->pSurface);
    else
        HW.pContext->CopyResource(rt_Generic_0->pSurface, dest_rt->pSurface);
#else
    //Main pass (we avoid write-read from the same buffer)
    u_setrt(rt_Generic_PingPong, nullptr, nullptr, nullptr);

    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(FALSE);

    //Fill vertex buffer
    FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
    pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
    pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
    pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
    pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
    RCache.Vertex.Unlock(4, g_combine->vb_stride);

    //Set pass
    RCache.set_Element(s_fakescope->E[0]);

    //Set geometry
    RCache.set_Geometry(g_combine);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

    //Draw to rt_Generic_0
    u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);

    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(FALSE);

    //Fill vertex buffer
    pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
    pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
    pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
    pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
    pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
    RCache.Vertex.Unlock(4, g_combine->vb_stride);

    //Set pass
    RCache.set_Element(s_fakescope->E[1]);

    //Set geometry
    RCache.set_Geometry(g_combine);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
#endif
};

//--DSR-- HeatVision_start
void CRenderTarget::phase_heatvision()
{
    //Constants
    u32 Offset = 0;
    u32 C = color_rgba(0, 0, 0, 255);

    float d_Z = EPS_S;
    float d_W = 1.0f;
    float w = float(Device.dwWidth);
    float h = float(Device.dwHeight);

    Fvector2 p0, p1;
#if defined(USE_DX10) || defined(USE_DX11)	
    p0.set(0.0f, 0.0f);
    p1.set(1.0f, 1.0f);
#else
    p0.set(0.5f / w, 0.5f / h);
    p1.set((w + 0.5f) / w, (h + 0.5f) / h);
#endif

    //////////////////////////////////////////////////////////////////////////
    //Set MSAA/NonMSAA rendertarget
#if defined(USE_DX10) || defined(USE_DX11)
    ref_rt& dest_rt = RImplementation.o.dx10_msaa ? rt_Generic : rt_Color;
    if (RImplementation.o.ssfx_core)
        u_setrt(rt_sceneFinal, nullptr, nullptr, nullptr);
    else
        u_setrt(dest_rt, nullptr, nullptr, nullptr);
#else
    u_setrt(rt_Generic_0, nullptr, nullptr, nullptr);
#endif		

    RCache.set_CullMode(CULL_NONE);
    RCache.set_Stencil(FALSE);

    //Fill vertex buffer
    FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
    pv->set(0, float(h), d_Z, d_W, C, p0.x, p1.y); pv++;
    pv->set(0, 0, d_Z, d_W, C, p0.x, p0.y); pv++;
    pv->set(float(w), float(h), d_Z, d_W, C, p1.x, p1.y); pv++;
    pv->set(float(w), 0, d_Z, d_W, C, p1.x, p0.y); pv++;
    RCache.Vertex.Unlock(4, g_combine->vb_stride);

    //Set pass
    RCache.set_Element(s_heatvision->E[ps_r2_heatvision]);

    //Set geometry
    RCache.set_Geometry(g_combine);
    RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);

#if defined(USE_DX10) || defined(USE_DX11)
    if (RImplementation.o.ssfx_core)
        HW.pContext->CopyResource(rt_sceneAA->pSurface, rt_sceneFinal->pSurface);
    else
        HW.pContext->CopyResource(rt_Generic_0->pSurface, dest_rt->pSurface);
#endif
};
//--DSR-- HeatVision_start

#if defined(USE_DX11)	//  Redotix99: for 3D Shader Based Scopes 		(sorry for using the nightvision phase file)
void CRenderTarget::phase_3DSSReticle()
{
    if (!RImplementation.o.ssfx_core)
    {
        HW.pContext->CopyResource(rt_Generic_2->pSurface, RImplementation.Target->rt_Position->pSurface);

        HW.pContext->CopyResource(rt_Generic_temp->pSurface, rt_Generic_0->pSurface);

        u_setrt(RImplementation.Target->rt_Generic_0, RImplementation.Target->rt_Position, 0, HW.pBaseZB);
    }
    else
    {
        HW.pContext->CopyResource(rt_sceneFinal->pSurface, rt_sceneAA->pSurface);
        u_setrt(rt_sceneAA, 0, 0, rt_tempzb->pZRT);
    }

    RCache.set_CullMode(CULL_CCW);
    RCache.set_Stencil(FALSE);
    RCache.set_ColorWriteEnable();

    RImplementation.render_Reticle();
};
#endif
