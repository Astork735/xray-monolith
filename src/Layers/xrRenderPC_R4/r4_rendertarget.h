#pragma once

#include "../xrRender/ColorMapManager.h"
#include "../xrRender/light_db.h"
#include "../../xrEngine/shader_bus.h"
class light;

//#define DU_SPHERE_NUMVERTEX 92
//#define DU_SPHERE_NUMFACES	180
//#define DU_CONE_NUMVERTEX	18
//#define DU_CONE_NUMFACES	32
//	no less than 2
#define	VOLUMETRIC_SLICES	100

class CRenderTarget : public IRender_Target
{
private:
	u32 dwWidth;
	u32 dwHeight;
	u32 dwAccumulatorClearMark;
public:
	enum eStencilOptimizeMode
	{
		SO_Light = 0,
		//	Default
		SO_Combine,
		//	Default
	};

	u32 dwLightMarkerID;
	// VR: each sun cascade's shadow map, kept by the first eye for the second
	// (g_vr_shadow_share). The first eye exchanges rt_smap_depth's surface
	// with the cascade's spare after accumulating it (vr_sun_keep); the
	// second puts it in for its own accumulation and takes it out again
	// (vr_sun_put). No copies. The spares are made on first use as twins of
	// rt_smap_depth, so they always match it; freed with the target (a reset
	// recreates it). With vr_perf_capture legacy 1 the maps are copied as
	// before.
	bool vr_sun_keep(u32 cascade);
	bool vr_sun_put(u32 cascade, bool in);
	Fmatrix vr_sun_combine[3];
	u32 vr_sun_frame[3] = {u32(-1), u32(-1), u32(-1)};
	// VR: the magnified scope's view renders at size x size. Between begin
	// and end every screen-sized target has a smaller twin's surface and
	// views (made on first use, kept until the size changes), and the device
	// and this target report that size, so every pass and shader runs
	// unchanged at it. False (nothing swapped) when a twin cannot be made.
	bool vr_scope_begin(u32 size);
	void vr_scope_end();
	// The view whose frame-to-frame history (previous matrices, water
	// reflections) is in use: 0 desktop, 1 left eye, 2 right eye, 3 the
	// scope's view. Flat is always 0.
	static const u32 vr_view_slots = 4;
	u32 vr_view_slot() const
	{
		if (!g_vr_rendering_eye) return 0;
		return g_vr_eye_index >= 0 ? u32(g_vr_eye_index) + 1 : 3;
	}
	// VR: the right eye swaps in its own rt_ssfx_water (the SSFX water's
	// reflection history) between begin and end. The left eye and the
	// scope's view (whose twins include it) keep their own already. False
	// when nothing was swapped in.
	bool vr_water_history_begin();
	void vr_water_history_end();
	// VR: the SSFX water work of a view with no water is skipped. The view
	// then clears its history before it next draws water, which is what the
	// desktop's history holds after any frame without water.
	bool vr_water_skipped[vr_view_slots] = {};
	u32 vr_waves_frame = u32(-1);
	u32 vr_ripples_frame = u32(-1); // SSFX rain ripples, stepped once a frame
	// VR "Simple Water" (vr_legacy_water) this view: water is routed as for
	// SSFX water but drawn with vr_water_element instead, and the SSFX water
	// passes are skipped. Set by CRender::Render for each view.
	bool vr_simple_water = false;
	// The stock water pass for a water material, with its base texture;
	// made on first use per texture and kept with the target.
	ShaderElement* vr_water_element(ShaderElement* material);
	xr_map<xr_string, ref_shader> vr_water_shaders;
	// VR: exchanges two targets' surfaces and views, so what one holds the
	// other now holds, instead of copying one into the other. Both keep
	// their names and shader bindings. Only for targets whose descriptions
	// match (false, nothing exchanged, otherwise), and only where the
	// source's old contents are not read afterwards.
	bool vr_exchange(ref_rt& a, ref_rt& b);
	// Whether this view's quarter and eighth blurs (rt_blur_4, rt_blur_8)
	// have a reader: phase_blur skips them when not. Always true on desktop.
	bool vr_blur_small_needed();
	// Whether this view's upscaled position and heat (rt_upscaled_pos,
	// rt_upscaled_heat) have a reader. Always true on desktop.
	bool vr_upscaled_pos_needed();
private:
	struct VrScreenTarget
	{
		ref_rt* rt;
		u32 divisor;
		// The twin's while out, the original's while swapped in.
		ID3DTexture2D* surface = nullptr;
		ID3DBaseTexture* texture_surface = nullptr;
		ID3DRenderTargetView* rtv = nullptr;
		ID3DDepthStencilView* dsv = nullptr;
		ID3D11UnorderedAccessView* uav = nullptr;
		ID3DShaderResourceView* srv = nullptr;
		u32 width = 0, height = 0;
	};
	xr_vector<VrScreenTarget> vr_screen_targets;
	u32 vr_twin_size = 0, vr_twin_failed = 0;
	bool vr_twins_in = false;
	// The twins of other scope view sizes, kept (each a VrScreenTarget per
	// screen target, only its twin fields used), so a size step back and
	// forth swaps sets instead of making all of them again; the least
	// recently used goes past vr_twin_sets_kept.
	struct VrTwinSet
	{
		u32 size = 0, used = 0;
		xr_vector<VrScreenTarget> twins;
	};
	xr_vector<VrTwinSet> vr_twin_sets;
	static constexpr size_t vr_twin_sets_kept = 2;
	// A set being made a few targets per scope frame (its size; the next).
	u32 vr_twin_building = 0;
	size_t vr_twin_next = 0;
	void vr_park_twins();
	bool vr_unpark_twins(u32 size);
	u32 vr_saved_size[2] = {};
	float vr_saved_half[2] = {};
	u32 vr_saved_target[4] = {}; // Device Target_ and Real_ Width/Height
	VrScreenTarget vr_water_history{&rt_ssfx_water, 1};
	VrScreenTarget vr_sun_maps[3]{{&rt_smap_depth, 1}, {&rt_smap_depth, 1}, {&rt_smap_depth, 1}};
	bool vr_sun_failed = false;
	bool vr_sun_spare(u32 cascade);
	bool vr_water_history_in = false, vr_water_history_failed = false;
	void vr_register_screen_target(ref_rt& rt, u32 divisor);
	bool vr_make_twins(u32 size);
	void vr_release_twins();
	void vr_swap_twins();
	// One target's twin: made from the original's descriptions at w x h
	// (cleared to black), released, and swapped with the original.
	bool vr_create_twin(VrScreenTarget& target, u32 width, u32 height);
	static void vr_release_twin(VrScreenTarget& target);
	static void vr_swap_twin(VrScreenTarget& target);
public:
	//
	IBlender* b_occq;
	IBlender* b_accum_mask;
	IBlender* b_accum_direct;
	IBlender* b_accum_point;
	IBlender* b_accum_spot;
	IBlender* b_accum_reflected;
	IBlender* b_bloom;
	IBlender* b_luminance;
	IBlender* b_combine;
	IBlender* b_sunshafts;
	IBlender* b_postprocess_msaa;
	IBlender* b_bloom_msaa;
	IBlender* b_combine_msaa[8];
	IBlender* b_accum_mask_msaa[8];
	IBlender* b_accum_spot_msaa[8];
	IBlender* b_accum_direct_msaa[8];
	IBlender* b_accum_direct_volumetric_msaa[8];
	IBlender* b_accum_direct_volumetric_sun_msaa[8];
	IBlender* b_accum_volumetric_msaa[8];
	IBlender* b_accum_point_msaa[8];
	IBlender* b_accum_reflected_msaa[8];
	IBlender* b_ssao;
	IBlender* b_ssao_msaa[8];

