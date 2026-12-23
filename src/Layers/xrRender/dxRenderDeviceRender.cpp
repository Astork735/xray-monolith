#include "stdafx.h"
#include "dxRenderDeviceRender.h"

#include "ResourceManager.h"
#include "../../xrEngine/Vr/vr_performance.h"
#include "../../xrEngine/shader_bus.h"
#if defined(USE_DX11)
#include "../xrRenderDX10/dx10GpuTimeline.h"
#endif

// the $user$ name of a bus lane's texture or target, or of its float or uint buffer view
void bus_alias(LPSTR out, u32 size, LPCSTR id, bool buffer, bool uint_rows)
{
	xr_sprintf(out, size, !buffer ? "$user$bus_%s" : uint_rows ? "$user$busbufu_%s" : "$user$busbuf_%s", id);
}

// a shader bus texture lane's $user$bus_ alias and the texture it shows
struct bus_texture_slot
{
	ref_texture alias;
	ref_texture target;
	ID3DBaseTexture* applied;
};

static xr_vector<bus_texture_slot> bus_texture_slots;
static u32 bus_texture_serial = 0;

// empties every alias so no surface outlives a reset or the device
static void bus_textures_release()
{
	for (u32 i = 0; i < bus_texture_slots.size(); ++i)
	{
		bus_texture_slots[i].alias->surface_set(nullptr);
		bus_texture_slots[i].applied = nullptr;
	}
}

// rebuilds the slots when a lane's texture changed and follows targets whose surface moved
static void bus_textures_update()
{
	const u32 serial = ShaderBus::texture_serial();
	if (serial != bus_texture_serial)
	{
		bus_texture_serial = serial;

		// the old slots keep their textures loaded until the new slots take them
		xr_vector<bus_texture_slot> old_slots;
		old_slots.swap(bus_texture_slots);

		shared_str id, name;
		for (u32 i = 0; ShaderBus::texture_get(i, id, name); ++i)
		{
			if (!name.size())
				continue;

			bus_texture_slot slot;
			slot.target.create(name.c_str());
			if (!slot.target)
				continue;

			string_path alias;
			bus_alias(alias, sizeof(alias), id.c_str(), false, false);
			slot.alias.create(alias);
			slot.applied = nullptr;
			bus_texture_slots.push_back(slot);
		}

		for (u32 i = 0; i < old_slots.size(); ++i)
			old_slots[i].alias->surface_set(nullptr);
	}

	for (u32 i = 0; i < bus_texture_slots.size(); ++i)
	{
		bus_texture_slot& slot = bus_texture_slots[i];
		ID3DBaseTexture* surface = slot.target->surface_get();
		if (surface != slot.applied)
		{
			slot.alias->surface_set(surface);
			slot.applied = surface;
		}
		_RELEASE(surface);
	}
}

#if defined(USE_DX10) || defined(USE_DX11)
void bus_device_destroy();
void bus_device_reset();
void bus_frame_begin();
#endif
#if defined(USE_DX11)
void bus_readback_poll();
#endif

dxRenderDeviceRender::dxRenderDeviceRender()
	: Resources(0)
{
	;
}

void dxRenderDeviceRender::Copy(IRenderDeviceRender& _in)
{
	*this = *(dxRenderDeviceRender*)&_in;
}

void dxRenderDeviceRender::setGamma(float fGamma)
{
	m_Gamma.Gamma(fGamma);
}

void dxRenderDeviceRender::setBrightness(float fGamma)
{
	m_Gamma.Brightness(fGamma);
}

void dxRenderDeviceRender::setContrast(float fGamma)
{
	m_Gamma.Contrast(fGamma);
}

void dxRenderDeviceRender::updateGamma()
{
	m_Gamma.Update();
}

void dxRenderDeviceRender::OnDeviceDestroy(BOOL bKeepTextures)
{
	vr_engine_stop();
	m_WireShader.destroy();
	m_SelectionShader.destroy();

	bus_textures_release();
#if defined(USE_DX10) || defined(USE_DX11)
	bus_device_destroy();
#endif
	bus_texture_slots.clear();
	bus_texture_serial = 0;
	Resources->OnDeviceDestroy(bKeepTextures);
	RCache.OnDeviceDestroy();
}

void dxRenderDeviceRender::ValidateHW()
{
	HW.Validate();
}

void dxRenderDeviceRender::DestroyHW()
{
	xr_delete(Resources);
	HW.DestroyDevice();
}

void dxRenderDeviceRender::Reset(HWND hWnd, u32& dwWidth, u32& dwHeight, float& fWidth_2, float& fHeight_2)
{
    vr_engine_stop();
#if defined(USE_DX11)
    unsigned long low = 0; long high = 0; unsigned feature = 0;
    vr_renderer_mode(vr_engine_prepare(low, high, feature));
#endif
#ifdef DEBUG
    _SHOW_REF("*ref -CRenderDevice::ResetTotal: DeviceREF:",HW.pDevice);
#endif // DEBUG

	bus_textures_release();
#if defined(USE_DX10) || defined(USE_DX11)
	bus_device_reset();
#endif
	Resources->reset_begin();
	Memory.mem_compact();

#if !defined(USE_DX10) && !defined(USE_DX11)
	const bool noTexturesInRAM = RImplementation.o.no_ram_textures;
	if (noTexturesInRAM)
		ResourcesDeferredUnload();
#endif

	HW.Reset(hWnd);

#if defined(USE_DX11)
	dwWidth = HW.m_ChainDesc.Width;
	dwHeight = HW.m_ChainDesc.Height;
#elif defined(USE_DX10)
	dwWidth = HW.m_ChainDesc.BufferDesc.Width;
	dwHeight = HW.m_ChainDesc.BufferDesc.Height;
#else	//	USE_DX10
	if (noTexturesInRAM)
		ResourcesDeferredUpload();

	dwWidth = HW.DevPP.BackBufferWidth;
	dwHeight = HW.DevPP.BackBufferHeight;
#endif	//	USE_DX10

	fWidth_2 = float(dwWidth / 2);
	fHeight_2 = float(dwHeight / 2);
#if defined(USE_DX11)
    if (vr_engine_start(HW.pDevice))
    {
        vr_engine_dimensions(dwWidth, dwHeight);
        fWidth_2 = float(dwWidth) / 2; fHeight_2 = float(dwHeight) / 2;
    }
    else
    {
        const bool hdr_was_disabled = ps_r4_hdr10_on == 0;
        vr_renderer_mode(false);
        if (hdr_was_disabled && ps_r4_hdr10_on) HW.Reset(hWnd);
    }
    // The render targets recreated below take the output size from the
    // device's: the eye's in VR, the new backbuffer's otherwise.
    Device.Target_Width = dwWidth;
    Device.Target_Height = dwHeight;
    Device.Device_CalcUpscaling();
#endif
	Resources->reset_end();

#ifdef DEBUG
    _SHOW_REF("*ref +CRenderDevice::ResetTotal: DeviceREF:",HW.pDevice);
#endif // DEBUG
}

void dxRenderDeviceRender::SetupStates()
{
	HW.Caps.Update();

#if defined(USE_DX10) || defined(USE_DX11)
	//	TODO: DX10: Implement Resetting of render states into default mode
	//VERIFY(!"dxRenderDeviceRender::SetupStates not implemented.");
	SSManager.SetMaxAnisotropy(ps_r__tf_Anisotropic);
	SSManager.SetMipLODBias(ps_r__tf_Mipbias);
#else	//	USE_DX10
	for (u32 i = 0; i < HW.Caps.raster.dwStages; i++)
	{
		CHK_DX(HW.pDevice->SetSamplerState(i, D3DSAMP_MAXANISOTROPY, ps_r__tf_Anisotropic));
		CHK_DX(HW.pDevice->SetSamplerState(i, D3DSAMP_MIPMAPLODBIAS, *(LPDWORD)&ps_r__tf_Mipbias));
		CHK_DX(HW.pDevice->SetSamplerState ( i, D3DSAMP_MINFILTER, D3DTEXF_LINEAR ));
		CHK_DX(HW.pDevice->SetSamplerState ( i, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR ));
		CHK_DX(HW.pDevice->SetSamplerState ( i, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR ));
	}
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_DITHERENABLE, TRUE ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_COLORVERTEX, TRUE ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_ZENABLE, TRUE ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_SHADEMODE, D3DSHADE_GOURAUD ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_CULLMODE, D3DCULL_CCW ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_ALPHAFUNC, D3DCMP_GREATER ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_LOCALVIEWER, TRUE ));

	CHK_DX(HW.pDevice->SetRenderState( D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_MATERIAL ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_SPECULARMATERIALSOURCE,D3DMCS_MATERIAL ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_AMBIENTMATERIALSOURCE, D3DMCS_MATERIAL ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_EMISSIVEMATERIALSOURCE,D3DMCS_COLOR1 ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_MULTISAMPLEANTIALIAS, FALSE ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_NORMALIZENORMALS, TRUE ));

	if (psDeviceFlags.test(rsWireframe))
		RCache.set_FillMode(D3DFILL_WIREFRAME);
	else
		RCache.set_FillMode(D3DFILL_SOLID);

	// ******************** Fog parameters
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_FOGCOLOR, 0 ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_RANGEFOGENABLE, FALSE ));
	if (HW.Caps.bTableFog)
	{
		CHK_DX(HW.pDevice->SetRenderState( D3DRS_FOGTABLEMODE, D3DFOG_LINEAR ));
		CHK_DX(HW.pDevice->SetRenderState( D3DRS_FOGVERTEXMODE, D3DFOG_NONE ));
	}
	else
	{
		CHK_DX(HW.pDevice->SetRenderState( D3DRS_FOGTABLEMODE, D3DFOG_NONE ));
		CHK_DX(HW.pDevice->SetRenderState( D3DRS_FOGVERTEXMODE, D3DFOG_LINEAR ));
	}

#endif	//	USE_DX10
}

void dxRenderDeviceRender::OnDeviceCreate(LPCSTR shName)
{
	// Signal everyone - device created
	RCache.OnDeviceCreate();
	m_Gamma.Update();
	Resources->OnDeviceCreate(shName);
	::Render->create();
	Device.Statistic->OnDeviceCreate();
#if defined(USE_DX11)
	ShaderBus::enable_gpu_lanes();
	ShaderBus::set_pass_slots(_min(CBackend::mtMaxPixelShaderTextures, CBackend::mtMaxComputeShaderTextures));
#elif defined(USE_DX10)
	ShaderBus::set_pass_slots(CBackend::mtMaxPixelShaderTextures);
#endif
#if defined(USE_DX10) || defined(USE_DX11)
	ShaderBus::enable_buffers();
	ShaderBus::enable_mask();
	ShaderBus::set_mask_msaa(RImplementation.o.dx10_msaa);
	ShaderBus::set_enable_targets(true);
#endif

	//#ifndef DEDICATED_SERVER
	if (!g_dedicated_server)
	{
		m_WireShader.create("editor\\wire");
		m_SelectionShader.create("editor\\selection");

		DUImpl.OnDeviceCreate();
	}
	//#endif
}

void dxRenderDeviceRender::Create(HWND hWnd, u32& dwWidth, u32& dwHeight, float& fWidth_2, float& fHeight_2,
                                  bool move_window)
{
	HW.CreateDevice(hWnd, move_window);
#if defined(USE_DX11)
	dwWidth = HW.m_ChainDesc.Width;
	dwHeight = HW.m_ChainDesc.Height;
#elif defined(USE_DX10)
	dwWidth = HW.m_ChainDesc.BufferDesc.Width;
	dwHeight = HW.m_ChainDesc.BufferDesc.Height;
#else	//	USE_DX10
	dwWidth = HW.DevPP.BackBufferWidth;
	dwHeight = HW.DevPP.BackBufferHeight;
#endif	//	USE_DX10
	fWidth_2 = float(dwWidth / 2);
	fHeight_2 = float(dwHeight / 2);
	Resources = xr_new<CResourceManager>();

#if defined(USE_DX11)
	// The engine's D3D11 device and backbuffer size are known - attempt to enter
	// native OpenXR VR (no-op unless requested with -vr / vr_enabled). The eye
	// swapchains take the runtime's recommended size; the device then takes
	// theirs (vr_engine_dimensions).
	if (vr_engine_start(HW.pDevice))
    {
        vr_engine_dimensions(dwWidth, dwHeight);
        fWidth_2 = float(dwWidth) / 2; fHeight_2 = float(dwHeight) / 2;
    }
    else
    {
        const bool hdr_was_disabled = ps_r4_hdr10_on == 0;
        vr_renderer_mode(false);
        if (hdr_was_disabled && ps_r4_hdr10_on) HW.Reset(hWnd);
    }
#endif
}

