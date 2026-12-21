#include "stdafx.h"
#include "HUDManager.h"
#include "hudtarget.h"
#include "actor.h"
#include "../xrEngine/igame_level.h"
#include "../xrEngine/xr_input.h"
#include "../xrEngine/gamemtllib.h"
#include "MainMenu.h"
#include "grenade.h"
#include "spectator.h"
#include "Car.h"
#include "UIGameCustom.h"
#include "UICursor.h"
#include "string_table.h"
#include "game_cl_base.h"
#ifdef	DEBUG
#include "phdebug.h"
#endif

#include "Flashlight.h"
#include "Inventory.h"
#include "map_manager.h"
#include "player_hud.h"
#include "Weapon.h"
#include "VrWeaponInteraction.h"
#include "VrBodySlots.h"
#include "../xrEngine/Vr/vr_gameplay.h"
#include "script_attachment_manager.h"
#include "UI3dStatic.h"

extern CUIGameCustom* CurrentGameUI()
{
	return g_hud ? HUD().GetGameUI() : nullptr;
}

CFontManager::CFontManager()
{
	Device.seqDeviceReset.Add(this, REG_PRIORITY_HIGH);

	m_all_fonts.push_back(&pFontMedium); // used cpp
	m_all_fonts.push_back(&pFontDI); // used cpp
	m_all_fonts.push_back(&pFontArial14); // used xml
	m_all_fonts.push_back(&pFontGraffiti19Russian);
	m_all_fonts.push_back(&pFontGraffiti22Russian);
	m_all_fonts.push_back(&pFontLetterica16Russian);
	m_all_fonts.push_back(&pFontLetterica18Russian);
	m_all_fonts.push_back(&pFontGraffiti32Russian);
	m_all_fonts.push_back(&pFontGraffiti50Russian);
	m_all_fonts.push_back(&pFontLetterica25);
	m_all_fonts.push_back(&pFontStat);

	FONTS_VEC_IT it = m_all_fonts.begin();
	FONTS_VEC_IT it_e = m_all_fonts.end();
	for (; it != it_e; ++it)
		(**it) = NULL;

	InitializeFonts();
}

// VR: the font PDA messages are drawn in (vr_message_text_size): a copy of
// the large Letterica (the sharpest glyphs) at a height of its own, so no
// other text changes size. Drawn with the manager's fonts (m_all_fonts,
// which also deletes it) and initialized again with them on a reset.
static CGameFont* s_vr_message_font = nullptr;
static float s_vr_message_height = 0.f;
static const char* const vr_message_font_section = "ui_font_letter_25";
CGameFont* VrMessageFont(float height)
{
	CFontManager& fonts = UI().Font();
	if (!s_vr_message_font)
	{
		fonts.InitializeFont(s_vr_message_font, vr_message_font_section);
		fonts.m_all_fonts.push_back(&s_vr_message_font);
	}
	s_vr_message_height = height;
	s_vr_message_font->SetHeight(height);
	return s_vr_message_font;
}

void CFontManager::InitializeFonts()
{
	if (s_vr_message_font)
	{
		InitializeFont(s_vr_message_font, vr_message_font_section);
		if (s_vr_message_height > 0.f) s_vr_message_font->SetHeight(s_vr_message_height);
	}
	InitializeFont(pFontMedium, "hud_font_medium");
	InitializeFont(pFontDI, "hud_font_di", CGameFont::fsGradient | CGameFont::fsDeviceIndependent);
	InitializeFont(pFontArial14, "ui_font_arial_14");
	InitializeFont(pFontGraffiti19Russian, "ui_font_graffiti19_russian");
	InitializeFont(pFontGraffiti22Russian, "ui_font_graffiti22_russian");
	InitializeFont(pFontLetterica16Russian, "ui_font_letterica16_russian");
	InitializeFont(pFontLetterica18Russian, "ui_font_letterica18_russian");
	InitializeFont(pFontGraffiti32Russian, "ui_font_graff_32");
	InitializeFont(pFontGraffiti50Russian, "ui_font_graff_50");
	InitializeFont(pFontLetterica25, "ui_font_letter_25");
	InitializeFont(pFontStat, "stat_font", CGameFont::fsDeviceIndependent);
	pFontStat->SetInterval(0.75f, 1.0f);
}