	IBlender* b_hdr10_bloom_downsample;
	IBlender* b_hdr10_bloom_blur;
	IBlender* b_hdr10_bloom_upsample;
	
	IBlender* b_hdr10_lens_flare_downsample;
	IBlender* b_hdr10_lens_flare_fgen;
	IBlender* b_hdr10_lens_flare_blur;
	IBlender* b_hdr10_lens_flare_upsample;

	IBlender* b_blur;
	IBlender* b_dof;
	IBlender* b_pp_bloom;
	IBlender* b_gasmask_drops;
	IBlender* b_gasmask_dudv;
	IBlender* b_nightvision;
	IBlender* b_fakescope; //crookr
	IBlender* b_heatvision; //--DSR-- HeatVision
	IBlender* b_lut;
	IBlender* b_smaa;
	// compute shader for hdao
	IBlender* b_hdao_cs;
	IBlender* b_hdao_msaa_cs;

	// [SSS Stuff]
	IBlender* b_ssfx_fog_scattering;
	IBlender* b_ssfx_motion_blur;
	IBlender* b_ssfx_taa;
	IBlender* b_ssfx_rain;
	IBlender* b_ssfx_water_blur;
	IBlender* b_vr_water;
	IBlender* b_ssfx_bloom_downsample;
	IBlender* b_ssfx_bloom_upsample;
	IBlender* b_ssfx_bloom;
	IBlender* b_ssfx_bloom_lens;
	IBlender* b_ssfx_sss_ext;
	IBlender* b_ssfx_sss;
	IBlender* b_ssfx_ssr;
	IBlender* b_ssfx_volumetric_blur;
	IBlender* b_ssfx_ao;
    IBlender* b_ssfx_dlss;
    IBlender* b_ssfx_terrain;

#ifdef DEBUG
	struct		dbg_line_t		{
		Fvector	P0,P1;
		u32		color;
	};
	xr_vector<std::pair<Fsphere,Fcolor> >		dbg_spheres;
	xr_vector<dbg_line_t>										dbg_lines;
	xr_vector<Fplane>												dbg_planes;
#endif