void dxRenderDeviceRender::SetupGPU(BOOL bForceGPU_SW, BOOL bForceGPU_NonPure, BOOL bForceGPU_REF)
{
	HW.Caps.bForceGPU_SW = bForceGPU_SW;
	HW.Caps.bForceGPU_NonPure = bForceGPU_NonPure;
	HW.Caps.bForceGPU_REF = bForceGPU_REF;
}

void dxRenderDeviceRender::overdrawBegin()
{
#if defined(USE_DX10) || defined(USE_DX11)
	//	TODO: DX10: Implement overdrawBegin
	VERIFY(!"dxRenderDeviceRender::overdrawBegin not implemented.");
#else	//	USE_DX10
	// Turn stenciling
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILENABLE, TRUE ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILFUNC, D3DCMP_ALWAYS ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILREF, 0 ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILMASK, 0x00000000 ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILWRITEMASK, 0xffffffff ));

	// Increment the stencil buffer for each pixel drawn
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILPASS, D3DSTENCILOP_INCRSAT ));

	if (1 == HW.Caps.SceneMode)
	{
		CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP ));
	} // Overdraw
	else
	{
		CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILZFAIL, D3DSTENCILOP_INCRSAT ));
	} // ZB access
#endif	//	USE_DX10
}

void dxRenderDeviceRender::overdrawEnd()
{
#if defined(USE_DX10) || defined(USE_DX11)
	//	TODO: DX10: Implement overdrawEnd
	VERIFY(!"dxRenderDeviceRender::overdrawBegin not implemented.");
#else	//	USE_DX10
	// Set up the stencil states
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILPASS, D3DSTENCILOP_KEEP ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILFUNC, D3DCMP_EQUAL ));
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILMASK, 0xff ));

	// Set the background to black
	CHK_DX(HW.pDevice->Clear(0,0,D3DCLEAR_TARGET,D3DCOLOR_XRGB(255,0,0),0,0));

	// Draw a rectangle wherever the count equal I
	RCache.OnFrameEnd();
	CHK_DX(HW.pDevice->SetFVF( FVF::F_TL ));

	// Render gradients
	for (int I = 0; I < 12; I++)
	{
		u32 _c = I * 256 / 13;
		u32 c = D3DCOLOR_XRGB(_c, _c, _c);

		FVF::TL pv[4];
		pv[0].set(float(0), float(Device.dwHeight), c, 0, 0);
		pv[1].set(float(0), float(0), c, 0, 0);
		pv[2].set(float(Device.dwWidth), float(Device.dwHeight), c, 0, 0);
		pv[3].set(float(Device.dwWidth), float(0), c, 0, 0);

		CHK_DX(HW.pDevice->SetRenderState ( D3DRS_STENCILREF, I ));
		CHK_DX(HW.pDevice->DrawPrimitiveUP ( D3DPT_TRIANGLESTRIP, 2, pv, sizeof(FVF::TL) ));
	}
	CHK_DX(HW.pDevice->SetRenderState( D3DRS_STENCILENABLE, FALSE ));
#endif	//	USE_DX10
}

void dxRenderDeviceRender::DeferredLoad(BOOL E)
{
	Resources->DeferredLoad(E);
}

void dxRenderDeviceRender::ResourcesDeferredUpload()
{
	Resources->DeferredUpload();
}

void dxRenderDeviceRender::ResourcesDeferredUnload()
{
	Resources->DeferredUnload();
}

void dxRenderDeviceRender::ResourcesBackgroundBegin()
{
	Resources->BackgroundBegin();
}

u32 dxRenderDeviceRender::ResourcesBackgroundEnd()
{
	return Resources->BackgroundEnd();
}

bool dxRenderDeviceRender::ResourcesBackgroundDone(u32 ticket)
{
	return !Resources || Resources->BackgroundDone(ticket);
}

void dxRenderDeviceRender::ResourcesBackgroundWait(u32 ticket)
{
	if (Resources) Resources->BackgroundWait(ticket);
}

void dxRenderDeviceRender::ResourcesPrefetchCreateTexture(LPCSTR name)
{
	Resources->_CreateTexture(name);
}

void dxRenderDeviceRender::ResourcesGetMemoryUsage(u32& m_base, u32& c_base, u32& m_lmaps, u32& c_lmaps)
{
	if (Resources)
		Resources->_GetMemoryUsage(m_base, c_base, m_lmaps, c_lmaps);
}

void dxRenderDeviceRender::ResourcesStoreNecessaryTextures()
{
	dxRenderDeviceRender::Instance().Resources->StoreNecessaryTextures();
}

void dxRenderDeviceRender::ResourcesDumpMemoryUsage()
{
	dxRenderDeviceRender::Instance().Resources->_DumpMemoryUsage();
}

dxRenderDeviceRender::DeviceState dxRenderDeviceRender::GetDeviceState()
{
	HW.Validate();
#if defined(USE_DX10) || defined(USE_DX11)
    HRESULT _hr = HW.m_pSwapChain->Present(0, DXGI_PRESENT_TEST);

	if (FAILED(_hr))
	{
		//LV: Check if it's correct. If so - that should be fix for AMD issues. Thank me later. Yo
		// If the device was lost, do not render until we get it back
		if (DXGI_ERROR_DEVICE_REMOVED == _hr)
			return dsLost;

		// Check if the device is ready to be reset
		if (DXGI_ERROR_DEVICE_RESET == _hr)
			return dsNeedReset;
	}
#else	//	USE_DX10
	HRESULT _hr = HW.pDevice->TestCooperativeLevel();

	if (FAILED(_hr))
	{
		// If the device was lost, do not render until we get it back
		if (D3DERR_DEVICELOST == _hr)
			return dsLost;

		// Check if the device is ready to be reset
		if (D3DERR_DEVICENOTRESET == _hr)
			return dsNeedReset;
	}
#endif	//	USE_DX10

	return dsOK;
}

BOOL dxRenderDeviceRender::GetForceGPU_REF()
{
	return HW.Caps.bForceGPU_REF;
}

u32 dxRenderDeviceRender::GetCacheStatPolys()
{
	return RCache.stat.polys;
}

void dxRenderDeviceRender::Begin()
{
#if !defined(USE_DX10) && !defined(USE_DX11)
	CHK_DX(HW.pDevice->BeginScene());
#endif	//	USE_DX10

#if defined(USE_DX11)
	if (ps_r__gpu_timeline)
		gpu_timeline::frame_start();
#endif

	RCache.OnFrameBegin();
	RCache.set_CullMode(CULL_CW);
	RCache.set_CullMode(CULL_CCW);
	if (HW.Caps.SceneMode) overdrawBegin();
	bus_textures_update();
#if defined(USE_DX10) || defined(USE_DX11)
	bus_frame_begin();
#endif
}

void dxRenderDeviceRender::Clear()
{
#if defined(USE_DX10) || defined(USE_DX11)
	HW.pContext->ClearDepthStencilView(RCache.get_ZB(),
	                                   D3D_CLEAR_DEPTH | D3D_CLEAR_STENCIL, 1.0f, 0);

	if (psDeviceFlags.test(rsClearBB))
	{
		FLOAT ColorRGBA[4] = {0.0f, 0.0f, 0.0f, 0.0f};
		HW.pContext->ClearRenderTargetView(RCache.get_RT(), ColorRGBA);
	}
#else	//	USE_DX10
	CHK_DX(HW.pDevice->Clear(0,0,
		D3DCLEAR_ZBUFFER|
		(psDeviceFlags.test(rsClearBB)?D3DCLEAR_TARGET:0)|
		(HW.Caps.bStencil?D3DCLEAR_STENCIL:0),
		D3DCOLOR_XRGB(0,0,0),1,0
	));
#endif	//	USE_DX10
}

void DoAsyncScreenshot();

void dxRenderDeviceRender::End()
{
	VERIFY(HW.pDevice);

	if (HW.Caps.SceneMode) overdrawEnd();

	// Draw calls and polys this frame
	PROF_TAG("draws", RCache.stat.calls);
	PROF_TAG("polys", RCache.stat.polys);
	RCache.OnFrameEnd();
	Memory.dbg_check();

	{
		PROF_EVENT("Async Screenshot", PROF_CAT(IO));
		DoAsyncScreenshot();
	}

#if defined(USE_DX10) || defined(USE_DX11)
    UINT present_flags = 0;
	bool use_vsync = !!psDeviceFlags.test(rsVSync);
	UINT present_interval = (!g_vr_owns_present && use_vsync) ? 1 : 0;

# if defined(USE_DX11)
	// NOTE: https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/variable-refresh-rate-displays
    if (g_vr_owns_present) present_flags |= DXGI_PRESENT_DO_NOT_WAIT;
    BOOL is_windowed = HW.m_ChainDescFullscreen.Windowed;
	if (is_windowed && !use_vsync && HW.m_SupportsVRR) {
        present_flags |= DXGI_PRESENT_ALLOW_TEARING;
	}

	if (ps_r__gpu_timeline)
		gpu_timeline::frame_end();
# endif

	CRenderDevice::FrameRecord* const record = Device.frame_record_on ? &Device.frame_record : nullptr;
	if (record)
	{
		record->present[0] = CPU::QPC();
		record->presented = false;
	}
	// The runtime presents the headset. The desktop mirror may skip a busy
	// present rather than pacing the headset against the desktop monitor.
	if (g_vr_owns_present || (!Device.m_SecondViewport.IsSVPFrame() && !Device.m_SecondViewport.isCamReady)) {
		vr::PerfScope timing(vr::PerfStage::Present);
        Device.SetStreamlineMarker(sl::PCLMarker::ePresentStart);
		const HRESULT hr = HW.m_pSwapChain->Present(present_interval, present_flags);
        Device.SetStreamlineMarker(sl::PCLMarker::ePresentEnd);
		// Occluded windows or failed Presents show nothing
		if (record)
			record->presented = hr == S_OK;
# if defined(USE_DX11)
		if (ps_r__gpu_timeline)
			gpu_timeline::frame_presented();
# endif
	}
	if (record)
		record->present[1] = CPU::QPC();
#else //!USE_DX10 || USE_DX11
	CHK_DX(HW.pDevice->EndScene());

	if (!Device.m_SecondViewport.IsSVPFrame() && !Device.m_SecondViewport.isCamReady)
		HW.pDevice->Present(NULL, NULL, NULL, NULL);
#endif //-USE_DX10
#if defined(USE_DX11)
	bus_readback_poll();
#endif
	//HRESULT _hr		= HW.pDevice->Present( NULL, NULL, NULL, NULL );
	//if				(D3DERR_DEVICELOST==_hr)	return;			// we will handle this later
}

void dxRenderDeviceRender::ResourcesDestroyNecessaryTextures()
{
	Resources->DestroyNecessaryTextures();
}

void dxRenderDeviceRender::ClearTarget()
{
#if defined(USE_DX10) || defined(USE_DX11)
	FLOAT ColorRGBA[4] = {0.0f, 0.0f, 0.0f, 0.0f};
	HW.pContext->ClearRenderTargetView(RCache.get_RT(), ColorRGBA);
#else	//	USE_DX10
	CHK_DX(HW.pDevice->Clear(0,0,D3DCLEAR_TARGET,D3DCOLOR_XRGB(0,0,0),1,0));
#endif	//	USE_DX10
}

void dxRenderDeviceRender::SetCacheXform(Fmatrix& mView, Fmatrix& mProject)
{
	RCache.set_xform_view(mView);
	RCache.set_xform_project(mProject);
}

void dxRenderDeviceRender::SetCacheXform_prev(Fmatrix& mView, Fmatrix& mProject)
{
	RCache.set_xform_view_prev(mView);
	RCache.set_xform_project_prev(mProject);
}

