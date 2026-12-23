#include "stdafx.h"
#include "../../xrEngine/Vr/vr_performance.h"
#include "../../xrEngine/igame_persistent.h"
#include "../../xrEngine/environment.h"

#include "../xrRender/dxEnvironmentRender.h"
#include "../xrRender/FBasicVisual.h"
void bus_readback_capture(u32 source, ID3D11Resource* res);

#include "NGXWrapper.h"

#define STENCIL_CULL 0

// VR: the screen area (UV, 0..1) the queued water can cover, from the
// projected corners of each water visual's box. False when a box reaches
// behind the eye, where its projection is unbounded.
static bool vr_water_screen_bounds(Fvector4& bounds)
{
	bounds.set(1.f, 1.f, 0.f, 0.f);
	const Fmatrix& m = Device.mFullTransform;
	for (auto* node = RImplementation.mapWater.begin(); node != RImplementation.mapWater.end(); ++node)
	{
		Fbox box;
		box.xform(node->val.pVisual->vis.box, node->val.Matrix);
		for (int corner = 0; corner < 8; ++corner)
		{
			Fvector p;
			box.getpoint(corner, p);
			const float cw = p.x * m._14 + p.y * m._24 + p.z * m._34 + m._44;
			if (cw < EPS_L) return false;
			const float u = (p.x * m._11 + p.y * m._21 + p.z * m._31 + m._41) / cw * 0.5f + 0.5f;
			const float v = 0.5f - (p.x * m._12 + p.y * m._22 + p.z * m._32 + m._42) / cw * 0.5f;
			bounds.x = _min(bounds.x, u); bounds.y = _min(bounds.y, v);
			bounds.z = _max(bounds.z, u); bounds.w = _max(bounds.w, v);
		}
	}
	bounds.set(clampr(bounds.x, 0.f, 1.f), clampr(bounds.y, 0.f, 1.f), clampr(bounds.z, 0.f, 1.f),
		clampr(bounds.w, 0.f, 1.f));
	return true;
}

// Whether a final combine shader samples one of these textures. All of them are
// bound; the compiler leaves the unread ones out of a shader's table.
static bool vr_combine_samples(const ref_shader& combine, std::initializer_list<LPCSTR> textures)
{
	for (int element = 1; element <= 4; ++element)
	{
		ShaderElement* E = combine->E[element]._get();
		if (!E) continue;
		for (const ref_pass& pass : E->passes)
		{
			if (!pass._get() || !pass->ps._get()) return true;
			R_constant_table& constants = pass->ps->constants;
			for (LPCSTR texture : textures)
				if (constants.get(texture)) return true;
		}
	}
	return false;
}

bool CRenderTarget::vr_blur_small_needed()
{
	if (!g_vr_rendering_eye) return true;
	// Their other readers: night and heat vision; pp_bloom (used without SSFX
	// bloom); depth of field. The flat-screen scopes and SSFX fog are off in VR.
	if (ps_r2_nightvision > 0 || ps_r2_heatvision > 0 || !RImplementation.o.ssfx_bloom ||
		ps_r2_ls_flags.test(R2FLAG_DOF) || RImplementation.o.dx10_msaa)
		return true;
	return vr_combine_samples(s_combine, {"s_blur_4", "s_blur_8"});
}

bool CRenderTarget::vr_upscaled_pos_needed()
{
	if (!g_vr_rendering_eye || vr::PerfLegacy()) return true;
	// Their readers: night and heat vision, and 3DSS reticles, which the eyes
	// never draw. The final combine has the position bound as s_debug4.
	return ps_r2_nightvision > 0 || ps_r2_heatvision > 0 || RImplementation.o.dx10_msaa ||
		vr_combine_samples(s_combine, {"s_debug4"});
}

void CRenderTarget::DoAsyncScreenshot()
{
	//	Igor: screenshot will not have postprocess applied.
	//	TODO: fox that later
	if (RImplementation.m_bMakeAsyncSS)
	{
		PIX_EVENT(async_screenshot);
		HRESULT hr;

		//	HACK: unbind RT. CopyResourcess needs src and targetr to be unbound.
		//u_setrt				( Device.dwWidth,Device.dwHeight,HW.pBaseRT,NULL,NULL,HW.pBaseZB);

		//ID3DTexture2D *pTex = 0;
		//if (RImplementation.o.dx10_msaa)
		//	pTex = rt_Generic->pSurface;
		//else
		//	pTex = rt_Color->pSurface;


		//HW.pDevice->CopyResource( t_ss_async, pTex );
		ID3DTexture2D* pBuffer;
		hr = HW.m_pSwapChain->GetBuffer(0, __uuidof( ID3D10Texture2D), (LPVOID*)&pBuffer);
		// TODO: this won't work in DX11 with HDR due to texture format incompat
		HW.pContext->CopyResource(t_ss_async, pBuffer);


		RImplementation.m_bMakeAsyncSS = false;
	}
}

float hclip(float v, float dim) { return 2.f * v / dim - 1.f; }