	// MRT-path
	ref_rt rt_Depth; // Z-buffer like - initial depth
	ref_rt rt_MSAADepth; // z-buffer for MSAA deferred shading
	ref_rt rt_Generic_0_r; // MRT generic 0
	ref_rt rt_Generic_1_r; // MRT generic 1
	ref_rt rt_Generic;
	ref_rt rt_Position; // 64bit,	fat	(x,y,z,?)				(eye-space)
	ref_rt rt_Color; // 64/32bit,fat	(r,g,b,specular-gloss)	(or decompressed MET-8-8-8-8)

	//--DSR-- HeatVision_start
	ref_rt rt_Heat;
	//--DSR-- HeatVision_end

	//
	ref_rt rt_Accumulator; // 64bit		(r,g,b,specular)
	ref_rt rt_Accumulator_temp; // only for HW which doesn't feature fp16 blend
	ref_rt rt_sunshafts_0; // ss0
	ref_rt rt_sunshafts_1; // ss1
	ref_rt rt_Generic_0; // 32bit		(r,g,b,a)				// post-process, intermidiate results, etc.
	ref_rt rt_Generic_1; // 32bit		(r,g,b,a)				// post-process, intermidiate results, etc.

	resptr_core<CRT, resptrcode_crt> rt_Generic_temp;

	ref_rt rt_secondVP;	// 32bit		(r,g,b,a) --//#SM+#-- +SecondVP+


	ref_rt rt_fakescope;	// crookr fakescope

	ref_rt rt_dof;
	ref_rt rt_ui_pda;
	ref_rt rt_ui_3d_icons;
	ref_rt rt_ui_3d_icons_raw;
	ref_rt rt_ui_3d_icons_raw_msaa;
	ref_rt rt_ui_3d_icons_depth;

	ref_rt rt_blur_h_2;
	ref_rt rt_blur_2;