bool dxRenderDeviceRender::HWSupportsShaderYUV2RGB()
{
	u32 v_dev = CAP_VERSION(HW.Caps.raster_major, HW.Caps.raster_minor);
	u32 v_need = CAP_VERSION(2, 0);
	return (v_dev >= v_need);
}

void dxRenderDeviceRender::OnAssetsChanged()
{
	Resources->m_textures_description.UnLoad();
	Resources->m_textures_description.Load();
}

extern ENGINE_API void SetStartupMonitor(HMONITOR h);
extern XRAPI_API xr_token* vid_mode_token;
#if defined(USE_DX11) || defined(USE_DX10)
void fill_vid_mode_list(CHW* _hw);
void free_vid_mode_list();
#endif

// Windowed: keep user's pick if present in vid_mode_token, else monitor native.
// Borderless/fullscreen: always monitor native.  Moves the window to match.
// Caller must have set HW.m_pOutput / vid_mode_token to reflect the target
// monitor before calling.
static void FinalizeMonitorGeometry(const MONITORINFO& mi, HWND hWnd,
                                    u32 g_screenmode_,
                                    u32& vidModeW, u32& vidModeH)
{
    const int monX = mi.rcMonitor.left;
    const int monY = mi.rcMonitor.top;
    const int monW = mi.rcMonitor.right  - mi.rcMonitor.left;
    const int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;

    u32 finalW = (u32)monW;
    u32 finalH = (u32)monH;
    if (g_screenmode_ == 0)
    {
        string32 cur_buf;
        xr_sprintf(cur_buf, sizeof(cur_buf), "%ux%u", vidModeW, vidModeH);
        for (xr_token* t = vid_mode_token; t && t->name; ++t)
        {
            if (!xr_strcmp(t->name, cur_buf))
            {
                finalW = vidModeW;
                finalH = vidModeH;
                break;
            }
        }
    }
    vidModeW = finalW;
    vidModeH = finalH;

    int wx, wy, ww = (int)finalW, wh = (int)finalH;
    if (g_screenmode_ == 0)
    {
        wx = monX + (monW - ww) / 2;
        wy = monY + (monH - wh) / 2;
    }
    else
    {
        wx = monX;
        wy = monY;
    }
    SetWindowPos(hWnd, HWND_TOP, wx, wy, ww, wh,
                 SWP_FRAMECHANGED | SWP_NOCOPYBITS | SWP_DRAWFRAME);
}

bool dxRenderDeviceRender::SwitchOutputMonitor(HMONITOR hTargetMon, HWND hWnd,
                                               u32 g_screenmode_,
                                               u32& vidModeW, u32& vidModeH)
{
    if (hTargetMon == NULL)
        return false;

    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoA(hTargetMon, &mi))
    {
        Msg("! vid_monitor: GetMonitorInfoA failed for target monitor");
        return false;
    }

#if defined(USE_DX11) || defined(USE_DX10)
    IDXGIOutput* new_output = HW.FindOutputOnCurrentAdapter(hTargetMon);
    if (!new_output)
    {
        Msg("! vid_monitor: target monitor is not on the current adapter, restart to apply");
        return false;
    }

    SetStartupMonitor(hTargetMon);

    if (g_screenmode_ == 2)
        HW.m_pSwapChain->SetFullscreenState(FALSE, NULL); // best-effort

    _RELEASE(HW.m_pOutput);
    HW.m_pOutput = new_output;

    free_vid_mode_list();
    fill_vid_mode_list(&HW);

    FinalizeMonitorGeometry(mi, hWnd, g_screenmode_, vidModeW, vidModeH);
    Msg("* vid_monitor: output swapped, final mode %ux%u", vidModeW, vidModeH);
    return true;

#elif !defined(USE_DX10) && !defined(USE_DX11)
    UINT target_adapter = UINT(-1);
    for (UINT a = 0; a < HW.pD3D->GetAdapterCount(); ++a)
    {
        if (HW.pD3D->GetAdapterMonitor(a) == hTargetMon)
        {
            target_adapter = a;
            break;
        }
    }
    if (target_adapter == UINT(-1))
    {
        Msg("! vid_monitor: target monitor not found among D3D9 adapters, restart to apply");
        return false;
    }

    if (target_adapter != HW.DevAdapter)
    {
        D3DADAPTER_IDENTIFIER9 id_cur, id_new;
        HRESULT hr1 = HW.pD3D->GetAdapterIdentifier(HW.DevAdapter, 0, &id_cur);
        HRESULT hr2 = HW.pD3D->GetAdapterIdentifier(target_adapter,  0, &id_new);
        const bool same_gpu = SUCCEEDED(hr1) && SUCCEEDED(hr2)
                           && memcmp(&id_cur.DeviceIdentifier,
                                     &id_new.DeviceIdentifier,
                                     sizeof(GUID)) == 0;
        if (!same_gpu)
        {
            Msg("! vid_monitor: target monitor is on a different D3D9 adapter, restart to apply");
            return false;
        }
    }
    if (g_screenmode_ == 2)
    {
        Msg("! vid_monitor: DX9 exclusive fullscreen across monitors requires restart to apply");
        return false;
    }

    SetStartupMonitor(hTargetMon);

    FinalizeMonitorGeometry(mi, hWnd, g_screenmode_, vidModeW, vidModeH);
    Msg("* vid_monitor: DX9 output swapped, final mode %ux%u", vidModeW, vidModeH);
    return true;

#else
    return false;
#endif
}

// Blit the current engine backbuffer into a destination texture of identical
// size and format (used to present a rendered eye to OpenXR). Declared in the
// engine's device.h and compiled for every configuration.
#if defined(USE_DX11)
#include <d3dcompiler.h>
#include <future>
#include "../../xrEngine/Vr/vr_night_vision.h"
#include "../../xrEngine/Vr/vr_ui_policy.h"
// 3DSS's illumination and mode switch (console markswitch_*, set by scripts):
// an illuminated reticle's colour, and a scope's image mode (0 on; NV 1 off;
// thermal 1 black-hot, 2 off).
extern int ps_markswitch_current;
extern int ps_markswitch_count;
extern Fvector4 ps_markswitch_color;
namespace
{
    // The mark switch as 3DSS's shaders read it (s3ds_bus_select.h): with
    // the shader bus (bus_s3ds_ready 1, GAMMA 0.9.5.1's 3DSS) its lanes,
    // s3ds_marks (current, count), s3ds_mark (colour) and s3ds_markdot (the
    // reflex dot's offset in texture units); else the console values, the
    // offset packed in markswitch_color's alpha. The bus leaves the console
    // values unset, and the whole atlas of marks was drawn.
    struct vr_marks
    {
        int current, count;
        float color[3];
        float dot[2];
    };
    vr_marks vr_mark_switch()
    {
        vr_marks m{ps_markswitch_current, ps_markswitch_count,
            {ps_markswitch_color.x, ps_markswitch_color.y, ps_markswitch_color.z}, {0.f, 0.f}};
        Fvector4 ready, marks;
        if (ShaderBus::get("s3ds_ready", ready) && ready.x > 0.5f && ShaderBus::get("s3ds_marks", marks))
        {
            // As the shaders' int(): truncated.
            m.current = int(marks.x); m.count = int(marks.y);
            Fvector4 color, dot;
            if (!ShaderBus::get("s3ds_mark", color)) color.set(0.f, 0.f, 0.f, 0.f);
            if (!ShaderBus::get("s3ds_markdot", dot)) dot.set(0.f, 0.f, 0.f, 0.f);
            m.color[0] = color.x; m.color[1] = color.y; m.color[2] = color.z;
            m.dot[0] = dot.x; m.dot[1] = dot.y;
        }
        else if (ps_markswitch_color.w > 0.f)
        {
            // unpack_ms_dot_offset: x * 2049 + y + 1 over 4198401, each of
            // 0..2048 across -0.01..0.01.
            const float packed = std::floor(std::min(ps_markswitch_color.w, 1.f) * 4198401.f + 0.5f) - 1.f;
            const float x = std::floor(packed / 2049.f), y = packed - x * 2049.f;
            m.dot[0] = (x / 2048.f * 2.f - 1.f) * 0.01f;
            m.dot[1] = (y / 2048.f * 2.f - 1.f) * 0.01f;
        }
        return m;
    }
    // 3DSS mark_adjust: mark current of count in a square grid, its cell's
    // origin and size in the texture (part.xy, part.zw).
    void vr_mark_cell(const vr_marks& m, float part[4])
    {
        if (m.count <= 1) return;
        int sides = 1;
        while (sides * sides < m.count) ++sides;
        const int current = m.current < 0 ? 0 : m.current;
        part[0] = float(current % sides) / float(sides);
        part[1] = float(current / sides) / float(sides);
        part[2] = part[3] = 1.f / float(sides);
    }
    ID3D11RenderTargetView* vr_desktop_rt = nullptr;
    ID3D11DepthStencilView* vr_desktop_depth = nullptr;
    ID3D11DepthStencilView* vr_depth = nullptr;
    unsigned vr_depth_width = 0, vr_depth_height = 0;
    ID3D11VertexShader* vr_blit_vs = nullptr;
    ID3D11PixelShader* vr_blit_ps = nullptr;
    ID3D11SamplerState* vr_blit_sampler = nullptr;
    ID3D11BlendState* vr_blit_blend = nullptr;
    // A mirror whose resources could not be made stays off until the next
    // renderer reset: the headset's images and settings do not depend on it.
    bool vr_mirror_failed = false;
    // The same for the scope's lens, its thermal image, the comfort vignette
    // and the night-vision tubes: off after a failed setup until the renderer
    // is released (a device reset, VR started again), then tried again.
    bool vr_lens_failed = false, vr_thermal_failed = false, vr_vignette_failed = false, vr_nvg_failed = false;
    // Each mirrored image's shader view, made the first time it is mirrored
    // (it was made and released twice a frame). Keyed by the image's render
    // target view, which lives as long as the session: they are let go
    // before the session's swapchains are destroyed (vr_mirror_forget).
    struct VrMirrorView
    {
        void* target = nullptr;
        ID3D11ShaderResourceView* view = nullptr;
        float width = 0.f, height = 0.f;
    };
    VrMirrorView vr_mirror_views[8];
    void vr_mirror_views_release()
    {
        for (VrMirrorView& entry : vr_mirror_views) { _RELEASE(entry.view); entry = VrMirrorView{}; }
    }
    void vr_mirror_release()
    {
        vr_mirror_views_release();
        _RELEASE(vr_blit_vs); _RELEASE(vr_blit_ps);
        _RELEASE(vr_blit_sampler); _RELEASE(vr_blit_blend);
    }
    bool vr_settings_saved = false;
    u32 vr_saved_msaa = 0;
    int vr_saved_hdr = 0;
    // The magnified scope's view (rendered like an eye) and its lens.
    ID3D11Texture2D* vr_scope_texture = nullptr;
    ID3D11RenderTargetView* vr_scope_rtv = nullptr;
    ID3D11ShaderResourceView* vr_scope_srv = nullptr;
    unsigned vr_scope_width = 0, vr_scope_height = 0;
    // Its own depth: a scope view smaller than the eye would otherwise
    // recreate the eye's twice a frame.
    ID3D11DepthStencilView* vr_scope_depth = nullptr;
    unsigned vr_scope_depth_width = 0, vr_scope_depth_height = 0;
    ID3D11VertexShader* vr_lens_vs = nullptr;
    ID3D11PixelShader* vr_lens_ps = nullptr;
    ID3D11Buffer* vr_lens_constants = nullptr;
    ID3D11RasterizerState* vr_lens_raster = nullptr;
    ID3D11SamplerState* vr_lens_sampler = nullptr;
    ID3D11BlendState* vr_lens_add = nullptr;
    ID3D11DepthStencilState* vr_lens_depth = nullptr;
    // Comfort vignette: darkens the eye beyond a view angle.
    ID3D11VertexShader* vr_vignette_vs = nullptr;
    ID3D11PixelShader* vr_vignette_ps = nullptr;
    ID3D11Buffer* vr_vignette_constants = nullptr;
    ID3D11BlendState* vr_vignette_blend = nullptr;
    void vr_vignette_release()
    {
        _RELEASE(vr_vignette_vs); _RELEASE(vr_vignette_ps);
        _RELEASE(vr_vignette_constants); _RELEASE(vr_vignette_blend);
    }
    // Night-vision goggles' tubes in an eye (vr_night_vision_tubes).
    ID3D11VertexShader* vr_night_vision_vs = nullptr;
    ID3D11PixelShader* vr_night_vision_ps = nullptr;
    ID3D11Buffer* vr_night_vision_constants = nullptr;
    ID3D11BlendState* vr_night_vision_blend = nullptr;
    void vr_night_vision_release()
    {
        _RELEASE(vr_night_vision_vs); _RELEASE(vr_night_vision_ps);
        _RELEASE(vr_night_vision_constants); _RELEASE(vr_night_vision_blend);
    }
    void vr_lens_release()
    {
        _RELEASE(vr_lens_vs); _RELEASE(vr_lens_ps); _RELEASE(vr_lens_constants);
        _RELEASE(vr_lens_raster); _RELEASE(vr_lens_sampler); _RELEASE(vr_lens_add); _RELEASE(vr_lens_depth);
    }
    // The scope's reticle (vr_scope_reticle) and the texture loaded for it.
    shared_str vr_reticle_name, vr_reticle_loaded;
    ref_texture vr_reticle;
    // Its part of the texture in texels (x1, y1, x2, y2), when not all of it.
    float vr_reticle_rect[4] = {};
    bool vr_reticle_part = false;
    // vr_scope_reticle's optics: source, 3D-scope size and type, image, lens
    // colour (r, g, b), time, the lens' shape, atlas, the reticle's shape.
    float vr_reticle_optics[13] = {0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 1.f, 1.f, 0.f, 0.f, 0.f};
    // A reflex sight's own reticle (vr_reflex_reticle) for the red-dot mode.
    shared_str vr_reflex_name, vr_reflex_loaded;
    ref_texture vr_reflex;
    // Sight reticles loading ahead of the lens (vr_texture_prefetch), kept
    // referenced so they stay loaded: the last few.
    ref_texture vr_prefetched[8];
    unsigned vr_prefetch_next = 0;
    // The last prefetch's batch on the background loader (0: none).
    u32 vr_prefetch_ticket = 0;
    float vr_reflex_window[4] = {0.f, 0.f, 100.f, 100.f};
    bool vr_reflex_atlas = false;
    // The thermal pass (vr_scope_thermal) and the colour map it may use
    // (3DSS's wpn\scope_utility\heat_map, when installed).
    ID3D11VertexShader* vr_thermal_vs = nullptr;
    ID3D11PixelShader* vr_thermal_ps = nullptr;
    ID3D11Buffer* vr_thermal_constants = nullptr;
    ref_texture vr_heat_map;
    bool vr_heat_map_checked = false;
    void vr_thermal_release()
    {
        _RELEASE(vr_thermal_vs); _RELEASE(vr_thermal_ps); _RELEASE(vr_thermal_constants);
        vr_heat_map = nullptr; vr_heat_map_checked = false;
    }
    void vr_scope_release()
    {
        vr_thermal_release();
        vr_reticle = nullptr; vr_reticle_loaded = nullptr;
        vr_reflex = nullptr; vr_reflex_loaded = nullptr;
        for (ref_texture& texture : vr_prefetched) texture = nullptr;
        _RELEASE(vr_scope_srv); _RELEASE(vr_scope_rtv); _RELEASE(vr_scope_texture);
        vr_scope_width = vr_scope_height = 0;
        _RELEASE(vr_scope_depth);
        vr_scope_depth_width = vr_scope_depth_height = 0;
        vr_lens_release();
    }
}
// VR's own passes (mirror, scope lens, thermal, comfort vignette, night-vision
// tubes): their shaders. Compiled on a worker as soon as VR rendering starts
// (vr_renderer_mode), not by the first frame that draws each pass (a hitch
// of several to tens of ms, the vignette's on the first step taken); the
// bytecode is kept, so a device reset only creates the shaders again.
static const char vr_mirror_shader[] =
    "Texture2D image:register(t0); SamplerState linearSampler:register(s0);"
    "struct V {float4 p:SV_Position; float2 uv:TEXCOORD0;};"
    "V vs(uint id:SV_VertexID){V o; o.uv=float2((id<<1)&2,id&2); o.p=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;}"
    "float4 ps(V i):SV_Target{return image.Sample(linearSampler,i.uv);}";