void CRenderTarget::phase_combine()
{
	PIX_EVENT(phase_combine);
	
	bool ssfx_PrevPos_Requiered = false;

	//	TODO: DX10: Remove half poxel offset
	bool _menu_pp = g_pGamePersistent ? g_pGamePersistent->OnRenderPPUI_query() : false;
	bus_readback_capture(ShaderBus::readback_light, rt_Accumulator->pSurface);
	phase_bus(ShaderBus::stage_lighting);

	u32 Offset = 0;
	Fvector2 p0, p1;

	//*** exposure-pipeline
	u32			gpu_id = Device.dwFrame % HW.Caps.iGPUNum;
	if (Device.m_SecondViewport.IsSVPActive()) //--#SM+#-- +SecondVP+
	{
		// clang-format off
		gpu_id = (Device.dwFrame - 1) % HW.Caps.iGPUNum;
	}
	// VR: only the first eye adapts (phase_luminance); the other passes read
	// its result, which its swap below left in slot 0, and keep the history.
	const bool vr_shared_exposure = g_vr_rendering_eye && g_vr_eye_index != 0;
	if (vr_shared_exposure)
	{
		t_LUM_src->surface_set(rt_LUM_pool[gpu_id * 2 + 0]->pSurface);
		t_LUM_dest->surface_set(rt_LUM_pool[gpu_id * 2 + 0]->pSurface);
	}
	else
	{
		t_LUM_src->surface_set(rt_LUM_pool[gpu_id * 2 + 0]->pSurface);
		t_LUM_dest->surface_set(rt_LUM_pool[gpu_id * 2 + 1]->pSurface);
	}

	// VR capture only (vr_perf_capture): the parts of this pass in order.
	vr::PerfSection perf;
	perf.Next(vr::PerfStage::PostAo);
	if (RImplementation.o.ssao_hdao && RImplementation.o.ssao_ultra)
	{
		if (ps_r_ssao > 0)
		{
			PIX_EVENT(phase_hdao);
			phase_hdao();
		}
	}
	else
	{
		if (RImplementation.o.ssao_opt_data)
		{
			PIX_EVENT(phase_downsamp);
			phase_downsamp();
			//phase_ssao();
		}
		else if (RImplementation.o.ssao_blur_on)
		{
			PIX_EVENT(phase_ssao);
			phase_ssao();
		}
	}

	// Save previus and current matrices
	Fvector2 m_blur_scale;
	{
		// One per view (vr_view_slot): a VR eye's previous frame is its own,
		// not the other eye's.
		static Fmatrix m_saved_viewproj[vr_view_slots];

		if (!Device.m_SecondViewport.IsSVPFrame())
		{
			static Fvector3 saved_position[vr_view_slots];
			const u32 slot = vr_view_slot();
			Position_previous.set(saved_position[slot]);
			saved_position[slot].set(Device.vCameraPosition);

			Matrix_previous.mul(m_saved_viewproj[slot], Device.mInvView);
			Matrix_current.set(Device.mProject);
			m_saved_viewproj[slot].set(Device.mFullTransform);
		}
		float scale = g_vr_rendering_eye ? 0.f : ps_r2_mblur / 2.f;
		m_blur_scale.set(scale, -scale).div(12.f);
	}

	{
		// Disable when rendering SecondViewport
		if (!Device.m_SecondViewport.IsSVPFrame())
		{
			// Clear RT
			{
				PIX_EVENT(combine_clear_ssfx);
				FLOAT ColorRGBA[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
				HW.pContext->ClearRenderTargetView(rt_ssfx_temp->pRT, ColorRGBA);
				HW.pContext->ClearRenderTargetView(rt_ssfx_temp2->pRT, ColorRGBA);
			}

			if (RImplementation.o.ssfx_ao && ps_ssfx_ao.y > 0)
			{
				ssfx_PrevPos_Requiered = true;
				phase_ssfx_ao(); // [SSFX] - New AO Phase
			}

			if (RImplementation.o.ssfx_il && ps_ssfx_il.y > 0)
			{
				PIX_EVENT(phase_ssfx_il);
				ssfx_PrevPos_Requiered = true;
				phase_ssfx_il(); // [SSFX] - New IL Phase
			}
		}
	}

	FLOAT ColorRGBA[4] = {0.0f, 0.0f, 0.0f, 0.0f};
	// low/hi RTs
	if (!RImplementation.o.dx10_msaa)
	{
		PIX_EVENT(combine_clear_generic);
		HW.pContext->ClearRenderTargetView(rt_Generic_0->pRT, ColorRGBA);
		HW.pContext->ClearRenderTargetView(rt_Generic_1->pRT, ColorRGBA);
		u_setrt(rt_Generic_0, rt_Generic_1, rt_Heat, HW.pBaseZB);	//--DSR-- HeatVision
	}
	else
	{
		PIX_EVENT(combine_clear_generic_msaa);
		HW.pContext->ClearRenderTargetView(rt_Generic_0_r->pRT, ColorRGBA);
		HW.pContext->ClearRenderTargetView(rt_Generic_1_r->pRT, ColorRGBA);
		u_setrt(rt_Generic_0_r, rt_Generic_1_r, rt_Heat, RImplementation.Target->rt_MSAADepth->pZRT);	//--DSR-- HeatVision
	}
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);

	BOOL split_the_scene_to_minimize_wait = FALSE;
	if (ps_r2_ls_flags.test(R2FLAG_EXP_SPLIT_SCENE)) split_the_scene_to_minimize_wait = TRUE;

	// draw skybox
	perf.Next(vr::PerfStage::PostSky);
	if (1)
	{
		PIX_EVENT(combine_sky);
		//	Moved to shader!
		//RCache.set_ColorWriteEnable					();
		//	Moved to shader!
		//RCache.set_Z(FALSE);
		g_pGamePersistent->Environment().RenderSky();

		//	Igor: Render clouds before compine without Z-test
		//	to avoid siluets. HOwever, it's a bit slower process.
		g_pGamePersistent->Environment().RenderClouds();

		//	Moved to shader!
		//RCache.set_Z(TRUE);
	}

	// 
	//if (RImplementation.o.bug)	{
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00); // stencil should be >= 1
	if (RImplementation.o.nvstencil)
	{
		u_stencil_optimize(CRenderTarget::SO_Combine);
		RCache.set_ColorWriteEnable();
	}
	//}

	// calc m-blur matrices
	/*Fmatrix m_previous, m_current;
	Fvector2 m_blur_scale;
	{
		static Fmatrix m_saved_viewproj;

		// (new-camera) -> (world) -> (old_viewproj)
		m_previous.mul(m_saved_viewproj, Device.mInvView);
		m_current.set(Device.mProject);
		m_saved_viewproj.set(Device.mFullTransform);
		float scale = g_vr_rendering_eye ? 0.f : ps_r2_mblur / 2.f;
		m_blur_scale.set(scale, -scale).div(12.f);
	}*/

	// Draw full-screen quad textured with our scene image
	perf.Next(vr::PerfStage::PostCombine);
	if (!_menu_pp)
	{
		PIX_EVENT(combine_1);
		// Compute params
		CEnvDescriptorMixer& envdesc = *g_pGamePersistent->Environment().CurrentEnv;
		const float minamb = 0.001f;
		Fvector4 ambclr = {
			_max(envdesc.ambient.x * 2, minamb), _max(envdesc.ambient.y * 2, minamb),
			_max(envdesc.ambient.z * 2, minamb), 0
		};
		ambclr.mul(ps_r2_sun_lumscale_amb + g_pGamePersistent->nv_shader_data.lum_factor);

		//.		Fvector4	envclr			= { envdesc.sky_color.x*2+EPS,	envdesc.sky_color.y*2+EPS,	envdesc.sky_color.z*2+EPS,	envdesc.weight					};
		Fvector4 envclr = {
			envdesc.hemi_color.x * 2 + EPS, envdesc.hemi_color.y * 2 + EPS, envdesc.hemi_color.z * 2 + EPS,
			envdesc.weight
		};

		Fvector4 fogclr = { envdesc.fog_color.x, envdesc.fog_color.y, envdesc.fog_color.z, 0 };
		envclr.x *= 2 * ps_r2_sun_lumscale_hemi;
		envclr.y *= 2 * ps_r2_sun_lumscale_hemi;
		envclr.z *= 2 * ps_r2_sun_lumscale_hemi;
		Fvector4 sunclr, sundir;

		float fSSAONoise = 2.0f;
		fSSAONoise *= tan(deg2rad(67.5f / 2.0f));
		fSSAONoise /= tan(deg2rad(Device.fFOV / 2.0f));

		float fSSAOKernelSize = 150.0f;
		fSSAOKernelSize *= tan(deg2rad(67.5f / 2.0f));
		fSSAOKernelSize /= tan(deg2rad(Device.fFOV / 2.0f));


		// sun-params
		{
			light* fuckingsun = (light*)RImplementation.Lights.sun_adapted._get();
			Fvector L_dir, L_clr;
			float L_spec;
			L_clr.set(fuckingsun->color.r, fuckingsun->color.g, fuckingsun->color.b);
			L_spec = u_diffuse2s(L_clr);
			Device.mView.transform_dir(L_dir, fuckingsun->direction);
			L_dir.normalize();

			sunclr.set(L_clr.x, L_clr.y, L_clr.z, L_spec);
			sundir.set(L_dir.x, L_dir.y, L_dir.z, 0);
		}

		/*
		// Fill VB
		//float	_w					= float(Device.dwWidth);
		//float	_h					= float(Device.dwHeight);
		//p0.set						(.5f/_w, .5f/_h);
		//p1.set						((_w+.5f)/_w, (_h+.5f)/_h );
		//p0.set						(.5f/_w, .5f/_h);
		//p1.set						((_w+.5f)/_w, (_h+.5f)/_h );

		// Fill vertex buffer
		Fvector4* pv				= (Fvector4*)	RCache.Vertex.Lock	(4,g_combine_VP->vb_stride,Offset);
		//pv->set						(hclip(EPS,		_w),	hclip(_h+EPS,	_h),	p0.x, p1.y);	pv++;
		//pv->set						(hclip(EPS,		_w),	hclip(EPS,		_h),	p0.x, p0.y);	pv++;
		//pv->set						(hclip(_w+EPS,	_w),	hclip(_h+EPS,	_h),	p1.x, p1.y);	pv++;
		//pv->set						(hclip(_w+EPS,	_w),	hclip(EPS,		_h),	p1.x, p0.y);	pv++;
		pv->set						(-1,	1,	0, 1);	pv++;
		pv->set						(-1,	-1,	0, 0);	pv++;
		pv->set						(1,		1,	1, 1);	pv++;
		pv->set						(1,		-1,	1, 0);	pv++;
		RCache.Vertex.Unlock		(4,g_combine_VP->vb_stride);
		*/

		// Fill VB
		float scale_X = float(Device.dwWidth) / float(TEX_jitter);
		float scale_Y = float(Device.dwHeight) / float(TEX_jitter);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(-1, 1, 0, 1, 0, 0, scale_Y);
		pv++;
		pv->set(-1, -1, 0, 0, 0, 0, 0);
		pv++;
		pv->set(1, 1, 1, 1, 0, scale_X, scale_Y);
		pv++;
		pv->set(1, -1, 1, 0, 0, scale_X, 0);
		pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		dxEnvDescriptorMixerRender& envdescren = *(dxEnvDescriptorMixerRender*)(&*envdesc.m_pDescriptorMixer);

		// Setup textures
		ID3DBaseTexture* e0 = _menu_pp ? 0 : envdescren.sky_r_textures_env[0].second->surface_get();
		ID3DBaseTexture* e1 = _menu_pp ? 0 : envdescren.sky_r_textures_env[1].second->surface_get();
		t_envmap_0->surface_set(e0);
		_RELEASE(e0);
		t_envmap_1->surface_set(e1);
		_RELEASE(e1);

		// Draw
		RCache.set_Element(s_combine->E[0]);
		//RCache.set_Geometry			(g_combine_VP		);
		RCache.set_Geometry(g_combine);

		RCache.set_c("m_v2w", Device.mInvView);
		RCache.set_c("L_ambient", ambclr);

		RCache.set_c("Ldynamic_color", sunclr);
		RCache.set_c("Ldynamic_dir", sundir);

		RCache.set_c("env_color", envclr);
		RCache.set_c("fog_color", fogclr);

		RCache.set_c("ssao_noise_tile_factor", fSSAONoise);
		RCache.set_c("ssao_kernel_size", fSSAOKernelSize);

		if (!RImplementation.o.dx10_msaa)
			RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
		else
		{
			RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x01, 0x81, 0);
			RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
			if (RImplementation.o.dx10_msaa_opt)
			{
				RCache.set_Element(s_combine_msaa[0]->E[0]);
				RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x81, 0x81, 0);
				RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
			}
			else
			{
				for (u32 i = 0; i < RImplementation.o.dx10_msaa_samples; ++i)
				{
					RCache.set_Element(s_combine_msaa[i]->E[0]);
					StateManager.SetSampleMask(u32(1) << i);
					RCache.set_Stencil(TRUE, D3DCMP_EQUAL, 0x81, 0x81, 0);
					RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
				}
				StateManager.SetSampleMask(0xffffffff);
			}
			RCache.set_Stencil(FALSE, D3DCMP_EQUAL, 0x01, 0xff, 0);
		}
	}

	//Copy previous rt
	perf.Next(vr::PerfStage::PostWater);
	// VR: this copy of the scene ($user$generic_temp) is read by SSR, SSFX
	// rain and the water, and by SSFX glass after its own copy below. A view
	// with no water and the others off skips it. (3DSS scope reticles read
	// it too, but the eyes never draw them.)
	const bool vr_scene_copy_unread = g_vr_rendering_eye && !vr::PerfLegacy() && !RImplementation.o.dx10_msaa &&
		!RImplementation.o.ssfx_ssr && !RImplementation.o.ssfx_rain && !RImplementation.o.ssfx_ice &&
		RImplementation.mapWater.size() == 0;
	if (!vr_scene_copy_unread)
	{
		PIX_EVENT(copy_generic_temp);
		if (!RImplementation.o.dx10_msaa)
			HW.pContext->CopyResource(rt_Generic_temp->pSurface, rt_Generic_0->pSurface);
		else
			HW.pContext->CopyResource(rt_Generic_temp->pSurface, rt_Generic_0_r->pSurface);
	}

	if (RImplementation.o.ssfx_ssr && !Device.m_SecondViewport.IsSVPFrame())
	{
        PIX_EVENT(SSFX_SSR);
		ssfx_PrevPos_Requiered = true;
		phase_ssfx_ssr(); // [SSFX] - New SSR Phase
	}

	// VR: the right eye reads and writes its own reflection history, from
	// here through the final water draw below.
	struct WaterHistoryEnd
	{
		CRenderTarget& target; bool active;
		~WaterHistoryEnd() { if (active) target.vr_water_history_end(); }
	} water_history_end{*this, RImplementation.o.ssfx_water && !vr_simple_water && vr_water_history_begin()};

	// VR: a view with no water skips the work below; its history is then
	// cleared before it next draws water, to the black a desktop frame
	// without water leaves in it.
	bool water_work = RImplementation.o.ssfx_water && !vr_simple_water && !Device.m_SecondViewport.IsSVPFrame();
	if (water_work && g_vr_rendering_eye)
	{
		bool& skipped = vr_water_skipped[vr_view_slot()];
		if (RImplementation.mapWater.size() == 0)
		{
			skipped = true;
			water_work = false;
		}
		else if (skipped)
		{
			const FLOAT black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			HW.pContext->ClearRenderTargetView(rt_ssfx_water->pRT, black);
			skipped = false;
		}
	}

	// [SSFX] - Rain ripples: a simulation stepped by time, so in VR the first
	// view of a frame steps it for the others. Rain on any surface reads it,
	// so a view without water steps it too.
	if (RImplementation.o.ssfx_water && !Device.m_SecondViewport.IsSVPFrame() &&
		(!g_vr_rendering_eye || vr_ripples_frame != Device.dwFrame))
	{
		phase_ssfx_rain_ripples();
		vr_ripples_frame = g_vr_rendering_eye ? Device.dwFrame : u32(-1);
	}

	// [SSFX] - Water SSR rendering
	if (water_work)
	{
		PIX_EVENT(phase_ssfx_water);
		FLOAT ColorRGBA[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		HW.pContext->ClearRenderTargetView(rt_ssfx_temp->pRT, ColorRGBA);
		HW.pContext->ClearRenderTargetView(rt_ssfx_temp2->pRT, ColorRGBA);

		if (!RImplementation.o.dx10_msaa)
			u_setrt(rt_ssfx_temp, 0, 0, 0);
		else
			u_setrt(rt_ssfx_temp, 0, 0, 0);

		float w = float(Device.dwWidth);
		float h = float(Device.dwHeight);

		// VR: where on screen the water can be. Outside it rt_ssfx_temp keeps
		// its clear colour through the SSR pass, so the history copy and the
		// blur below only need its area (vr_water_screen_bounds).
		Fvector4 water_uv;
		const bool water_area = g_vr_rendering_eye && vr_water_screen_bounds(water_uv);

		// Render Scale
		set_viewport_size(HW.pContext, w / ps_ssfx_water.x, h / ps_ssfx_water.x);

		// Render Water SSR
		RCache.set_xform_world(Fidentity);
		RImplementation.r_dsgraph_render_water_ssr();

		// Restore Viewport
		set_viewport_size(HW.pContext, w, h);

		// Save Frame
		if (water_area)
		{
			// The history gets the same clear colour, then the water's part
			// (the SSR pass draws at 1 / ps_ssfx_water.x of the screen; 2
			// pixels spare for rasterization).
			const float scale = 1.f / ps_ssfx_water.x;
			const float tw = float(rt_ssfx_temp->dwWidth), th = float(rt_ssfx_temp->dwHeight);
			D3D11_BOX box;
			box.left = u32(clampr(floorf(water_uv.x * w * scale) - 2.f, 0.f, tw));
			box.top = u32(clampr(floorf(water_uv.y * h * scale) - 2.f, 0.f, th));
			box.right = u32(clampr(ceilf(water_uv.z * w * scale) + 2.f, 0.f, tw));
			box.bottom = u32(clampr(ceilf(water_uv.w * h * scale) + 2.f, 0.f, th));
			box.front = 0; box.back = 1;
			HW.pContext->ClearRenderTargetView(rt_ssfx_water->pRT, ColorRGBA);
			if (box.right > box.left && box.bottom > box.top)
				HW.pContext->CopySubresourceRegion(rt_ssfx_water->pSurface, 0, box.left, box.top, 0,
					rt_ssfx_temp->pSurface, 0, &box);
		}
		else
			HW.pContext->CopyResource(rt_ssfx_water->pSurface, rt_ssfx_temp->pSurface);

		// SSFX ice has no waves phase.
		if (!RImplementation.o.ssfx_ice && RImplementation.mapWater.size() > 0)
		{
			// Water SSR Blur. In VR only the half-size area the water's
			// reflections can spread to: the water's area plus the two passes'
			// reach (at most 12 and 24 half-size pixels, 13 taps each).
			PIX_EVENT(phase_ssfx_water_blur);
			if (water_area)
			{
				const float hw = w / 2, hh = h / 2, reach = 32.f;
				Irect blur_area;
				blur_area.x1 = iFloor(clampr(water_uv.x * hw - reach, 0.f, hw));
				blur_area.y1 = iFloor(clampr(water_uv.y * hh - reach, 0.f, hh));
				blur_area.x2 = iCeil(clampr(water_uv.z * hw + reach, 0.f, hw));
				blur_area.y2 = iCeil(clampr(water_uv.w * hh + reach, 0.f, hh));
				phase_ssfx_water_blur(&blur_area);
			}
			else
				phase_ssfx_water_blur();

			// Water waves: from time and wind only, so in VR the first view of a
			// frame makes them for the others.
			if (!g_vr_rendering_eye || vr_waves_frame != Device.dwFrame)
			{
				PIX_EVENT(phase_ssfx_water_waves);
				phase_ssfx_water_waves();
				vr_waves_frame = g_vr_rendering_eye ? Device.dwFrame : u32(-1);
			}
		}
	}

	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Generic_0, 0, rt_ssfx_motion_vectors, HW.pBaseZB);
	else
		u_setrt(rt_Generic_0_r, 0, rt_ssfx_motion_vectors, rt_MSAADepth->pZRT);

	// Final water rendering ( All the code above can be omitted if the Water module isn't installed )
	{
		PIX_EVENT(render_water);
		RCache.set_xform_world(Fidentity);
		RImplementation.r_dsgraph_render_water();
	}
	if (water_history_end.active)
	{
		water_history_end.active = false;
		vr_water_history_end();
	}

	{
		if (RImplementation.o.ssfx_rain)
		{
			{
				PIX_EVENT(phase_ssfx_rain);
				phase_ssfx_rain(); // Render a small color buffer to do the refraction and more
			}

			if (!RImplementation.o.dx10_msaa)
				u_setrt(rt_Generic_0, 0, rt_ssfx_motion_vectors, HW.pBaseZB);
			else
				u_setrt(rt_Generic_0_r, 0, rt_ssfx_motion_vectors, rt_MSAADepth->pZRT);
		}

		PIX_EVENT(render_last);
		g_pGamePersistent->Environment().RenderLast(); // rain/thunder-bolts
	}

	/*if (ssfx_PrevPos_Requiered)
		HW.pContext->CopyResource(rt_ssfx_prevPos->pSurface, rt_Position->pSurface);*/

	// Update rt_Generic_temp ( rain and water )
	if (RImplementation.o.ssfx_glass)
	{
		PIX_EVENT(copy_glass);
		if (!RImplementation.o.dx10_msaa)
			HW.pContext->CopyResource(rt_Generic_temp->pSurface, rt_Generic_0->pSurface);
		else
			HW.pContext->CopyResource(rt_Generic_temp->pSurface, rt_Generic_0_r->pSurface);
	}

	// Forward rendering
	perf.Next(vr::PerfStage::PostForward);
	{
		PIX_EVENT(Forward_rendering);

		//--DSR-- HeatVision_start
		if (!RImplementation.o.dx10_msaa)
			u_setrt(rt_Generic_0, rt_Heat, rt_ssfx_motion_vectors, HW.pBaseZB); // LDR RT
		else
			u_setrt(rt_Generic_0_r, rt_Heat, rt_ssfx_motion_vectors, RImplementation.Target->rt_MSAADepth->pZRT); // LDR RT
		//--DSR-- HeatVision_end

		RCache.set_CullMode(CULL_CCW);
		RCache.set_Stencil(FALSE);
		RCache.set_ColorWriteEnable();
		//	TODO: DX10: CHeck this!
		//g_pGamePersistent->Environment().RenderClouds	();
		RImplementation.render_forward();
		if (!g_vr_rendering_eye && g_pGamePersistent) g_pGamePersistent->OnRenderPPUI_main(); // PP-UI
	}

	//	Igor: for volumetric lights
	//	combine light volume here
	if (RImplementation.o.ssfx_volumetric)
	{
		if (m_bHasActiveVolumetric || m_bHasActiveVolumetric_spot)
			phase_combine_volumetric();
	}
	else
	{
		if (m_bHasActiveVolumetric)
			phase_combine_volumetric();
	}

	// Perform blooming filter and distortion if needed
	perf.Next(vr::PerfStage::PostBloom);
	RCache.set_Stencil(FALSE);

	if (RImplementation.o.dx10_msaa)
	{
		PIX_EVENT(resolve_msaa);
		// we need to resolve rt_Generic_1 into rt_Generic_1_r
		HW.pContext->ResolveSubresource(rt_Generic_1->pSurface, 0,
		                                rt_Generic_1_r->pSurface, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
		HW.pContext->ResolveSubresource(rt_Generic_0->pSurface, 0,
		                                rt_Generic_0_r->pSurface, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
	}

	phase_bus(ShaderBus::stage_scene);

	bus_readback_capture(ShaderBus::readback_scene, rt_Generic_0->pSurface);
	// for msaa we need a resolved color buffer - Holger
	phase_bloom(); // HDR RT invalidated here

	//RImplementation.rmNormal();
	//u_setrt(rt_Generic_1,0,0,HW.pBaseZB);

	// Distortion filter
	BOOL bDistort = RImplementation.o.distortion_enabled; // This can be modified
	{
		u32 count = RImplementation.mapDistort.size() + RImplementation.mapHUDDistort.size();
		if ((count < 1 && !_menu_pp))
		{
			bDistort = FALSE;
		}
		if (bDistort)
		{
			PIX_EVENT(render_distort_objects);
			FLOAT ColorRGBA[4] = {127.0f / 255.0f, 127.0f / 255.0f, 0.0f, 127.0f / 255.0f};
			if (!RImplementation.o.dx10_msaa)
			{
				u_setrt(rt_Generic_1, 0, 0, HW.pBaseZB); // Now RT is a distortion mask
				HW.pContext->ClearRenderTargetView(rt_Generic_1->pRT, ColorRGBA);
			}
			else
			{
				u_setrt(rt_Generic_1_r, 0, 0, RImplementation.Target->rt_MSAADepth->pZRT);
				// Now RT is a distortion mask
				HW.pContext->ClearRenderTargetView(rt_Generic_1_r->pRT, ColorRGBA);
			}
			RCache.set_CullMode(CULL_CCW);
			RCache.set_Stencil(FALSE);
			RCache.set_ColorWriteEnable();
			//CHK_DX(HW.pDevice->Clear	( 0L, NULL, D3DCLEAR_TARGET, color_rgba(127,127,0,127), 1.0f, 0L));
			RImplementation.r_dsgraph_render_distort();
			if (!g_vr_rendering_eye && g_pGamePersistent) g_pGamePersistent->OnRenderPPUI_PP(); // PP-UI
		}
	}

	/*
	   if( RImplementation.o.dx10_msaa )
	   {
	      // we need to resolve rt_Generic_1 into rt_Generic_1_r
	      if( bDistort )
	         HW.pDevice->ResolveSubresource( rt_Generic_1_r->pSurface, 0, rt_Generic_1->pSurface, 0, DXGI_FORMAT_R8G8B8A8_UNORM );
	   }
	   */
	RCache.set_Stencil(FALSE);




	perf.Next(vr::PerfStage::PostScatter);
	if (!_menu_pp)
	{
		if (ps_sunshafts_mode == R2SS_SCREEN_SPACE || ps_sunshafts_mode == R2SS_COMBINE_SUNSHAFTS)
			phase_sunshafts();
	}

	if (RImplementation.o.ssfx_fog && ps_ssfx_fog_scattering > 0)
	{
        PIX_EVENT(SSFX_FOG_SCATTERING);
		phase_ssfx_fog_scattering();
	}

	if (RImplementation.o.ssfx_motionblur && ps_ssfx_motionblur.y > 0)
	{
        PIX_EVENT(SSFX_MOTION_BLUR);
		phase_ssfx_motion_blur();
	}

    // Vanilla Path -------------------------------------------
    if (!RImplementation.o.ssfx_core)
    {

	    // The flat-screen scope passes; VR draws its own lens and red dot.
	    if (scope_3D_fake_enabled && !g_vr_rendering_eye)
	    {
		    PIX_EVENT(phase_3DSSReticle);
		    phase_3DSSReticle(); // Redotix99: for 3D Shader Based Scopes
	    }

	    //Compute blur textures
	    perf.Next(vr::PerfStage::PostBlur);
	    //if (!Device.m_SecondViewport.IsSVPFrame()) // Temp fix for blur buffer and SVP
		    phase_blur();

	    //Compute bloom (new)
	    /*if (RImplementation.o.ssfx_bloom)
	    {
		    if (!Device.m_SecondViewport.IsSVPFrame())
			    phase_ssfx_bloom();
		    else
			    HW.pContext->ClearRenderTargetView(rt_ssfx_bloom1->pRT, ColorRGBA);
	    }
	    else*/
	    {
		    PIX_EVENT(phase_pp_bloom);
		    phase_pp_bloom();
	    }
	
	    if (ps_r2_ls_flags.test(R2FLAG_DOF))
	    {	
		    phase_dof();
	    }

	    perf.Next(vr::PerfStage::PostGrade);
	    phase_lut();	

	    if(ps_r2_mask_control.x > 0)
	    {
		    {
			    PIX_EVENT(phase_gasmask_dudv);
			    phase_gasmask_dudv();
		    }
		    if (ps_r2_drops_control.x > 0)
		    {
			    PIX_EVENT(phase_gasmask_drops);
			    phase_gasmask_drops();
		    }
	    }

	    if(ps_r2_nightvision > 0)
	    {
		    PIX_EVENT(phase_nightvision);
		    phase_nightvision();
	    }

	    //--DSR-- HeatVision_start
	    if (ps_r2_heatvision > 0)
	    {
		    PIX_EVENT(phase_heatvision);
		    phase_heatvision();
	    }
	    //--DSR-- HeatVision_end

	    if (scope_fake_enabled && !g_vr_rendering_eye)
	    {
		    PIX_EVENT(phase_fakescope);
		    phase_fakescope(); //crookr
	    }

        //SMAA
	    perf.Next(vr::PerfStage::PostAa);
	    if (ps_smaa_quality)
	    {
            PIX_EVENT(SMAA);
            phase_smaa();
            RCache.set_Stencil(FALSE);
        }
    }
    else
    {
        if (RImplementation.o.ssfx_core)
        {
            // Reset to Target Resolution
            Device.dwWidth = Device.Target_Width;
            Device.dwHeight = Device.Target_Height;
            set_viewport_size(HW.pContext, Device.dwWidth, Device.dwHeight);


            perf.Next(vr::PerfStage::PostAa);
            if (ps_ssfx_upscaler <= Device.Upscalers::NONE || RImplementation.o.dx10_msaa)
            {
                if (RImplementation.o.ssfx_taa && ps_ssfx_taa.x > 0)
                {
                    PIX_EVENT(SSFX_TAA);
                    phase_ssfx_taa();
                }
                else
                {
                    HW.pContext->CopyResource(RImplementation.Target->rt_sceneAA->pSurface, RImplementation.Target->rt_Generic_0->pSurface);
                }
            }
            else
            {
                // Update rt_tempzb
                ID3D11Resource* zbuffer_res;
                HW.pBaseZB->GetResource(&zbuffer_res);
                HW.pContext->CopyResource(RImplementation.Target->rt_tempzb->pSurface, zbuffer_res);

                switch (ps_ssfx_upscaler)
                {
                case Device.Upscalers::FSR:
                    phase_ssfx_fsr();
                    phase_ssfx_dlss_sharp();
                    break;
                case Device.Upscalers::DLSS:
                    phase_ssfx_dlss();
                    phase_ssfx_dlss_sharp();
                    break;
                }
            }

            // SceneAA is the upscaled/TAA result --->

            // An eye has no upscaler: it needs the position and heat at the
            // target's size only for the passes that read them there, and the
            // weapon's depth also for what is drawn after upscaling.
            const bool upscaled_pos = vr_upscaled_pos_needed();
            if (upscaled_pos || RImplementation.afterUpscaling.size() > 0)
            {
                // Full res stencil
                PIX_EVENT(SSFX_FULLRES_STENCIL);
                FLOAT ColorRGBA[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                HW.pContext->ClearRenderTargetView(rt_ssfx_taa_data->pRT, ColorRGBA);

                HW.pContext->ClearDepthStencilView(rt_tempzb->pZRT, D3D_CLEAR_DEPTH, 1.0f, 0);
                u_setrt(rt_ssfx_taa_data, NULL, NULL, NULL, rt_tempzb->pZRT);
                RImplementation.r_dsgraph_render_hudfull();
                RImplementation.r_dsgraph_render_3DSSFix(0);
            }

            // Upscale position buffer & heat buffer ( Compatibility for 3DSS, NV and HV )
            if (upscaled_pos)
            {
                PIX_EVENT(SSFX_POS_UPSCALE);
                // An eye has no history of its own: the other eye drew it, or
                // it is as old as the last night vision. A hud mask of 1 makes
                // the shader take the position as it is now.
                if (g_vr_rendering_eye && !vr::PerfLegacy())
                {
                    const FLOAT no_history[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
                    HW.pContext->ClearRenderTargetView(rt_upscaled_pos_pv->pRT, no_history);
                }
                phase_ssfx_upscale_pos();
            }

            // The flat-screen scope passes; VR draws its own lens and red dot.
            if (scope_3D_fake_enabled && !g_vr_rendering_eye)
            {
                // Fix gap
                if (RImplementation.mapScopeHUDFix.size() > 0)
                {
                    FLOAT ColorRGBA[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                    HW.pContext->ClearRenderTargetView(rt_ssfx_3dssmask->pRT, ColorRGBA);

                    // Scope mask
                    u_setrt(rt_ssfx_3dssmask, 0, 0, rt_tempzb->pZRT);
                    RImplementation.r_dsgraph_render_3DSSFix(0);

                    // Dilated mask
                    u_setrt(rt_sceneAA, 0, 0, 0);
                    RImplementation.r_dsgraph_render_3DSSFix(1);

                    phase_3DSSReticle(); // Redotix99: for 3D Shader Based Scopes
                }
            }

            // Always clear
            RImplementation.HUDMask.clear();  // r_dsgraph_render_hudfull()
            RImplementation.mapScopeHUDFix.clear(); // r_dsgraph_render_ScopeSorted_fix()

            ///////////////////////////////////////////////////////////////////
            if (ssfx_PrevPos_Requiered)
                HW.pContext->CopyResource(rt_ssfx_prevPos->pSurface, rt_Position->pSurface);

            // Render stuff after upscaling
            if (RImplementation.afterUpscaling.size() > 0)
            {
                u_setrt(rt_sceneAA, 0, 0, rt_tempzb->pZRT);
                RImplementation.r_dsgraph_render_afterupscaling();
            }


            perf.Next(vr::PerfStage::PostBlur);
            if (!Device.m_SecondViewport.IsSVPFrame()) // Temp fix for blur buffer and SVP
            {
                Device.dwWidth = Device.Real_Width;
                Device.dwHeight = Device.Real_Height;
                set_viewport_size(HW.pContext, Device.Real_Width, Device.Real_Height);

                phase_blur();

                if (RImplementation.o.ssfx_bloom)
                {
                    if (!Device.m_SecondViewport.IsSVPFrame())
                    {
                        PIX_EVENT(SSFX_BLOOM);
                        phase_ssfx_bloom();
                    }
                    else
                        HW.pContext->ClearRenderTargetView(rt_ssfx_bloom1->pRT, ColorRGBA);
                }

                Device.dwWidth = Device.Target_Width;
                Device.dwHeight = Device.Target_Height;
                set_viewport_size(HW.pContext, Device.dwWidth, Device.dwHeight);

                if (!RImplementation.o.ssfx_bloom) // Vanilla Bloom after resolution restore
                    phase_pp_bloom();
            }

            if (ps_r2_ls_flags.test(R2FLAG_DOF))
            {
                phase_dof();
            }

            perf.Next(vr::PerfStage::PostGrade);
            phase_lut();

            if (ps_r2_mask_control.x > 0)
            {
                phase_gasmask_dudv();

                if (ps_r2_drops_control.x > 0)
                    phase_gasmask_drops();
            }

            if (ps_r2_nightvision > 0)
                phase_nightvision();

            if (ps_r2_heatvision > 0)
                phase_heatvision();

            if (scope_fake_enabled && !g_vr_rendering_eye)
                phase_fakescope(); //crookr
        }
    }

	// PP enabled ?
	perf.Next(vr::PerfStage::PostFinal);
	//	Render to RT texture to be able to copy RT even in windowed mode.
	BOOL PP_Complex = u_need_PP() | (BOOL)RImplementation.m_bMakeAsyncSS;
	if (_menu_pp) PP_Complex = FALSE;

	// HOLGER - HACK
	PP_Complex = TRUE;

	// Combine everything + perform AA
	if (RImplementation.o.dx10_msaa)
	{
		if (PP_Complex) u_setrt(RImplementation.o.ssfx_core ? rt_sceneFinal : rt_Generic, 0, 0, HW.pBaseZB); // LDR RT
		else u_setrt(Device.dwWidth, Device.dwHeight, HW.pBaseRT,NULL,NULL, HW.pBaseZB);
	}
	else
	{
		if (PP_Complex) u_setrt(RImplementation.o.ssfx_core ? rt_sceneFinal : rt_Color, 0, 0, HW.pBaseZB); // LDR RT
		else u_setrt(Device.dwWidth, Device.dwHeight, HW.pBaseRT,NULL,NULL, HW.pBaseZB);
	}
	//. u_setrt				( Device.dwWidth,Device.dwHeight,HW.pBaseRT,NULL,NULL,HW.pBaseZB);
	RCache.set_CullMode(CULL_NONE);
	RCache.set_Stencil(FALSE);


	if (1)
	{
		PIX_EVENT(combine_2);
		// 
		struct v_aa
		{
			Fvector4 p;
			Fvector2 uv0;
			Fvector2 uv1;
			Fvector2 uv2;
			Fvector2 uv3;
			Fvector2 uv4;
			Fvector4 uv5;
			Fvector4 uv6;
		};

		float _w = float(Device.dwWidth);
		float _h = float(Device.dwHeight);
		float ddw = 1.f / _w;
		float ddh = 1.f / _h;
		p0.set(.5f / _w, .5f / _h);
		p1.set((_w + .5f) / _w, (_h + .5f) / _h);

		// Fill vertex buffer
		v_aa* pv = (v_aa*)RCache.Vertex.Lock(4, g_aa_AA->vb_stride, Offset);
		pv->p.set(EPS, float(_h + EPS), EPS, 1.f);
		pv->uv0.set(p0.x, p1.y);
		pv->uv1.set(p0.x - ddw, p1.y - ddh);
		pv->uv2.set(p0.x + ddw, p1.y + ddh);
		pv->uv3.set(p0.x + ddw, p1.y - ddh);
		pv->uv4.set(p0.x - ddw, p1.y + ddh);
		pv->uv5.set(p0.x - ddw, p1.y, p1.y, p0.x + ddw);
		pv->uv6.set(p0.x, p1.y - ddh, p1.y + ddh, p0.x);
		pv++;
		pv->p.set(EPS, EPS, EPS, 1.f);
		pv->uv0.set(p0.x, p0.y);
		pv->uv1.set(p0.x - ddw, p0.y - ddh);
		pv->uv2.set(p0.x + ddw, p0.y + ddh);
		pv->uv3.set(p0.x + ddw, p0.y - ddh);
		pv->uv4.set(p0.x - ddw, p0.y + ddh);
		pv->uv5.set(p0.x - ddw, p0.y, p0.y, p0.x + ddw);
		pv->uv6.set(p0.x, p0.y - ddh, p0.y + ddh, p0.x);
		pv++;
		pv->p.set(float(_w + EPS), float(_h + EPS), EPS, 1.f);
		pv->uv0.set(p1.x, p1.y);
		pv->uv1.set(p1.x - ddw, p1.y - ddh);
		pv->uv2.set(p1.x + ddw, p1.y + ddh);
		pv->uv3.set(p1.x + ddw, p1.y - ddh);
		pv->uv4.set(p1.x - ddw, p1.y + ddh);
		pv->uv5.set(p1.x - ddw, p1.y, p1.y, p1.x + ddw);
		pv->uv6.set(p1.x, p1.y - ddh, p1.y + ddh, p1.x);
		pv++;
		pv->p.set(float(_w + EPS), EPS, EPS, 1.f);
		pv->uv0.set(p1.x, p0.y);
		pv->uv1.set(p1.x - ddw, p0.y - ddh);
		pv->uv2.set(p1.x + ddw, p0.y + ddh);
		pv->uv3.set(p1.x + ddw, p0.y - ddh);
		pv->uv4.set(p1.x - ddw, p0.y + ddh);
		pv->uv5.set(p1.x - ddw, p0.y, p0.y, p1.x + ddw);
		pv->uv6.set(p1.x, p0.y - ddh, p0.y + ddh, p1.x);
		pv++;
		RCache.Vertex.Unlock(4, g_aa_AA->vb_stride);

		//	Set up variable


		// Draw COLOR
		if (!RImplementation.o.dx10_msaa)
		{
			if (ps_r2_ls_flags.test(R2FLAG_AA)) RCache.set_Element(s_combine->E[bDistort ? 3 : 1]);
				// look at blender_combine.cpp
			else RCache.set_Element(s_combine->E[bDistort ? 4 : 2]); // look at blender_combine.cpp
		}
		else
		{
			if (ps_r2_ls_flags.test(R2FLAG_AA)) RCache.set_Element(s_combine_msaa[0]->E[bDistort ? 3 : 1]);
				// look at blender_combine.cpp
			else RCache.set_Element(s_combine_msaa[0]->E[bDistort ? 4 : 2]); // look at blender_combine.cpp
		}
		RCache.set_c("e_barrier", ps_r2_aa_barier.x, ps_r2_aa_barier.y, ps_r2_aa_barier.z, 0);
		RCache.set_c("e_weights", ps_r2_aa_weight.x, ps_r2_aa_weight.y, ps_r2_aa_weight.z, 0);
		RCache.set_c("e_kernel", ps_r2_aa_kernel, ps_r2_aa_kernel, ps_r2_aa_kernel, 0);
		RCache.set_c("m_current", Matrix_current);
		RCache.set_c("m_previous", Matrix_previous);
		RCache.set_c("m_blur", m_blur_scale.x, m_blur_scale.y, 0, 0);
		/////lvutner		
		RCache.set_c("mask_control", ps_r2_mask_control.x, ps_r2_mask_control.y, ps_r2_mask_control.z, ps_r2_mask_control.w);

		RCache.set_c("tnmp_a", ps_r2_tnmp_a);
		RCache.set_c("tnmp_b", ps_r2_tnmp_b);
		RCache.set_c("tnmp_c", ps_r2_tnmp_c);
		RCache.set_c("tnmp_d", ps_r2_tnmp_d);
		RCache.set_c("tnmp_e", ps_r2_tnmp_e);
		RCache.set_c("tnmp_f", ps_r2_tnmp_f);
		RCache.set_c("tnmp_w", ps_r2_tnmp_w);

		RCache.set_c("tnmp_exposure", ps_r2_tnmp_exposure);
		RCache.set_c("tnmp_gamma", ps_r2_tnmp_gamma);
		RCache.set_c("tnmp_onoff", ps_r2_tnmp_onoff);

		//////////

		RCache.set_Geometry(g_aa_AA);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
	RCache.set_Stencil(FALSE);

	if (RImplementation.o.dx11_hdr10) {
		// TODO: we should be able to avoid a copy if both are enabled
		if (ps_r4_hdr10_bloom_on) {
			PIX_EVENT(phase_hdr10_bloom);
			HW.pContext->CopyResource(rt_Generic_0->pSurface, rt_Color->pSurface);
			phase_hdr10_bloom(); // samples from rt_Generic_0, writes to rt_Color
		}
		if (ps_r4_hdr10_flare_on) {
			PIX_EVENT(phase_hdr10_lens_flare);
			HW.pContext->CopyResource(rt_Generic_0->pSurface, rt_Color->pSurface);
			phase_hdr10_lens_flare(); // samples from rt_Generic_0, writes to rt_Color
		}
	}

	//	if FP16-BLEND !not! supported - draw flares here, overwise they are already in the bloom target
	/* if (!RImplementation.o.fp16_blend)*/
	if (ps_r2_anomaly_flags.test(R2_AN_FLAG_FLARES) && ps_r2_heatvision == 0) //--DSR-- HeatVision
	{
		PIX_EVENT(render_flares);
		g_pGamePersistent->Environment().RenderFlares(); // lens-flares
	}

	phase_bus(ShaderBus::stage_post);

	//	PP-if required
	perf.Next(vr::PerfStage::PostPp);
	if (PP_Complex)
	{
		PIX_EVENT(phase_pp);
		phase_pp();
	}

	//	Re-adapt luminance
	RCache.set_Stencil(FALSE);

	//*** exposure-pipeline-clear
	{
		if (!vr_shared_exposure) std::swap(rt_LUM_pool[gpu_id * 2 + 0], rt_LUM_pool[gpu_id * 2 + 1]);
		t_LUM_src->surface_set(NULL);
		t_LUM_dest->surface_set(NULL);
	}

#ifdef DEBUG
	RCache.set_CullMode	( CULL_CCW );
	static	xr_vector<Fplane>		saved_dbg_planes;
	if (bDebug)		saved_dbg_planes= dbg_planes;
	else			dbg_planes		= saved_dbg_planes;
	if (1) for (u32 it=0; it<dbg_planes.size(); it++)
	{
		Fplane&		P	=	dbg_planes[it];
		Fvector		zero	;
		zero.mul	(P.n,P.d);
		
		Fvector             L_dir,L_up=P.n,L_right;
		L_dir.set           (0,0,1);                if (_abs(L_up.dotproduct(L_dir))>.99f)  L_dir.set(1,0,0);
		L_right.crossproduct(L_up,L_dir);           L_right.normalize       ();
		L_dir.crossproduct  (L_right,L_up);         L_dir.normalize         ();

		Fvector				p0,p1,p2,p3;
		float				sz	= 100.f;
		p0.mad				(zero,L_right,sz).mad	(L_dir,sz);
		p1.mad				(zero,L_right,sz).mad	(L_dir,-sz);
		p2.mad				(zero,L_right,-sz).mad	(L_dir,-sz);
		p3.mad				(zero,L_right,-sz).mad	(L_dir,+sz);
		RCache.dbg_DrawTRI	(Fidentity,p0,p1,p2,0xffffffff);
		RCache.dbg_DrawTRI	(Fidentity,p2,p3,p0,0xffffffff);
	}

	static	xr_vector<dbg_line_t>	saved_dbg_lines;
	if (bDebug)		saved_dbg_lines	= dbg_lines;
	else			dbg_lines		= saved_dbg_lines;
	if (1) for (u32 it=0; it<dbg_lines.size(); it++)
	{
		RCache.dbg_DrawLINE		(Fidentity,dbg_lines[it].P0,dbg_lines[it].P1,dbg_lines[it].color);
	}
#endif

	// ********************* Debug
	/*
	if (0)		{
		u32		C					= color_rgba	(255,255,255,255);
		float	_w					= float(Device.dwWidth)/3;
		float	_h					= float(Device.dwHeight)/3;

		// draw light-spheres
#ifdef DEBUG
		if (0) for (u32 it=0; it<dbg_spheres.size(); it++)
		{
			Fsphere				S	= dbg_spheres[it].first;
			Fmatrix				M;	
			u32				ccc		= dbg_spheres[it].second.get();
			M.scale					(S.R,S.R,S.R);
			M.translate_over		(S.P);
			RCache.dbg_DrawEllipse	(M,ccc);
			RCache.dbg_DrawAABB		(S.P,.05f,.05f,.05f,ccc);
		}
#endif
		// Draw quater-screen quad textured with our direct-shadow-map-image
		if (1) 
		{
			u32							IX=0,IY=1;
			p0.set						(.5f/_w, .5f/_h);
			p1.set						((_w+.5f)/_w, (_h+.5f)/_h );

			// Fill vertex buffer
			FVF::TL* pv					= (FVF::TL*) RCache.Vertex.Lock	(4,g_combine->vb_stride,Offset);
			pv->set						((IX+0)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p0.x, p1.y);	pv++;
			pv->set						((IX+0)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p0.x, p0.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p1.x, p1.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p1.x, p0.y);	pv++;
			RCache.Vertex.Unlock		(4,g_combine->vb_stride);

			// Draw COLOR
			RCache.set_Shader			(s_combine_dbg_0);
			RCache.set_Geometry			(g_combine);
			RCache.Render				(D3DPT_TRIANGLELIST,Offset,0,4,0,2);
		}

		// Draw quater-screen quad textured with our accumulator
		if (0)
		{
			u32							IX=1,IY=1;
			p0.set						(.5f/_w, .5f/_h);
			p1.set						((_w+.5f)/_w, (_h+.5f)/_h );

			// Fill vertex buffer
			FVF::TL* pv					= (FVF::TL*) RCache.Vertex.Lock	(4,g_combine->vb_stride,Offset);
			pv->set						((IX+0)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p0.x, p1.y);	pv++;
			pv->set						((IX+0)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p0.x, p0.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+1)*_h+EPS,	EPS,	1.f, C, p1.x, p1.y);	pv++;
			pv->set						((IX+1)*_w+EPS,	(IY+0)*_h+EPS,	EPS,	1.f, C, p1.x, p0.y);	pv++;
			RCache.Vertex.Unlock		(4,g_combine->vb_stride);

			// Draw COLOR
			RCache.set_Shader			(s_combine_dbg_1);
			RCache.set_Geometry			(g_combine);
			RCache.Render				(D3DPT_TRIANGLELIST,Offset,0,4,0,2);
		}
	}
	*/
#ifdef DEBUG
	dbg_spheres.clear	();
	dbg_lines.clear		();
	dbg_planes.clear	();
#endif
	bus_readback_capture(ShaderBus::readback_backbuffer, nullptr);
}

void CRenderTarget::phase_wallmarks()
{
	// Targets
	RCache.set_RT(NULL, 2);
	RCache.set_RT(NULL, 1);
	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Color,NULL,NULL, HW.pBaseZB);
	else
		u_setrt(rt_Color,NULL,NULL, rt_MSAADepth->pZRT);
	// Stencil	- draw only where stencil >= 0x1
	RCache.set_Stencil(TRUE, D3DCMP_LESSEQUAL, 0x01, 0xff, 0x00);
	RCache.set_CullMode(CULL_CCW);
	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
}

void CRenderTarget::phase_combine_volumetric()
{
	PIX_EVENT(phase_combine_volumetric);
	u32 Offset = 0;
	//Fvector2	p0,p1;

	//	TODO: DX10: Remove half pixel offset here

	//u_setrt(rt_Generic_0,0,0,HW.pBaseZB );			// LDR RT
	if (!RImplementation.o.dx10_msaa)
		u_setrt(rt_Generic_0, rt_Generic_1, 0, HW.pBaseZB);
	else
		u_setrt(rt_Generic_0_r, rt_Generic_1_r, 0, RImplementation.Target->rt_MSAADepth->pZRT);
	//	Sets limits to both render targets
	RCache.set_ColorWriteEnable(D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE);
	{
		// Fill VB
		//float scale_X = float(Device.dwWidth) / float(TEX_jitter);
		//float scale_Y = float(Device.dwHeight) / float(TEX_jitter);

		// Fill vertex buffer
		FVF::TL* pv = (FVF::TL*)RCache.Vertex.Lock(4, g_combine->vb_stride, Offset);
		pv->set(-1, 1, 0, 1, 0, 0, 1); pv++;
		pv->set(-1, -1, 0, 0, 0, 0, 0); pv++;
		pv->set(1, 1, 1, 1, 0, 1, 1); pv++;
		pv->set(1, -1, 1, 0, 0, 1, 0); pv++;
		RCache.Vertex.Unlock(4, g_combine->vb_stride);

		// Draw
		RCache.set_Element(s_combine_volumetric->E[0]);
		//RCache.set_Geometry			(g_combine_VP		);
		RCache.set_Geometry(g_combine);
		RCache.Render(D3DPT_TRIANGLELIST, Offset, 0, 4, 0, 2);
	}
	RCache.set_ColorWriteEnable();
}