LPCSTR CFontManager::GetFontTexName(LPCSTR section) { return GetFontTextureName(section); }

void CFontManager::InitializeFont(CGameFont*& F, LPCSTR section, u32 flags)
{
	LPCSTR font_tex_name = GetFontTexName(section);
	R_ASSERT(font_tex_name);
	LPCSTR sh_name = pSettings->r_string(section, "shader");
	if (!F)
		F = xr_new<CGameFont>(sh_name, font_tex_name, flags);
	else
		F->Initialize(sh_name, font_tex_name);

#ifdef DEBUG
    F->m_font_name = section;
#endif
}

CFontManager::~CFontManager()
{
	Device.seqDeviceReset.Remove(this);
	FONTS_VEC_IT it = m_all_fonts.begin();
	FONTS_VEC_IT it_e = m_all_fonts.end();
	for (; it != it_e; ++it)
		xr_delete(**it);
}

void CFontManager::Render()
{
	FONTS_VEC_IT it = m_all_fonts.begin();
	FONTS_VEC_IT it_e = m_all_fonts.end();
	for (; it != it_e; ++it)
		(**it)->OnRender();
}

void CFontManager::OnDeviceReset()
{
	InitializeFonts();
}

//--------------------------------------------------------------------
CHUDManager::CHUDManager() : pUIGame(NULL), m_pHUDTarget(xr_new<CHUDTarget>()), b_online(false)
{
}

//--------------------------------------------------------------------
CHUDManager::~CHUDManager()
{
	OnDisconnected();

	if (pUIGame)
		pUIGame->UnLoad();

	xr_delete(pUIGame);
	xr_delete(m_pHUDTarget);
}

//--------------------------------------------------------------------
void CHUDManager::OnFrame()
{
	if (!psHUD_Flags.is(HUD_DRAW_RT2))
		return;

	if (!b_online)
		return;

	if (pUIGame)
	{
		PROF_EVENT("UIGame::OnFrame", PROF_CAT(UI));
		pUIGame->OnFrame();
	}

	PP.CameraPick();
	// VR: what the player targets is what a free hand points at (the hand
	// that uses), else what the head looks at, not the body camera's line.
	// Scripts read this as the crosshair target (level.get_target_obj).
	if (g_vr_owns_present)
		if (auto* actor = smart_cast<CActor*>(Level().CurrentControlEntity()))
		{
			Fmatrix ray;
			const int hand = actor->m_vr_pickup.use_hand;
			if ((hand >= 0 && vr::HandTransform(hand, true, ray)) || vr::HeadTransform(ray))
			{
				PP.defs.start = ray.c;
				PP.defs.dir = ray.k;
				PP.barrel_matrix = ray;
			}
		}
	g_player_hud->OnFrame();
	DoPick(PP);
}

//--------------------------------------------------------------------
void CHUDManager::Render_First()
{
	if (!psHUD_Flags.is(HUD_WEAPON | HUD_WEAPON_RT | HUD_WEAPON_RT2 | HUD_DRAW_RT2))return;
	if (0 == pUIGame) return;
	CObject* O = g_pGameLevel->CurrentViewEntity();
	if (0 == O) return;
	CActor* A = smart_cast<CActor*>(O);
	if (!A) return;
	if (A && !A->HUDview()) return;

	// only shadow
	::Render->set_Invisible(TRUE);
	::Render->set_Object(O->H_Root());
	O->renderable_Render();
	::Render->set_Invisible(FALSE);
}

bool need_render_hud()
{
	CObject* O = g_pGameLevel ? g_pGameLevel->CurrentViewEntity() : NULL;
	if (0 == O)
		return false;

	CActor* A = smart_cast<CActor*>(O);
	if (A && (!A->HUDview() || !A->g_Alive()))
		return false;

	if (smart_cast<CCar*>(O) || smart_cast<CSpectator*>(O))
		return false;

	return true;
}