// optics: reticle source (1 flat-screen, 2 3D-scope eyepiece), its
// 3D-scope size and type, image (1 night vision); lens: colour, time;
// illum: the illuminated reticle's colour, markswitch_current.
// A reticle's channels by its 3DSS type as 3DSS's
// scope_custom_reticle.h reads them: LED 1 (its shape lit in the
// illumination colour), LED masked 2 (r black lines, g lit), ACOG 3
// (r black, g lit, b text), Specter 4 (r black, g/b lit by the
// switch), DFP 9 (r/g lines, b lit); any other by colour and alpha.
// Night vision as 3DSS's apply_nvg: a green-weighted gray, brightened
// seven times, levels that leave it green, grain.
static const char vr_lens_shader[] =
    "cbuffer C:register(b0){float4 corner[4]; float4 params; float4 extra; float4 part;"
    " float4 optics; float4 lens; float4 illum; float4 shape; float4 geo0; float4 geo1; float4 geo2;};"
    "Texture2D image:register(t0); Texture2D reticle:register(t1); SamplerState linearSampler:register(s0);"
    "struct V {float4 p:SV_Position; float2 uv:TEXCOORD0;};"
    "V vs(uint id:SV_VertexID){V o; o.p=corner[id]; o.uv=float2(id&1,(id>>1)&1); return o;}"
    "float4 over(float4 b,float4 a){float n=a.a+b.a*(1-a.a);"
    " return float4(n>0?(a.rgb*a.a+b.rgb*b.a*(1-a.a))/n:float3(0,0,0),n);}"
    "float hash(float2 p){return frac(sin(dot(p,float2(12.9898,78.233)))*43758.5453);}"
    "float4 probe(float2 t,float level){return reticle.SampleLevel(linearSampler,part.xy+t*part.zw,level);}"
    // A red dot's reticle through a magnifier: its texture (or its
    // mark's cell) as the dot draws it, nothing past its edge.
    "float4 dotmark(float2 t){float inside=(any(t<0)||any(t>1))?0:1;"
    " return reticle.Sample(linearSampler,part.xy+saturate(t)*part.zw)*inside;}"
    // A flat-screen scope texture is a picture of the whole sight: its
    // marks lie on painted glass (tint, grain, scratches, a soft dark
    // edge) and its housing. Stretched over a whole screen the glass is
    // faint; filling a lens it veils the view (the stock FN2000's green
    // grain). A mark is clear of ink on both sides in some direction; what
    // covers a point in every direction, the least of four opposite pairs'
    // greater, is that glass or housing (its edge too), not a mark:
    // only what rises above it is drawn. The housing is not: the
    // lens has its own edge, and shows its view up to it.
    "float4 marks(float2 t,float4 m){"
    " float2 r=0.05*float2(extra.w,1); float2 d=r*0.7071; float g=2;"
    " float2 o[4]={float2(r.x,0),float2(0,r.y),d,float2(d.x,-d.y)};"
    " [unroll] for(int i=0;i<4;++i) g=min(g,max(probe(saturate(t+o[i]),0).a,probe(saturate(t-o[i]),0).a));"
    " float a=saturate((m.a-g-0.06)/max(0.94-g,0.05))*(1-smoothstep(0.5,0.9,g));"
    " return float4(m.rgb,a);}"
    "float4 mark(float2 t){"
    " bool mesh=optics.x>1.5;"
    " if(any(t<0)||any(t>1)) return float4(0,0,0,0);"
    " float4 m=reticle.Sample(linearSampler,part.xy+t*part.zw);"
    // An opaque texture (no alpha), which would cover the view, is
    // drawn by its lines alone: bright lines on a dark ground (a 3D
    // scope's black-backed reticle) by their brightness, dark lines
    // on a light ground as black. Probed where the ground is: for 3D
    // scopes as 3DSS does (two points at the smallest mip); a
    // flat-screen texture may have no mips and is opaque round its
    // window, which can be small (the PSO-1's, the FN2000's), so two
    // points further out and two near the middle, off the crosshair.
    " float level=mesh?24:0;"
    " float4 a=probe(mesh?float2(0.233,0.1):float2(0.5+0.3*extra.w,0.3),level);"
    " float4 b=probe(mesh?float2(0.1,0.233):float2(0.5-0.3*extra.w,0.7),level);"
    " float mid=mesh?1:min(probe(float2(0.5+0.06*extra.w,0.43),0).a,probe(float2(0.5-0.06*extra.w,0.6),0).a);"
    " if(min(a.a,b.a)>0.99&&mid>0.99){"
    "  float ground=dot(a.rgb+b.rgb,1.0/6);"
    "  float lum=dot(m.rgb,1.0/3);"
    "  m=ground>0.5?float4(0,0,0,saturate((ground-lum)/ground)):float4(m.rgb,saturate(length(m.rgb)));"
    "  if(!mesh) return m;}"
    " if(!mesh) return marks(t,m);"
    " int type=(int)(optics.z+0.5);"
    " float3 lit=dot(illum.rgb,1)>0.01?illum.rgb:float3(1,0.1,0.05);"
    " if(type==1) return float4(lit,m.a);"
    " if(type==2) return over(float4(0,0,0,m.r),float4(lit,m.g));"
    " if(type==3) return over(over(float4(0,0,0,m.r),float4(lit,m.g)),float4(0.3,0.3,0.3,m.b*0.5));"
    " if(type==4){float4 l=float4(0,0,0,0);"
    "  if(abs(illum.w-1)<0.5) l=float4(lit,m.g); if(abs(illum.w-2)<0.5) l=float4(lit,m.b);"
    "  return over(float4(0,0,0,m.r),l);}"
    " if(type==9) return over(float4(0,0,0,max(m.r,m.g)),float4(lit,m.b));"
    " return m;}"
    "float3 nvg(float3 c,float2 uv){"
    " float l=dot(saturate(c),float3(0.2,0.7,0.1));"
    " l=saturate(l*7+0.15);"
    " float n=hash(floor(uv*480)+floor(lens.w*30)*float2(7.13,3.71))-0.5;"
    " l=saturate(l+n*lerp(0.35,0.12,l));"
    " return pow(l.xxx,float3(3.92,1,7.467));}"
    "float4 ps(V i):SV_Target{"
    " float2 q=i.uv*2-1; float r=length(q);"
    " if(extra.y>0.5){"
    // A reflex reticle: o in the reticle's span (the quad is
    // extra.w times it), sampled clamped to its mark as 3DSS does.
    "  if(extra.z>0.5){float2 o=q*max(extra.w,1);"
    "   float2 w=abs(o-shape.xy)/max(abs(shape.zw),1e-4); w*=w;"
    "   if(shape.z>=0) w*=w;"
    "   if(w.x+w.y>1) discard;"
    "   float4 m=reticle.Sample(linearSampler,part.xy+saturate(0.5+0.5*o)*part.zw);"
    "   float k=m.a*params.x; return float4(m.rgb*k,k);}"
    "  float a=params.x*(exp(-r*r/0.12)+0.3*exp(-r*r/0.5))*saturate(1-r);"
    "  return float4(float3(1,0.13,0.08)*a*1.6,a);}"
    // The lens' own outline over the quad (its glass's width and
    // height): a rectangle with rounded corners, or an ellipse.
    " float edge=shape.z>0.5?max(max(abs(q.x),abs(q.y)),0.88+length(max(abs(q)-0.88,0))):r;"
    " float aa=max(fwidth(edge),1e-4);"
    " if(edge>1+aa) discard;"
    " float rim=saturate((1-edge)/aa);"
    // No view: dark glass.
    " if(params.x<0.01) return float4(float3(0.014,0.016,0.02)*(1.3-0.6*edge)*rim,1);"
    // Where this point of the picture is (c: -1..1 across the field,
    // y up). A screen shows it on its surface, edge to edge over its
    // longer side. An optical scope's image and reticle are at
    // infinity: by the angle of the ray from this eye through the
    // point, against the scope's axis, inside its round field stop,
    // and only where that ray passes the exit pupil at the eye relief
    // (the picture does not move or scale as the head moves; aside
    // or out of the eye box it shades and is cut off).
    " float2 c; float seen=1;"
    " if(geo1.w>0.5){float l=max(max(geo1.x,geo1.y),1e-5); c=float2(q.x*geo1.x,-q.y*geo1.y)/l;}"
    " else{"
    "  float3 d=float3(geo1.x*q.x,-geo1.y*q.y,0)-geo0.xyz;"
    "  float dz=max(d.z,1e-5);"
    "  c=d.xy/dz/max(geo1.z,1e-4);"
    "  float fr=length(c); seen=saturate((1-fr)/max(fwidth(fr),1e-4));"
    "  float s=(-geo0.w-geo0.z)/dz; float2 p=geo0.xy+d.xy*s;"
    "  seen*=1-smoothstep(geo2.x,geo2.y,length(p));}"
    " float3 col=image.Sample(linearSampler,0.5+0.5*float2(c.x*extra.x,-c.y)).rgb;"
    " int img=(int)(optics.w+0.5); int ms=(int)(illum.w+0.5);"
    " if(img==1&&ms==0) col=nvg(col*lens.rgb,i.uv);"
    " else if(img<2||ms>=2) col*=lens.rgb;"
    // The reticle: a 3D scope's screen texture fills its screen; any
    // other spans optics.y of its texture's height over the field
    // (the texture's texels square, extra.w).
    " if(extra.z>0.5){"
    "  float2 t=(geo1.w>0.5&&optics.x>1.5&&optics.x<2.5)?i.uv:0.5+0.5*float2(c.x*extra.w,-c.y)*optics.y;"
    // A red dot's reticle is light added over the image, as the dot
    // adds it over the scene.
    "  if(optics.x>2.5){float4 m=dotmark(t); col+=m.rgb*m.a;}"
    "  else{float4 m=mark(t); col=lerp(col,m.rgb,m.a);}}"
    " else{"
    "  float px=max(fwidth(c.x),fwidth(c.y));"
    "  float w1=max(0.005,px*0.75), w2=max(0.02,px*1.5);"
    "  float thin=(abs(c.x)<w1||abs(c.y)<w1)?1:0;"
    "  float thick=((abs(c.x)<w2&&abs(c.y)>0.55)||(abs(c.y)<w2&&abs(c.x)>0.55))?1:0;"
    "  col*=1-max(thin,thick);}"
    " col*=params.x*seen*rim;"
    " return float4(col,1);}";