	ref_rt rt_blur_h_4;
	ref_rt rt_blur_4;

	ref_rt rt_blur_h_8;
	ref_rt rt_blur_8;

	ref_rt rt_pp_bloom;

	ref_rt rt_smaa_edgetex;
	ref_rt rt_smaa_blendtex;

	//	Igor: for volumetric lights
	ref_rt rt_Generic_2; // 32bit		(r,g,b,a)				// post-process, intermidiate results, etc.
	ref_rt rt_Bloom_1; // 32bit, dim/4	(r,g,b,?)
	ref_rt rt_Bloom_2; // 32bit, dim/4	(r,g,b,?)
	ref_rt rt_LUM_64; // 64bit, 64x64,	log-average in all components
	ref_rt rt_LUM_8; // 64bit, 8x8,		log-average in all components

	ref_rt rt_LUM_pool[CHWCaps::MAX_GPUS * 2]; // 1xfp32,1x1,		exp-result -> scaler
	ref_texture t_LUM_src; // source
	ref_texture t_LUM_dest; // destination & usage for current frame

	// HDR10
	ref_rt rt_HDR10_HalfRes[2];

	// env
	ref_texture t_envmap_0; // env-0
	ref_texture t_envmap_1; // env-1

	// smap
	ref_rt rt_smap_surf; // 32bit,		color
	ref_rt rt_smap_depth; // 24(32) bit,	depth
	ref_rt rt_smap_depth_minmax; //	is used for min/max sm
    ref_rt rt_sun_smap_depth[3];
	//	TODO: DX10: CHeck if we need old-style SMAP
	//	IDirect3DSurface9*			rt_smap_ZB;		//

	// Screen Space Shaders Stuff
    ref_rt rt_sceneAA;
    ref_rt rt_sceneFinal;
    ref_rt rt_upscaled_pos;
    ref_rt rt_upscaled_heat;
    ref_rt rt_upscaled_pos_pv;
    ref_rt rt_upscaled_data_pv;

	ref_rt rt_ssfx;
	ref_rt rt_ssfx_temp;
	ref_rt rt_ssfx_temp2;
	ref_rt rt_ssfx_temp3;

    ref_rt rt_ssfx_pos_special;
    ref_rt rt_ssfx_terrain_height;
	ref_rt rt_ssfx_accum;
	//ref_rt rt_ssfx_hud; // DEPRECATED
	ref_rt rt_ssfx_ssr;
	ref_rt rt_ssfx_water;
	ref_rt rt_ssfx_water_waves;
    ref_rt rt_ssfx_water_waves_tmp;
	ref_rt rt_ssfx_ao;
	ref_rt rt_ssfx_il;

	ref_rt rt_ssfx_sss;
	ref_rt rt_ssfx_sss_ext;
	ref_rt rt_ssfx_sss_ext2;
	ref_rt rt_ssfx_sss_tmp;
	ref_rt rt_ssfx_bloom1;
	ref_rt rt_ssfx_bloom_emissive;
	ref_rt rt_ssfx_bloom_lens;
	ref_rt rt_ssfx_rain;
    ref_rt rt_ssfx_rain_ripples;
    ref_rt rt_ssfx_rain_ripples_prev;
	ref_rt rt_ssfx_volumetric;
	ref_rt rt_ssfx_volumetric_tmp;

	ref_rt rt_ssfx_bloom_tmp2;
	ref_rt rt_ssfx_bloom_tmp4;
	ref_rt rt_ssfx_bloom_tmp8;
	ref_rt rt_ssfx_bloom_tmp16;
	ref_rt rt_ssfx_bloom_tmp32;
	ref_rt rt_ssfx_bloom_tmp64;

	ref_rt rt_ssfx_bloom_tmp32_2;
	ref_rt rt_ssfx_bloom_tmp16_2;
	ref_rt rt_ssfx_bloom_tmp8_2;
	ref_rt rt_ssfx_bloom_tmp4_2;