void CHUDManager::Render_Last()
{
	if (0 == pUIGame) return;
	if (g_actor) g_actor->RenderCamAttached();
	CObject* O = g_pGameLevel->CurrentViewEntity();
	// Temporary dropped magazines are world props, not a weapon HUD feature.
	// Keep them visible when the active weapon HUD is hidden or another item is selected.
	if (auto* actor = smart_cast<CActor*>(O))
	{
		::Render->set_Object(O->H_Root());
		extern void VrRenderWeaponProps(CActor& actor);
		VrRenderWeaponProps(*actor);
		RenderVrFloorMagazines();
		RenderVrPouch(*actor);
		RenderVrBodySlots(*actor);
		// The tracked arms, every eye, whether or not the body's own box is in
		// view (see CActor::renderable_Render).
		extern bool canRenderLegs(CActor* actor, CHolderCustom* m_holder) noexcept;
		if (g_vr_owns_present && actor->cam_Active()==actor->cam_FirstEye() &&
			canRenderLegs(actor, actor->Holder()))
			actor->m_legs_controller.render();
	}
	if (!psHUD_Flags.is(HUD_WEAPON | HUD_WEAPON_RT | HUD_WEAPON_RT2 | HUD_DRAW_RT2))return;
	if (!need_render_hud()) return;

	// hud itself
	::Render->set_Object(O->H_Root());
	if (auto* actor = smart_cast<CActor*>(O))
		if (auto* weapon = smart_cast<CWeapon*>(actor->inventory().ActiveItem()))
		{
			if (weapon->VrRender()) return;
			// No flat desktop weapon/arm geometry inside the stereo view,
			// including transient tracking failures. A weapon with no VR
			// profile (the knife) is drawn at the hand below.
			if (g_vr_owns_present && weapon->VrSupported()) return;
		}
    if (g_vr_owns_present)
    {
        // The stock bolt/knife HUD includes flat FPS arms. Draw the active
        // item's world visual at the tracked hand instead of that HUD rig:
        // a grenade or bolt in the hand that took it, and not once thrown;
        // a knife in its weapon hand.
        if (auto* actor=smart_cast<CActor*>(O))
            if (auto* item=actor->inventory().ActiveItem())
                if (auto* visual=item->object().Visual())
                {
                    auto* missile=smart_cast<CMissile*>(item);
                    auto* weapon=item->cast_weapon();
                    const int side=missile ? VrMissileHand(*actor) : weapon ? weapon->VrWeaponHand() : 1;
                    Fmatrix hand;
                    // The knife's or binoculars' first-person model, held as
                    // in first person; not the binoculars while looked
                    // through (their view is on lenses at the eyes).
                    auto* hud=weapon ? weapon->HudItemData() : nullptr;
                    if (VrBinocularsAtEyes(*actor)) {}
                    else if (hud && hud->m_model && VrKnifePose(*actor,hand))
                    {
                        ::Render->set_Transform(&hand);
                        ::Render->add_Visual(hud->m_model->dcast_RenderVisual());
                    }
                    // A grenade: its first-person model as its idle's hand
                    // holds it, firm in the fist.
                    else if (missile && missile->HudItemData() && missile->HudItemData()->m_model &&
                        VrMissilePose(*actor,hand))
                    {
                        if (!VrRenderGrenade(*actor))
                        {
                            ::Render->set_Transform(&hand);
                            ::Render->add_Visual(missile->HudItemData()->m_model->dcast_RenderVisual());
                        }
                    }
                    else if ((!missile || !missile->VrThrown()) && side>=0 && !VrBinocularsAtEyes(*actor) &&
                        VrHeldItemPose(side,hand))
                    {
                        ::Render->set_Transform(&hand);
                        ::Render->add_Visual(visual);
                    }
                }
        return;
    }
	::Render->set_HUD(TRUE);
	::Render->set_Object(O->H_Root());
	O->OnHUDDraw(this);
	::Render->set_HUD(FALSE);
}

void CHUDManager::Render_R1_Attachment_UI()
{
	for (auto att : g_pGamePersistent->AttachmentUIsToRender)
		att->RenderUI();

	g_pGamePersistent->AttachmentUIsToRender.clear_not_free();
}


bool CHUDManager::RenderActiveItemUIQuery()
{
	if (!psHUD_Flags.is(HUD_DRAW_RT2))
		return false;

	if (!psHUD_Flags.is(HUD_WEAPON | HUD_WEAPON_RT | HUD_WEAPON_RT2))return false;

	if (!need_render_hud()) return false;

	return (g_player_hud && g_player_hud->render_item_ui_query());
}