static const char vr_thermal_shader[] =
    "cbuffer C:register(b0){float4 view; float4 mode;};"
    "Texture2D heat:register(t0); Texture2D position:register(t1); Texture2D map:register(t2);"
    "SamplerState linearSampler:register(s0);"
    "struct V {float4 p:SV_Position;};"
    "V vs(uint id:SV_VertexID){V o; float2 uv=float2((id<<1)&2,id&2); o.p=float4(uv*float2(2,-2)+float2(-1,1),0,1); return o;}"
    "float3 at(int2 p){float z=position.Load(int3(p,0)).z; float2 uv=(p+0.5)/view.zw;"
    " return float3((uv*2-1)*float2(view.x,-view.y)*z,z);}"
    "float3 ironbow(float v){return saturate(float3(1.5*v+0.1,2.2*v-0.9,v<0.5?0.9*sin(v*6.2832):3*v-2.4));}"
    "float4 ps(V i):SV_Target{"
    " int2 p=int2(i.p.xy);"
    " float3 P=at(p); float v=0.1;"
    " if(P.z>0.001){"
    "  float3 dx=at(p+int2(2,0))-at(p-int2(2,0)), dy=at(p+int2(0,2))-at(p-int2(0,2));"
    "  float3 n=cross(dx,dy);"
    "  float facing=dot(n,n)>1e-12?abs(dot(normalize(n),normalize(P))):1;"
    "  float3 h=heat.Load(int3(p,0)).rgb; float hot=saturate(max(h.r,max(h.g,h.b)));"
    "  float cold=lerp(0.24,0.36,facing);"
    "  float warm=lerp(0.36,0.8,smoothstep(0,1,facing));"
    "  v=lerp(cold,warm,hot);}"
    " if(mode.y>0.5) v=1-v;"
    " float3 c=v.xxx;"
    " if(mode.x>2.5) c=mode.z>0.5?map.SampleLevel(linearSampler,float2(v,0.5),0).rgb:ironbow(v);"
    " return float4(c,1);}";

static const char vr_vignette_shader[] =
    "cbuffer C:register(b0){float4 projection; float4 params;};"
    "struct V {float4 p:SV_Position; float2 ndc:TEXCOORD0;};"
    "V vs(uint id:SV_VertexID){V o; float2 uv=float2((id<<1)&2,id&2);"
    " o.ndc=uv*float2(2,-2)+float2(-1,1); o.p=float4(o.ndc,0,1); return o;}"
    "float4 ps(V i):SV_Target{"
    " float2 t=float2((i.ndc.x-projection.z)/projection.x,(i.ndc.y-projection.w)/projection.y);"
    " float angle=atan(length(t)); float s=saturate(params.x);"
    " float inner=radians(55-35*s);"
    " float tunnel=s>0.001?smoothstep(inner,inner+radians(15),angle):0;"
    " return float4(0,0,0,max(tunnel,saturate(params.y)));}";

static const char vr_tubes_shader[] =
    "cbuffer C:register(b0){float4 projection; float4 tubes; float4 params;};"
    "struct V {float4 p:SV_Position; float2 ndc:TEXCOORD0;};"
    "V vs(uint id:SV_VertexID){V o; float2 uv=float2((id<<1)&2,id&2);"
    " o.ndc=uv*float2(2,-2)+float2(-1,1); o.p=float4(o.ndc,0,1); return o;}"
    "float cube(float x){return x*x*x;}"
    "float4 ps(V i):SV_Target{"
    " float2 t=float2((i.ndc.x-projection.z)/projection.x,(i.ndc.y-projection.w)/projection.y);"
    " float3 n=normalize(float3(t,1));"
    " float r=params.y, v=max(params.z,1e-4);"
    " float a0=acos(saturate(dot(n,normalize(float3(tubes.xy,1)))));"
    " float a1=acos(saturate(dot(n,normalize(float3(tubes.zw,1)))));"
    " float w0=max(fwidth(a0),1e-6), w1=max(fwidth(a1),1e-6);"
    " float m0=params.x>0.5?saturate((r-a0)/w0+0.5):0;"
    " float m1=params.x>1.5?saturate((r-a1)/w1+0.5):0;"
    " float g0=m0*cube(smoothstep(r,r-v,a0)), g1=m1*cube(smoothstep(r,r-v,a1));"
    " return float4(0,0,0,1-(1-g0)*(1-g1));}";