	//ref_rt rt_ssfx_taa;
	ref_rt rt_ssfx_taa_pv_frame;
	ref_rt rt_ssfx_motion_vectors;
    ref_rt rt_ssfx_taa_data;

	ref_rt rt_ssfx_prevPos;
    ref_rt rt_ssfx_3dssmask;

    ref_shader s_ssfx_3dss_mask;
    ref_shader s_ssfx_3dss_edge;
    ref_shader s_ssfx_dlss;
    ref_shader s_ssfx_ice;
    ref_shader s_ssfx_terrain;
	ref_shader s_ssfx_water;
	ref_shader s_ssfx_water_blur;
	ref_shader s_ssfx_water_ssr;
	ref_shader s_ssfx_ao;
	//ref_shader s_ssfx_hud[5]; // SSS23: DEPRECATED

	Fmatrix Matrix_previous, Matrix_current, Matrix_Prev_to_Cur;
	//Fmatrix Matrix_HUD_previous, Matrix_HUD_current;
	Fvector3 Position_previous;
	//bool RVelocity;

	ref_rt rt_tempzb; // Redotix99: for 3D Shader Based Scopes
	ref_rt rt_bus_mask; // shader bus mask, R32F, tag times 2^-24
	ref_rt rt_bus_object_id; // shader bus object ids, R32F, id + 1 times 2^-24
	ref_rt rt_bus_mask_layer; // shader bus mask layer, R32F, layer bits times 2^-24
	ref_rt rt_bus_particle_mask; // shader bus particle tags, R32F, tag times 2^-24
	ref_rt rt_bus_cover_mask; // shader bus forward and hidden coverage tags, R32F, tag times 2^-24
	ref_rt rt_bus_cover_object_id; // shader bus forward and hidden coverage ids, R32F, id + 1 times 2^-24
	ref_rt rt_bus_cover_layer; // shader bus forward and hidden coverage layer, R32F, layer bits times 2^-24
	ref_rt rt_bus_hidden_depth; // shader bus hidden coverage depth, D24S8, the scene depth and hidden tagged objects
	ref_shader s_bus_hidden_resolve; // the scene depth into the hidden coverage depth inside a rectangle
	ref_geom& bus_quad() { return g_combine; } // the screen quad geometry, for the bus passes drawn outside the target
	ref_ps s_bus_mask;
	ref_ps s_bus_mask_particle;
	ref_ps s_bus_mask_particle_add;
	ref_ps s_bus_mask_particle_alpha_add;
	ref_ps s_bus_mask_cutout;
	ref_ps s_bus_mask_blend;
	ID3DBlendState* bs_bus_mask = nullptr;

	ref_shader s_ssfx_dumb;

	//	Igor: for async screenshots
	ID3DTexture2D* t_ss_async; //32bit		(r,g,b,a) is situated in the system memory

	// Textures
	ID3DTexture3D* t_material_surf;
	ref_texture t_material;

	ID3DTexture2D* t_noise_surf [TEX_jitter_count];
	ref_texture t_noise [TEX_jitter_count];
	ID3DTexture2D* t_noise_surf_mipped;
	ref_texture t_noise_mipped;
private:
	// OCCq

	ref_shader s_occq;
	ref_shader s_sunshafts;
	// SSAO
	ref_rt rt_ssao_temp;
	ref_rt rt_half_depth;
	ref_shader s_ssao;
	ref_shader s_ssao_msaa[8];
	ref_shader s_hdao_cs;
	ref_shader s_hdao_cs_msaa;



	// Accum
	ref_shader s_accum_mask;
	ref_shader s_accum_direct;
	ref_shader s_accum_direct_volumetric;
	ref_shader s_accum_direct_volumetric_minmax;
	ref_shader s_accum_point;
	ref_shader s_accum_spot;
	ref_shader s_accum_reflected;
	ref_shader s_accum_volume;
	ref_shader s_blur;
	ref_shader s_dof;
	ref_shader s_pp_bloom;
	ref_shader s_gasmask_drops;
	ref_shader s_gasmask_dudv;
	ref_shader s_nightvision;
	ref_shader s_fakescope; //crookr
	ref_shader s_heatvision; //--DSR-- HeatVision
	ref_shader s_smaa;