bool CHUDManager::RenderCamAttachedUIQuery()
{
	if (!g_actor) return false;

	for (auto& pair : *g_actor->GetAttachments())
	{
		script_attachment* att = pair.second;
		if (att->GetType() == eSA_CamAttached)
			return true;
	}
	return false;
}

void CHUDManager::RenderActiveItemUI()
{
	if (!psHUD_Flags.is(HUD_DRAW_RT2))
		return;

	g_player_hud->render_item_ui();
}

void CHUDManager::RenderCamAttachedUI()
{
	for (auto& pair : *g_actor->GetAttachments())
	{
		script_attachment* att = pair.second;
		if (att->GetType() == eSA_CamAttached)
			att->RenderUI();
	}
}

extern ENGINE_API BOOL bShowPauseString;
//отрисовка элементов интерфейса
void CHUDManager::RenderUI()
{
	PROF_EVENT("CHUDManager::RenderUI", PROF_CAT(UI));
	if (!psHUD_Flags.is(HUD_DRAW_RT2))
		return;

	if (!b_online) return;

	if (true /*|| psHUD_Flags.is(HUD_DRAW | HUD_DRAW_RT)*/)
	{
		CUI3dStatic::PrepareAtlas();
		HitMarker.Render();
		if (pUIGame)
			pUIGame->Render();

		UI().RenderFont();
	}

	// VR: the crosshair would sit at the centre of the head-locked panel and
	// its target from the body camera; the weapon's own sights aim, and the
	// hand rays and item labels name what is pointed at.
	if (!g_vr_owns_present)
		m_pHUDTarget->Render();

	if (Device.Paused() && bShowPauseString)
	{
		CGameFont* pFont = UI().Font().pFontGraffiti50Russian;
		pFont->SetColor(0x80FF0000);
		LPCSTR _str = CStringTable().translate("st_game_paused").c_str();

		Fvector2 _pos;
		_pos.set(UI_BASE_WIDTH / 2.0f, UI_BASE_HEIGHT / 2.0f);
		UI().ClientToScreenScaled(_pos);
		pFont->SetAligment(CGameFont::alCenter);
		pFont->Out(_pos.x, _pos.y, _str);
		pFont->OnRender();
	}
}

void CHUDManager::OnEvent(EVENT E, u64 P1, u64 P2)
{
}

bool CHUDManager::FireposActive()
{
	// If we have an actor...
	CActor* pActor = smart_cast<CActor*>(Level().CurrentEntity());
	if (!pActor)
		return psActorFlags.test(AF_FIREPOS);

	// And a weapon...
	CWeapon* pWeapon = smart_cast<CWeapon*>(pActor->inventory().ActiveItem());
	if (!pWeapon)
		return psActorFlags.test(AF_FIREPOS);

	if (!pWeapon->GetFirepos())
		return false;

	// Firepos is active if a setting matches its respective zoom state
	float zFac = pWeapon->GetZRotatingFactor();
	return (psActorFlags.test(AF_FIREPOS) && zFac < 1.f)
		|| (psActorFlags.test(AF_FIREPOS_ZOOM) && zFac >= 1.f);
}

bool CHUDManager::AimposActive()
{
	// If we have an actor...
	CActor* pActor = smart_cast<CActor*>(Level().CurrentEntity());
	if (!pActor)
		return psActorFlags.test(AF_AIMPOS);

	// And a weapon...
	CWeapon* pWeapon = smart_cast<CWeapon*>(pActor->inventory().ActiveItem());
	if (!pWeapon)
		return psActorFlags.test(AF_AIMPOS);

	if (!pWeapon->GetAimpos())
		return false;

	// Firepos is active if a setting matches its respective zoom state
	float zFac = pWeapon->GetZRotatingFactor();
	return (psActorFlags.test(AF_AIMPOS) && zFac < 1.f)
		|| (psActorFlags.test(AF_AIMPOS_ZOOM) && zFac >= 1.f);
}