enum VrShaderId { VrShaderMirror, VrShaderLens, VrShaderThermal, VrShaderVignette, VrShaderTubes, VrShaderCount };
namespace
{
    struct VrCompiledShader
    {
        ID3DBlob* vs = nullptr; ID3DBlob* ps = nullptr; ID3DBlob* errors = nullptr;
        HRESULT result = E_PENDING;
    };
    VrCompiledShader vr_compiled[VrShaderCount];
    std::future<void> vr_compile_job;
    const char* const vr_shader_sources[VrShaderCount] = {
        vr_mirror_shader, vr_lens_shader, vr_thermal_shader, vr_vignette_shader, vr_tubes_shader};
    void vr_shader_compile(VrCompiledShader& out, const char* source)
    {
        const size_t size = xr_strlen(source);
        out.result = D3DCompile(source, size, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &out.vs, &out.errors);
        if (SUCCEEDED(out.result))
        {
            _RELEASE(out.errors);
            out.result = D3DCompile(source, size, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &out.ps, &out.errors);
        }
    }
    void vr_shaders_compile_start()
    {
        if (vr_compile_job.valid()) return;
        vr_compile_job = std::async(std::launch::async, []()
        {
            for (int i = 0; i < VrShaderCount; ++i) vr_shader_compile(vr_compiled[i], vr_shader_sources[i]);
        });
    }
    // The pass' bytecode (references the caller releases), waiting for the
    // worker if it is still compiling; compiled here if it never started.
    HRESULT vr_shader_take(VrShaderId id, ID3DBlob** vs, ID3DBlob** ps, ID3DBlob** errors)
    {
        if (vr_compile_job.valid()) vr_compile_job.wait();
        VrCompiledShader& compiled = vr_compiled[id];
        if (compiled.result == E_PENDING) vr_shader_compile(compiled, vr_shader_sources[id]);
        auto share = [](ID3DBlob* blob, ID3DBlob** out) { if (out) { *out = blob; if (blob) blob->AddRef(); } };
        share(compiled.vs, vs); share(compiled.ps, ps); share(compiled.errors, errors);
        return compiled.result;
    }
}
void vr_renderer_mode(bool enabled)
{
    if (enabled) vr_shaders_compile_start();
    if (enabled && !vr_settings_saved)
    {
        vr_saved_msaa = ps_r3_msaa; vr_saved_hdr = ps_r4_hdr10_on;
        ps_r3_msaa = 0; ps_r4_hdr10_on = 0;
        vr_settings_saved = true;
    }
    else if (!enabled && vr_settings_saved)
    {
        ps_r3_msaa = vr_saved_msaa; ps_r4_hdr10_on = vr_saved_hdr;
        vr_settings_saved = false;
    }
}
void vr_renderer_config_save(bool begin)
{
    // While VR runs, the cvars hold VR's values and the desktop ones wait in
    // vr_saved_*; swap them in for the write and back after it.
    static u32 vr_msaa = 0;
    static int vr_hdr = 0;
    if (!vr_settings_saved) return;
    if (begin)
    {
        vr_msaa = ps_r3_msaa; vr_hdr = ps_r4_hdr10_on;
        ps_r3_msaa = vr_saved_msaa; ps_r4_hdr10_on = vr_saved_hdr;
    }
    else
    {
        ps_r3_msaa = vr_msaa; ps_r4_hdr10_on = vr_hdr;
    }
}
bool vr_render_target(void* target, unsigned width, unsigned height)
{
    if (!target)
    {
        if (vr_desktop_rt)
        {
            HW.pBaseRT = vr_desktop_rt; HW.pBaseZB = vr_desktop_depth;
            vr_desktop_rt = nullptr; vr_desktop_depth = nullptr;
            HW.pContext->ClearState();
            RCache.ResetExternalState();
            RCache.set_RT(HW.pBaseRT); RCache.set_ZB(HW.pBaseZB);
            RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
            D3D11_VIEWPORT viewport{0,0,float(HW.m_ChainDesc.Width),float(HW.m_ChainDesc.Height),0,1};
            HW.pContext->RSSetViewports(1, &viewport);
        }
        return true;
    }
    const bool scope = target == vr_scope_rtv;
    ID3D11DepthStencilView*& depth_view = scope ? vr_scope_depth : vr_depth;
    unsigned& depth_width = scope ? vr_scope_depth_width : vr_depth_width;
    unsigned& depth_height = scope ? vr_scope_depth_height : vr_depth_height;
    if (!depth_view || depth_width != width || depth_height != height)
    {
        _RELEASE(depth_view);
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width; description.Height = height;
        description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1;
        description.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        description.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ID3D11Texture2D* depth = nullptr;
        HRESULT result = HW.pDevice->CreateTexture2D(&description, nullptr, &depth);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateDepthStencilView(depth, nullptr, &depth_view);
        _RELEASE(depth);
        if (FAILED(result)) { Msg("! [VR] eye depth creation failed: %08x", result); return false; }
        depth_width = width; depth_height = height;
    }
    if (!vr_desktop_rt) { vr_desktop_rt = HW.pBaseRT; vr_desktop_depth = HW.pBaseZB; }
    HW.pBaseRT = static_cast<ID3D11RenderTargetView*>(target); HW.pBaseZB = depth_view;
    // Invalidate assumes an empty context, including all shader resource slots.
    HW.pContext->ClearState();
    RCache.ResetExternalState();
    RCache.set_RT(HW.pBaseRT); RCache.set_RT(nullptr, 1); RCache.set_RT(nullptr, 2); RCache.set_RT(nullptr, 3);
    RCache.set_ZB(depth_view);
    HW.pContext->ClearDepthStencilView(depth_view, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
    D3D11_VIEWPORT viewport{0,0,float(width),float(height),0,1};
    HW.pContext->RSSetViewports(1, &viewport);
    return true;
}
void vr_world_overlay()
{
    RCache.set_RT(HW.pBaseRT); RCache.set_RT(nullptr, 1); RCache.set_RT(nullptr, 2); RCache.set_RT(nullptr, 3);
    RCache.set_ZB(HW.pBaseZB);
    RCache.set_xform_world(Fidentity);
    RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
    RCache.set_Shader(dxRenderDeviceRender::Instance().m_WireShader);
    RCache.set_c("tfactor", 1.f, 1.f, 1.f, 1.f);
    RCache.set_Stencil(FALSE); RCache.set_Z(TRUE); RCache.set_ZFunc(D3DCMP_LESSEQUAL);
    RCache.set_CullMode(CULL_NONE); RCache.set_ColorWriteEnable();
    D3D11_VIEWPORT viewport{0,0,float(Device.dwWidth),float(Device.dwHeight),0,1};
    HW.pContext->RSSetViewports(1, &viewport);
}
void vr_world_overlay_color(u32 color)
{
    RCache.set_c("tfactor", float(color_get_R(color))/255.f, float(color_get_G(color))/255.f,
        float(color_get_B(color))/255.f, float(color_get_A(color))/255.f);
}
void vr_mirror(void* target, bool overlay)
{
    if (!target || !vr_desktop_rt || vr_mirror_failed) return;
    if (!vr_blit_vs)
    {
        ID3DBlob* vs = nullptr; ID3DBlob* ps = nullptr;
        HRESULT result = vr_shader_take(VrShaderMirror, &vs, &ps, nullptr);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vr_blit_vs);
        if (SUCCEEDED(result)) result = HW.pDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &vr_blit_ps);
        _RELEASE(vs); _RELEASE(ps);
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateSamplerState(&sampler, &vr_blit_sampler);
        D3D11_BLEND_DESC blend{};
        auto& rt = blend.RenderTarget[0]; rt.BlendEnable = TRUE;
        rt.SrcBlend = D3D11_BLEND_ONE; rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOp = D3D11_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D11_BLEND_ONE; rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBlendState(&blend, &vr_blit_blend);
        if (FAILED(result))
        {
            // Only the mirror's own resources: the eye, scope, vignette and
            // night-vision resources and the VR render settings belong to the
            // OpenXR session, which keeps presenting.
            Msg("! [VR] mirror shader initialization failed: %08x; desktop mirror off until the next VR renderer reset", result);
            vr_mirror_release();
            vr_mirror_failed = true;
            return;
        }
    }
    VrMirrorView* entry = nullptr;
    for (VrMirrorView& cached : vr_mirror_views)
        if (cached.target == target) { entry = &cached; break; }
    if (!entry)
    {
        for (VrMirrorView& cached : vr_mirror_views)
            if (!cached.target) { entry = &cached; break; }
        // More images than a runtime keeps: start the cache again.
        if (!entry) { vr_mirror_views_release(); entry = &vr_mirror_views[0]; }
        ID3D11Resource* source = nullptr;
        static_cast<ID3D11RenderTargetView*>(target)->GetResource(&source);
        // The image's own proportions: an eye's image (about square on a
        // Quest 2) was stretched to the 16:9 window, so screenshots showed
        // round scope lenses as wide ellipses. It covers the window at its
        // own aspect, its top and bottom cropped (0.8.2 showed it whole
        // between black bars, which read as the view cut off at the sides).
        // The UI is drawn over it at its panel's 16:9, whole (0.8.0 cropped
        // the menu with the eye).
        float width = float(HW.m_ChainDesc.Width), height = float(HW.m_ChainDesc.Height);
        ID3D11Texture2D* source_texture = nullptr;
        if (source && SUCCEEDED(source->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&source_texture))))
        {
            D3D11_TEXTURE2D_DESC source_description{};
            source_texture->GetDesc(&source_description);
            width = float(source_description.Width); height = float(source_description.Height);
            _RELEASE(source_texture);
        }
        D3D11_RENDER_TARGET_VIEW_DESC view{};
        static_cast<ID3D11RenderTargetView*>(target)->GetDesc(&view);
        D3D11_SHADER_RESOURCE_VIEW_DESC description{};
        description.Format = view.Format; description.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        description.Texture2D.MipLevels = 1;
        const HRESULT result = source ? HW.pDevice->CreateShaderResourceView(source, &description, &entry->view) : E_FAIL;
        _RELEASE(source);
        if (FAILED(result)) { entry->view = nullptr; return; }
        entry->target = target; entry->width = width; entry->height = height;
    }
    float source_width = entry->width, source_height = entry->height;
    // The UI's texture is eye-sized (nearly square) but laid out for, and
    // shown in the headset on, a 16:9 panel (vr::kUiPanelAspect): it is shown
    // at the panel's proportions, filling a 16:9 window, or the menu looks
    // squeezed sideways.
    if (overlay) source_height = source_width * vr::kUiPanelAspect;
    ID3D11ShaderResourceView* texture = entry->view;
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT previous_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    HW.pContext->RSGetViewports(&viewport_count, previous_viewports);
    HW.pContext->ClearState();
    HW.pContext->OMSetRenderTargets(1, &vr_desktop_rt, nullptr);
    const float window_width = float(HW.m_ChainDesc.Width), window_height = float(HW.m_ChainDesc.Height);
    // The eye covers the window; the UI fits inside it, never cropped.
    const float scale_x = source_width > 0.f ? window_width / source_width : 1.f;
    const float scale_y = source_height > 0.f ? window_height / source_height : 1.f;
    const float scale = overlay ? std::min(scale_x, scale_y) : std::max(scale_x, scale_y);
    const float shown_width = source_width * scale, shown_height = source_height * scale;
    D3D11_VIEWPORT viewport{0.5f * (window_width - shown_width), 0.5f * (window_height - shown_height),
        shown_width, shown_height, 0, 1};
    HW.pContext->RSSetViewports(1, &viewport);
    HW.pContext->RSSetState(nullptr);
    HW.pContext->OMSetDepthStencilState(nullptr, 0);
    HW.pContext->OMSetBlendState(overlay ? vr_blit_blend : nullptr, nullptr, 0xffffffff);
    HW.pContext->IASetInputLayout(nullptr);
    HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    HW.pContext->VSSetShader(vr_blit_vs, nullptr, 0);
    HW.pContext->PSSetShader(vr_blit_ps, nullptr, 0);
    HW.pContext->GSSetShader(nullptr, nullptr, 0);
    HW.pContext->HSSetShader(nullptr, nullptr, 0); HW.pContext->DSSetShader(nullptr, nullptr, 0);
    HW.pContext->PSSetSamplers(0, 1, &vr_blit_sampler);
    HW.pContext->PSSetShaderResources(0, 1, &texture);
    HW.pContext->Draw(3, 0);
    ID3D11ShaderResourceView* empty = nullptr;
    HW.pContext->PSSetShaderResources(0, 1, &empty);
    HW.pContext->ClearState();
    RCache.ResetExternalState();
    RCache.set_RT(HW.pBaseRT); RCache.set_ZB(HW.pBaseZB);
    RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
}
// A game texture's shader view for VR's own passes. Game textures load as
// CPU staging copies and get their GPU copy and view on their first bind
// (CTexture::Apply); VR binds them itself, so it makes them here. A sight
// reticle whose mesh is left out of the headset was never bound by the
// game: no view, and the plain dot was drawn across the reticle's whole
// span (a big soft disc) or the scope fell back to its duplex.
static ID3D11ShaderResourceView* vr_texture_view(ref_texture& texture)
{
    CTexture* t = texture._get();
    if (!t) return nullptr;
    if (!t->get_SRView())
    {
        // A prefetched texture (vr_texture_prefetch) the worker has read is
        // taken in, not read again: the loader publishes finished batches
        // only when asked (BackgroundDone), and the weapon prewarm stops
        // asking once its own models are in.
        if (!t->flags.bLoaded && vr_prefetch_ticket && DEV) DEV->BackgroundDone(vr_prefetch_ticket);
        if (!t->flags.bLoaded) t->Load();
        if (ID3DBaseTexture* surface = t->surface_get()) surface->Release();
    }
    return t->get_SRView();
}
bool vr_scope_target(unsigned width, unsigned height)
{
    if (!vr_scope_rtv || vr_scope_width != width || vr_scope_height != height)
    {
        _RELEASE(vr_scope_srv); _RELEASE(vr_scope_rtv); _RELEASE(vr_scope_texture);
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width; description.Height = height;
        description.MipLevels = description.ArraySize = description.SampleDesc.Count = 1;
        description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT result = HW.pDevice->CreateTexture2D(&description, nullptr, &vr_scope_texture);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateRenderTargetView(vr_scope_texture, nullptr, &vr_scope_rtv);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateShaderResourceView(vr_scope_texture, nullptr, &vr_scope_srv);
        if (FAILED(result))
        {
            Msg("! [VR] scope target creation failed: %08x", result);
            _RELEASE(vr_scope_srv); _RELEASE(vr_scope_rtv); _RELEASE(vr_scope_texture);
            return false;
        }
        vr_scope_width = width; vr_scope_height = height;
    }
    return vr_render_target(vr_scope_rtv, width, height);
}
void vr_scope_lens(const float* clip, const float* params, const float* geometry)
{
    // Mode 0: the scope's last view on its eyepiece (a disc, or a digital
    // sight's rectangle), drawn into the eye being rendered: the middle of
    // it in the lens' own proportions, through the scope's image processor
    // (night vision; thermal is made in the view itself, vr_scope_thermal)
    // and lens colour, under its own reticle (vr_scope_reticle) or else a
    // duplex crosshair at least a pixel wide, shaded where the eye is off the
    // exit pupil (offset) and by brightness; brightness 0 is dark glass (no
    // view: the eye is off the scope's axis). Mode 1: a red dot or the
    // sight's own reticle (vr_reflex_reticle), added over the scene.
    // params[3]: test against the scene's depth (no writes).
    const bool dot = params[4] > 0.5f;
    // Set up once: a failure is not retried (and logged) every eye of every
    // frame, only after the renderer is released (vr_renderer_release).
    bool& failed = vr_lens_failed;
    if (failed) return;
    if (!vr_lens_vs)
    {
        ID3DBlob* vs = nullptr; ID3DBlob* ps = nullptr;
        HRESULT result = vr_shader_take(VrShaderLens, &vs, &ps, nullptr);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vr_lens_vs);
        if (SUCCEEDED(result)) result = HW.pDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &vr_lens_ps);
        _RELEASE(vs); _RELEASE(ps);
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(float) * 56; buffer.Usage = D3D11_USAGE_DEFAULT;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBuffer(&buffer, nullptr, &vr_lens_constants);
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID; raster.CullMode = D3D11_CULL_NONE; raster.DepthClipEnable = TRUE;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateRasterizerState(&raster, &vr_lens_raster);
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        // The thermal pass may have made it already (same description).
        if (SUCCEEDED(result) && !vr_lens_sampler) result = HW.pDevice->CreateSamplerState(&sampler, &vr_lens_sampler);
        D3D11_BLEND_DESC blend{};
        auto& add = blend.RenderTarget[0]; add.BlendEnable = TRUE;
        add.SrcBlend = add.DestBlend = D3D11_BLEND_ONE; add.BlendOp = D3D11_BLEND_OP_ADD;
        add.SrcBlendAlpha = D3D11_BLEND_ZERO; add.DestBlendAlpha = D3D11_BLEND_ONE; add.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        add.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBlendState(&blend, &vr_lens_add);
        D3D11_DEPTH_STENCIL_DESC depth{};
        depth.DepthEnable = TRUE; depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        depth.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateDepthStencilState(&depth, &vr_lens_depth);
        if (FAILED(result))
        {
            Msg("! [VR] scope lens initialization failed: %08x", result);
            vr_lens_release();
            failed = true;
            return;
        }
    }
    float constants[56];
    for (int i = 0; i < 16; ++i) constants[i] = clip[i];
    // The lens' geometry for this eye (vr_scope_lens); none: a screen.
    static const float screen[12] = {0.f, 0.f, -0.07f, 0.07f, 1.f, 1.f, 1.f, 1.f, 0.006f, 0.014f, 0.f, 0.f};
    for (int i = 0; i < 12; ++i) constants[44 + i] = geometry ? geometry[i] : screen[i];
    for (int i = 0; i < 4; ++i) constants[16 + i] = params[i];
    constants[20] = vr_scope_width ? float(vr_scope_height) / float(vr_scope_width) : 1.f;
    constants[21] = dot ? 1.f : 0.f;
    // The scope's optics (vr_scope_reticle) and 3DSS's illumination switch.
    for (int i = 0; i < 8; ++i) constants[28 + i] = vr_reticle_optics[i];
    const vr_marks marks = vr_mark_switch();
    constants[36] = marks.color[0]; constants[37] = marks.color[1];
    constants[38] = marks.color[2]; constants[39] = float(marks.current);
    // The lens' shape: width and height as parts of the larger, rectangle;
    // for a reflex reticle, its glass in the quad.
    for (int i = 0; i < 3; ++i) constants[40 + i] = vr_reticle_optics[8 + i];
    constants[43] = 0.f;
    if (dot) for (int i = 0; i < 4; ++i) constants[40 + i] = vr_reflex_window[i];
    // The scope's own reticle: its texture spans the sight's flat-screen
    // zoomed field, of which the lens shows its part (vr::ReticleCrop),
    // centred. Over the view by its alpha. Only its own part of the texture:
    // UI textures are often parts of a larger sheet.
    ID3D11ShaderResourceView* reticle = nullptr;
    constants[22] = constants[23] = 0.f;
    constants[24] = constants[25] = 0.f; constants[26] = constants[27] = 1.f;
    // A reflex sight's own reticle fills the dot's quad.
    if (dot && vr_reflex_name.size())
    {
        if (vr_reflex_loaded != vr_reflex_name)
        {
            vr_reflex_loaded = vr_reflex_name;
            vr_reflex.create(vr_reflex_name.c_str());
        }
        reticle = vr_texture_view(vr_reflex);
        constants[22] = reticle ? 1.f : 0.f;
        // 3DSS mark_adjust: the mark switch's cell of an atlas of marks,
        // moved by the dot's offset (added after the cell, as 3DSS does).
        if (vr_reflex_atlas) vr_mark_cell(marks, constants + 24);
        constants[24] += marks.dot[0]; constants[25] += marks.dot[1];
        // 3DSS samples the texture clamped: past the reticle's span its
        // edge (often a faint tint) fills the rest of the glass. The quad
        // grows to the glass (extra.w: how many times the reticle's span),
        // or the tint showed as a square in it. Not without a glass: the
        // eye at or past it sees the reticle 10 m out over everything.
        const float* w = vr_reflex_window;
        if (reticle && w[3] < 50.f)
        {
            const float reach = std::max(std::abs(w[0]) + std::abs(w[2]), std::abs(w[1]) + std::abs(w[3]));
            const float grow = std::min(std::max(reach, 1.f), 16.f);
            constants[23] = grow;
            if (grow > 1.f)
                for (int c = 0; c < 4; ++c)
                {
                    // The corners are clip-space points of a flat quad: from
                    // their mean (its centre) in homogeneous space.
                    const float centre = 0.25f * (clip[c] + clip[4 + c] + clip[8 + c] + clip[12 + c]);
                    for (int corner = 0; corner < 4; ++corner)
                        constants[corner * 4 + c] = centre + (clip[corner * 4 + c] - centre) * grow;
                }
        }
    }
    if (!dot && vr_reticle_name.size())
    {
        if (vr_reticle_loaded != vr_reticle_name)
        {
            vr_reticle_loaded = vr_reticle_name;
            vr_reticle.create(vr_reticle_name.c_str());
        }
        const float w = vr_reticle._get() ? float(vr_reticle->get_Width()) : 0.f;
        const float h = vr_reticle._get() ? float(vr_reticle->get_Height()) : 0.f;
        float part[4] = {0.f, 0.f, w, h};
        if (vr_reticle_part) for (int i = 0; i < 4; ++i) part[i] = vr_reticle_rect[i];
        if (w > 0.f && h > 0.f && part[2] > part[0] && part[3] > part[1])
        {
            reticle = vr_texture_view(vr_reticle);
            constants[22] = reticle ? 1.f : 0.f;
            // Its height for its width: as the flat screen shows it, else
            // its texels square.
            constants[23] = vr_reticle_optics[12] > 0.f ? vr_reticle_optics[12] :
                (part[3] - part[1]) / (part[2] - part[0]);
            constants[24] = part[0] / w; constants[25] = part[1] / h;
            constants[26] = (part[2] - part[0]) / w; constants[27] = (part[3] - part[1]) / h;
            // A red dot's atlas of marks through a magnifier: the mark
            // switch's cell, as the dot itself shows (3DSS mark_adjust).
            if (vr_reticle_optics[11] > 0.5f) vr_mark_cell(marks, constants + 24);
        }
    }
    HW.pContext->UpdateSubresource(vr_lens_constants, 0, nullptr, constants, 0, 0);
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT previous_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    HW.pContext->RSGetViewports(&viewport_count, previous_viewports);
    HW.pContext->ClearState();
    const bool depth_test = params[3] > 0.5f && HW.pBaseZB;
    HW.pContext->OMSetRenderTargets(1, &HW.pBaseRT, depth_test ? HW.pBaseZB : nullptr);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
    HW.pContext->RSSetState(vr_lens_raster);
    HW.pContext->OMSetDepthStencilState(depth_test ? vr_lens_depth : nullptr, 0);
    HW.pContext->OMSetBlendState(dot ? vr_lens_add : nullptr, nullptr, 0xffffffff);
    HW.pContext->IASetInputLayout(nullptr);
    HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    HW.pContext->VSSetShader(vr_lens_vs, nullptr, 0);
    HW.pContext->VSSetConstantBuffers(0, 1, &vr_lens_constants);
    HW.pContext->PSSetShader(vr_lens_ps, nullptr, 0);
    HW.pContext->PSSetConstantBuffers(0, 1, &vr_lens_constants);
    HW.pContext->PSSetSamplers(0, 1, &vr_lens_sampler);
    if (!dot) HW.pContext->PSSetShaderResources(0, 1, &vr_scope_srv);
    if (reticle) HW.pContext->PSSetShaderResources(1, 1, &reticle);
    HW.pContext->Draw(4, 0);
    ID3D11ShaderResourceView* empty[2] = {nullptr, nullptr};
    HW.pContext->PSSetShaderResources(0, 2, empty);
    HW.pContext->ClearState();
    RCache.ResetExternalState();
    RCache.set_RT(HW.pBaseRT); RCache.set_ZB(HW.pBaseZB);
    RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
}
void vr_scope_reticle(const char* texture, const float* rect, const float* optics)
{
    vr_reticle_name = texture && texture[0] ? texture : nullptr;
    vr_reticle_part = rect != nullptr;
    for (int i = 0; i < 4; ++i) vr_reticle_rect[i] = rect ? rect[i] : 0.f;
    static const float plain[13] = {0.f, 1.f, 0.f, 0.f, 1.f, 1.f, 1.f, 0.f, 1.f, 1.f, 0.f, 0.f, 0.f};
    for (int i = 0; i < 13; ++i) vr_reticle_optics[i] = optics ? optics[i] : plain[i];
    // A flat-screen reticle without a source given (an older caller).
    if (vr_reticle_name.size() && vr_reticle_optics[0] < 0.5f) vr_reticle_optics[0] = 1.f;
    if (vr_reticle_optics[1] <= 0.f) vr_reticle_optics[1] = 1.f;
    for (int i = 8; i < 10; ++i)
        if (vr_reticle_optics[i] <= 0.f || vr_reticle_optics[i] > 1.f) vr_reticle_optics[i] = 1.f;
}
void vr_reflex_reticle(const char* texture, const float* window, bool atlas)
{
    vr_reflex_atlas = atlas;
    // The glass it is seen through (a rounded rectangle); none: everywhere.
    static const float open[4] = {0.f, 0.f, 100.f, 100.f};
    for (int i = 0; i < 4; ++i) vr_reflex_window[i] = window ? window[i] : open[i];
    // Only an existing file: a missing one loads as the opaque
    // missing-texture image, which would be added over the scene.
    static shared_str checked;
    static bool exists = false;
    const shared_str name = texture && texture[0] ? texture : nullptr;
    if (name != checked)
    {
        checked = name;
        string_path file;
        exists = name.size() && FS.exist(file, "$game_textures$", name.c_str(), ".dds");
        if (name.size() && !exists) Msg("! [VR] reflex sight reticle %s: no such texture; the plain dot is drawn", name.c_str());
    }
    vr_reflex_name = exists ? name : shared_str();
}
void vr_texture_prefetch(const char* texture)
{
    // A sight's reticle, named when the weapon's sight is measured (drawn,
    // or a scope attached), long before an eye reaches it: read and decoded
    // on the background loader (CResourceManager::BackgroundBegin), so the
    // lens' first draw finds it in memory instead of loading it then (a few
    // to tens of ms; vr_texture_view takes it in). Not yet read by then:
    // vr_texture_view loads it as before. Only an existing file (a missing
    // one is the opaque missing-texture image).
    if (!texture || !texture[0] || !DEV) return;
    for (const ref_texture& kept : vr_prefetched)
        if (kept._get() && !xr_strcmp(kept->cName.c_str(), texture)) return;
    string_path file;
    if (!FS.exist(file, "$game_textures$", texture, ".dds")) return;
    DEV->BackgroundBegin();
    vr_prefetched[vr_prefetch_next].create(texture);
    if (const u32 ticket = DEV->BackgroundEnd()) vr_prefetch_ticket = ticket;
    vr_prefetch_next = (vr_prefetch_next + 1) % (sizeof(vr_prefetched) / sizeof(vr_prefetched[0]));
}
bool vr_scope_thermal(int image)
{
    // The scope's view just rendered: its heat (rt_Heat, the hotness each
    // object writes in the G-buffer pass) and depth (rt_Position) still hold
    // it. Turned into a thermal image in the scope's target, as 3DSS's
    // infrared() does: the sky cold (0.1), surfaces 0.24-0.36 by how much
    // they face the eye, hot ones up to 0.8; white-hot, black-hot when
    // markswitch_current is 1, or through a colour map (image 3). Facing comes
    // from the depth's slope, so it does not depend on how a shader mod packs
    // the G-buffer's normals.
    if (!vr_scope_rtv) return false;
    const int mark = vr_mark_switch().current;
    if (mark >= 2) return false;
    CRenderTarget* target = RImplementation.Target;
    CRT* heat = target ? target->rt_Heat._get() : nullptr;
    CRT* position = target ? target->rt_Position._get() : nullptr;
    ID3D11ShaderResourceView* views[3] = {
        heat && heat->pTexture._get() ? heat->pTexture->get_SRView() : nullptr,
        position && position->pTexture._get() ? position->pTexture->get_SRView() : nullptr, nullptr};
    static bool warned = false;
    bool& failed = vr_thermal_failed;
    if (failed || !views[0] || !views[1]) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    views[0]->GetDesc(&desc);
    if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D)
    {
        if (!warned) Msg("! [VR] thermal scope: the heat buffer is multisampled; the scope shows a normal image");
        warned = true;
        return false;
    }
    if (!vr_thermal_vs)
    {
        ID3DBlob* vs = nullptr; ID3DBlob* ps = nullptr; ID3DBlob* errors = nullptr;
        HRESULT result = vr_shader_take(VrShaderThermal, &vs, &ps, &errors);
        if (FAILED(result) && errors) Msg("! [VR] thermal scope shader: %s", (const char*)errors->GetBufferPointer());
        _RELEASE(errors);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vr_thermal_vs);
        if (SUCCEEDED(result)) result = HW.pDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &vr_thermal_ps);
        _RELEASE(vs); _RELEASE(ps);
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(float) * 8; buffer.Usage = D3D11_USAGE_DEFAULT;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBuffer(&buffer, nullptr, &vr_thermal_constants);
        if (FAILED(result))
        {
            Msg("! [VR] thermal scope initialization failed: %08x", result);
            vr_thermal_release();
            failed = true;
            return false;
        }
    }
    // The colour map 3DSS uses, when installed; otherwise an iron-bow ramp.
    if (!vr_heat_map_checked)
    {
        vr_heat_map_checked = true;
        string_path file;
        if (FS.exist(file, "$game_textures$", "wpn\\scope_utility\\heat_map", ".dds"))
            vr_heat_map.create("wpn\\scope_utility\\heat_map");
        Msg("* [VR] thermal scope colours: %s", vr_heat_map._get() ? "wpn\\scope_utility\\heat_map" : "built-in iron-bow");
    }
    views[2] = image == 3 ? vr_texture_view(vr_heat_map) : nullptr;
    // The scope's projection is still the device's (vr_stereo restores the
    // eye's camera after this).
    const float constants[8] = {
        Device.mProject._11 != 0.f ? 1.f / Device.mProject._11 : 1.f,
        Device.mProject._22 != 0.f ? 1.f / Device.mProject._22 : 1.f,
        float(vr_scope_width), float(vr_scope_height),
        float(image), mark == 1 ? 1.f : 0.f, views[2] ? 1.f : 0.f, 0.f};
    HW.pContext->UpdateSubresource(vr_thermal_constants, 0, nullptr, constants, 0, 0);
    if (!vr_lens_sampler)
    {
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        HW.pDevice->CreateSamplerState(&sampler, &vr_lens_sampler);
    }
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT previous_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    HW.pContext->RSGetViewports(&viewport_count, previous_viewports);
    HW.pContext->ClearState();
    HW.pContext->OMSetRenderTargets(1, &vr_scope_rtv, nullptr);
    D3D11_VIEWPORT viewport{0, 0, float(vr_scope_width), float(vr_scope_height), 0, 1};
    HW.pContext->RSSetViewports(1, &viewport);
    HW.pContext->IASetInputLayout(nullptr);
    HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    HW.pContext->VSSetShader(vr_thermal_vs, nullptr, 0);
    HW.pContext->PSSetShader(vr_thermal_ps, nullptr, 0);
    HW.pContext->PSSetConstantBuffers(0, 1, &vr_thermal_constants);
    HW.pContext->PSSetSamplers(0, 1, &vr_lens_sampler);
    HW.pContext->PSSetShaderResources(0, 3, views);
    HW.pContext->Draw(3, 0);
    ID3D11ShaderResourceView* empty[3] = {nullptr, nullptr, nullptr};
    HW.pContext->PSSetShaderResources(0, 3, empty);
    HW.pContext->ClearState();
    RCache.ResetExternalState();
    RCache.set_RT(HW.pBaseRT); RCache.set_ZB(HW.pBaseZB);
    RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
    return true;
}
void vr_comfort_vignette(const float* params)
{
    // A full-eye triangle. Each pixel's angle from the eye's optical axis
    // comes from its projection (asymmetric per eye), so both eyes darken
    // the same directions. params: _11, _22, _31, _32 of the projection,
    // the strength (0 none .. 1 a narrow tunnel), and a fade of the whole eye
    // to black (0..1).
    bool& failed = vr_vignette_failed;
    if (failed) return;
    if (!vr_vignette_vs)
    {
        ID3DBlob* vs = nullptr; ID3DBlob* ps = nullptr;
        HRESULT result = vr_shader_take(VrShaderVignette, &vs, &ps, nullptr);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vr_vignette_vs);
        if (SUCCEEDED(result)) result = HW.pDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &vr_vignette_ps);
        _RELEASE(vs); _RELEASE(ps);
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(float) * 8; buffer.Usage = D3D11_USAGE_DEFAULT;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBuffer(&buffer, nullptr, &vr_vignette_constants);
        D3D11_BLEND_DESC blend{};
        auto& darken = blend.RenderTarget[0]; darken.BlendEnable = TRUE;
        darken.SrcBlend = D3D11_BLEND_ZERO; darken.DestBlend = D3D11_BLEND_INV_SRC_ALPHA; darken.BlendOp = D3D11_BLEND_OP_ADD;
        darken.SrcBlendAlpha = D3D11_BLEND_ZERO; darken.DestBlendAlpha = D3D11_BLEND_ONE; darken.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        darken.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBlendState(&blend, &vr_vignette_blend);
        if (FAILED(result))
        {
            Msg("! [VR] comfort vignette initialization failed: %08x", result);
            vr_vignette_release();
            failed = true;
            return;
        }
    }
    float constants[8] = {params[0], params[1], params[2], params[3], params[4], params[5], 0.f, 0.f};
    HW.pContext->UpdateSubresource(vr_vignette_constants, 0, nullptr, constants, 0, 0);
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT previous_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    HW.pContext->RSGetViewports(&viewport_count, previous_viewports);
    HW.pContext->ClearState();
    HW.pContext->OMSetRenderTargets(1, &HW.pBaseRT, nullptr);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
    HW.pContext->OMSetBlendState(vr_vignette_blend, nullptr, 0xffffffff);
    HW.pContext->IASetInputLayout(nullptr);
    HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    HW.pContext->VSSetShader(vr_vignette_vs, nullptr, 0);
    HW.pContext->PSSetShader(vr_vignette_ps, nullptr, 0);
    HW.pContext->PSSetConstantBuffers(0, 1, &vr_vignette_constants);
    HW.pContext->Draw(3, 0);
    HW.pContext->ClearState();
    RCache.ResetExternalState();
    RCache.set_RT(HW.pBaseRT); RCache.set_ZB(HW.pBaseZB);
    RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
}
void vr_night_vision_tubes(ID3D11RenderTargetView* target, const vr::NightVisionEyePlan& plan)
{
    // Beef's night vision has just drawn the eye into target
    // (rendertarget_phase_nightvision): its circle (just holding the tubes)
    // in night vision, black beyond it. Inside the tubes, on the eye's axis,
    // the image stays, darkened at the rim as Beef's vignette; all else goes
    // black (the rest of Beef's circle, which is not on the eye's axis).
    // One blend: target *= factor.
    bool& failed = vr_nvg_failed;
    if (failed || !target) return;
    if (!vr_night_vision_vs)
    {
        ID3DBlob* vs = nullptr; ID3DBlob* ps = nullptr; ID3DBlob* errors = nullptr;
        HRESULT result = vr_shader_take(VrShaderTubes, &vs, &ps, &errors);
        if (FAILED(result) && errors) Msg("! [VR] night-vision tubes shader: %s", (const char*)errors->GetBufferPointer());
        _RELEASE(errors);
        if (SUCCEEDED(result)) result = HW.pDevice->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vr_night_vision_vs);
        if (SUCCEEDED(result)) result = HW.pDevice->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &vr_night_vision_ps);
        _RELEASE(vs); _RELEASE(ps);
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(float) * 12; buffer.Usage = D3D11_USAGE_DEFAULT;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBuffer(&buffer, nullptr, &vr_night_vision_constants);
        D3D11_BLEND_DESC blend{};
        auto& tubes = blend.RenderTarget[0]; tubes.BlendEnable = TRUE;
        tubes.SrcBlend = D3D11_BLEND_ZERO; tubes.DestBlend = D3D11_BLEND_SRC_ALPHA; tubes.BlendOp = D3D11_BLEND_OP_ADD;
        tubes.SrcBlendAlpha = D3D11_BLEND_ZERO; tubes.DestBlendAlpha = D3D11_BLEND_ONE; tubes.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        tubes.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (SUCCEEDED(result)) result = HW.pDevice->CreateBlendState(&blend, &vr_night_vision_blend);
        if (FAILED(result))
        {
            Msg("! [VR] night-vision tubes initialization failed: %08x; Beef's whole circle shows", result);
            vr_night_vision_release();
            failed = true;
            return;
        }
    }
    ID3D11Resource* resource = nullptr;
    target->GetResource(&resource);
    D3D11_TEXTURE2D_DESC size{};
    if (resource) static_cast<ID3D11Texture2D*>(resource)->GetDesc(&size);
    _RELEASE(resource);
    if (!size.Width || !size.Height) return;
    // The eye's projection (asymmetric): a tube lies on the eye's own axis.
    const Fmatrix& P = Device.mProject;
    if (P._11 == 0.f || P._22 == 0.f) return;
    const float constants[12] = {P._11, P._22, P._31, P._32,
        plan.tube[0].x, plan.tube[0].y, plan.tube[1].x, plan.tube[1].y,
        float(plan.count), plan.radius, plan.vignette, 0.f};
    HW.pContext->UpdateSubresource(vr_night_vision_constants, 0, nullptr, constants, 0, 0);
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT previous_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
    HW.pContext->RSGetViewports(&viewport_count, previous_viewports);
    HW.pContext->ClearState();
    HW.pContext->OMSetRenderTargets(1, &target, nullptr);
    D3D11_VIEWPORT viewport{0, 0, float(size.Width), float(size.Height), 0, 1};
    HW.pContext->RSSetViewports(1, &viewport);
    HW.pContext->OMSetBlendState(vr_night_vision_blend, nullptr, 0xffffffff);
    HW.pContext->IASetInputLayout(nullptr);
    HW.pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    HW.pContext->VSSetShader(vr_night_vision_vs, nullptr, 0);
    HW.pContext->PSSetShader(vr_night_vision_ps, nullptr, 0);
    HW.pContext->PSSetConstantBuffers(0, 1, &vr_night_vision_constants);
    HW.pContext->Draw(3, 0);
    HW.pContext->ClearState();
    RCache.ResetExternalState();
    RCache.set_RT(target); RCache.set_ZB(nullptr);
    RCache.set_xform_view(Device.mView); RCache.set_xform_project(Device.mProject);
    HW.pContext->RSSetViewports(viewport_count, previous_viewports);
}
void vr_copy_eye_depth(void* texture)
{
    if (!texture || !vr_depth) return;
    ID3D11Resource* source = nullptr;
    vr_depth->GetResource(&source);
    // Same size and the D24S8 format family (the runtime's may be typeless).
    if (source) HW.pContext->CopyResource(static_cast<ID3D11Resource*>(texture), source);
    _RELEASE(source);
}
void vr_mirror_forget()
{
    vr_mirror_views_release();
}
void vr_ui_blend_release();
void vr_renderer_release()
{
    vr_render_target(nullptr, 0, 0);
    vr_ui_blend_release();
    vr_scope_release();
    vr_vignette_release();
    vr_night_vision_release();
    _RELEASE(vr_depth);
    vr_mirror_release();
    vr_mirror_failed = false;
    vr_lens_failed = vr_thermal_failed = vr_vignette_failed = vr_nvg_failed = false;
    vr_renderer_mode(false);
}
bool vr_scope_resize_begin(unsigned size)
{
    return RImplementation.Target && RImplementation.Target->vr_scope_begin(size);
}
void vr_scope_resize_end()
{
    if (RImplementation.Target) RImplementation.Target->vr_scope_end();
}
#else
bool vr_render_target(void*, unsigned, unsigned) { return false; }
bool vr_scope_target(unsigned, unsigned) { return false; }
bool vr_scope_resize_begin(unsigned) { return false; }
void vr_scope_resize_end() {}
void vr_scope_lens(const float*, const float*, const float*) {}
void vr_scope_reticle(const char*, const float*, const float*) {}
void vr_reflex_reticle(const char*, const float*, bool) {}
void vr_texture_prefetch(const char*) {}
bool vr_scope_thermal(int) { return false; }
void vr_comfort_vignette(const float*) {}
void vr_copy_eye_depth(void*) {}
void vr_mirror(void*, bool) {}
void vr_mirror_forget() {}
void vr_world_overlay() {}
void vr_world_overlay_color(u32) {}
void vr_renderer_release() {}
void vr_renderer_mode(bool) {}
void vr_renderer_config_save(bool) {}
#endif