	ref_shader s_lut;
	//	generate min/max
	ref_shader s_create_minmax_sm;

	//	DX10 Rain
	ref_shader s_rain;

	ref_shader s_rain_msaa[8]; // up to 8 shaders for DX10.0 support
	ref_shader s_accum_direct_volumetric_msaa[8];
	ref_shader s_accum_mask_msaa[8];
	ref_shader s_accum_direct_msaa[8];
	ref_shader s_mark_msaa_edges;
	ref_shader s_accum_point_msaa[8];
	ref_shader s_accum_spot_msaa[8];
	ref_shader s_accum_reflected_msaa[8];
	ref_shader s_accum_volume_msaa[8];

	// Screen Space Shaders Stuff
    ref_shader s_ssfx_special_pos;
	ref_shader s_ssfx_fog_scattering;
	ref_shader s_ssfx_motion_blur;
	ref_shader s_ssfx_taa;
	ref_shader s_ssfx_rain;
	ref_shader s_ssfx_bloom;
	ref_shader s_ssfx_bloom_lens;
	ref_shader s_ssfx_bloom_upsample;
	ref_shader s_ssfx_bloom_downsample;
	ref_shader s_ssfx_sss_ext;
	ref_shader s_ssfx_sss;

	ref_shader s_ssfx_ssr;
	ref_shader s_ssfx_volumetric_blur;

	ref_geom g_accum_point;
	ref_geom g_accum_spot;
	ref_geom g_accum_omnipart;
	ref_geom g_accum_volumetric;

	ID3DVertexBuffer* g_accum_point_vb;
	ID3DIndexBuffer* g_accum_point_ib;

	ID3DVertexBuffer* g_accum_omnip_vb;
	ID3DIndexBuffer* g_accum_omnip_ib;

	ID3DVertexBuffer* g_accum_spot_vb;
	ID3DIndexBuffer* g_accum_spot_ib;

	ID3DVertexBuffer* g_accum_volumetric_vb;
	ID3DIndexBuffer* g_accum_volumetric_ib;

	// Bloom
	ref_geom g_bloom_build;
	ref_geom g_bloom_filter;
	ref_shader s_bloom_dbg_1;
	ref_shader s_bloom_dbg_2;
	ref_shader s_bloom;
	ref_shader s_bloom_msaa;
	float f_bloom_factor;

	// HDR10
	ref_shader s_hdr10_bloom_downsample;
	ref_shader s_hdr10_bloom_blur;
	ref_shader s_hdr10_bloom_upsample;
	
	ref_shader s_hdr10_lens_flare_downsample;
	ref_shader s_hdr10_lens_flare_fgen;
	ref_shader s_hdr10_lens_flare_blur;
	ref_shader s_hdr10_lens_flare_upsample;

	// Luminance
	ref_shader s_luminance;
	float f_luminance_adapt;

	// Combine
	ref_geom g_KD;
	ref_geom g_combine;
	ref_geom g_combine_VP; // xy=p,zw=tc
	ref_geom g_combine_2UV;
	ref_geom g_combine_cuboid;
	ref_geom g_aa_blur;
	ref_geom g_aa_AA;
	ref_shader s_combine_dbg_0;
	ref_shader s_combine_dbg_1;
	ref_shader s_combine_dbg_Accumulator;
	ref_shader s_combine;
	ref_shader s_combine_msaa[8];
	ref_shader s_combine_volumetric;
public:
	ref_shader s_postprocess;
	ref_shader s_postprocess_msaa;
	ref_geom g_postprocess;
	ref_shader s_menu;
	ref_geom g_menu;
	ref_shader s_ui_icons[6];
	ref_shader s_ui_3d_icons_postprocess;
private:
	float im_noise_time;
	u32 im_noise_shift_w;
	u32 im_noise_shift_h;