ICF static BOOL pick_trace_callback(collide::rq_result& result, LPVOID params)
{
	SPickParam* pp = (SPickParam*)params;
	//	collide::rq_result* RQ	= pp->RQ;
	++pp->pass;

	if (result.O)
	{
		pp->result = result;
		return FALSE;
	}
	else
	{
		//получить треугольник и узнать его материал
		CDB::TRI* T = Level().ObjectSpace.GetStaticTris() + result.element;

		SGameMtl* mtl = GMLib.GetMaterialByIdx(T->material);
		pp->power *= mtl->fVisTransparencyFactor;
		if (pp->power > 0.34f)
		{
			return TRUE;
		}
		//.		if (mtl->Flags.is(SGameMtl::flPassable)) 
		//.			return TRUE;
	}
	pp->result = result;
	return FALSE;
}

bool CHUDManager::DoPick(SPickParam& pp)
{
	VERIFY(!fis_zero(pp.defs.dir.square_magnitude()));

	pp.result.set(NULL, pp.defs.range, -1);
	pp.power = 1.0f;
	pp.pass = 0;

	collide::rq_results rqr;
	rqr.r_clear();
	return Level().ObjectSpace.RayQuery(
		rqr,
		pp.defs,
		pick_trace_callback,
		&pp,
		NULL,
		Level().CurrentEntity()
	);
}

void CHUDManager::SetCrosshairDisp(float dispf, float disps)
{
	m_pHUDTarget->SetDispersion(psHUD_Flags.test(HUD_CROSSHAIR_DYNAMIC) ? dispf : disps);
}

#ifdef DEBUG
void CHUDManager::SetFirstBulletCrosshairDisp(float fbdispf)
{
    m_pHUDTarget->GetHUDCrosshair().SetFirstBulletDispertion(fbdispf);
}
#endif

void CHUDManager::ShowCrosshair(bool show)
{
	m_pHUDTarget->ShowCrosshair(show);
}

void CHUDManager::HitMarked(int idx, float power, const Fvector& dir)
{
	HitMarker.Hit(dir);
	clamp(power, 0.0f, 1.0f);
	pInput->feedback(u16(iFloor(u16(-1) * power)), u16(iFloor(u16(-1) * power)), 0.5f);
}

bool CHUDManager::AddGrenade_ForMark(CGrenade* grn)
{
	return HitMarker.AddGrenade_ForMark(grn);
}

void CHUDManager::Update_GrenadeView(Fvector& pos_actor)
{
	HitMarker.Update_GrenadeView(pos_actor);
}

void CHUDManager::SetHitmarkType(LPCSTR tex_name)
{
	HitMarker.InitShader(tex_name);
}

void CHUDManager::SetGrenadeMarkType(LPCSTR tex_name)
{
	HitMarker.InitShader_Grenade(tex_name);
}

// ------------------------------------------------------------------------------------

#include "ui\UIMainInGameWnd.h"
extern CUIXml* pWpnScopeXml;
extern CUIXml* g_uiSpotXml;

void CHUDManager::Load()
{
	if (!pUIGame)
	{
		pUIGame = Game().createGameUI();
	}
	else
	{
		pUIGame->SetClGame(&Game());
	}
}

void CHUDManager::OnScreenResolutionChanged()
{
	pUIGame->HideShownDialogs();

	xr_delete(pWpnScopeXml);
	xr_delete(g_uiSpotXml);

	pUIGame->UnLoad();

	Level().MapManager().ReloadSpots();

	pUIGame->Load();

	pUIGame->OnConnected();

	::luabind::functor<bool> funct;
	if (ai().script_engine().functor("_G.CHUDManager_OnScreenResolutionChanged", funct))
		funct();
}

void CHUDManager::OnDisconnected()
{
	b_online = false;
	if (pUIGame)
		Device.seqFrame.Remove(pUIGame);
}

void CHUDManager::OnConnected()
{
	if (b_online) return;
	b_online = true;
	if (pUIGame)
		Device.seqFrame.Add(pUIGame, REG_PRIORITY_LOW - 1000);
}

void CHUDManager::net_Relcase(CObject* obj)
{
	if (PP.result.O == obj)
		PP.result.O = NULL;

	HitMarker.net_Relcase(obj);

	VERIFY(g_player_hud);
	g_player_hud->net_Relcase(obj);

#ifdef	DEBUG
    DBG_PH_NetRelcase( obj );
#endif
}

CDialogHolder* CurrentDialogHolder()
{
	if (MainMenu()->IsActive())
		return MainMenu();
	else
		return HUD().GetGameUI();
}