	float param_blur;
	float param_gray;
	float param_duality_h;
	float param_duality_v;
	float param_noise;
	float param_noise_scale;
	float param_noise_fps;
	u32 param_color_base;
	u32 param_color_gray;
	Fvector param_color_add;

	//	Color mapping
	float param_color_map_influence;
	float param_color_map_interpolate;
	ColorMapManager color_map_manager;

	//	Igor: used for volumetric lights
	bool m_bHasActiveVolumetric;
	bool m_bHasActiveVolumetric_spot;
public:
	CRenderTarget();
	~CRenderTarget();
	void accum_point_geom_create();
	void accum_point_geom_destroy();
	void accum_omnip_geom_create();
	void accum_omnip_geom_destroy();
	void accum_spot_geom_create();
	void accum_spot_geom_destroy();
	//	Igor: used for volumetric lights
	void accum_volumetric_geom_create();
	void accum_volumetric_geom_destroy();

	void u_stencil_optimize(eStencilOptimizeMode eSOM = SO_Light);
	void u_compute_texgen_screen(Fmatrix& dest);
	void u_compute_texgen_jitter(Fmatrix& dest);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, const ref_rt& _4, ID3DDepthStencilView* zb);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, const ref_rt& _3, ID3DDepthStencilView* zb);
	void u_setrt(const ref_rt& _1, const ref_rt& _2, ID3DDepthStencilView* zb);
	void u_setrt(u32 W, u32 H, ID3DRenderTargetView* _1, ID3DRenderTargetView* _2, ID3DRenderTargetView* _3,
	             ID3DDepthStencilView* zb);
	void u_calc_tc_noise(Fvector2& p0, Fvector2& p1);
	void u_calc_tc_duality_ss(Fvector2& r0, Fvector2& r1, Fvector2& l0, Fvector2& l1);
	BOOL u_need_PP();
	bool u_need_CM();
	BOOL u_DBT_enable(float zMin, float zMax);
	void u_DBT_disable();
	void phase_sunshafts();
	void phase_blur();
	void phase_pp_bloom();
	void phase_dof();
	void phase_gasmask_drops();
	void phase_gasmask_dudv();
	void phase_nightvision();
	void phase_fakescope(); //crookr
	void phase_heatvision(); //--DSR-- HeatVision
	void phase_3DSSReticle(); // Redotix99: for 3D Shader Based Scopes
	void phase_lut();
	void phase_smaa();
	void phase_scene_prepare();
	void phase_scene_begin();
	void phase_scene_end();
	void phase_occq();
	void phase_ssao();
	void phase_hdao();
	void phase_bus(u32 stage);
	void phase_downsamp();
	void phase_wallmarks();
	void phase_smap_direct(light* L, u32 sub_phase);
	void phase_smap_direct_tsh(light* L, u32 sub_phase);
	void phase_smap_spot_clear();
	void phase_smap_spot(light* L);
	void phase_smap_spot_tsh(light* L);
	void phase_accumulator();
	void phase_vol_accumulator();
	void shadow_direct(light* L, u32 dls_phase);

	// SSS Stuff
    void phase_ssfx_build_terrain();
    void phase_ssfx_special_pos();
    void phase_ssfx_upscale_pos();
    void phase_ssfx_dlss_sharp();
    void init_ssfx_dlss();
    void phase_ssfx_dlss();
    void init_ssfx_fsr();
    void phase_ssfx_fsr();

	void phase_ssfx_taa();
	void phase_ssfx_motion_blur();
	void phase_ssfx_fog_scattering();
	void phase_ssfx_rain(); // Bloom PP
    void phase_ssfx_rain_ripples();
	void phase_ssfx_bloom(); // Bloom PP
	void phase_ssfx_sss(); // SSS
	void phase_ssfx_sss_ext(light_Package& LP); // SSS Spot lights

	void phase_ssfx_ssr(); // SSR Phase
	void phase_ssfx_volumetric_blur(); // Volumetric Blur
	// Water Blur. VR passes the part of the half-size target the reflections
	// can reach; the rest is left at the black blurring there would give.
	void phase_ssfx_water_blur(const Irect* scissor = nullptr);
	void phase_ssfx_water_waves(); // Water Waves
	void phase_ssfx_ao(); // AO
	void phase_ssfx_il(); // IL
	void set_viewport_size(ID3DDeviceContext* dev, float w, float h);

	// HDR10
	void phase_hdr10_bloom();
	void phase_hdr10_lens_flare();

	//	Generates min/max sm
	void create_minmax_SM();

	void phase_rain();
	void draw_rain(light& RainSetup);

	void mark_msaa_edges();

	bool need_to_render_sunshafts();
	bool use_minmax_sm_this_frame();

	BOOL enable_scissor(light* L); // true if intersects near plane
	void enable_dbt_bounds(light* L);

	void disable_aniso();

	void draw_volume(light* L);
	void accum_direct(u32 sub_phase);
	void accum_direct_cascade(u32 sub_phase, Fmatrix& xform, Fmatrix& xform_prev, float fBias);
	void accum_direct_f(u32 sub_phase);
	void accum_direct_lum();
	void accum_direct_blend();
	void accum_direct_volumetric(u32 sub_phase, const u32 Offset, const Fmatrix& mShadow);
	void accum_point(light* L);
	void accum_spot(light* L);
	void accum_reflected(light* L);
	//	Igor: for volumetric lights
	void accum_volumetric(light* L);
	void phase_bloom();
	void phase_luminance();
	void phase_combine();
	void phase_combine_volumetric();
	void phase_ui_3d_icons_postprocess();
	void phase_pp();

	virtual void set_blur(float f) { param_blur = f; }
	virtual void set_gray(float f) { param_gray = f; }
	virtual void set_duality_h(float f) { param_duality_h = _abs(f); }
	virtual void set_duality_v(float f) { param_duality_v = _abs(f); }
	virtual void set_noise(float f) { param_noise = f; }
	virtual void set_noise_scale(float f) { param_noise_scale = f; }
	virtual void set_noise_fps(float f) { param_noise_fps = _abs(f) + EPS_S; }
	virtual void set_color_base(u32 f) { param_color_base = f; }
	virtual void set_color_gray(u32 f) { param_color_gray = f; }
	virtual void set_color_add(const Fvector& f) { param_color_add = f; }

	virtual u32 get_width() { return dwWidth; }
	virtual u32 get_height() { return dwHeight; }

	virtual void set_cm_imfluence(float f) { param_color_map_influence = f; }
	virtual void set_cm_interpolate(float f) { param_color_map_interpolate = f; }

	virtual void set_cm_textures(const shared_str& tex0, const shared_str& tex1)
	{
		color_map_manager.SetTextures(tex0, tex1);
	}

	//	Need to reset stencil only when marker overflows.
	//	Don't clear when render for the first time
	void reset_light_marker(bool bResetStencil = false);
	void increment_light_marker();

	void DoAsyncScreenshot();

#ifdef DEBUG
	IC void						dbg_addline				(Fvector& P0, Fvector& P1, u32 c)					{
		dbg_lines.push_back		(dbg_line_t());
		dbg_lines.back().P0		= P0;
		dbg_lines.back().P1		= P1;
		dbg_lines.back().color	= c;
	}
	IC void						dbg_addplane			(Fplane& P0,  u32 c)								{
		dbg_planes.push_back(P0);
	}
#else
	IC void dbg_addline(Fvector& P0, Fvector& P1, u32 c)
	{
	}

	IC void dbg_addplane(Fplane& P0, u32 c)
	{
	}
#endif
};
