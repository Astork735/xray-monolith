// A weapon's VR profile: loaded from the overrides or derived from its model,
// animations and config (never its rate of fire), measured once it is the player's.
#include "stdafx.h"
#include "VrWeaponInteraction.h"
#include "VrWeaponPose.h"
#include "VrReloadDerivation.h"
#include "VrMagazineWayIn.h"
#include "VrSupportAction.h"
#include "VrInteractionCompat.h"
#include "VrWeaponNames.h"
#include "VrBodySlots.h"
#include "VrSaveLedger.h"
#include "Bolt.h"
#include "WeaponAmmo.h"
#include "ai_object_location.h"
#include "Weapon.h"
#include "WeaponMagazined.h"
#include "WeaponPistol.h"
#include "WeaponRevolver.h"
#include "WeaponKnife.h"
#include "WeaponBinoculars.h"
#include "xr_level_controller.h"
#include "Actor.h"
#include "inventory.h"
#include "PhysicsShellHolder.h"
#include "Level.h"
#include "game_cl_base.h"
#include "player_hud.h"
#include "HUDManager.h"
#include "UIGameCustom.h"
#include "ai_space.h"
#include "script_engine.h"
#include "script_game_object.h"
#include "../xrEngine/CameraBase.h"
#include "../xrEngine/xr_input.h"
#include "../xrEngine/Vr/vr_gameplay.h"
#include "../xrEngine/Vr/vr_stereo.h"
#include "../Include/xrRender/Kinematics.h"
#include "../Include/xrRender/DrawUtils.h"
#include "../xrEngine/Vr/vr_overlay_draw.h"
#include "../xrEngine/bone.h"
#include "../xrEngine/EnnumerateVertices.h"
#include "WeaponShotgun.h"
#include "WeaponBM16.h"
#include "WeaponRG6.h"
#include "WeaponRPG7.h"
#include "../Include/xrRender/KinematicsAnimated.h"
#include "ClimableObject.h"
#include "../xrphysics/Extendedgeom.h"
#include "../xrPhysics/PhysicsShell.h"
#include "CharacterPhysicsSupport.h"
#include "PHMovementControl.h"
#include "xrServer_Objects_ALife_Items.h"
#include "VrWeaponInteractionInternal.h"
using namespace vrwi;

bool CVrWeaponInteraction::LoadProfile()
{
    // Binoculars are a magazine weapon to the game, but no gun: deriving a
    // gun from their model held them reversed in the hand and took them off
    // the belt-item path that looks through them (VrBodySlots.cpp).
    if (!m_weapon.cast_weapon_magazined() || smart_cast<CWeaponBinoculars*>(&m_weapon)) return false;
    // Whether the weapon is held in one hand (VrHandgun).
    m_handgun=VrHandgun(m_weapon);
    m_pistol_handgun=m_handgun && smart_cast<CWeaponPistol*>(&m_weapon)!=nullptr;
    xr_string section="vr_wpn_";
    section+=m_weapon.cNameSect().c_str();
    if (!pSettings->section_exist(m_weapon.HudSection()) ||
        !pSettings->line_exist(m_weapon.HudSection(),"item_visual"))
    {
        Msg("! [VR weapon] %s: HUD visual is unavailable",section.c_str());
        return false;
    }
    m_profile.section=section.c_str();
    m_profile.visual=pSettings->r_string(m_weapon.HudSection(),"item_visual");
    if (pSettings->line_exist(m_weapon.HudSection(),"fire_point"))
        m_profile.muzzle=pSettings->r_fvector3(m_weapon.HudSection(),"fire_point");
    if (pSettings->line_exist(m_weapon.HudSection(),"shell_point"))
    {
        m_profile.shell_point=pSettings->r_fvector3(m_weapon.HudSection(),"shell_point");
        // A point parked far off the model (the MP-133's -50,-50,-50) hides
        // the native shell particles because the shot animation shows the
        // case: it is no ejection port.
        if (m_profile.shell_point.magnitude()>1.5f)
        {
            Msg("* [VR weapon] %s: shell_point (%.1f %.1f %.1f) is off the model; not used as the ejection port",
                section.c_str(),m_profile.shell_point.x,m_profile.shell_point.y,m_profile.shell_point.z);
            m_profile.shell_point.set(0.f,0.f,0.f);
        }
    }
    // Every weapon is derived: grip, muzzle and magazine from the HUD
    // model's own bones and meshes when it is first loaded (AutoProfile).
    // The hand-written PM, AK-74 and USP profiles were retired: GAMMA's
    // models already failed them, and the derived path covers them.
    m_profile.automatic=true;
    m_profile.grip_offset.set(0.f,0.f,0.f);
    m_profile.detachable=m_profile.chamber=m_profile.slide_stop=false;
    m_profile.cycle_travel=0.f;
    m_basic_magazine=PistolHandgun();
    if (m_basic_magazine)
    {
        m_profile.mag_box_center.set(0.f,0.f,0.f);
        m_profile.mag_box_half.set(0.018f,0.053f,0.012f);
        m_profile.mag_base.set(0.f,-0.045f,0.065f);
    }
    m_profile.locks_on_empty=false;
    Msg("* [VR weapon] %s: deriving the profile from the HUD model",section.c_str());
    return true;
}

namespace
{
// A model's sight meshes (its glass, and meshes with a sight texture,
// [vr_derivation] sight_textures), their bind-space boxes 3 mm larger.
xr_vector<Fbox> SightMeshBoxes(IKinematics& model)
{
    xr_vector<Fbox> boxes;
    IRenderVisual* visual=model.dcast_RenderVisual();
    xr_vector<IRenderVisual*>* children=visual ? visual->get_children() : nullptr;
    if (!children) return boxes;
    for (IRenderVisual* child:*children)
    {
        if (!child) continue;
        LPCSTR shader=child->getDebugShader();
        LPCSTR texture=child->getDebugTexture();
        bool dot=false, soft=false;
        if (SightGlass(shader,texture,dot,soft) || (texture && NameHasAny(texture,VrNames().sight_textures)))
        {
            Fbox box=child->getVisData().box;
            box.grow(0.003f);
            boxes.push_back(box);
        }
    }
    return boxes;
}
// Bounds of the vertices outside every one of the boxes.
struct BoundsOutside : public SEnumVerticesCallback
{
    BoneBounds bounds;
    const xr_vector<Fbox>& skip;
    explicit BoundsOutside(const xr_vector<Fbox>& boxes) : skip(boxes) {}
    void operator()(const Fvector& p) override
    {
        for (const Fbox& box:skip) if (box.contains(p)) return;
        bounds(p);
    }
};
// A hinged part's mesh with what hangs under it, less the sights mounted on
// it: their bones ([vr_derivation] sight_bones; GAMMA's M249 carries its
// scope under its top cover) and their meshes (its EOTech and G33 are
// skinned to the cover itself). A hand closing on the sight took the cover.
bool MeasurePartShape(IKinematics& model, u16 part, Fbox& box, const xr_vector<Fbox>& sights)
{
    BoundsOutside outside(sights);
    for (u16 id=0;id<model.LL_BoneCount();++id)
    {
        if (!Descends(model,id,part)) continue;
        bool sight=false;
        for (u16 a=id;a!=part && a<model.LL_BoneCount() && !sight;a=model.LL_GetData(a).GetParentID())
            sight=NameHasAny(model.LL_BoneName_dbg(a),VrNames().sight_bones);
        if (!sight) model.EnumBoneVertices(outside,id);
    }
    box=outside.bounds.box;
    return outside.bounds.count>0;
}
// Each bone's own mesh (bind space, 5 mm voxels), gathered once for the
// nearest-mesh queries below.
struct BoneMeshes
{
    xr_vector<xr_vector<Fvector>> points;
    explicit BoneMeshes(IKinematics& model)
    {
        points.resize(model.LL_BoneCount());
        for (u16 id=0;id<model.LL_BoneCount();++id)
        {
            CloudCollector collector(points[id]);
            model.EnumBoneVertices(collector,id);
        }
    }
    // The bone whose mesh, each bone posed by pose(id) (model space) from
    // its bind place, lies nearest `at`; BI_NONE for none. skip(id) leaves a
    // bone out.
    template<class Pose, class Skip>
    u16 Nearest(const xr_vector<Fmatrix>& bind, Pose pose, Skip skip, const Fvector& at, float& distance) const
    {
        u16 best=BI_NONE;
        float nearest=flt_max;
        for (u16 id=0;id<points.size() && id<bind.size();++id)
        {
            if (points[id].empty() || skip(id)) continue;
            Fmatrix skin; skin.mul_43(pose(id),Fmatrix().invert(bind[id]));
            for (const Fvector& p:points[id])
            {
                Fvector q; skin.transform_tiny(q,p);
                const float d=q.distance_to_sqr(at);
                if (d<nearest) { nearest=d; best=id; }
            }
        }
        distance=best!=BI_NONE ? _sqrt(nearest) : flt_max;
        return best;
    }
};
}
void CVrWeaponInteraction::SetBeltChain(IKinematics& model, const xr_vector<u16>& chain)
{
    const u16 count=model.LL_BoneCount();
    m_profile.belt_chain_ids.assign(chain.begin(),chain.end());
    // Each bone moves with the nearest link above it (the rounds on a
    // GAMMA RPD's mesh-less joints).
    m_profile.belt_link_of.assign(count,-1);
    for (u16 id=0;id<count;++id)
        for (u16 a=id; a<count; a=model.LL_GetData(a).GetParentID())
        {
            const auto at=std::find(chain.begin(),chain.end(),a);
            if (at!=chain.end()) { m_profile.belt_link_of[id]=s16(at-chain.begin()); break; }
        }
}
void CVrWeaponInteraction::AutoProfile(IKinematics& model)
{
    m_profile.automatic=false;
    m_profile.derived=true;
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    LPCSTR hud=m_weapon.HudSection().c_str();
    // The weapon at rest as the flat-screen game shows it: the idle's first
    // frame. Its points (fire_point on fire_bone, ...) are authored there.
    // VR draws the bind pose; a point is carried into it through the bone
    // whose mesh is nearest it in the idle, so it keeps its place on that
    // mesh. For most models this is the bind place itself; a GAMMA model
    // whose idle moves the fire bone off the barrel (the Thompsons) had its
    // muzzle on the trigger or at the origin.
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    const VrSampledClip* idle=clips.Bones()==count ? clips.Idle() : nullptr;
    // A bone the idle scales away (a hidden part) has no place in it.
    const auto shown=[&](u16 id)
    {
        if (!idle) return true;
        const Fmatrix& m=idle->At(0,id);
        return fsimilar(m.i.magnitude(),1.f,0.01f) && fsimilar(m.j.magnitude(),1.f,0.01f) &&
            fsimilar(m.k.magnitude(),1.f,0.01f);
    };
    const BoneMeshes meshes(model);
    const auto bind_pose=[&](u16 id) -> const Fmatrix& { return bind[id]; };
    const auto idle_pose=[&](u16 id) -> const Fmatrix& { return idle->At(0,id); };
    const auto hidden=[&](u16 id) { return !shown(id); };
    // Muzzle and ejection port: HUD offsets are relative to their bones.
    const auto place=[&](LPCSTR bone_name, const Fvector& offset, Fvector& out, LPCSTR what) -> bool
    {
        const u16 id=bone_name ? model.LL_BoneID(bone_name) : u16(BI_NONE);
        if (id==BI_NONE || id>=bind.size()) return false;
        bind[id].transform_tiny(out,offset);
        if (!idle || !shown(id)) return true;
        Fvector animated; idle->At(0,id).transform_tiny(animated,offset);
        float distance=0.f;
        const u16 carrier=meshes.Nearest(bind,idle_pose,hidden,animated,distance);
        if (carrier==BI_NONE || carrier==id) return true;
        Fmatrix to_drawn; to_drawn.mul_43(bind[carrier],Fmatrix().invert(idle->At(0,carrier)));
        Fvector drawn; to_drawn.transform_tiny(drawn,animated);
        if (drawn.distance_to(out)>=0.01f)
            Note("%s placed as the idle shows it, %.0f mm from %s's mesh: (%.3f %.3f %.3f), not (%.3f %.3f %.3f) "
                "from %s's bind place",what,distance*1000.f,model.LL_BoneName_dbg(carrier),drawn.x,drawn.y,drawn.z,
                out.x,out.y,out.z,bone_name);
        out=drawn;
        return true;
    };
    const auto read_point=[&](LPCSTR key, const Fvector& otherwise)
    { return pSettings->line_exist(hud,key) ? pSettings->r_fvector3(hud,key) : otherwise; };
    const auto read_bone=[&](LPCSTR key, LPCSTR otherwise) -> LPCSTR
    { return pSettings->line_exist(hud,key) ? pSettings->r_string(hud,key) : otherwise; };
    LPCSTR fire_bone=read_bone("fire_bone",nullptr);
    const Fvector fire_point=read_point("fire_point",Fvector().set(0.f,0.f,0.f));
    place(fire_bone,fire_point,m_profile.muzzle,"fire_point");
    if (pSettings->line_exist(hud,"shell_bone"))
        place(read_bone("shell_bone",nullptr),read_point("shell_point",Fvector().set(0.f,0.f,0.f)),
            m_profile.shell_point,"shell_point");
    // As the game reads them (hud_item_measures::load): the silencer's on
    // the fire bone and at the fire point unless given; the launcher's only
    // when given.
    if (pSettings->line_exist(hud,"fire_bone_silencer") || pSettings->line_exist(hud,"fire_point_silencer"))
        m_profile.has_muzzle_silencer=place(read_bone("fire_bone_silencer",fire_bone),
            read_point("fire_point_silencer",fire_point),m_profile.muzzle_silencer,"fire_point_silencer");
    if (pSettings->line_exist(hud,"fire_bone2"))
        m_profile.has_muzzle2=place(read_bone("fire_bone2",nullptr),read_point("fire_point2",fire_point),
            m_profile.muzzle2,"fire_point2");
    // Every audited HUD gun has its grip about 2.5 cm below and 5.5 cm
    // behind the trigger blade; place the controller and palm there.
    const u16 trigger=FindTrigger(model);
    Fvector grip; grip.set(0.f,-0.03f,-0.05f);
    if (trigger!=BI_NONE)
    {
        Fbox box;
        if (MeasureBone(model,trigger,box,false)) box.getcenter(m_profile.trigger_point.emplace());
        else m_profile.trigger_point=bind[trigger].c;
        grip.add(*m_profile.trigger_point,Fvector().set(0.f,-0.028f,-0.058f));
    }
    m_profile.grip_offset=grip;
    m_profile.hand_grip_center=grip;
    // Magazine: a bone named like "magazin"/"magazine"/"mag_*" whose subtree
    // has a magazine-sized mesh. Insertion follows the gun's +Y axis, which
    // holds for every bottom-fed HUD model in the game.
    // Of several, the one in the well: just ahead of and below the trigger.
    // The first by bone order was GAMMA's UDP-9's spare in its stock
    // (magazin2), and the one in the gun was hidden as a reload-only spare.
    // Magazine-shaped ones first (MeasureMagazine's box, the size test
    // below): on a bullpup (GAMMA's Groza Nimble) the magazine is 15-25 cm
    // behind that point, and a small magazine-named part nearer it won, then
    // failed the size test, and a reload-carried part 48 cm out was taken.
    u16 magazine=BI_NONE;
    float nearest=flt_max;
    bool nearest_shaped=false;
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        if (!vr::MagazineBoneName(name)) continue;
        if (magazine==BI_NONE) magazine=id;
        BoneBounds part;
        EnumSubtreeVertices(model,id,part);
        if (!m_profile.trigger_point || !part.count) continue;
        Fvector centre; part.box.getcenter(centre);
        Fvector well=*m_profile.trigger_point; well.y-=0.06f; well.z+=0.06f;
        const float distance=centre.distance_to(well);
        Fbox found;
        bool magazine_shaped=false;
        if (MeasureMagazine(model,id,found,nullptr,&bind))
        {
            Fvector size; found.getsize(size);
            magazine_shaped=size.y>0.03f && size.y<0.45f && size.x<0.12f && size.z<0.3f;
        }
        if ((magazine_shaped && !nearest_shaped) || (magazine_shaped==nearest_shaped && distance<nearest))
        {
            nearest=distance; magazine=id; nearest_shaped=magazine_shaped;
        }
    }
    // Unnamed magazines: a separate part hanging well below the receiver
    // just ahead of the trigger, magazine-sized, holding a minority of the
    // mesh. Finds the Saiga's "joint13", for example. Of several, the
    // nearest the well; never a grip (a vertical foregrip hangs there too:
    // it was taken out of a SIG 550 as its magazine).
    if (magazine==BI_NONE && trigger!=BI_NONE && m_weapon.iMagazineSize>2)
    {
        BoneBounds all;
        for (u16 id=0;id<count;++id) model.EnumBoneVertices(all,id);
        float closest=flt_max;
        for (u16 id=0;id<count;++id)
        {
            if (model.LL_GetData(id).GetParentID()==BI_NONE || ShellName(model.LL_BoneName_dbg(id)) ||
                NameHas(model.LL_BoneName_dbg(id),"grip") || NameHas(model.LL_BoneName_dbg(id),"handle")) continue;
            BoneBounds part;
            EnumSubtreeVertices(model,id,part);
            if (!part.count || part.count*5>all.count*2) continue;
            const Fbox& b=part.box;
            const float centre_z=(b.min.z+b.max.z)*0.5f;
            const Fvector& t=*m_profile.trigger_point;
            if (b.min.y<t.y-0.06f && centre_z>t.z && centre_z<t.z+0.25f &&
                b.max.y-b.min.y>0.05f && b.max.x-b.min.x<0.06f)
            {
                Fvector centre; b.getcenter(centre);
                const float distance=centre.distance_to(Fvector().set(t.x,t.y-0.06f,t.z+0.06f));
                if (distance<closest) { closest=distance; magazine=id; }
            }
        }
    }
    // The reload animation knows the magazine whatever its name or shape (a
    // drum, a belt box), and which way it leaves the well. A magazine the
    // name and shape already find keeps the measured well and extraction
    // the stock weapons were checked with.
    const u16 moved=m_weapon.iMagazineSize>1 ? DeriveReload(model,trigger) : u16(BI_NONE);
    bool shaped=false;
    {
        Fbox found;
        if (magazine!=BI_NONE && MeasureMagazine(model,magazine,found,&m_profile.rest_local,&bind))
        {
            Fvector size; found.getsize(size);
            shaped=size.y>0.03f && size.y<0.45f && size.x<0.12f && size.z<0.3f;
        }
    }
    const bool by_motion=moved!=BI_NONE && !shaped;
    if (by_motion) magazine=moved;
    else m_profile.explicit_well_axis=false;
    // Loaded a round at a time (tri_state_reload with its open, add and
    // close motions): an internal magazine, never a detachable one.
    if (m_weapon.IsTriStateReload() && pSettings->line_exist(hud,"anm_open") &&
        pSettings->line_exist(hud,"anm_add_cartridge") && pSettings->line_exist(hud,"anm_close"))
    {
        magazine=BI_NONE;
        m_profile.explicit_well_axis=false;
    }
    Fbox box;
    if (m_weapon.iMagazineSize>1 && MeasureMagazine(model,magazine,box,&m_profile.rest_local,&bind))
    {
        Fvector size; box.getsize(size);
        // A named drum no reload moves is wider than any box magazine.
        const float widest=vr::MagazineBoneName(model.LL_BoneName_dbg(magazine)) ? 0.2f : 0.12f;
        if (by_motion || (size.y>0.03f && size.y<0.45f && size.x<widest && size.z<0.3f))
        {
            m_profile.mag_bone=model.LL_BoneName_dbg(magazine);
            m_profile.rounds_bone="";
            m_profile.mag_extra_bones[0]=m_profile.mag_extra_bones[1]="";
            const float magazine_height=MagazineHeight(model,magazine);
            int extra=0;
            for (u16 id=0;id<count;++id)
            {
                if (id>=bind.size() || model.LL_GetData(id).GetParentID()!=magazine ||
                    !InMagazine(model,id,magazine,magazine_height)) continue;
                Fbox part;
                if (!MeasureBone(model,id,part,true)) continue;
                LPCSTR name=model.LL_BoneName_dbg(id);
                // More rounds hide with the magazine, their parent, and by
                // their count (MeasureRounds): no slot of their own.
                const bool round=vr::MagazineRoundName(name);
                if (round && !m_profile.rounds_bone.size()) m_profile.rounds_bone=name;
                else if (!round && extra<2) m_profile.mag_extra_bones[extra++]=name;
            }
            // Parts the magazine carries though they are not bound under it:
            // the stock PM's round column and follower, the SVT-40's top
            // round, hang off the gun's root. Told by what they do, not by
            // where they hang: at the magazine's farthest-out frame of a
            // reload they keep their rest place against it (within 5 mm, the
            // magazine at least 3 cm out), and their mesh lies in it. Left
            // out, the rounds stayed in an empty well and a magazine in the
            // hand showed none.
            if (clips.Bones()==count && bind.size()>=count)
            {
                Fbox within=box; within.grow(0.02f);
                // At rest as the idle shows it (else as bound).
                const auto at_rest=[&](u16 from, u16 to)
                {
                    const Fmatrix& a=idle ? idle->At(0,from) : bind[from];
                    const Fmatrix& b=idle ? idle->At(0,to) : bind[to];
                    return Fmatrix().mul_43(Fmatrix().invert(a),b);
                };
                const u16 holder=model.LL_GetData(magazine).GetParentID();
                const auto rides=[&](u16 id)
                {
                    for (LPCSTR key:{"anm_reload","anm_reload_empty"})
                    {
                        const VrSampledClip* clip=clips.Clip(key,360);
                        if (!clip || holder>=count) continue;
                        // The magazine's farthest-out frame, against what holds it.
                        const Fmatrix rest_place=at_rest(holder,magazine);
                        int peak=-1; float farthest=0.03f;
                        for (int step=0;step<clip->Steps();++step)
                        {
                            Fmatrix now; now.mul_43(Fmatrix().invert(clip->At(step,holder)),clip->At(step,magazine));
                            const float out=now.c.distance_to(rest_place.c);
                            if (out>farthest) { farthest=out; peak=step; }
                        }
                        if (peak<0) continue;
                        Fmatrix now, rest;
                        now.mul_43(Fmatrix().invert(clip->At(peak,magazine)),clip->At(peak,id));
                        rest=at_rest(magazine,id);
                        if (now.c.distance_to(rest.c)<=0.005f) return true;
                    }
                    return false;
                };
                xr_vector<u16> riders;
                for (u16 id=0;id<count;++id)
                {
                    if (id==magazine || Descends(model,id,magazine) || Descends(model,magazine,id) ||
                        (trigger!=BI_NONE && Descends(model,trigger,id)) ||
                        model.LL_GetData(id).GetParentID()==BI_NONE) continue;
                    LPCSTR name=model.LL_BoneName_dbg(id);
                    if (ShellName(name) || AttachmentName(name)) continue;
                    // Its subtree is carried with it.
                    bool inside_rider=false;
                    for (u16 r:riders) inside_rider=inside_rider || Descends(model,id,r);
                    if (inside_rider) continue;
                    Fbox part;
                    if (!MeasureBone(model,id,part,true) || !within.contains(part.min) || !within.contains(part.max) ||
                        !rides(id)) continue;
                    riders.push_back(id);
                    const bool round=NameHas(name,"round") || NameHas(name,"cartr");
                    const bool as_rounds=round && !m_profile.rounds_bone.size();
                    if (as_rounds) m_profile.rounds_bone=name;
                    else if (extra<2) m_profile.mag_extra_bones[extra++]=name;
                    else { Warn("magazine part %s rides with the magazine; no slot left for it",name); continue; }
                    Note("%s rides with the magazine in the reload: its %s",name,as_rounds ? "rounds" : "part");
                }
            }
            box.getcenter(m_profile.mag_box_center);
            m_profile.mag_box_half.set(std::max(size.x*0.5f,0.005f),size.y*0.5f,std::max(size.z*0.5f,0.005f));
            // The face the hand holds and pushes: the bottom of one going up
            // into a well, the top of one going down onto the receiver (a
            // P90's, DeriveReload).
            const bool downward=by_motion && m_profile.explicit_well_axis && m_profile.well_axis.y<-0.5f;
            m_profile.mag_base.set(m_profile.mag_box_center.x,downward ? box.max.y : box.min.y,m_profile.mag_box_center.z);
            m_profile.mag_grip.invert(m_profile.mag_base);
            // A magazine found by its motion may be a drum or a box hanging
            // on a rail: it clears its seat in half its height or less.
            m_profile.extraction=by_motion ? clampr(size.y*0.5f,0.04f,0.12f) : clampr(size.y*0.95f,0.05f,0.25f);
            m_profile.guide_radius=0.015f;
            m_profile.detachable=true;
            m_profile.chamber=m_profile.slide_stop=false;
            m_basic_magazine=false;
            // Its contents, parents first, if the idle lays any out otherwise
            // than bound (DeriveReload): VR then poses them so.
            if (m_profile.rest_local.size()==count)
            {
                xr_vector<u16> depth(count,0);
                bool away=false;
                for (u16 id=0;id<count;++id)
                {
                    if (id==magazine || !InMagazine(model,id,magazine,magazine_height)) continue;
                    const u16 parent=model.LL_GetData(id).GetParentID();
                    Fmatrix bound; bound.mul_43(Fmatrix().invert(bind[parent]),bind[id]);
                    const Fmatrix& rest=m_profile.rest_local[id];
                    away=away || bound.c.distance_to(rest.c)>=0.0005f || bound.i.dotproduct(rest.i)<0.9999f ||
                        bound.j.dotproduct(rest.j)<0.9999f;
                    for (u16 a=parent;a<count && a!=magazine;a=model.LL_GetData(a).GetParentID()) ++depth[id];
                    m_profile.rest_contents.push_back(id);
                }
                if (!away) m_profile.rest_contents.clear();
                std::sort(m_profile.rest_contents.begin(),m_profile.rest_contents.end(),
                    [&](u16 a, u16 b) { return depth[a]<depth[b]; });
                if (m_profile.rest_contents.size())
                    Note("magazine parts rest away from their bind place; %u posed at rest",
                        unsigned(m_profile.rest_contents.size()));
            }
        }
    }
    CacheReloadMagazines(model);
    MeasureRounds(model);
    if (!Handgun())
    {
        // A fire point not ahead of the grip (a launcher's tube) put the
        // support hand's place behind the grip: the front of the mesh is the
        // muzzle then, at the fire point's height.
        if (m_profile.muzzle.z<grip.z+0.1f)
        {
            // The front of what is drawn: not the addons the game hides
            // (wpn_scope, wpn_silencer, wpn_launcher subtrees), reload-only
            // magazines or parts the idle hides. At the middle of the
            // front's mesh (its last 2 cm), not at the bad fire point's height.
            u16 addons[3]={model.LL_BoneID("wpn_scope"),model.LL_BoneID("wpn_silencer"),model.LL_BoneID("wpn_launcher")};
            const auto drawn=[&](u16 id)
            {
                bool skip=!shown(id) || m_profile.ReloadMagazineBone(id,count);
                for (u16 addon:addons) skip=skip || (addon!=BI_NONE && Descends(model,id,addon));
                return !skip;
            };
            float front=-flt_max;
            for (u16 id=0;id<count;++id)
                if (drawn(id))
                    for (const Fvector& p:meshes.points[id]) front=std::max(front,p.z);
            if (front>grip.z+0.15f)
            {
                Fvector centre; centre.set(0.f,0.f,0.f);
                unsigned used=0;
                for (u16 id=0;id<count;++id)
                    if (drawn(id))
                        for (const Fvector& p:meshes.points[id])
                            if (p.z>=front-0.02f) { centre.add(p); ++used; }
                if (used) centre.div(float(used));
                Note("fire point (%.2f %.2f %.2f) not ahead of the grip; muzzle at the drawn model's front, "
                    "(%.3f %.3f %.3f)",m_profile.muzzle.x,m_profile.muzzle.y,m_profile.muzzle.z,centre.x,centre.y,front);
                m_profile.muzzle.set(centre.x,centre.y,front);
                // Their points were as wrong: those shots flash here too.
                m_profile.has_muzzle_silencer=m_profile.has_muzzle2=false;
            }
        }
        // The bore runs over the trigger: a fire point off to the side (a
        // model built off its centreline, as the Mosin's is 15 cm) would skew
        // the fore-end line the support hand steers by.
        if (m_profile.trigger_point && _abs(m_profile.muzzle.x-m_profile.trigger_point->x)>0.03f)
        {
            Note("fire point %.3f m aside of the trigger; muzzle moved onto its line",
                m_profile.muzzle.x-m_profile.trigger_point->x);
            const float aside=m_profile.trigger_point->x-m_profile.muzzle.x;
            m_profile.muzzle.x=m_profile.trigger_point->x;
            m_profile.muzzle_silencer.x+=aside;
            m_profile.muzzle2.x+=aside;
        }
        // A fire point near the barrel's end but off its bore (GAMMA's MP5:
        // 29 mm under it and 7 cm inside the barrel; the flat screen hides
        // it, in VR the flash came from under the gun): onto the middle of
        // the barrel's front face. Its front is the drawn mesh's last 1.5 cm
        // without the addons, narrow enough to be a barrel (not a bipod or a
        // wide fore-end). The silencer's and launcher's points move with it
        // when they were the same point.
        {
            const u16 addons[3]={model.LL_BoneID("wpn_scope"),model.LL_BoneID("wpn_silencer"),model.LL_BoneID("wpn_launcher")};
            const auto drawn=[&](u16 id)
            {
                bool skip=!shown(id) || m_profile.ReloadMagazineBone(id,count);
                for (u16 addon:addons) skip=skip || (addon!=BI_NONE && Descends(model,id,addon));
                return !skip;
            };
            float front=-flt_max;
            for (u16 id=0;id<count;++id)
                if (drawn(id)) for (const Fvector& p:meshes.points[id]) front=std::max(front,p.z);
            Fbox face; face.invalidate();
            for (u16 id=0;id<count;++id)
                if (drawn(id)) for (const Fvector& p:meshes.points[id]) if (p.z>=front-0.015f) face.modify(p);
            Fvector size; face.getsize(size);
            Fvector bore; face.getcenter(bore);
            const Fvector old=m_profile.muzzle;
            const float off=_sqrt(_sqr(old.x-bore.x)+_sqr(old.y-bore.y));
            if (front>-flt_max && size.x<0.06f && size.y<0.06f && old.z>front-0.15f && old.z<front+0.05f && off>0.012f)
            {
                Note("fire point (%.3f %.3f %.3f) %.0f mm off the bore; muzzle at the barrel's front, (%.3f %.3f %.3f)",
                    old.x,old.y,old.z,off*1000.f,bore.x,bore.y,front);
                m_profile.muzzle.set(bore.x,bore.y,front);
                const Fvector shift=Fvector().sub(m_profile.muzzle,old);
                for (Fvector* other:{&m_profile.muzzle_silencer,&m_profile.muzzle2})
                    if (other->x==old.x && other->y==old.y)
                    {
                        other->x+=shift.x; other->y+=shift.y;
                        if (other->z==old.z) other->z=front;
                    }
            }
        }
        Fvector muzzle=m_profile.muzzle;
        if (muzzle.z<grip.z+0.1f) muzzle.set(grip.x,grip.y,grip.z+0.5f);
        m_profile.two_handed=true;
        m_profile.support_offset.lerp(grip,muzzle,0.5f);
        m_profile.support_offset.x=grip.x;
        m_profile.support_offset.y=grip.y+0.02f;
    }
    // A handgun's fire point past the drawn barrel's front: GAMMA's
    // TT-33 HUD section sets fire_point twice and the later one (wpn_body +
    // 30 cm) wins, 5 cm ahead of its barrel; the flat screen's small HUD
    // hides that, VR's real scale does not. At the model's muzzle bone
    // ([vr_derivation] muzzle_bones) when it is at the front, else onto the
    // front. The silencer's and launcher's points keep their own places.
    // Only handguns: a long gun's point ahead of its barrel is GAMMA's own
    // flash placement past the muzzle device (AKs 2-13 cm, pulled back they
    // flashed inside the brake), and a rocket launcher puts its rocket out
    // ahead of the tube on purpose (an RPG-7's 34 cm; launched from the
    // tube's front it started inside the tube).
    if (Handgun())
    {
        const u16 addons[3]={model.LL_BoneID("wpn_scope"),model.LL_BoneID("wpn_silencer"),model.LL_BoneID("wpn_launcher")};
        const auto drawn=[&](u16 id)
        {
            bool skip=!shown(id) || m_profile.ReloadMagazineBone(id,count);
            for (u16 addon:addons) skip=skip || (addon!=BI_NONE && (id==addon || Descends(model,id,addon)));
            return !skip;
        };
        float front=-flt_max;
        for (u16 id=0;id<count;++id)
            if (drawn(id)) for (const Fvector& p:meshes.points[id]) front=std::max(front,p.z);
        const Fvector old=m_profile.muzzle;
        if (front>-flt_max && old.z>front+0.01f)
        {
            Fvector fixed=old;
            LPCSTR from=nullptr;
            for (u16 id=0;id<count && !from;++id)
            {
                LPCSTR name=model.LL_BoneName_dbg(id);
                // Not a launcher's own muzzle (GAMMA's AK-12 and AEK: muzzle_gl,
                // 5 cm under the barrel).
                if (!name || !NameHasAny(name,VrNames().muzzle_bones) || !drawn(id) ||
                    NameHas(name,"_gl") || NameHas(name,"launch")) continue;
                Fvector at;
                if (place(name,Fvector().set(0.f,0.f,0.f),at,"muzzle bone") && at.z>front-0.05f && at.z<=front+0.01f)
                {
                    fixed=at;
                    from=name;
                }
            }
            if (!from) fixed.z=front;
            Note("fire point (%.3f %.3f %.3f) %.0f mm past the barrel's front; muzzle at %s (%.3f %.3f %.3f)",
                old.x,old.y,old.z,(old.z-front)*1000.f,from ? from : "the front",fixed.x,fixed.y,fixed.z);
            m_profile.muzzle=fixed;
        }
    }
    if (!m_profile.detachable && m_weapon.VrShellLoader()) DetectShells(model,trigger);
    m_profile.locks_on_empty=false;
    // A pump that no animation slides is not what the shots cycle: its bolt
    // is (GAMMA's SPAS-12, a self-loader in the game), so measure that too.
    if (!m_profile.break_action && (!m_profile.pump_bone.size() || m_profile.pump_still)) MeasureCycle(model);
    Note("derived profile; grip=(%.3f %.3f %.3f) magazine=%s two_handed=%d shells=%s",grip.x,grip.y,grip.z,
        m_profile.detachable ? m_profile.mag_bone.c_str() : "none",m_profile.two_handed,
        m_profile.break_action ? "break-action" : m_profile.tube ? "tube" : "none");
}

void CVrWeaponInteraction::MeasureRounds(IKinematics& model)
{
    // Every round the model shows apart: many model the top several, a bone
    // each (43 of GAMMA's families), and with one hidden the others stayed in
    // an empty magazine. In the magazine's subtree, or hung off the gun with
    // their mesh wholly in the seated magazine (the stock G3's "bullets").
    m_profile.round_bones.clear();
    m_profile.chamber_rounds.clear();
    m_profile.loose_rounds.clear();
    if (!m_profile.detachable || !m_profile.mag_bone.size()) return;
    const u16 count=model.LL_BoneCount();
    const u16 magazine=model.LL_BoneID(m_profile.mag_bone.c_str());
    if (magazine>=count) return;
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count) return;
    const u16 trigger=FindTrigger(model);
    const float height=MagazineHeight(model,magazine);
    Fbox seated;
    seated.min.sub(m_profile.mag_box_center,m_profile.mag_box_half);
    seated.max.add(m_profile.mag_box_center,m_profile.mag_box_half);
    Fbox within=seated; within.grow(0.005f);
    // The way in, toward the feed lips: down for one on the receiver.
    Fvector lips; lips.set(0.f,1.f,0.f);
    if (m_profile.explicit_well_axis && m_profile.well_axis.y<-0.5f) lips=m_profile.well_axis;
    xr_vector<std::pair<float,shared_str>> rounds;
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        Fbox part;
        if (id==magazine || !vr::MagazineRoundName(name) || AttachmentName(name) ||
            m_profile.ReloadMagazineBone(id,count) || model.LL_GetData(id).GetParentID()==BI_NONE ||
            Descends(model,magazine,id) || (trigger!=BI_NONE && Descends(model,trigger,id)) ||
            !MeasureBone(model,id,part,false,&m_profile.rest_local,BI_NONE,&bind)) continue;
        Fvector centre, size; part.getcenter(centre); part.getsize(size);
        const bool under=Descends(model,id,magazine);
        if (under && !InMagazine(model,id,magazine,height)) continue;
        // Off the gun, a case is what the port throws out, not a round.
        const bool spent=NameHas(name,"shell") || NameHas(name,"gilza") || NameHas(name,"casing");
        if (under || (!spent && within.contains(part.min) && within.contains(part.max)))
            rounds.push_back(std::make_pair(centre.dotproduct(lips),shared_str(name)));
        else if (!spent && size.x<0.03f && size.y<0.1f && size.z<0.1f)
        {
            // Above the magazine or ahead of its top: the one in the chamber.
            const bool chambered=part.min.y>=seated.max.y-0.005f ||
                (part.min.z>=seated.max.z-0.015f && part.max.y>=seated.max.y-0.005f);
            (chambered ? m_profile.chamber_rounds : m_profile.loose_rounds).push_back(shared_str(name));
        }
    }
    std::stable_sort(rounds.begin(),rounds.end(),[](const auto& a, const auto& b) { return a.first<b.first; });
    for (const auto& round:rounds) m_profile.round_bones.push_back(round.second);
    if (rounds.size()>1 || m_profile.chamber_rounds.size() || m_profile.loose_rounds.size())
        Note("rounds: %u parts in the magazine (top %s), %u in the chamber, %u elsewhere",unsigned(rounds.size()),
            rounds.empty() ? "none" : rounds.back().second.c_str(),unsigned(m_profile.chamber_rounds.size()),
            unsigned(m_profile.loose_rounds.size()));
}

void CVrWeaponInteraction::CacheReloadMagazines(IKinematics& model)
{
    m_profile.reload_magazines.clear();
    const u16 count=model.LL_BoneCount();
    m_profile.reload_magazine_mask.assign(count,0);
    if (!m_profile.detachable || !m_profile.mag_bone.size()) return;
    const u16 magazine=model.LL_BoneID(m_profile.mag_bone.c_str());
    // The seated magazine as drawn: its contents at rest (Pose), like the
    // idle boxes compared with it below.
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    const xr_vector<Fmatrix>* rest=m_profile.MagazineRest();
    Fbox seated;
    if (magazine>=count || !MeasureMagazine(model,magazine,seated,rest,&bind)) return;
    const float minimum=std::max(0.03f,(seated.max.y-seated.min.y)*0.5f);
    const float magazine_height=MagazineHeight(model,magazine);
    xr_vector<u16> candidates;
    xr_vector<Fbox> boxes;
    // A joint under the magazine that skins the magazine's own faces (the
    // GAMMA Thompson M1928's mag_joint over its drum) is part of it, not a
    // second magazine. Hidden as one, its render transform is scaled to
    // nothing (CollapseHiddenSkinning) and every drum vertex weighted to it
    // was pulled in: the drum was drawn shrunk. Faces, not positions: a
    // spare modelled on the seat (an AKS-74U's magazin_2) has faces of its
    // own and stays a spare. A bone's faces are those any of whose vertices
    // it skins (CBoneData::child_faces, per child mesh).
    const auto shares_magazine_mesh=[&](u16 id)
    {
        const auto& own=model.LL_GetData(magazine).child_faces;
        const auto& joint=model.LL_GetData(id).child_faces;
        size_t faces=0, shared=0;
        for (size_t child=0;child<joint.size();++child)
        {
            if (joint[child].empty()) continue;
            faces+=joint[child].size();
            if (child>=own.size() || own[child].empty()) continue;
            xr_set<u16> mine; mine.insert(own[child].begin(),own[child].end());
            for (u16 face:joint[child]) if (mine.count(face)) ++shared;
        }
        return faces && shared*10>=faces*9;
    };
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        if (!vr::MagazineBoneName(name) || Descends(model,magazine,id) ||
            (Descends(model,id,magazine) && InMagazine(model,id,magazine,magazine_height))) continue;
        if (Descends(model,id,magazine) && shares_magazine_mesh(id))
        {
            Note("magazine joint %s skins %s's own mesh: part of the magazine, not hidden",
                name,m_profile.mag_bone.c_str());
            continue;
        }
        // Explicit authored components (followers, rounds, floor plates)
        // remain owned by the canonical magazine, even outside its subtree.
        bool component=false;
        for (const shared_str* part:{&m_profile.rounds_bone,&m_profile.mag_extra_bones[0],&m_profile.mag_extra_bones[1]})
            if (part->size()) component=component || Descends(model,id,model.LL_BoneID(part->c_str()));
        Fbox box;
        if (component || !MeasureBone(model,id,box,false) || box.max.y-box.min.y<minimum) continue;
        candidates.push_back(id);
        boxes.push_back(box);
    }
    if (candidates.empty()) return;
    // Where the weapon's idle shows each of them (ReloadOnlyMagazine): a
    // second magazine it shows on the gun is part of the model.
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    const VrSampledClip* idle_clip=clips.Bones()==count && bind.size()>=count ? clips.Idle() : nullptr;
    const bool idle=idle_clip!=nullptr;
    // A bone's bind-space mesh as the idle places it.
    const auto at_idle=[&](u16 id) { return Fmatrix().mul_43(idle_clip->At(0,id),Fmatrix().invert(bind[id])); };
    Fmatrix to_seat;
    if (idle) to_seat.invert(at_idle(magazine));
    Fvector seat; seated.getcenter(seat);
    for (size_t n=0;n<candidates.size();++n)
    {
        const u16 id=candidates[n];
        LPCSTR name=model.LL_BoneName_dbg(id);
        bool scaled=false;
        float distance=0.f, overlap=0.f;
        if (idle)
        {
            const Fmatrix& pose=idle_clip->At(0,id);
            scaled=pose.i.magnitude()<0.5f || pose.j.magnitude()<0.5f || pose.k.magnitude()<0.5f;
            // Its idle box in the seated magazine's frame.
            const Fmatrix to=Fmatrix().mul_43(to_seat,at_idle(id));
            Fbox placed; placed.xform(boxes[n],to);
            Fvector centre; placed.getcenter(centre);
            distance=centre.distance_to(seat);
            Fvector low, high, size;
            low.max(placed.min,seated.min); high.min(placed.max,seated.max);
            placed.getsize(size);
            const float volume=size.x*size.y*size.z;
            overlap=high.x>low.x && high.y>low.y && high.z>low.z && volume>EPS_S ?
                (high.x-low.x)*(high.y-low.y)*(high.z-low.z)/volume : 0.f;
        }
        if (!vr::ReloadOnlyMagazine(idle,scaled,distance,overlap))
        {
            Note("second magazine %s shown by the idle (%.0f mm from %s); kept",
                name,distance*1000.f,m_profile.mag_bone.c_str());
            continue;
        }
        m_profile.reload_magazines.push_back(name);
        ForSubtree(model,id,[&](u16 child) { m_profile.reload_magazine_mask[child]=1; });
        Note("reload-only magazine %s hidden; canonical %s",
            name,m_profile.mag_bone.c_str());
    }
}

u16 CVrWeaponInteraction::DeriveReload(IKinematics& model, u16 trigger)
{
    LPCSTR hud=m_weapon.HudSection().c_str();
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count) return BI_NONE;
    // Not the receiver chain carrying the trigger (the animation moves the
    // whole gun), loose shells or attachments.
    xr_vector<u8> excluded(count,0), loose(count,0);
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        loose[id]=ShellName(name) || NameHas(name,"clip") || NameHas(name,"obojm");
        excluded[id]=model.LL_GetData(id).GetParentID()==BI_NONE || ShellName(name) || AttachmentName(name);
    }
    for (u16 id=trigger; id<count; id=model.LL_GetData(id).GetParentID()) excluded[id]=1;
    // Each bone relative to its parent, in the weapon's frame: its largest
    // move and turn, the frame of the largest move, which way it first moved
    // (5 mm out), and its turn at every frame.
    xr_vector<float> travel(count,0.f), turn(count,0.f);
    xr_vector<Fvector> leave(count,Fvector().set(0.f,0.f,0.f));
    xr_vector<int> peak(count,0);
    xr_vector<xr_vector<float>> turns(count);
    LPCSTR source="";
    m_profile.rest_local.clear();
    m_profile.rest_contents.clear();
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    // The weapon at rest, as its idle shows it, relative to each parent: a
    // magazine's contents are measured, drawn and touched laid out so (a
    // GAMMA RPD's belt links are bound half a metre behind the gun, a stock
    // RPD's standing straight out of the drum). The reloads' first frames
    // are no rest: the GAMMA RPD's empty one starts without its belt. Parts
    // the idle scales (hides) keep their bind place.
    const VrSampledClip* idle=clips.Bones()==count ? clips.Idle() : nullptr;
    if (idle)
    {
        m_profile.rest_local.assign(bind.begin(),bind.begin()+count);
        for (u16 id=0;id<count;++id)
        {
            const u16 parent=model.LL_GetData(id).GetParentID();
            if (parent>=count) continue;
            Fmatrix& rest=m_profile.rest_local[id];
            rest.mul_43(Fmatrix().invert(idle->At(0,parent)),idle->At(0,id));
            const bool unscaled=fsimilar(rest.i.magnitude(),1.f,0.01f) && fsimilar(rest.j.magnitude(),1.f,0.01f) &&
                fsimilar(rest.k.magnitude(),1.f,0.01f);
            if (!unscaled) rest.mul_43(Fmatrix().invert(bind[parent]),bind[id]);
        }
    }
    // Movement is measured from that rest, along the parent's axes there: a
    // part parked in its bind place (a GAMMA M249's jmbt, PKM's rounds) did
    // not move when the reload's first frame shows it on the gun.
    const bool rested=m_profile.rest_local.size()==count;
    xr_vector<Fmatrix> rest_world(count);
    for (u16 id=0;id<count;++id)
    {
        u16 root=id;
        while (model.LL_GetData(root).GetParentID()<count) root=model.LL_GetData(root).GetParentID();
        rest_world[id]=rested ? RestPose(model,bind,m_profile.rest_local,id,root) : bind[id];
    }
    const xr_vector<Fmatrix> bind_local=BindLocal(model,bind);
    LPCSTR key=nullptr;
    if (clips.Bones()==count)
        if (const VrSampledClip* reload=clips.Reload(360,key))
        {
            const int steps=ClipSteps(reload->length,360);
            for (int step=0;step<steps;++step)
            {
                for (u16 id=0;id<count;++id)
                {
                    // Rounds and clips too: only for the clip evidence below.
                    if (excluded[id] && !(loose[id] && model.LL_GetData(id).GetParentID()<count)) continue;
                    const u16 parent=model.LL_GetData(id).GetParentID();
                    const Fmatrix& rest=rested ? m_profile.rest_local[id] : bind_local[id];
                    Fmatrix now;
                    now.mul_43(Fmatrix().invert(reload->At(step,parent)),reload->At(step,id));
                    Fvector moved; moved.sub(now.c,rest.c);
                    rest_world[parent].transform_dir(moved);
                    const float distance=moved.magnitude();
                    if (distance>travel[id]) { travel[id]=distance; peak[id]=step; }
                    if (leave[id].square_magnitude()<0.5f && distance>0.005f) leave[id].div(moved,distance);
                    Fquaternion a, b; a.set(rest); b.set(now);
                    const float dot=_abs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w);
                    const float angle=2.f*acosf(clampr(dot,0.f,1.f));
                    turns[id].push_back(angle);
                    turn[id]=std::max(turn[id],angle);
                }
            }
            source=key;
        }
    if (!*source) return BI_NONE;
    // A stripper clip or rounds coming in from above (4 cm or more): an
    // internal magazine charged through the open action.
    m_profile.evidence.top_loaded=false;
    // Resting above the trigger, or parked well away from the gun until
    // the reload brings it in (an SKS's clip): a magazine or belt box rests
    // below the receiver (an RPD's box first lifts off its hook, upward).
    const auto rests_above=[&](u16 id)
    {
        Fbox box;
        if (!MeasureBone(model,id,box,true,&m_profile.rest_local,BI_NONE,&bind)) return false;
        Fvector centre; box.getcenter(centre);
        const Fvector at=m_profile.trigger_point.value_or(Fvector().set(0.f,0.f,0.f));
        if (centre.distance_to(at)>=0.3f) return true;
        return m_profile.trigger_point && centre.y>=m_profile.trigger_point->y+0.03f;
    };
    // The magazine: the part that travels furthest (4 cm or more), not
    // straight back along the bore (that is the bolt or charging handle),
    // unless it is named a magazine and rests at the seat (a GAMMA RPD's
    // drum first slides back off its hook). Only the outermost such part:
    // what moves inside it is its contents (a GAMMA PKM's link chain swings
    // further inside its box than the box moves).
    xr_vector<u8> candidate(count,0);
    for (u16 id=0;id<count;++id)
    {
        Fbox box;
        // Not a part that leaves upward: a stripper clip or the rounds of an
        // internal magazine come in from above.
        // Keep cheap rejection ahead of mesh enumeration on first draw.
        if (excluded[id] || travel[id]<0.04f ||
            (leave[id].z<-0.8f && !vr::MagazineBoneName(model.LL_BoneName_dbg(id))) ||
            !MeasureBone(model,id,box,true,&m_profile.rest_local,BI_NONE,&bind)) continue;
        Fvector centre; box.getcenter(centre);
        const bool named_near_seat=m_profile.trigger_point &&
            vr::MagazineBoneName(model.LL_BoneName_dbg(id)) && centre.distance_to(*m_profile.trigger_point)<0.3f;
        Fvector size; box.getsize(size);
        const bool above=rests_above(id);
        const bool top=vr::TopMagazine(named_near_seat,above,std::max(size.x,size.z));
        if (!vr::ReloadMagazineMotion(travel[id],leave[id].y,leave[id].z,leave[id].y>0.5f && above,named_near_seat,top))
            continue;
        if (top) Note("%s lies on the receiver (%.0f mm long) and leaves it in the reload: a top magazine",
            model.LL_BoneName_dbg(id),std::max(size.x,size.z)*1000.f);
        candidate[id]=top ? 2 : 1;
    }
    u16 magazine=BI_NONE;
    for (u16 id=0;id<count;++id)
    {
        if (!candidate[id]) continue;
        bool inside=false;
        for (u16 a=model.LL_GetData(id).GetParentID(); a<count && !inside; a=model.LL_GetData(a).GetParentID())
            inside=candidate[a]!=0;
        if (!inside && (magazine==BI_NONE || travel[id]>travel[magazine])) magazine=id;
    }
    // A parent carried along with it is the magazine, not the child.
    while (magazine!=BI_NONE)
    {
        const u16 parent=model.LL_GetData(magazine).GetParentID();
        if (parent>=count || excluded[parent] || travel[parent]<0.75f*travel[magazine]) break;
        magazine=parent;
    }
    // Select the detachable root first: its belt links/rounds can move up
    // above the trigger during reload without being a stripper clip.
    for (u16 id=0;id<count && !m_profile.evidence.top_loaded;++id)
        if ((!excluded[id] || loose[id]) && travel[id]>=0.04f && travel[id]<=0.6f && leave[id].y>0.5f &&
            vr::ReloadClipMotion(travel[id],leave[id].y,rests_above(id),
            magazine!=BI_NONE && (id==magazine || Descends(model,id,magazine))))
        {
            m_profile.evidence.top_loaded=true;
            Note("%s comes in from above in %s (a clip or rounds): internal magazine",model.LL_BoneName_dbg(id),source);
        }
    // Without a detachable magazine, also by where the parts go in the
    // receiver's frame: a clip or rounds carried by a group bone (the SKS's
    // mesh-less "zaladunek" with its "lodka" clip and "naboje" rounds) do not
    // move against their parent, and a clip parked off the gun first moves
    // toward it, not upward. A small part whose mesh drops 5 cm or more,
    // mostly straight down, above the trigger and into the action, after
    // coming from 8 cm or more away, is charged through the open action.
    if (!m_profile.evidence.top_loaded && magazine==BI_NONE && m_profile.trigger_point && clips.Bones()==count)
        if (const VrSampledClip* reload=clips.Reload(360,key))
        {
            const u16 receiver=ReceiverBone(model,trigger);
            const Fvector& t=*m_profile.trigger_point;
            const int steps=ClipSteps(reload->length,360);
            float best=0.f; u16 best_id=BI_NONE;
            for (u16 id=0;id<count && !m_profile.evidence.top_loaded;++id)
            {
                bool chain=false;
                for (u16 a=trigger; a<count && !chain; a=model.LL_GetData(a).GetParentID()) chain=a==id;
                Fbox box;
                if (chain || AttachmentName(model.LL_BoneName_dbg(id)) || !MeasureBone(model,id,box,false)) continue;
                Fvector size; box.getsize(size);
                if (std::max(size.x,std::max(size.y,size.z))>0.12f) continue;
                Fvector centre; box.getcenter(centre);
                Fvector local; Fmatrix().invert(bind[id]).transform_tiny(local,centre);
                Fvector first{}, high{};
                float away=0.f;
                for (int step=0;step<steps && !m_profile.evidence.top_loaded;++step)
                {
                    Fmatrix rel; rel.invert(reload->At(step,receiver)); rel.mulA_43(bind[receiver]);
                    Fvector now; reload->At(step,id).transform_tiny(now,local);
                    rel.transform_tiny(now);
                    if (!step) { first=now; high=now; continue; }
                    away=std::max(away,now.distance_to(first));
                    if (now.y>high.y) high=now;
                    Fvector drop; drop.sub(high,now);
                    const float length=drop.magnitude();
                    best=std::max(best,drop.y); if (best==drop.y) best_id=id;
                    if (away>=0.08f && drop.y>=0.05f && drop.y>=0.7f*length && now.y>=t.y+0.03f &&
                        now.distance_to(t)<0.3f)
                    {
                        m_profile.evidence.top_loaded=true;
                        Note("%s drops %.0f mm into the action in %s (a clip or rounds): internal magazine",
                            model.LL_BoneName_dbg(id),drop.y*1000.f,source);
                    }
                }
            }
            if (!m_profile.evidence.top_loaded && best_id!=BI_NONE)
                Note("no clip comes in from above (largest drop %.0f mm, %s)",
                    best*1000.f,model.LL_BoneName_dbg(best_id));
        }
    if (magazine!=BI_NONE)
    {
        // Into the well: against the way it first left it. Kept only for a
        // magazine found by its motion alone (a drum, a belt box): one the
        // name and shape find takes its axis from its mesh (AutoProfile,
        // MeasureGeometry), as the bone's origin moves sideways or down with
        // any turn of the magazine (an AK's rock-out, a pistol's swing).
        m_profile.well_axis.invert(leave[magazine]);
        m_profile.well_axis.normalize_safe();
        // No magazine goes into its well along the bore: a first motion within
        // 25 degrees of it is a rock-out or a pull clear (GAMMA's AK-12
        // Monolith kit: forward first), and the held magazine then lay on its
        // side off the fist. The mesh's axis is used (MeasureGeometry).
        const bool along_bore=_abs(m_profile.well_axis.z)>0.9f;
        m_profile.explicit_well_axis=!along_bore && m_profile.well_axis.square_magnitude()>0.5f;
        Note("magazine %s from %s: out %.0f mm, well axis (%.2f %.2f %.2f)%s",
            model.LL_BoneName_dbg(magazine),source,travel[magazine]*1000.f,
            m_profile.well_axis.x,m_profile.well_axis.y,m_profile.well_axis.z,
            along_bore ? "; along the bore, not its way in: the mesh's axis is used" : "");
        if (along_bore) m_profile.well_axis.set(0.f,1.f,0.f);
        // A magazine on top of the receiver (a P90's) goes in downward onto
        // it, whichever way it first slid off: the mesh's axis assumes a
        // well under the gun.
        if (candidate[magazine]==2 && (along_bore || m_profile.well_axis.y>-0.3f))
        {
            m_profile.well_axis.set(0.f,-1.f,0.f);
            m_profile.explicit_well_axis=true;
            Note("a top magazine: it goes in downward onto the receiver");
        }
        // A magazine under the gun goes in upward: a first motion up (GAMMA's
        // HK21 lifts its box off the latch before taking it down) gave a way
        // in pointing down, and the magazine in the hand was upside down.
        // The mesh's axis is used (MeasureGeometry).
        Fbox held;
        if (m_profile.explicit_well_axis && m_profile.well_axis.y<-0.3f && m_profile.trigger_point &&
            MeasureBone(model,magazine,held,false))
        {
            Fvector middle; held.getcenter(middle);
            if (middle.y<m_profile.trigger_point->y+0.03f)
            {
                m_profile.explicit_well_axis=false;
                m_profile.well_axis.set(0.f,1.f,0.f);
                Note("the magazine sits under the gun but its first motion is upward: the mesh's axis is used");
            }
        }
    }
    // Hinged parts: turned 25 degrees or more about their own origin. Only
    // beside a magazine the animation takes out (a cover over its feed), and
    // never on a shell-loaded gun: a break-action's barrels turn on their
    // hinge too, and InteractShells already works them.
    const bool covers=magazine!=BI_NONE && !m_weapon.VrShellLoader();
    const xr_vector<Fbox> sight_meshes=covers ? SightMeshBoxes(model) : xr_vector<Fbox>();
    Fbox magazine_box;
    const bool magazine_measured=covers && MeasureBone(model,magazine,magazine_box,true);
    // How far the shot animation turns a part: a cover never moves when the
    // gun fires, a bolt-action's handle lifts on every shot (GAMMA's
    // Remington 700 and L96A1: as a cover over the magazine it refused the
    // magazine and every rack until lifted, and lifted it could not be
    // closed).
    const VrSampledClip* shot=nullptr;
    if (covers && clips.Bones()==count)
        for (LPCSTR shot_key:{"anm_shots","anm_shot"})
            if ((shot=clips.Clip(shot_key,240))!=nullptr) break;
    const auto shot_turn=[&](u16 id)
    {
        float most=0.f;
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (!shot || parent>=count) return most;
        const Fmatrix& rest=rested ? m_profile.rest_local[id] : bind_local[id];
        Fquaternion a; a.set(rest);
        for (int step=0,steps=ClipSteps(shot->length,240);step<steps;++step)
        {
            Fmatrix now; now.mul_43(Fmatrix().invert(shot->At(step,parent)),shot->At(step,id));
            Fquaternion b; b.set(now);
            most=std::max(most,2.f*acosf(clampr(_abs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w),0.f,1.f)));
        }
        return most;
    };
    for (u16 id=0;covers && id<count && m_profile.part_count<vr::max_parts;++id)
    {
        Fbox box;
        if (excluded[id] || turn[id]<deg2rad(25.f) || travel[id]>0.03f || !MeasurePartShape(model,id,box,sight_meshes)) continue;
        // A cover or lid, not a small lever or latch the animation flicks.
        Fvector size; box.getsize(size);
        if (std::max(size.x,std::max(size.y,size.z))<0.08f) continue;
        // Beside the magazine: a bipod the reload folds (GAMMA's HK21, at
        // the muzzle) is no cover, and as a grabbable part beside the
        // fore-end it took the support hand's pulls.
        if (magazine_measured)
        {
            Fvector gap;
            gap.set(std::max(0.f,std::max(box.min.x-magazine_box.max.x,magazine_box.min.x-box.max.x)),
                std::max(0.f,std::max(box.min.y-magazine_box.max.y,magazine_box.min.y-box.max.y)),
                std::max(0.f,std::max(box.min.z-magazine_box.max.z,magazine_box.min.z-box.max.z)));
            if (gap.magnitude()>0.12f)
            {
                Note("%s turns %.0f deg in %s but lies %.0f mm from the magazine: not a cover",
                    model.LL_BoneName_dbg(id),rad2deg(turn[id]),source,gap.magnitude()*1000.f);
                continue;
            }
        }
        if (magazine!=BI_NONE && OnOneChain(model,id,magazine)) continue;
        const float fired=shot_turn(id);
        if (fired>=0.5f*turn[id])
        {
            Note("%s turns %.0f deg in %s and %.0f deg in the shots: the action, not a cover",
                model.LL_BoneName_dbg(id),rad2deg(turn[id]),source,rad2deg(fired));
            continue;
        }
        // A child turning with its parent is part of the parent's part.
        const u16 parent=model.LL_GetData(id).GetParentID();
        bool inside=false;
        for (int p=0;p<m_profile.part_count;++p)
            if (model.LL_BoneID(m_profile.part_bones[p].c_str())==parent) inside=true;
        if (inside) continue;
        const int n=m_profile.part_count++;
        vr::PartDef& def=m_profile.parts[n];
        def=vr::PartDef{};
        def.kind=vr::PartHinge;
        def.pivot={bind[id].c.x,bind[id].c.y,bind[id].c.z};
        // Taken at its end farthest from the hinge (a cover's latch).
        Fvector centre; box.getcenter(centre);
        Fvector end_point; end_point.sub(centre,bind[id].c).mul(2.f).add(bind[id].c);
        end_point.x=clampr(end_point.x,box.min.x,box.max.x);
        end_point.y=clampr(end_point.y,box.min.y,box.max.y);
        end_point.z=clampr(end_point.z,box.min.z,box.max.z);
        def.grab={end_point.x,end_point.y,end_point.z};
        // Taken anywhere along its outer 60% too: only its tip (a PKM
        // cover's, at the very rear of the receiver) left a hand on the
        // cover's middle holding nothing. The inner part stays out, where
        // the hand's angle about the hinge is too twitchy to follow.
        // On its own shape, not a line through its middle: a hand closing
        // on a PKM cover's top was 8 cm above that line and took nothing.
        Fvector inner; inner.lerp(bind[id].c,end_point,0.4f);
        def.grab_from={inner.x,inner.y,inner.z};
        def.box_min={box.min.x,box.min.y,box.min.z};
        def.box_max={box.max.x,box.max.y,box.max.z};
        def.grab_box=true;
        def.max=turn[id];
        def.open_at=0.8f*def.max;
        def.closed_at=deg2rad(3.f);
        // On the cover's own shape, within 1.5 cm of it: at 7 cm an RPK's
        // cover, spanning the receiver, reached over the charging handle, and
        // at 4 cm an M249's took a hand at the scope mounted on it. Let go
        // only 7 cm out, so a held cover does not slip.
        def.grab_radius=0.015f;
        def.release_distance=0.07f;
        def.max_speed=6.f;
        m_profile.part_bones[n]=model.LL_BoneName_dbg(id);
        m_profile.part_names[n]=model.LL_BoneName_dbg(id);
        m_profile.part_from_animation[n]=true;
        // Open while the magazine comes out: the magazine needs it open,
        // and the weapon fires and chambers only with it closed.
        const bool gates=magazine!=BI_NONE && size_t(peak[magazine])<turns[id].size() &&
            turns[id][size_t(peak[magazine])]>0.5f*turn[id];
        if (gates)
        {
            const bool kept=m_profile.rules.magazine.Add(vr::GatePartOpen,n) &
                m_profile.rules.fire.Add(vr::GatePartClosed,n) & m_profile.rules.chamber.Add(vr::GatePartClosed,n);
            if (!kept) Warn("too many reload conditions; %s not required",model.LL_BoneName_dbg(id));
        }
        Note("hinged part %s from %s, opens %.0f deg%s",
            model.LL_BoneName_dbg(id),source,rad2deg(turn[id]),gates ? "; open for the magazine" : "");
        // A belt: the longest chain of single links hanging from the
        // magazine whose end reaches under this part.
        if (!gates || m_profile.belt.used) continue;
        u16 end=BI_NONE; int depth=0;
        for (u16 bone=0;bone<count;++bone)
        {
            if (bone==magazine || !Descends(model,bone,magazine)) continue;
            int d=0;
            for (u16 a=bone; a<count && a!=magazine; a=model.LL_GetData(a).GetParentID()) ++d;
            if (d>depth) { depth=d; end=bone; }
        }
        // Where a link rests on the gun: its mesh, or the joint itself (a
        // GAMMA RPD's belt_N joints carry no mesh; their plr_N rounds do).
        const auto link_at=[&](u16 bone)
        {
            Fbox mesh; Fvector at;
            if (MeasureBone(model,bone,mesh,false,&m_profile.rest_local,magazine,&bind)) mesh.getcenter(at);
            else at=m_profile.rest_local.size()==count ?
                RestPose(model,bind,m_profile.rest_local,bone,magazine).c : bind[bone].c;
            return at;
        };
        // 2.5 cm round it: a belt fed from the side (RPD) ends beside the cover.
        Fbox cover=box; cover.grow(0.025f);
        xr_vector<u16> chain;
        if (end!=BI_NONE && depth>=4 && cover.contains(link_at(end)))
        {
            for (u16 a=end; a<count && a!=magazine; a=model.LL_GetData(a).GetParentID()) chain.push_back(a);
            std::reverse(chain.begin(),chain.end());
        }
        // The rounds the game counts (bullet_bones), when that chain carries
        // none of them: they are the belt, each hung from the box, from
        // inside it to the tray. A GAMMA PKM's one chain is the strip of
        // spent links leaving its other side, which also ends at the tray: a
        // hand laid that strip on the tray, the rounds staying in the box.
        xr_vector<u16> rounds;
        bool rounds_on_chain=false;
        if (m_weapon.bHasBulletsToHide)
            for (const shared_str& name:m_weapon.bullets_bones)
            {
                const u16 id=BoneNamed(model,name);
                if (id>=count || !Descends(model,id,magazine)) continue;
                rounds.push_back(id);
                for (u16 link:chain) rounds_on_chain=rounds_on_chain || Descends(model,id,link);
            }
        if (rounds.size()>=4 && !rounds_on_chain)
        {
            // From the box to the tray: the round at the tray last.
            if (cover.contains(link_at(rounds.front())) && !cover.contains(link_at(rounds.back())))
                std::reverse(rounds.begin(),rounds.end());
            if (cover.contains(link_at(rounds.back())))
            {
                if (chain.size())
                    Note("belt: the rounds %s..%s, not the chain %s..%s (no rounds on it)",
                        model.LL_BoneName_dbg(rounds.front()),model.LL_BoneName_dbg(rounds.back()),
                        model.LL_BoneName_dbg(chain.front()),model.LL_BoneName_dbg(chain.back()));
                chain.swap(rounds);
            }
        }
        if (chain.size()<4) continue;
        end=chain.back();
        const Fvector tray=link_at(end);
        const size_t loose=std::max<size_t>(1,chain.size()*3/4-1);
        const Fvector box_end=link_at(chain[loose-1]);
        m_profile.belt.used=true;
        m_profile.belt.tray={tray.x,tray.y,tray.z};
        m_profile.belt.box_end={box_end.x,box_end.y,box_end.z};
        m_profile.belt_free_bone=model.LL_BoneName_dbg(chain[loose]);
        SetBeltChain(model,chain);
        const bool kept=m_profile.rules.belt.Add(vr::GatePartOpen,n) & m_profile.rules.belt.Add(vr::GateMagazineIn) &
            m_profile.rules.fire.Add(vr::GateBeltSeated) & m_profile.rules.chamber.Add(vr::GateBeltSeated);
        if (!kept) Warn("too many reload conditions; the belt is not fully required");
        Note("belt %s..%s, loose from %s",
            model.LL_BoneName_dbg(chain.front()),model.LL_BoneName_dbg(end),m_profile.belt_free_bone.c_str());
    }
    return magazine;
}

void CVrWeaponInteraction::MeasureCycle(IKinematics& model)
{
    // The weapon's own first-person animations show which part cycles: the
    // bolt or slide in the shot animation, else the charging handle in the
    // empty reload. Play them on a private copy of the HUD model and take the
    // part that travels furthest straight back relative to its parent.
    LPCSTR hud=m_weapon.HudSection().c_str();
    const u16 count=model.LL_BoneCount();
    const VrNameTables& names=VrNames();
    m_profile.cycle_grab_mirror.reset();
    m_profile.evidence.cylinder_part=false;
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count) return;
    xr_vector<u8> excluded(count,0);
    const u16 trigger=FindTrigger(model);
    const u16 magazine=BoneNamed(model,m_profile.mag_bone);
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        excluded[id]=model.LL_GetData(id).GetParentID()==BI_NONE ||
            m_profile.ReloadMagazineBone(id,count) ||
            (magazine!=BI_NONE && Descends(model,id,magazine)) || ShellName(name) || AttachmentName(name);
    }
    // The trigger and the receiver chain carrying it: a shot animation that
    // kicks the receiver back must not make the whole gun the bolt.
    for (u16 id=trigger; id<count; id=model.LL_GetData(id).GetParentID()) excluded[id]=1;
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    // anm_shot_l is read at 97% of its length, off the 60 Hz grid.
    HudSample& copy=clips.Copy();
    auto* animated=copy.animated;
    auto* sample=copy.sample;
    // How far each part moves straight back relative to its parent, in the
    // shot animation and in the reload: the first of each that moves one.
    xr_vector<float> rear_shot(count,0.f), rear_reload(count,0.f);
    // And how far each turns about the bore (a bolt-action's handle) and
    // across the weapon (a lever) in the shot animation.
    xr_vector<float> turn_bore(count,0.f), turn_side(count,0.f);
    xr_vector<Fmatrix> first_local(count);
    // Each part's way back and turn about the bore at every shot frame: how
    // long it stays back, and whether a handle lifts before it comes back.
    xr_vector<xr_vector<float>> shot_back(count), shot_turn(count);
    const xr_vector<Fmatrix> bind_local=BindLocal(model,bind);
    const auto sample_motion=[&](std::initializer_list<LPCSTR> keys, xr_vector<float>& rear, bool turns) -> LPCSTR
    {
        if (clips.Bones()!=count) return nullptr;
        for (LPCSTR key:keys)
        {
            const VrSampledClip* clip=clips.Clip(key,240);
            if (!clip) continue;
            std::fill(rear.begin(),rear.end(),0.f);
            if (turns)
            {
                std::fill(turn_bore.begin(),turn_bore.end(),0.f);
                std::fill(turn_side.begin(),turn_side.end(),0.f);
                for (auto& frames:shot_back) frames.clear();
                for (auto& frames:shot_turn) frames.clear();
            }
            // One play of the clip: a cycling clip repeated would count its
            // time back twice.
            const int frames=ClipSteps(clip->length,240);
            for (int step=0;step<frames;++step)
            {
                for (u16 id=0;id<count;++id)
                {
                    if (excluded[id]) continue;
                    const u16 parent=model.LL_GetData(id).GetParentID();
                    Fmatrix to_parent; to_parent.invert(clip->At(step,parent));
                    Fvector now; to_parent.transform_tiny(now,clip->At(step,id).c);
                    const Fvector& rest=bind_local[id].c;
                    // Travel in the weapon's frame, using the parent's bind axes.
                    Fvector moved; moved.sub(now,rest);
                    bind[parent].transform_dir(moved);
                    const float back=-moved.z;
                    const bool straight=back>0.f && back>2.f*_sqrt(moved.x*moved.x+moved.y*moved.y);
                    if (straight)
                        rear[id]=std::max(rear[id],back);
                    if (turns)
                    {
                        shot_back[id].push_back(straight ? back : 0.f);
                        Fmatrix now_local;
                        now_local.mul_43(to_parent,clip->At(step,id));
                        if (!step) first_local[id]=now_local;
                        const float bore=vr::TurnAbout(first_local[id],now_local,bind[parent],2);
                        shot_turn[id].push_back(bore);
                        turn_bore[id]=std::max(turn_bore[id],bore);
                        turn_side[id]=std::max(turn_side[id],vr::TurnAbout(first_local[id],now_local,bind[parent],0));
                    }
                }
            }
            for (u16 id=0;id<count;++id)
                if (rear[id]>=0.01f) return key;
        }
        return nullptr;
    };
    LPCSTR shot_source=sample_motion({"anm_shots","anm_shot"},rear_shot,true);
    LPCSTR reload_source=sample_motion({"anm_reload_empty","anm_reload"},rear_reload,false);
    m_profile.shot_moves_magazine=false;
    // What the shots move inside the magazine (a belt feeding, a drum's
    // follower): VR copies it from the game's own model while the magazine
    // is seated. Logged so a belt that stays still can be told from one the
    // animation never moves.
    if (shot_source && magazine<count)
        if (const VrSampledClip* clip=clips.Clip(shot_source,240))
        {
            u16 most=BI_NONE; float farthest=0.f; unsigned moved=0, inside=0;
            const int steps=ClipSteps(clip->length,240);
            for (u16 id=0;id<count;++id)
            {
                if (id==magazine || !Descends(model,id,magazine)) continue;
                ++inside;
                float far_off=0.f;
                Fmatrix first; first.mul_43(Fmatrix().invert(clip->At(0,magazine)),clip->At(0,id));
                for (int step=1;step<steps;++step)
                {
                    Fmatrix now; now.mul_43(Fmatrix().invert(clip->At(step,magazine)),clip->At(step,id));
                    far_off=std::max(far_off,now.c.distance_to(first.c));
                }
                if (far_off>=0.002f) ++moved;
                if (far_off>farthest) { farthest=far_off; most=id; }
            }
            m_profile.shot_moves_magazine=moved>=2;
            // A belt in its box the shots feed with no cover to lay it under
            // (GAMMA's HK21): its links step toward the feed on each shot as a
            // laid belt's do (PoseBeltFeed), the longest chain of links in the
            // box, from the box to the feed. Copied from the game's shot, its
            // 16 mm were not seen moving.
            if (m_profile.shot_moves_magazine && !m_profile.belt.used && m_profile.belt_chain_ids.empty())
            {
                u16 end=BI_NONE; int depth=0;
                for (u16 id=0;id<count;++id)
                {
                    if (id==magazine || !Descends(model,id,magazine)) continue;
                    int d=0;
                    for (u16 a=id; a<count && a!=magazine; a=model.LL_GetData(a).GetParentID()) ++d;
                    if (d>depth) { depth=d; end=id; }
                }
                if (end!=BI_NONE && depth>=6)
                {
                    xr_vector<u16> chain;
                    for (u16 a=end; a<count && a!=magazine; a=model.LL_GetData(a).GetParentID()) chain.push_back(a);
                    std::reverse(chain.begin(),chain.end());
                    // The round on the last link is not a link: it rides it.
                    const auto counted_round=[&](u16 id)
                    {
                        for (const shared_str& name:m_weapon.bullets_bones)
                            if (name.size() && model.LL_BoneID(name.c_str())==id) return true;
                        return false;
                    };
                    while (chain.size()>6 && counted_round(chain.back())) chain.pop_back();
                    SetBeltChain(model,chain);
                    Note("the shots feed the belt %s..%s in the magazine one link a shot",
                        model.LL_BoneName_dbg(chain.front()),model.LL_BoneName_dbg(chain.back()));
                }
            }
            if (inside)
                Note("%s moves %u of the %u parts in the magazine%s%s (%.0f mm)",shot_source,moved,inside,
                    most!=BI_NONE ? ", most " : "",most!=BI_NONE ? model.LL_BoneName_dbg(most) : "",farthest*1000.f);
        }
    MeasureCylinder(model,clips,bind);
    const auto best=[&](const xr_vector<float>& rear, auto accept)
    {
        u16 found=BI_NONE; float most=0.f;
        for (u16 id=0;id<count;++id)
        {
            Fbox box;
            if (rear[id]>most && rear[id]>=0.01f && rear[id]<=0.2f && accept(id) && MeasureBone(model,id,box,true))
            { found=id; most=rear[id]; }
        }
        return found;
    };
    const auto any=[](u16) { return true; };
    // The bolt or slide: what the shot cycles (else what the reload pulls).
    u16 chosen=best(rear_shot,any);
    LPCSTR source=shot_source ? shot_source : "";
    m_profile.cycle_from_reload=false;
    bool unanimated=false;
    if (chosen==BI_NONE)
    {
        chosen=best(rear_reload,any); source=reload_source ? reload_source : "";
        // Only a handle stays still under fire: a bolt the shots do not
        // animate (an MP5's zatvor) still cycles.
        m_profile.cycle_from_reload=chosen!=BI_NONE && !NameHasAny(model.LL_BoneName_dbg(chosen),names.bolt_bones);
    }
    // A charging handle of its own: a part the reload pulls straight back
    // that the shots leave where it is (an MP5's on its front tube, a P90's
    // under the receiver, an AR-15's T). An AK's handle rides its carrier
    // and is found as the carrier. Not a part the reload moves only because
    // the part it hangs from does (GAMMA's UDP-9: the latch on its T-handle,
    // whose bolt hangs under the T): the T carrying the bolt is found below.
    const auto rides=[&](u16 id)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        return parent<count && rear_reload[parent]>=0.01f && rear_reload[parent]>=0.5f*rear_reload[id];
    };
    u16 handle=BI_NONE;
    if (chosen!=BI_NONE && shot_source)
        handle=best(rear_reload,[&](u16 id)
        {
            return id!=chosen && rear_shot[id]<0.3f*rear_reload[id] &&
                !OnOneChain(model,id,chosen) && !rides(id);
        });
    // Not shown by the animations (an AR-15's reload drops the bolt with its
    // release, never pulling the handle): a part named as a charging handle.
    if (handle==BI_NONE)
        for (u16 id=0;id<count && handle==BI_NONE;++id)
        {
            LPCSTR name=model.LL_BoneName_dbg(id);
            Fbox box;
            if (excluded[id] || id==chosen || rides(id) || !MeasureBone(model,id,box,true)) continue;
            if (NameHasAny(name,names.charging_handle_bones))
            {
                handle=id;
                if (chosen!=BI_NONE && OnOneChain(model,id,chosen)) handle=BI_NONE;
                if (rear_reload[id]<0.01f) rear_reload[id]=0.07f;
            }
        }
    // A second bolt-named part beside the receiver that the shots and the
    // reload leave still while they cycle another (GAMMA's FAL: "side" is
    // the carrier, "bolt" its non-reciprocating handle on the left, moved
    // only by a reload the HUD never plays): the handle, pulled through the
    // carrier's stroke. Not a bolt catch, release or stop. Still, or nearly:
    // GAMMA's UMP-45 twitches its zatvor 10 mm in the shot that cycles its
    // bolt 46 mm, and a sliver of the bolt seen in the ejection port was
    // racked in its place.
    if (handle==BI_NONE && chosen!=BI_NONE && shot_source && rear_shot[chosen]>=0.01f)
    {
        const float bore_x=BoreX();
        for (u16 id=0;id<count && handle==BI_NONE;++id)
        {
            LPCSTR name=model.LL_BoneName_dbg(id);
            Fbox box;
            if (excluded[id] || id==chosen || OnOneChain(model,id,chosen) ||
                !NameHasAny(name,names.bolt_bones) || strstr(name,"catch") || strstr(name,"release") ||
                strstr(name,"stop") || rear_shot[id]>=0.3f*rear_shot[chosen] || rear_reload[id]>=0.002f ||
                !MeasureBone(model,id,box,true)) continue;
            Fvector centre; box.getcenter(centre);
            if (_abs(centre.x-bore_x)<0.015f || box.max.z-box.min.z>0.2f) continue;
            handle=id;
            rear_reload[id]=clampr(rear_shot[chosen],0.01f,0.15f);
            Note("%s beside the receiver is still while the shots cycle %s: its charging handle",
                name,model.LL_BoneName_dbg(chosen));
        }
    }
    // A handle named only "slide" that no animation moves, reaching past the
    // cycling part on both sides (GAMMA's Grot, with an end on each side of
    // the receiver; its M4 Tac's and CAR-15's T): the bolt itself was racked,
    // at the ejection port. A bolt catch so named is a small part on one side.
    bool through=false;
    if (handle==BI_NONE && !Handgun() && chosen!=BI_NONE && shot_source && rear_shot[chosen]>=0.01f)
    {
        Fbox moving;
        const bool measured=MeasureBone(model,chosen,moving,false);
        for (u16 id=0;id<count && measured && handle==BI_NONE;++id)
        {
            LPCSTR name=model.LL_BoneName_dbg(id);
            Fbox box;
            if (excluded[id] || id==chosen || !vr::SlideHandleName(name) || OnOneChain(model,id,chosen) ||
                rear_shot[id]>=0.3f*rear_shot[chosen] || rear_reload[id]>=0.01f || !MeasureBone(model,id,box,false) ||
                box.min.x>moving.min.x-0.005f || box.max.x<moving.max.x+0.005f) continue;
            handle=id;
            through=true;
            rear_reload[id]=clampr(rear_shot[chosen],0.01f,0.15f);
            Note("%s reaches past %s on both sides and no animation moves it: its charging handle",
                name,model.LL_BoneName_dbg(chosen));
        }
    }
    // A handle carrying the bolt: the model hangs the bolt the shots cycle
    // under a small part of its own the shots leave still (an MP7's
    // T-handle, its reload pulling only the bolt). Pulled, it takes the bolt
    // with it; on a shot the bolt moves alone. Not the receiver: its mesh
    // is no longer than the bolt's and its stroke together.
    bool carrying=false;
    if (handle==BI_NONE && chosen!=BI_NONE && shot_source && rear_shot[chosen]>=0.01f)
    {
        const u16 parent=model.LL_GetData(chosen).GetParentID();
        Fbox own, bolt;
        if (parent<count && !excluded[parent] && rear_shot[parent]<0.3f*rear_shot[chosen] &&
            turn_bore[parent]<deg2rad(10.f) && turn_side[parent]<deg2rad(10.f) &&
            MeasureBone(model,parent,own,false) && MeasureBone(model,chosen,bolt,false) &&
            own.max.z-own.min.z<=bolt.max.z-bolt.min.z+rear_shot[chosen])
        {
            handle=parent;
            carrying=true;
        }
    }
    if (chosen==BI_NONE && handle!=BI_NONE) { chosen=handle; handle=BI_NONE; source="its name"; }
    // Nothing moved and no handle named: a bolt or carrier with a mesh of its
    // own that no animation moves (GAMMA's AMB-17, KRISS Vector, FAL), the
    // longest one (not a bolt catch). Its stroke is about half its length.
    if (chosen==BI_NONE)
    {
        float longest=0.f;
        for (u16 id=0;id<count;++id)
        {
            Fbox box;
            if (excluded[id] || !NameHasAny(model.LL_BoneName_dbg(id),names.bolt_bones) ||
                !MeasureBone(model,id,box,false))
                continue;
            const float length=box.max.z-box.min.z;
            if (length>longest) { longest=length; chosen=id; }
        }
        if (chosen!=BI_NONE)
        {
            rear_reload[chosen]=clampr(0.5f*longest,0.03f,0.09f);
            source="its name (no animation moves it)";
            unanimated=true;
        }
    }
    float travel=chosen!=BI_NONE ? std::max(rear_shot[chosen],rear_reload[chosen]) : 0.f;
    // Mechanics evidence (VrWeaponMechanics): how far the cycling part, a
    // handle on it or the part carrying it turns about the bore over the
    // shots (a bolt-action's handle lifts ~90 degrees; a self-loader's
    // carrier only slides), a lever swinging below the receiver, and
    // whether the last shot leaves the action back (holds open).
    vr::MechanicsEvidence& evidence=m_profile.evidence;
    evidence.cycling_part=chosen!=BI_NONE;
    evidence.separate_handle=handle!=BI_NONE;
    evidence.bolt_turn_deg=0.f;
    evidence.lever_part=evidence.has_shot_l=evidence.shot_l_holds_back=false;
    m_profile.action_path=vr::ActionPath();
    m_profile.path_bones.clear(); m_profile.path_poses.clear();
    const float centre_x=BoreX();
    const u16 trigger_parent=trigger!=BI_NONE ? model.LL_GetData(trigger).GetParentID() : BI_NONE;
    const u16 receiver=trigger_parent<count ? trigger_parent : (trigger!=BI_NONE ? trigger : u16(0));
    u16 turner=BI_NONE, lever=BI_NONE;
    if (chosen!=BI_NONE)
    {
        float turned=0.f;
        for (u16 id=0;id<count;++id)
            if (!excluded[id] && turn_bore[id]>turned && OnOneChain(model,id,chosen))
            { turned=turn_bore[id]; turner=id; }
        evidence.bolt_turn_deg=rad2deg(turned);
        // A lever: a part reaching below the trigger that the shot swings 30
        // degrees or more across the weapon (the Winchester's loop). By its
        // mesh: its pivot sits up at the receiver (GAMMA's Winchester 1873's
        // bolt_realise turns 71 degrees about a pivot above the trigger, and
        // by its origin it was taken for no lever).
        float swung=deg2rad(30.f);
        for (u16 id=0;id<count;++id)
        {
            Fbox reach;
            if (!excluded[id] && turn_side[id]>swung && m_profile.trigger_point && !Descends(model,id,chosen) &&
                MeasureBone(model,id,reach,true) && reach.min.y<m_profile.trigger_point->y)
            { swung=turn_side[id]; lever=id; }
        }
        evidence.lever_part=lever!=BI_NONE && evidence.bolt_turn_deg<vr::bolt_action_turn_deg;
    }
    // Back half its stroke or more for at most 0.15 s of the shot: the bolt
    // cycles by itself. A hand-worked bolt or lever stays back while the
    // hand works it (0.4 s or more).
    evidence.fast_return=false;
    if (chosen!=BI_NONE && shot_source && rear_shot[chosen]>=0.01f)
    {
        unsigned back_frames=0;
        for (float back:shot_back[chosen]) back_frames+=back>=0.5f*rear_shot[chosen];
        evidence.fast_return=vr::FastReturn(float(back_frames)/60.f);
    }
    evidence.turn_leads=false;
    if (chosen!=BI_NONE && turner!=BI_NONE && shot_source && shot_turn[turner].size()==shot_back[chosen].size())
        evidence.turn_leads=vr::TurnLeadsStroke(shot_turn[turner].data(),shot_back[chosen].data(),
            shot_back[chosen].size(),turn_bore[turner],rear_shot[chosen]);
    if (chosen!=BI_NONE && animated && sample && sample->LL_BoneCount()==count)
    {
        float length=0.f;
        evidence.has_shot_l=PlayHudMotion(*animated,hud,"anm_shot_l",&length);
        if (evidence.has_shot_l && length>0.f)
        {
            animated->LL_UpdateTracks(0.f,true,true);
            copy.Evaluate(length*0.97f);
            const float full=std::max(rear_shot[chosen],rear_reload[chosen]);
            evidence.shot_l_holds_back=full>0.005f && RearInReceiver(*sample,bind,chosen,receiver)>=0.6f*full;
        }
        // Worked by hand along the path its own shot animation moves it.
        if (shot_source && vr::BoltActionTurn(evidence.bolt_turn_deg,evidence.turn_leads))
        {
            // The knob rides the deepest of the turning part and the bolt.
            const u16 knob=turner!=BI_NONE && Descends(model,turner,chosen) ? turner : chosen;
            RecordActionPath(clips,model,bind,shot_source,knob,GrabPoint(model,knob,false,centre_x),receiver,chosen,true);
        }
        else if (shot_source && evidence.lever_part)
            RecordActionPath(clips,model,bind,shot_source,lever,LowestPoint(model,lever),receiver,chosen,false);
        // A dust cover: hinged beside the ejection port, swung open by the
        // shots and left open (its pose at the end of the shot).
        m_profile.dust_cover_bone="";
        evidence.dust_cover_part=false;
        if (shot_source && m_profile.shell_point.square_magnitude()>EPS_S)
            for (u16 id=0;id<count && !evidence.dust_cover_part;++id)
            {
                if (excluded[id] || OnOneChain(model,id,chosen) || id==lever) continue;
                if (turn_side[id]<deg2rad(30.f) && turn_bore[id]<deg2rad(30.f)) continue;
                Fbox box;
                if (!MeasureBone(model,id,box,true)) continue;
                Fvector centre; box.getcenter(centre);
                if (centre.distance_to(m_profile.shell_point)>0.06f) continue;
                const VrSampledClip* clip=clips.Frames(shot_source,120);
                if (!clip) break;
                // Its widest swing over the shot is its open pose.
                float widest=-1.f; Fmatrix open=bind[id];
                for (int step=0;step<120;++step)
                {
                    Fmatrix rel; rel.invert(clip->At(step,receiver)); rel.mulA_43(bind[receiver]);
                    Fmatrix pose; pose.mul_43(rel,clip->At(step,id));
                    const float off=pose.k.distance_to(bind[id].k)+pose.j.distance_to(bind[id].j);
                    if (off>widest) { widest=off; open=pose; }
                }
                evidence.dust_cover_part=true;
                m_profile.dust_cover_bone=model.LL_BoneName_dbg(id);
                m_profile.dust_cover_open=open;
                m_profile.dust_cover_grab=centre;
            }
    }
    if (chosen==BI_NONE)
    {
        // No moving part in the animations: still a closed bolt. A charging
        // point on the receiver above the trigger cycles it (no visible part).
        if (m_weapon.iMagazineSize<2 || m_profile.tube || !m_profile.trigger_point) return;
        m_profile.cycle_bone="";
        m_profile.cycle_travel=0.04f;
        // On the receiver's right side ahead of the trigger, where most such
        // guns (PK, RPD, AK family) carry it: the mesh's right extent there.
        m_profile.cycle_grab=*m_profile.trigger_point;
        m_profile.cycle_grab.y+=0.03f;
        m_profile.cycle_grab.z+=0.08f;
        {
            xr_vector<Fvector> points;
            PointCollector collector(points);
            for (u16 id=0;id<count;++id) model.EnumBoneVertices(collector,id);
            const Fvector& t=*m_profile.trigger_point;
            float right=-flt_max;
            for (const Fvector& p:points)
                if (p.z>t.z+0.03f && p.z<t.z+0.15f && p.y>t.y && p.y<t.y+0.07f) right=std::max(right,p.x);
            m_profile.cycle_grab.x=right>-flt_max ? right+0.015f : t.x+0.04f;
            // Not a belt-fed gun: an AR- or MP7-style handle at the rear of
            // the receiver's top, behind and under the rear sight (the MP7's
            // T-handle is part of its body mesh). The right-side point was
            // for machine guns; on an MP7 it sat beside the fore-end.
            if (!m_profile.belt.used)
            {
                float rear=flt_max;
                for (const Fvector& p:points)
                    if (_abs(p.x-t.x)<0.02f && p.y>t.y+0.03f && p.z>t.z-0.35f) rear=std::min(rear,p.z);
                float low=flt_max, high=-flt_max;
                for (const Fvector& p:points)
                    if (_abs(p.x-t.x)<0.02f && p.y>t.y+0.03f && p.z>=rear && p.z<=rear+0.03f)
                    { low=std::min(low,p.y); high=std::max(high,p.y); }
                if (rear<flt_max && low<high)
                {
                    m_profile.cycle_grab.set(t.x,0.5f*(low+high),rear+0.015f);
                    Note("no cycling part found; charging point at the rear of the receiver's top "
                        "(%.3f %.3f %.3f)",m_profile.cycle_grab.x,m_profile.cycle_grab.y,
                        m_profile.cycle_grab.z);
                }
            }
        }
        m_profile.grab_radius=0.08f;
        m_profile.travel_limit=m_profile.cycle_travel;
        m_profile.chamber=true;
        Note("no cycling part found; charging point on the right ahead of the trigger (%.3f %.3f %.3f)",
            m_profile.cycle_grab.x,m_profile.cycle_grab.y,m_profile.cycle_grab.z);
        return;
    }
    m_profile.cycle_bone=model.LL_BoneName_dbg(chosen);
    m_profile.handle_bone=handle!=BI_NONE ? model.LL_BoneName_dbg(handle) : "";
    m_profile.bolt_travel=0.f;
    if (handle!=BI_NONE)
    {
        m_profile.bolt_travel=clampr(std::max(rear_shot[chosen],rear_reload[chosen]),0.01f,0.15f);
        // A carrying handle's stroke is the bolt's: the reload pulls only that.
        travel=carrying ? m_profile.bolt_travel : rear_reload[handle];
    }
    m_profile.cycle_travel=clampr(travel,0.01f,0.15f);
    const u16 grabbed=handle!=BI_NONE ? handle : chosen;
    m_profile.cycle_grab=GrabPoint(model,grabbed,Handgun(),centre_x);
    // Knobs on both sides of one part (a P90's): either hand takes its own.
    if (const auto knobs=Handgun() ? std::nullopt : SideKnobs(model,grabbed,centre_x,through))
    {
        const Fvector &left=knobs->left, &right=knobs->right;
        m_profile.cycle_grab=left;
        m_profile.cycle_grab_mirror=right;
        Note("%s has a knob on each side, (%.3f %.3f %.3f) and (%.3f %.3f %.3f)",
            model.LL_BoneName_dbg(grabbed),left.x,left.y,left.z,right.x,right.y,right.z);
    }
    m_profile.grab_radius=0.07f;
    m_profile.travel_limit=m_profile.cycle_travel;
    // An open bolt (a PPSh's, a Thompson's): the idle holds it back, cocked,
    // most of its stroke behind its bind place. It fires from there; drawn
    // at its bind place (forward) and racked back from it, it sat in the
    // wrong place and moved backward where it should go forward.
    m_profile.open_bolt=false;
    m_profile.open_back=0.f;
    {
        const u16 cycle=model.LL_BoneID(m_profile.cycle_bone.c_str());
        const u16 receiver=ReceiverBone(model,trigger);
        const VrSampledClip* idle=clips.Bones()==count ? clips.Idle() : nullptr;
        if (idle && idle->Steps() && cycle<count && receiver<count && m_profile.cycle_travel>0.f)
        {
            const float back=RearInReceiver(idle->At(0,receiver),idle->At(0,cycle),bind,cycle,receiver);
            if (back>=0.02f && back>=0.6f*m_profile.cycle_travel)
            {
                m_profile.open_bolt=true;
                m_profile.open_back=std::min(back,m_profile.cycle_travel);
                Note("open bolt: the idle holds %s %.0f mm back (of %.0f mm travel), cocked on its sear",
                    m_profile.cycle_bone.c_str(),back*1000.f,m_profile.cycle_travel*1000.f);
            }
        }
        // No animation moves it (GAMMA's Thompsons): the model rests it
        // cocked when its face stands behind the middle of the magazine's
        // mouth, where a closed bolt is on the chamber ahead of it. Racked
        // back from there it went further back; it fires forward.
        m_profile.open_bolt_static=false;
        const u16 magazine=BoneNamed(model,m_profile.mag_bone);
        Fbox bolt, held;
        if (!m_profile.open_bolt && unanimated && cycle<count && magazine<count &&
            MeasureBone(model,cycle,bolt,false) && MeasureBone(model,magazine,held,false))
        {
            // The magazine's top: its points within 3 cm of its highest.
            xr_vector<Fvector> points;
            PointCollector collector(points);
            model.EnumBoneVertices(collector,magazine);
            float sum=0.f; unsigned top=0;
            for (const Fvector& p:points)
                if (p.y>=held.max.y-0.03f) { sum+=p.z; ++top; }
            const float mouth=top ? sum/float(top) : 0.5f*(held.min.z+held.max.z);
            if (top && bolt.max.z<mouth-0.01f)
            {
                m_profile.open_bolt=m_profile.open_bolt_static=true;
                Note("open bolt: %s rests %.0f mm behind the magazine's mouth (no animation moves it), cocked on its "
                    "sear; it fires forward from there",m_profile.cycle_bone.c_str(),(mouth-bolt.max.z)*1000.f);
            }
        }
    }
    // A magazine weapon with a working bolt chambers like the audited ones:
    // a fresh magazine (or a reload) in an empty gun needs the bolt pulled.
    // An open bolt has nothing to chamber until it fires.
    m_profile.chamber=!m_profile.open_bolt;
    // Holding open on the last round, a slide stop or bolt catch, and a
    // manually worked action come from the mechanics classification
    // (ClassifyMechanics), never from the rate of fire.
    Note("cycling part %s, %.0f mm travel (from %s); %s%s, grabbed at (%.3f %.3f %.3f)",
        m_profile.cycle_bone.c_str(),m_profile.cycle_travel*1000.f,source,
        handle!=BI_NONE ? "charging handle " : "racked by the same part",
        handle!=BI_NONE ? m_profile.handle_bone.c_str() : "",
        m_profile.cycle_grab.x,m_profile.cycle_grab.y,m_profile.cycle_grab.z);
}

void CVrWeaponInteraction::MeasureThrownParts(IKinematics& model)
{
    // A hand-worked gun's shot animation works the action itself and throws
    // the spent case (the stock Remington 870's gilza flies 0.5 m out). The
    // hand works it in VR, which ejects its own case; copied from the native
    // animation, a case flew from every shot. A part the shot takes 15 cm or
    // more from its place in the receiver is such a part. Its place is where
    // the shot's first frame has it, not its bind place: a clip or rounds
    // bound away from the gun and laid on it by the animation stay put.
    LPCSTR hud=m_weapon.HudSection().c_str();
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    const u16 trigger=FindTrigger(model);
    const u16 receiver=ReceiverBone(model,trigger);
    if (bind.size()<count || receiver>=count) return;
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    xr_vector<u8> thrown(count,0);
    xr_vector<Fvector> first(count);
    // Never the parts the hand works (a long bolt's knob, a lever's loop).
    xr_vector<u8> worked(count,0);
    for (const shared_str* part:{&m_profile.cycle_bone,&m_profile.pump_bone,&m_profile.handle_bone})
    {
        const u16 bone=part->size() ? model.LL_BoneID(part->c_str()) : u16(BI_NONE);
        ForSubtree(model,bone,[&](u16 id) { worked[id]=1; });
    }
    bool any=false;
    if (clips.Bones()==count)
        for (LPCSTR key:{"anm_shots","anm_shot"})
        {
            const VrSampledClip* clip=clips.Clip(key,120);
            if (!clip) continue;
            const int steps=ClipSteps(clip->length,120);
            for (int step=0;step<steps;++step)
            {
                Fmatrix rel; rel.invert(clip->At(step,receiver)); rel.mulA_43(bind[receiver]);
                for (u16 id=0;id<count;++id)
                {
                    if (thrown[id] || worked[id] || Descends(model,receiver,id)) continue;
                    Fvector now; rel.transform_tiny(now,clip->At(step,id).c);
                    if (!step) first[id]=now;
                    else if (now.distance_to(first[id])>=0.15f) { thrown[id]=1; any=true; }
                }
            }
            break;
        }
    if (!any) return;
    m_profile.thrown_mask.swap(thrown);
    for (u16 id=0;id<count;++id)
    {
        if (!m_profile.thrown_mask[id] || (model.LL_GetData(id).GetParentID()<count &&
            m_profile.thrown_mask[model.LL_GetData(id).GetParentID()])) continue;
        // DropCase throws it from its bind place: only a case bound where
        // the shot starts it (in the chamber), else the shell particles.
        Fbox box;
        if (!m_profile.case_bone.size() && first[id].distance_to(bind[id].c)<0.03f && MeasureBone(model,id,box,true))
        {
            m_profile.case_bone=model.LL_BoneName_dbg(id);
            box.getcenter(m_profile.case_center);
            box.getsize(m_profile.case_half);
            m_profile.case_half.mul(0.5f);
        }
        Note("%s thrown by the shot animation; kept in place while worked by hand",model.LL_BoneName_dbg(id));
    }
}

void CVrWeaponInteraction::MeasureCylinder(IKinematics& model, VrClipSampler& clips, const xr_vector<Fmatrix>& bind)
{
    // A handgun whose shot turns a part one chamber on (360/capacity degrees,
    // within 12) about the bore, spinning on its own axis: a revolver's
    // cylinder, whatever the engine class (GAMMA's MP-412 is a pistol; the
    // RSh-12's model names its cylinder a magazine). MeasureCycle has
    // cleared evidence.cylinder_part.
    m_profile.cylinder=false;
    m_profile.cylinder_bone=nullptr;
    for (auto& name:m_profile.chamber_bones) name=nullptr;
    for (auto& name:m_profile.chamber_tips) name=nullptr;
    for (auto& name:m_profile.open_bones) name=nullptr;
    const int capacity=m_weapon.iMagazineSize;
    const u16 count=model.LL_BoneCount();
    if (!Handgun() || capacity<4 || capacity>12 || clips.Bones()!=count || bind.size()<count) return;
    LPCSTR key="anm_shots";
    const VrSampledClip* clip=clips.Clip(key,240);
    if (!clip) { key="anm_shot"; clip=clips.Clip(key,240); }
    const float chamber_deg=360.f/float(capacity);
    for (u16 id=0;id<count && clip;++id)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        LPCSTR name=model.LL_BoneName_dbg(id);
        Fbox box;
        if (parent>=count || ShellName(name) || AttachmentName(name) || !MeasureBone(model,id,box,false)) continue;
        // Its mesh centre in its own frame: the axis it spins on.
        Fvector centre, own; box.getcenter(centre);
        Fmatrix to_own; to_own.invert(bind[id]); to_own.transform_tiny(own,centre);
        float turned=0.f, drift=0.f;
        Fmatrix first; Fvector first_at;
        for (int step=0;step<clip->Steps();++step)
        {
            Fmatrix to_parent; to_parent.invert(clip->At(step,parent));
            Fmatrix local; local.mul_43(to_parent,clip->At(step,id));
            Fvector at; local.transform_tiny(at,own);
            if (!step) { first=local; first_at=at; }
            turned=std::max(turned,vr::TurnAbout(first,local,bind[parent],2));
            drift=std::max(drift,at.distance_to(first_at));
        }
        if (_abs(rad2deg(turned)-chamber_deg)>12.f || drift>0.006f) continue;
        m_profile.evidence.cylinder_part=true;
        Note("%s turns %.0f deg about the bore in %s (%d chambers): a revolver's cylinder",
            name,rad2deg(turned),key,capacity);
        MeasureRevolver(model,clips,bind,id);
        return;
    }
    // A shot that turns nothing (plain Anomaly's MP-412: only its hammer and
    // trigger move; its cylinder is part of the barrel, lufa, that tips
    // down): one part holding a part of a size for each chamber (l1..l6),
    // set round the bore in a ring. The cylinder is the nearest part with a
    // mesh that carries them, not the receiver; it is one only if the reload
    // swings it out (MeasureRevolver).
    const u16 root=model.LL_GetBoneRoot();
    for (u16 group=0;group<count;++group)
    {
        xr_vector<Fvector> centres;
        Fvector first_size{};
        bool alike=true;
        for (u16 id=0;id<count && alike;++id)
        {
            Fbox box;
            if (model.LL_GetData(id).GetParentID()!=group || !MeasureBone(model,id,box,false)) continue;
            Fvector size, mid; box.getsize(size); box.getcenter(mid);
            if (centres.empty()) first_size=size;
            else alike=_abs(size.magnitude()-first_size.magnitude())<=0.3f*first_size.magnitude();
            centres.push_back(mid);
        }
        if (!alike || int(centres.size())!=capacity) continue;
        // A ring across the bore: the same distance from their middle (within
        // a quarter), 4-30 mm out, side by side along it (within 5 mm).
        Fvector middle{0.f,0.f,0.f};
        for (const Fvector& c:centres) middle.add(c);
        middle.div(float(centres.size()));
        float mean=0.f, near_r=flt_max, far_r=0.f, lo=flt_max, hi=-flt_max;
        for (const Fvector& c:centres)
        {
            const float r=_sqrt(_sqr(c.x-middle.x)+_sqr(c.y-middle.y));
            mean+=r; near_r=std::min(near_r,r); far_r=std::max(far_r,r);
            lo=std::min(lo,c.z); hi=std::max(hi,c.z);
        }
        mean/=float(centres.size());
        if (mean<0.004f || mean>0.03f || far_r-near_r>0.25f*mean || hi-lo>0.005f) continue;
        u16 cylinder=group;
        for (Fbox box;cylinder<count && cylinder!=root && !MeasureBone(model,cylinder,box,false);)
            cylinder=model.LL_GetData(cylinder).GetParentID();
        if (cylinder>=count || cylinder==root) continue;
        Note("%s holds %d alike parts in a ring %.0f mm round the bore (%s turns nothing): a revolver's cylinder, %s",
            model.LL_BoneName_dbg(group),capacity,mean*1000.f,clip ? key : "no shot",model.LL_BoneName_dbg(cylinder));
        MeasureRevolver(model,clips,bind,cylinder);
        if (m_profile.cylinder) m_profile.evidence.cylinder_part=true;
        return;
    }
}

void CVrWeaponInteraction::MeasureRevolver(IKinematics& model, VrClipSampler& clips, const xr_vector<Fmatrix>& bind,
    u16 cylinder)
{
    // The cylinder worked by hand, from the weapon's own reload: it swings
    // out (a crane) or tips down (a top-break's barrel) and back. Its rounds
    // are the round-named parts in it at rest, a case and its bullet one
    // chamber (GAMMA's RSh-12: patron_in_weapon_00N carrying bullet00N; the
    // MP-412 Rex: bullet_N_casing beside bullet_N). Open is the first moment
    // the reload has the cylinder 85% of the way out; there each part the
    // reload has moved is recorded as posed against its parent, and each
    // chamber's place is where the cylinder carries its round.
    const u16 count=model.LL_BoneCount();
    const int capacity=m_weapon.iMagazineSize;
    LPCSTR key="anm_reload_empty";
    const VrSampledClip* reload=clips.Clip(key,240);
    if (!reload) { key="anm_reload"; reload=clips.Clip(key,240); }
    const VrSampledClip* idle=clips.Idle();
    const u16 trigger=FindTrigger(model);
    if (!reload || !idle || trigger>=count || capacity>vr::max_chambers)
    {
        Note("revolver: no reload to open the cylinder by; the game's own reload");
        return;
    }
    const u16 receiver=ReceiverBone(model,trigger);
    const int steps=reload->Steps();
    // Model space, the receiver at its bind place.
    const auto at=[&](const VrSampledClip* clip, int step, u16 id)
    {
        Fmatrix m; m.mul_43(Fmatrix().invert(clip->At(step,receiver)),clip->At(step,id));
        return Fmatrix().mul_43(bind[receiver],m);
    };
    const auto local=[&](const VrSampledClip* clip, int step, u16 id)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        return Fmatrix().mul_43(Fmatrix().invert(clip->At(step,parent)),clip->At(step,id));
    };
    Fbox cylinder_box;
    if (!MeasureBone(model,cylinder,cylinder_box,false)) return;
    Fvector centre; cylinder_box.getcenter(centre);
    Fvector centre_own; Fmatrix().invert(bind[cylinder]).transform_tiny(centre_own,centre);
    const Fmatrix cylinder_rest=at(idle,0,cylinder);
    Fvector centre_rest; cylinder_rest.transform_tiny(centre_rest,centre_own);
    float farthest=0.f;
    xr_vector<float> out(steps,0.f);
    for (int step=0;step<steps;++step)
    {
        Fvector now; at(reload,step,cylinder).transform_tiny(now,centre_own);
        out[step]=now.distance_to(centre_rest);
        farthest=std::max(farthest,out[step]);
    }
    if (farthest<0.01f)
    {
        Note("revolver: %s does not move the cylinder out; the game's own reload",key);
        return;
    }
    int open=0;
    while (open<steps-1 && out[open]<0.85f*farthest) ++open;
    // The chambers: round-named parts with a mesh within 4 cm of the
    // cylinder's middle at rest; a round under another is that one's bullet,
    // a bullet beside a case (within 3 cm) is the case's.
    struct Round { u16 id; Fvector at; };
    xr_vector<Round> rounds;
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        Fbox box;
        if (!name || !ShellName(name) || !MeasureBone(model,id,box,false)) continue;
        Fvector mid; box.getcenter(mid);
        Fvector own; Fmatrix().invert(bind[id]).transform_tiny(own,mid);
        Fvector rest; at(idle,0,id).transform_tiny(rest,own);
        if (rest.distance_to(centre_rest)<=0.04f) rounds.push_back({id,rest});
    }
    const auto is_case=[&](u16 id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        return NameHas(name,"casing") || NameHas(name,"patron") || NameHas(name,"gilza") || NameHas(name,"cartridge") ||
            NameHas(name,"shell");
    };
    int chambers=0;
    // Where the cylinder carries a chamber's round, open.
    const auto place=[&](int c, u16 id)
    {
        const Fmatrix to_cylinder=Fmatrix().mul_43(Fmatrix().invert(cylinder_rest),at(idle,0,id));
        Fmatrix carried; carried.mul_43(at(reload,open,cylinder),to_cylinder);
        Fbox box; MeasureBone(model,id,box,false);
        Fvector mid; box.getcenter(mid);
        Fvector own; Fmatrix().invert(bind[id]).transform_tiny(own,mid);
        carried.transform_tiny(m_profile.chamber_open[c],own);
    };
    xr_vector<bool> taken;
    taken.assign(rounds.size(),false);
    // Cases first, then any round left with nothing over it.
    for (int pass=0;pass<2;++pass)
        for (size_t r=0;r<rounds.size() && chambers<capacity;++r)
        {
            if (taken[r] || (pass==0 && !is_case(rounds[r].id))) continue;
            bool under=false;
            for (size_t o=0;o<rounds.size();++o)
                if (o!=r && Descends(model,rounds[r].id,rounds[o].id)) under=true;
            if (under) continue;
            taken[r]=true;
            const int c=chambers++;
            m_profile.chamber_bones[c]=model.LL_BoneName_dbg(rounds[r].id);
            // Its bullet: under it, else the nearest round beside it.
            float nearest=0.03f;
            for (size_t o=0;o<rounds.size();++o)
            {
                if (o==r || taken[o]) continue;
                const bool child=Descends(model,rounds[o].id,rounds[r].id);
                const float d=rounds[o].at.distance_to(rounds[r].at);
                if (child || d<nearest)
                {
                    if (!child) nearest=d;
                    m_profile.chamber_tips[c]=model.LL_BoneName_dbg(rounds[o].id);
                    if (child) break;
                }
            }
            if (const shared_str& tip=m_profile.chamber_tips[c]; tip.size())
                for (size_t o=0;o<rounds.size();++o)
                    if (rounds[o].id==model.LL_BoneID(tip.c_str())) taken[o]=true;
            place(c,rounds[r].id);
        }
    // Not named as rounds: in the cylinder, a part holding one part of a size
    // for each chamber (GAMMA's 3DSS MP-412: "bullets" holding l1..l6, each a
    // case carrying its bullet b1..b6). Each holds its bullet.
    for (u16 group=0;group<count && !chambers;++group)
    {
        if (group!=cylinder && !Descends(model,group,cylinder)) continue;
        xr_vector<u16> held;
        Fvector first_size{};
        bool alike=true;
        for (u16 id=0;id<count && alike;++id)
        {
            Fbox box;
            if (model.LL_GetData(id).GetParentID()!=group || !MeasureBone(model,id,box,false)) continue;
            Fvector size; box.getsize(size);
            if (held.empty()) first_size=size;
            else alike=_abs(size.magnitude()-first_size.magnitude())<=0.3f*first_size.magnitude();
            held.push_back(id);
        }
        if (!alike || int(held.size())!=capacity) continue;
        for (u16 id:held)
        {
            const int c=chambers++;
            m_profile.chamber_bones[c]=model.LL_BoneName_dbg(id);
            for (u16 child=0;child<count;++child)
            {
                Fbox box;
                if (model.LL_GetData(child).GetParentID()==id && MeasureBone(model,child,box,false))
                { m_profile.chamber_tips[c]=model.LL_BoneName_dbg(child); break; }
            }
            place(c,id);
        }
    }
    if (!chambers)
    {
        Note("revolver: no rounds in the cylinder %s; the game's own reload",model.LL_BoneName_dbg(cylinder));
        return;
    }
    at(reload,open,cylinder).transform_tiny(m_profile.cylinder_open_centre,centre_own);
    // What the reload has moved by then, against its parent: the cylinder,
    // its crane or barrel, the latch; not the receiver or what carries it,
    // not the rounds (each chamber's are its own).
    struct Moved { u16 id; float how; Fmatrix pose, rest; };
    xr_vector<Moved> moved;
    for (u16 id=0;id<count;++id)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (parent>=count || id==receiver || Descends(model,receiver,id)) continue;
        bool round=false;
        for (int c=0;c<chambers;++c)
        {
            const u16 r=model.LL_BoneID(m_profile.chamber_bones[c].c_str());
            const u16 t=BoneNamed(model,m_profile.chamber_tips[c]);
            round=round || id==r || id==t || (r<count && Descends(model,id,r));
        }
        if (round) continue;
        const Fmatrix rest=local(idle,0,id), now=local(reload,open,id);
        const float trace=rest.i.dotproduct(now.i)+rest.j.dotproduct(now.j)+rest.k.dotproduct(now.k);
        const float angle=acosf(clampr((trace-1.f)*0.5f,-1.f,1.f));
        const float shift=rest.c.distance_to(now.c);
        if (shift<0.003f && angle<deg2rad(5.f)) continue;
        moved.push_back({id,shift+angle*0.05f,now,rest});
    }
    std::sort(moved.begin(),moved.end(),[](const Moved& a, const Moved& b) { return a.how>b.how; });
    string256 parts="";
    for (size_t n=0;n<moved.size() && n<6;++n)
    {
        m_profile.open_bones[n]=model.LL_BoneName_dbg(moved[n].id);
        m_profile.open_local[n]=moved[n].pose;
        m_profile.open_rest[n]=moved[n].rest;
        xr_strcat(parts,n ? ", " : "");
        xr_strcat(parts,model.LL_BoneName_dbg(moved[n].id));
    }
    m_profile.cylinder=true;
    m_profile.cylinder_bone=model.LL_BoneName_dbg(cylinder);
    Note("revolver: %d chambers in %s (%s%s...), opened by %s at %.0f%% of it (%s, %.0f mm out)",chambers,
        m_profile.cylinder_bone.c_str(),m_profile.chamber_bones[0].c_str(),
        m_profile.chamber_tips[0].size() ? " with its bullet" : "",key,100.f*float(open)/float(std::max(1,steps-1)),
        parts,farthest*1000.f);
}

void CVrWeaponInteraction::RecordActionPath(VrClipSampler& clips, IKinematics& model,
    const xr_vector<Fmatrix>& bind, LPCSTR key, u16 knob, const Fvector& grab, u16 receiver, u16 moving_bolt, bool knob_rear)
{
    const u16 count=model.LL_BoneCount();
    const VrSampledClip* clip=clips.Clip(key,240);
    if (!clip || clip->bones!=count) return;
    const int steps=std::max(2,std::min(240,int(clip->length*60.f)+1));
    clip=clips.Frames(key,steps);
    if (!clip) return;
    Fmatrix unbind; unbind.invert(bind[knob]);
    Fvector grab_local; unbind.transform_tiny(grab_local,grab);
    // Every bone's model-space pose in the receiver's frame, per step.
    xr_vector<Fvector> grabs; xr_vector<float> rears; xr_vector<Fmatrix> frames;
    grabs.reserve(steps); rears.reserve(steps); frames.reserve(size_t(steps)*count);
    for (int step=0;step<steps;++step)
    {
        Fmatrix rel; rel.invert(clip->At(step,receiver)); rel.mulA_43(bind[receiver]);
        Fmatrix at; at.mul_43(rel,clip->At(step,knob));
        Fvector g; at.transform_tiny(g,grab_local);
        grabs.push_back(g);
        // Back along the bore: the knob's own travel for a bolt (its lift
        // turns about the bore and moves nothing back); the bolt's for a
        // lever, whose knob swings down.
        rears.push_back(knob_rear ? std::max(0.f,grab.z-g.z) :
            (moving_bolt<count ? std::max(0.f,RearInReceiver(clip->At(step,receiver),clip->At(step,moving_bolt),
                bind,moving_bolt,receiver)) : 0.f));
        for (u16 id=0;id<count;++id) { Fmatrix pose; pose.mul_43(rel,clip->At(step,id)); frames.push_back(pose); }
    }
    // From the knob's first movement to the action fully worked (the bolt
    // furthest back, or a lever's widest swing).
    size_t start=0, end=0;
    while (start<grabs.size() && grabs[start].distance_to(grab)<0.002f) ++start;
    float furthest=0.f;
    for (size_t i=0;i<grabs.size();++i)
    {
        const float measure=moving_bolt<count && rears[i]>0.003f ? rears[i]+1.f : grabs[i].distance_to(grab);
        if (measure>furthest+1e-4f) { furthest=measure; end=i; }
    }
    if (start>=grabs.size() || end<=start) return;
    // The bones that move on the path (the bolt, its handle, a lever and
    // what it drives); all the rest keep their place.
    xr_vector<u16> moving;
    for (u16 id=0;id<count;++id)
        for (size_t i=start;i<=end;++i)
        {
            const Fmatrix& p=frames[i*count+id];
            if (p.c.distance_to(bind[id].c)>0.001f || p.k.distance_to(bind[id].k)>0.01f || p.j.distance_to(bind[id].j)>0.01f)
            { moving.push_back(id); break; }
        }
    if (moving.empty()) return;
    // Up to 64 keys: the closed rest pose, then the worked span.
    xr_vector<size_t> keys;
    const size_t span=end-start+1, stride=std::max<size_t>(1,(span+62)/63);
    for (size_t i=start;i<end;i+=stride) keys.push_back(i);
    keys.push_back(end);
    std::vector<vr::V3> points; std::vector<float> backs;
    points.push_back(vr::V3(grab.x,grab.y,grab.z)); backs.push_back(0.f);
    m_profile.path_bones=moving;
    m_profile.path_poses.clear();
    for (u16 id:moving) m_profile.path_poses.push_back(bind[id]);
    for (size_t i:keys)
    {
        points.push_back(vr::V3(grabs[i].x,grabs[i].y,grabs[i].z)); backs.push_back(rears[i]);
        for (u16 id:moving) m_profile.path_poses.push_back(frames[i*count+id]);
    }
    m_profile.action_path.Build(points,backs);
}

float CVrWeaponInteraction::CycleGrabTravel() const
{
    // How far back the part the hand takes is now: a slide or bolt with the
    // action, a separate handle by itself (it stays home while the bolt is
    // locked). A worked path already follows its knob.
    if (m_profile.manual_cycle && m_profile.action_path.Valid()) return 0.f;
    if (m_profile.handle_bone.size() || m_profile.cycle_from_reload) return m_handle_slide;
    return m_profile.open_bolt ? OpenBoltSlide() : m_mechanism.slide;
}
float CVrWeaponInteraction::OpenBoltHome() const
{
    // An animated open bolt is home at its bind place; one no animation
    // moves rests cocked there and runs its stroke forward.
    return m_profile.open_bolt_static ? -m_profile.cycle_travel : 0.f;
}
float CVrWeaponInteraction::OpenBoltSear() const
{
    if (m_profile.open_bolt_static) return 0.f;
    return m_profile.open_back>0.f ? m_profile.open_back : m_profile.cycle_travel;
}
float CVrWeaponInteraction::OpenBoltSlide() const
{
    const float home=OpenBoltHome();
    return home+(OpenBoltSear()-home)*m_open.Position();
}
float CVrWeaponInteraction::BoreX() const
{
    return m_profile.trigger_point ? m_profile.trigger_point->x : 0.f;
}
std::optional<Fvector> CVrWeaponInteraction::CycleGrabMirror() const
{
    // A worked bolt-action path has one knob.
    if (m_profile.manual_cycle && m_profile.action_path.Valid()) return std::nullopt;
    // Both knobs on the part (SideKnobs).
    if (m_profile.cycle_grab_mirror) return m_profile.cycle_grab_mirror;
    // The second knob in the receiver mesh (ambidextrous_handle): the first
    // mirrored across the bore. It moves the knob the model does show.
    if (!m_mechanics.ambidextrous_handle || !m_profile.trigger_point) return std::nullopt;
    if (_abs(m_profile.cycle_grab.x-BoreX())<0.01f) return std::nullopt;
    return AcrossBore(m_profile.cycle_grab);
}
Fvector CVrWeaponInteraction::NearestCycleGrab(const Fvector& hand) const
{
    // A handle with a knob each side: the one on the hand's side.
    Fvector knob=m_profile.cycle_grab;
    if (const auto mirror=CycleGrabMirror(); mirror && hand.distance_to(*mirror)<hand.distance_to(knob))
        knob=*mirror;
    // The reload's hand on the handle, when the mesh's point is 6 cm or
    // more from it (a bullpup's bolt in the stock, a handle the bolt mesh
    // does not show). That hand may be nowhere near the part (a pistol's
    // slide runs home by its stop), so it is only a second place to take
    // it. Sampled by RefreshAuthoredHands, never here.
    const Fvector& reload=m_hands.handle_hand;
    if (m_hands.handle_hand_valid && reload.distance_to(knob)>=0.06f && hand.distance_to(reload)<hand.distance_to(knob))
        return reload;
    return knob;
}
Fvector CVrWeaponInteraction::CycleGrabLocal() const
{
    if (!m_profile.manual_cycle || !m_profile.action_path.Valid())
        return m_cycle_grab_at.value_or(m_profile.cycle_grab);
    const vr::V3 knob=m_profile.action_path.GrabAt(m_action_u);
    return Fvector().set(knob.x,knob.y,knob.z);
}

bool CVrWeaponInteraction::PoseActionPath(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    bool posed=false;
    const vr::ActionPath& path=m_profile.action_path;
    const size_t bones=m_profile.path_bones.size();
    if (m_profile.manual_cycle && path.Valid() && bones && m_action_u>0.f &&
        m_profile.path_poses.size()==path.grab.size()*bones)
    {
        size_t key; float t;
        path.Locate(m_action_u,key,t);
        for (size_t b=0;b<bones;++b)
        {
            const u16 id=m_profile.path_bones[b];
            if (id>=poses.size()) continue;
            const Fmatrix& a=m_profile.path_poses[key*bones+b];
            const Fmatrix& c=m_profile.path_poses[(key+1)*bones+b];
            poses[id]=BlendPose(a,c,t);
        }
        posed=true;
    }
    if (m_dust_open && m_profile.dust_cover_bone.size())
    {
        const u16 id=model.LL_BoneID(m_profile.dust_cover_bone.c_str());
        if (id<poses.size()) { poses[id]=m_profile.dust_cover_open; posed=true; }
    }
    return posed;
}

namespace vrwi
{
// A file of configs\vr; null, with a line in the log saying what is then
// missing, when it is not installed.
static CInifile* LoadVrConfig(LPCSTR file, LPCSTR tag, LPCSTR without)
{
    string_path path, name;
    xr_sprintf(name,"vr\\%s",file);
    if (FS.exist(path,"$game_config$",name)) return xr_new<CInifile>(path,TRUE,TRUE,FALSE);
    Msg("! [%s] configs\\vr\\%s is not installed: %s",tag,file,without);
    return nullptr;
}
// Sections no game section is named by or trimmed to (OverrideNames): a typo,
// or a weapon pack that is not installed. Said in one line.
static void ReportUnusedOverrides(CInifile& overrides)
{
    xr_set<shared_str> used;
    char names[8][64];
    for (const CInifile::Sect& section:pSettings->sections())
    {
        const int n=vr::OverrideNames(section.Name.c_str(),names,8);
        for (int i=0;i<n;++i)
            if (overrides.section_exist(names[i])) used.insert(shared_str(names[i]));
    }
    xr_string unused;
    unsigned count=0;
    for (const CInifile::Sect& section:overrides.sections())
        if (xr_strcmp(section.Name.c_str(),"vr_derivation") && xr_strcmp(section.Name.c_str(),"vr_ballistics") &&
            !used.count(section.Name))
        {
            unused.append(count++ ? ", " : "").append(section.Name.c_str());
        }
    if (count)
        Msg("* [VR mechanics] vr_weapon_mechanics.ltx: %u sections name no section of this game "
            "(a typo, or a weapon pack not installed): %s",count,unused.c_str());
}
// configs\vr\vr_weapon_mechanics.ltx, read once; null when not installed.
CInifile* VrMechanicsOverrides()
{
    static CInifile* overrides=[]
    {
        CInifile* ini=LoadVrConfig("vr_weapon_mechanics.ltx","VR mechanics","no bolt catches or hold-open from it");
        if (ini) ReportUnusedOverrides(*ini);
        return ini;
    }();
    return overrides;
}
xr_vector<VrLooseRound> DefaultLooseRounds()
{
    xr_vector<VrLooseRound> rounds;
    rounds.push_back({"7.62x39","vr\\round_762x39.ogf",0.028f});
    return rounds;
}
void ReadNameList(CInifile& ini, LPCSTR key, xr_vector<xr_string>& list)
{
    if (!ini.line_exist("vr_derivation",key)) return;
    LPCSTR value=ini.r_string("vr_derivation",key);
    list.clear();
    for (int i=0,n=value ? _GetItemCount(value) : 0;i<n;++i)
    {
        xr_string item;
        _GetItem(value,i,item);
        if (!item.empty()) list.push_back(item);
    }
}
const VrNameTables& VrNames()
{
    static VrNameTables names;
    static bool loaded=false;
    if (loaded) return names;
    loaded=true;
    CInifile* ini=VrMechanicsOverrides();
    if (!ini || !ini->section_exist("vr_derivation")) return names;
    ReadNameList(*ini,"spent_case_bones",names.spent_case_bones);
    ReadNameList(*ini,"bolt_bones",names.bolt_bones);
    ReadNameList(*ini,"charging_handle_bones",names.charging_handle_bones);
    ReadNameList(*ini,"trigger_bones",names.trigger_bones);
    ReadNameList(*ini,"red_dot_shaders",names.red_dot_shaders);
    ReadNameList(*ini,"red_dot_textures",names.red_dot_textures);
    ReadNameList(*ini,"soft_lens_shaders",names.soft_lens_shaders);
    ReadNameList(*ini,"glass_shaders",names.glass_shaders);
    ReadNameList(*ini,"glass_textures",names.glass_textures);
    ReadNameList(*ini,"reticle_shaders",names.reticle_shaders);
    ReadNameList(*ini,"sight_bones",names.sight_bones);
    ReadNameList(*ini,"sight_textures",names.sight_textures);
    ReadNameList(*ini,"laser_shaders",names.laser_shaders);
    ReadNameList(*ini,"mouse_tuned_devices",names.mouse_tuned_devices);
    ReadNameList(*ini,"grenade_pin_bones",names.grenade_pin_bones);
    ReadNameList(*ini,"muzzle_bones",names.muzzle_bones);
    if (ini->line_exist("vr_derivation","loose_rounds"))
    {
        xr_vector<xr_string> entries;
        ReadNameList(*ini,"loose_rounds",entries);
        names.loose_rounds.clear();
        for (const xr_string& entry:entries)
        {
            // ammunition : mesh : half length (m)
            VrLooseRound round;
            xr_string length;
            _GetItem(entry.c_str(),0,round.ammo,':');
            _GetItem(entry.c_str(),1,round.visual,':');
            _GetItem(entry.c_str(),2,length,':');
            if (length.size()) round.half_length=float(atof(length.c_str()));
            if (round.ammo.empty() || round.visual.empty() || round.half_length<=0.f)
                Msg("! [VR mechanics] [vr_derivation] loose_rounds: bad entry %s",entry.c_str());
            else names.loose_rounds.push_back(round);
        }
    }
    return names;
}
// Any of the parts in a bone or section name, ignoring case (NameHas).
bool NameHasAny(LPCSTR name, const xr_vector<xr_string>& parts)
{
    for (const xr_string& part:parts) if (NameHas(name,part.c_str())) return true;
    return false;
}
// Any of the parts in a shader or texture name, exactly.
bool ContainsAny(LPCSTR text, const xr_vector<xr_string>& parts)
{
    for (const xr_string& part:parts) if (strstr(text,part.c_str())) return true;
    return false;
}
}
// configs\vr\vr_weapon_interactions.ltx, read once; null when not
// installed (every weapon then keeps its usual controls).
static CInifile* VrInteractionEntries()
{
    static CInifile* entries=LoadVrConfig("vr_weapon_interactions.ltx","VR interactions","every weapon keeps its usual controls");
    return entries;
}

// configs\vr\vr_fire_selectors.ltx: the fire selector each HUD model draws,
// and where each fire mode has it. Read once; null when not installed.
static CInifile* VrFireSelectors()
{
    static CInifile* selectors=LoadVrConfig("vr_fire_selectors.ltx","VR weapon","fire selectors are drawn still");
    return selectors;
}

void CVrWeaponInteraction::ClassifyMechanics(IKinematics& model)
{
    vr::MechanicsEvidence& e=m_profile.evidence;
    // The native active list, including installed fire-mode upgrades (they
    // fill it without marking the weapon as having modes); the selected mode
    // alone and the base config can both be misleading.
    e.automatic_mode=false;
    if (auto* weapon=m_weapon.cast_weapon_magazined())
        for (s8 mode:weapon->m_aFireModes)
            e.automatic_mode=e.automatic_mode || vr::HasAutomaticFireMode(mode);
    e.pistol_class=PistolHandgun();
    e.revolver_class=smart_cast<CWeaponRevolver*>(&m_weapon)!=nullptr;
    // weapon_class is the weapon's own key (m_profile.section is VR's name).
    const shared_str& own=m_weapon.cNameSect();
    LPCSTR weapon_class=READ_IF_EXISTS(pSettings,r_string,own,"weapon_class",nullptr);
    e.shotgun_class=m_weapon.VrShellLoader() && (!weapon_class || !xr_strcmp(weapon_class,"shotgun"));
    e.bm16_class=smart_cast<CWeaponBM16*>(&m_weapon)!=nullptr;
    e.launcher_class=smart_cast<CWeaponRG6*>(&m_weapon)!=nullptr || smart_cast<CWeaponRPG7*>(&m_weapon)!=nullptr;
    LPCSTR hud=m_weapon.HudSection().c_str();
    e.tri_state=m_weapon.IsTriStateReload() && pSettings->line_exist(hud,"anm_open") &&
        pSettings->line_exist(hud,"anm_add_cartridge") && pSettings->line_exist(hud,"anm_close");
    e.smg_class=weapon_class && !xr_strcmp(weapon_class,"smg");
    e.detachable_magazine=m_profile.detachable;
    e.belt=m_profile.belt.used;
    // A pump with a cycling bolt of its own (measured only when no animation
    // slides the pump) is a self-loader worked by hand at will (DualPump).
    e.pump_part=m_profile.pump_bone.size()!=0 && !m_profile.cycle_bone.size();
    e.break_hinge=m_profile.break_action;
    e.capacity=unsigned(std::max(0,m_weapon.iMagazineSize));
    e.barrels=m_profile.break_action ? (m_profile.shell_bones[0]!=m_profile.shell_bones[1] ? 2u : 1u) : 0u;
    m_mechanics=vr::Classify(e);
    m_mechanics.open_bolt=m_profile.open_bolt;
    // Overrides from configs\vr\vr_weapon_mechanics.ltx: every section that
    // names the weapon or its parent (vr::OverrideLayers), the more specific
    // winning key by key.
    CInifile* overrides=VrMechanicsOverrides();
    const shared_str parent=READ_IF_EXISTS(pSettings,r_string,own,"parent_section",own);
    char layers[16][64];
    const int layer_count=overrides ? vr::OverrideLayers(own.c_str(),parent.c_str(),
        [&](LPCSTR name) { return !!overrides->section_exist(name); },layers,16) : 0;
    // The keys set, for checking below that each one took effect.
    xr_vector<xr_string> applied;
    string512 sources="";
    for (int layer=0;layer<layer_count;++layer)
    {
        // For the log only: names that no longer fit are left out (an
        // overflowing xr_strcat is fatal).
        if (xr_strlen(sources)+xr_strlen(layers[layer])+4<sizeof(sources))
        {
            xr_strcat(sources,layer ? " < " : "");
            xr_strcat(sources,layers[layer]);
        }
        for (const auto& item:overrides->r_section(layers[layer]).Data)
        {
            LPCSTR key=item.first.c_str(), value=item.second.c_str();
            const char* why=nullptr;
            if (vr::ApplyMechanicsOverride(m_mechanics,key,value,&why))
            {
                if (std::find(applied.begin(),applied.end(),key)==applied.end()) applied.push_back(key);
            }
            else Msg("! [VR mechanics] [%s] %s = %s not applied: %s",layers[layer],key,value,why);
        }
    }
    if (layer_count) Msg("* [VR mechanics] %s: overrides from [%s]",own.c_str(),sources);
    const auto overridden=[&](LPCSTR key) { return std::find(applied.begin(),applied.end(),key)!=applied.end(); };
    // Not loaded in VR (yet): a revolver's cylinder, a muzzle-loaded
    // launcher and a weapon without a feed use the game's own reload.
    vr::SettleMechanics(m_mechanics);
    // An open bolt named by an override (a MAC-10's, its telescoping bolt
    // reaching past the magazine's mouth however it rests): cocked where the
    // model rests it, running its stroke forward from there, as a Thompson's.
    // Only a self-loader with a bolt to work.
    if (m_mechanics.open_bolt!=m_profile.open_bolt)
    {
        if (m_mechanics.open_bolt && (m_mechanics.action!=vr::ActionKind::SelfLoading || !m_profile.cycle_bone.size() ||
            m_profile.cycle_travel<=0.f))
        {
            Msg("! [VR mechanics] %s: open_bolt = true not applied: no self-loading bolt to work",own.c_str());
            m_mechanics.open_bolt=false;
        }
        else
        {
            m_profile.open_bolt=m_mechanics.open_bolt;
            m_profile.open_bolt_static=m_profile.open_bolt && m_profile.open_back<=0.f;
            m_profile.chamber=!m_profile.open_bolt;
        }
    }
    // A muzzle-loaded rocket launcher whose reload shows the round going in
    // (MeasureLauncherLoad): loaded by hand at its mouth. Nothing else the
    // model offered (its rocket read as a magazine) loads it.
    if (m_mechanics.feed==vr::FeedKind::Muzzle && LauncherLoadsByHand())
    {
        m_mechanics.vr_reload_supported=true;
        m_profile.detachable=m_profile.tube=m_profile.internal_rounds=m_profile.break_action=false;
        m_profile.reload_magazines.clear();
    }
    // A revolver whose reload opens its cylinder (MeasureRevolver): loaded by
    // hand, a round a chamber. Its cylinder is no magazine (the RSh-12's,
    // named one, was read as one) and nothing else loads it.
    if (m_mechanics.feed==vr::FeedKind::Cylinder && m_profile.cylinder)
    {
        m_mechanics.vr_reload_supported=true;
        m_profile.detachable=m_profile.tube=m_profile.internal_rounds=m_profile.break_action=false;
        m_profile.reload_magazines.clear();
    }
    else m_profile.cylinder=false;
    // The profile follows the classification.
    // A launcher has no bolt to charge: it fires whenever the game's own
    // reload has put a round in it. A derived charging point stalled the
    // RG-6's drum after each shot, and racking it took a grenade out while
    // its rocket object stayed attached. Nor has a revolver: its trigger
    // turns the cylinder. The charging point derived for a handgun without
    // a slide kept a reloaded MP-412 or RSh-12 from firing until racked.
    if (m_mechanics.action==vr::ActionKind::Launcher || m_mechanics.action==vr::ActionKind::Revolver)
    {
        m_profile.chamber=false;
        m_profile.cycle_travel=0.f;
        m_profile.travel_limit=0.f;
    }
    m_profile.manual_cycle=m_mechanics.action==vr::ActionKind::ManualBolt || m_mechanics.action==vr::ActionKind::Lever;
    if (!m_profile.manual_cycle) m_profile.action_path=vr::ActionPath();
    if (vr::ApplyManualActionPath(m_mechanics,m_profile.action_path,m_profile.cycle_grab,m_profile.cycle_travel))
    {
        m_profile.travel_limit=m_profile.cycle_travel;
        Note("worked along its shot animation: %.0f deg turn, %u keys, %.0f mm path, %.0f mm back",
            e.bolt_turn_deg,unsigned(m_profile.action_path.grab.size()),
            m_profile.action_path.length*1000.f,m_profile.action_path.RearMax()*1000.f);
    }
    m_profile.slide_stop=m_mechanics.has_slide_stop || m_mechanics.has_bolt_catch;
    m_profile.locks_on_empty=m_mechanics.supports_last_round_hold_open;
    if (!m_mechanics.has_dust_cover) m_profile.dust_cover_bone="";
    // A bolt-action's internal magazine loads a round at a time through
    // the open action, at the ejection port.
    m_profile.internal_rounds=m_mechanics.feed==vr::FeedKind::InternalRounds && m_mechanics.vr_reload_supported &&
        m_profile.cycle_bone.size();
    // Chosen again from the current ammunition (a caliber upgrade).
    m_profile.loose_round_visual=nullptr;
    if (m_profile.internal_rounds)
    {
        m_profile.loading_port=m_profile.shell_point.square_magnitude()>EPS_S ? m_profile.shell_point :
            m_profile.cycle_grab;
        // The bolt's face, closed: the opening is what it leaves drawn back.
        Fbox bolt;
        const bool measured=MeasureBone(model,model.LL_BoneID(m_profile.cycle_bone.c_str()),bolt,true);
        float across=measured ? 0.5f*(bolt.min.y+bolt.max.y) : m_profile.loading_port.y;
        // A hand-worked action: the model's own round in the chamber. A
        // config's shell point assumes a gun centred on its origin.
        if (m_profile.manual_cycle && m_profile.trigger_point)
        {
            float nearest=0.3f;
            for (u16 id=0;id<model.LL_BoneCount();++id)
            {
                Fbox box; Fvector centre;
                if (!ShellName(model.LL_BoneName_dbg(id)) || !MeasureBone(model,id,box,false)) continue;
                box.getcenter(centre);
                const float away=centre.distance_to(*m_profile.trigger_point);
                if (away<nearest) { nearest=away; m_profile.loading_port=centre; across=centre.y; }
            }
        }
        const vr::LoadOpening opening=vr::OpenAction(m_profile.loading_port.z,measured ? bolt.max.z : flt_max,
            m_profile.cycle_travel);
        m_profile.loading_rear.set(BoreX(),across,opening.rear);
        m_profile.loading_front.set(BoreX(),across,opening.front);
        m_profile.chamber=true;
        // The spent-case fallback below is chosen again too: kept, it hid
        // the 7.62x39 round after a caliber change.
        const VrNameTables& names=VrNames();
        if (NameHasAny(m_profile.shell_bones[1].c_str(),names.spent_case_bones)) m_profile.shell_bones[1]="";
        // A round of the model's own (a cartridge bone) to show in the hand:
        // one single round first, else whatever carries some (the Mosin's
        // cartridge bone holds the chambered round and a whole clip).
        for (u16 pass=0;pass<2;++pass)
        for (u16 id=0;id<model.LL_BoneCount() && !m_profile.shell_bones[1].size();++id)
        {
            LPCSTR name=model.LL_BoneName_dbg(id);
            Fbox box;
            if (!ShellName(name) || NameHasAny(name,names.spent_case_bones) || !MeasureBone(model,id,box,true)) continue;
            Fvector size; box.getsize(size);
            if (!pass && !vr::OneRound(size.x,size.y,size.z)) continue;
            m_profile.shell_bones[1]=name;
            box.getcenter(m_profile.shell_center[1]);
            m_profile.shell_box_half.set(0.006f,0.006f,0.04f);
        }
        // Live rounds sharing a clip bone (the SKS's): one extracted live
        // cartridge for the ammunition (loose_rounds), rather than the
        // spent-case bone.
        string_path round_path;
        if (!m_profile.shell_bones[1].size())
            for (const VrLooseRound& round:names.loose_rounds)
                if (std::any_of(m_weapon.m_ammoTypes.begin(),m_weapon.m_ammoTypes.end(),
                        [&](const shared_str& ammo) { return NameHas(ammo.c_str(),round.ammo.c_str()); }) &&
                    FS.exist(round_path,"$game_meshes$",round.visual.c_str()))
                {
                    m_profile.loose_round_visual=round.visual.c_str();
                    m_profile.shell_center[1].set(0,0,0);
                    m_profile.shell_box_half.set(0.006f,0.006f,round.half_length);
                    break;
                }
        // Other models without a separate live round retain their case.
        for (u16 id=0;id<model.LL_BoneCount() && !m_profile.shell_bones[1].size();++id)
        {
            if (m_profile.loose_round_visual.size()) break;
            LPCSTR name=model.LL_BoneName_dbg(id);
            Fbox box;
            if (!NameHasAny(name,names.spent_case_bones) || !MeasureBone(model,id,box,true)) continue;
            m_profile.shell_bones[1]=name;
            box.getcenter(m_profile.shell_center[1]);
            m_profile.shell_box_half.set(0.006f,0.006f,0.04f);
        }
    }
    m_profile.thrown_mask.clear();
    m_profile.case_bone=nullptr;
    if (m_profile.manual_cycle || m_profile.pump_bone.size())
    {
        m_weapon.VrDropActionShotLayers();
        MeasureThrownParts(model);
    }
    // Left to the game's own reload: no VR loader stays on to block it,
    // whatever the model offered (a magazine, barrels, a tube).
    if (!m_mechanics.vr_reload_supported)
    {
        m_profile.tube=m_profile.internal_rounds=m_profile.break_action=false;
        if (m_profile.detachable)
        {
            m_profile.detachable=false;
            // Its reload's spare magazines stay as the game's animation shows them.
            m_profile.reload_magazines.clear();
            Msg("* [VR mechanics] %s: magazine %s left to the game's own reload",m_profile.section.c_str(),
                m_profile.mag_bone.c_str());
        }
    }
    // A feed or action the overrides ask for that the model does not offer.
    vr::ProfileHandling found;
    found.detachable=m_profile.detachable; found.belt=m_profile.belt.used;
    found.chambers=m_profile.break_action; found.tube=m_profile.tube; found.internal_rounds=m_profile.internal_rounds;
    found.cycling=m_profile.cycle_travel>0.f; found.pump=m_profile.pump_bone.size()!=0;
    if (overridden("feed") && !vr::FeedHonoured(m_mechanics.feed,found))
        Msg("! [VR mechanics] %s: feed = %s not applied: the model shows no such feed",own.c_str(),
            vr::FeedName(m_mechanics.feed));
    if (overridden("action") && !vr::ActionHonoured(m_mechanics.action,found))
        Msg("! [VR mechanics] %s: action = %s not applied: the model shows no part that works so",own.c_str(),
            vr::ActionName(m_mechanics.action));
    // Where the bolt catch (the receiver's left side above the rear of the
    // magazine well) or slide stop (the frame's left side above the
    // trigger) is pressed.
    // On the part itself where the model has it apart; else where the
    // models that do have it (GAMMA's AR-15s and pistols, by their meshes).
    const u16 catch_id=BoneNamed(model,m_profile.catch_bone);
    Fbox catch_box;
    if ((m_mechanics.has_bolt_catch || m_mechanics.has_slide_stop) && catch_id<model.LL_BoneCount() &&
        MeasureBone(model,catch_id,catch_box,true))
    {
        catch_box.getcenter(m_profile.release_point);
        const float bore=BoreX();
        m_profile.release_point.x=bore-catch_box.min.x>=catch_box.max.x-bore ? catch_box.min.x : catch_box.max.x;
    }
    else if (m_mechanics.has_bolt_catch && m_profile.detachable)
        m_profile.release_point.set(m_profile.mag_box_center.x-m_profile.mag_box_half.x-0.006f,
            m_profile.mag_box_center.y+m_profile.mag_box_half.y-0.008f,
            m_profile.mag_box_center.z-m_profile.mag_box_half.z-0.003f);
    else if (const auto& t=m_profile.trigger_point)
        m_profile.release_point.set(t->x-0.013f,t->y+0.015f,t->z-0.015f);
    Msg("* [VR mechanics] %s: %s, %s, %s(%u)%s%s%s%s%s%s%s; bolt turn %.0f deg%s%s%s%s",m_profile.section.c_str(),
        vr::FamilyName(m_mechanics.family),vr::ActionName(m_mechanics.action),vr::FeedName(m_mechanics.feed),
        m_mechanics.capacity,
        m_mechanics.open_bolt ? ", open bolt" : "",
        m_mechanics.supports_last_round_hold_open ? ", holds open" : "",
        m_mechanics.has_bolt_catch ? ", bolt catch" : "",
        m_mechanics.has_slide_stop ? ", slide stop" : "",
        m_mechanics.has_charging_handle ?
            (m_mechanics.ambidextrous_handle ? ", charging handle each side" : ", charging handle") : "",
        m_mechanics.has_dust_cover ? ", dust cover" : m_mechanics.handle_notch ? ", handle notch" : "",
        m_mechanics.requires_manual_charging ? ", charged by hand" : "",
        e.bolt_turn_deg,e.turn_leads ? ", handle lifts first" : "",e.fast_return ? ", cycles itself" : "",
        e.has_shot_l ? (e.shot_l_holds_back ? ", last shot holds open" : ", last shot closes") : "",
        m_mechanics.vr_reload_supported ? "" : "; the game's own reload");
    // A weapon-specific interaction comes only from this section's own
    // checked entry (never a variant's or parent's), on the HUD model it
    // was checked on, and only when the model shows the part it works.
    m_interaction=vr::InteractionSet{};
    m_mag_grip=vr::MagazineGrip{};
    m_catch_contact=vr::CatchContact{};
    m_catch_hand_known=false;
    CInifile* entries=VrInteractionEntries();
    if (entries && vr::InteractionSectionListed(own.c_str(),[&](LPCSTR name) { return !!entries->section_exist(name); }))
    {
        LPCSTR model_name=READ_IF_EXISTS(pSettings,r_string,hud,"item_visual",nullptr);
        vr::InteractionEntry entry;
        for (const auto& item:entries->r_section(own).Data)
            vr::SetInteractionKey(entry,item.first.c_str(),item.second.c_str());
        vr::InteractionEvidence found;
        found.detachable_magazine=m_profile.detachable;
        found.pistol_slide=m_mechanics.family==vr::WeaponFamily::Pistol && m_profile.cycle_bone.size()!=0 &&
            m_profile.cycle_travel>0.f;
        found.slide_stop=m_mechanics.has_slide_stop;
        found.internal_bolt=m_profile.internal_rounds && !m_profile.manual_cycle && !m_profile.open_bolt &&
            m_mechanics.supports_last_round_hold_open && m_profile.cycle_travel>0.f;
        found.bolt_catch=m_mechanics.has_bolt_catch;
        const vr::InteractionDecision decision=vr::DecideInteraction(entry,model_name,found);
        m_interaction=decision.profile;
        if (m_interaction.Any())
            Msg("* [VR interactions] %s (%s): %s on",own.c_str(),model_name,vr::InteractionSetName(m_interaction).c_str());
        if (!decision.reason.empty())
        {
            // What was asked for and is not on (one of two may be).
            vr::InteractionSet missing=entry.profile;
            if (m_interaction.mag!=vr::InteractionProfile::None) missing.mag=vr::InteractionProfile::None;
            if (m_interaction.action!=vr::InteractionProfile::None) missing.action=vr::InteractionProfile::None;
            Msg("! [VR interactions] %s (%s): %s off: %s",own.c_str(),model_name ? model_name : "no model",
                vr::InteractionSetName(missing).c_str(),decision.reason.c_str());
        }
    }
}

void CVrWeaponInteraction::MeasureSmallParts(IKinematics& model)
{
    // The bolt catch of a checked weapon (its entry in the interactions
    // database) and the fire selector its model's line names, both drawn
    // without a bone: pieces of the mesh joined to nothing else
    // (VrSmallParts.h). Nothing that fits: nothing moves. A few
    // milliseconds, once per model.
    m_small_parts=nullptr;
    m_selector_known=false;
    const bool want_catch=m_interaction.action==vr::InteractionProfile::BoltCatchSlap && !m_profile.catch_bone.size();
    std::vector<vr::SelectorSpec> selectors;
    if (CInifile* file=VrFireSelectors())
    {
        const std::string name=vr::NormalizeModelPath(m_profile.visual.c_str());
        if (file->section_exist("fire_selectors") && file->line_exist("fire_selectors",name.c_str()) &&
            !vr::ParseSelectors(file->r_string("fire_selectors",name.c_str()),selectors))
            Msg("! [VR weapon] vr_fire_selectors.ltx: the line of %s cannot be read",name.c_str());
    }
    if (!want_catch && selectors.empty()) return;
    static xr_map<xr_string,std::shared_ptr<const SmallParts>> measured;
    const xr_string key=xr_string(m_profile.visual.c_str())+(want_catch ? "|catch" : "");
    auto& result=measured[key];
    if (!result)
    {
        CTimer timer; timer.Start();
        auto found=std::make_shared<SmallParts>();
        const u16 count=model.LL_BoneCount(), trigger=FindTrigger(model);
        xr_vector<Fmatrix> bind;
        model.LL_GetBindTransform(bind);
        if (bind.size()>=count)
        {
            // The catch and an AR's selector are found from the trigger; a
            // piece the model's line names needs none (GAMMA's SR-2).
            const bool aimed=trigger<count;
            Fbox box;
            Fvector centre=aimed ? bind[trigger].c : Fvector().set(0.f,0.f,0.f);
            if (aimed && MeasureBone(model,trigger,box,false)) box.getcenter(centre);
            const float bore=BoreX();
            const auto pieces=[&](u16 from, u16 to)
            {
                std::vector<vr::Tri> tris;
                TriangleCollector collect(tris);
                for (u16 id=from;id<to;++id) model.EnumBoneVertices(collect,id);
                return vr::MeshPieces(tris);
            };
            const std::vector<vr::MeshPiece> all=pieces(0,count);
            const auto points=[](const std::vector<vr::MeshPiece>& of)
            {
                xr_vector<Fvector> out;
                for (const vr::V3& p:vr::PiecePoints(of)) out.push_back(F(p));
                return out;
            };
            const bool ar=std::any_of(selectors.begin(),selectors.end(),
                [](const vr::SelectorSpec& s) { return s.kind==vr::SelectorKind::Ar; });
            u16 own=BI_NONE;
            for (u16 id=0;id<count && own==BI_NONE && ar;++id)
                if (vr::SelectorName(model.LL_BoneName_dbg(id)) && model.LL_GetData(id).GetParentID()<count &&
                    MeasureBone(model,id,box,false)) own=id;
            const u16 receiver=ReceiverBone(model,trigger);
            const std::vector<vr::MeshPiece> body=want_catch || (ar && own==BI_NONE) ? pieces(receiver,receiver+1) :
                std::vector<vr::MeshPiece>();
            if (want_catch && aimed)
            {
                const vr::CatchPart part=vr::FindCatch(body,V(centre),bore);
                if (part.found)
                {
                    found->catch_points=points(vr::WholePieces(all,part.pieces));
                    found->catch_pin=part.pin;
                    found->catch_press=F(part.press);
                }
            }
            vr::SelectorPart& selector=found->selector;
            bool bone=false;
            for (const vr::SelectorSpec& spec:selectors)
            {
                bone=spec.kind==vr::SelectorKind::Ar && own!=BI_NONE;
                if (spec.kind!=vr::SelectorKind::Ar)
                {
                    selector=vr::MatchSelector(all,spec);
                    // One on a bone of its own is posed by that bone, from
                    // the bind pose the marks were read in: animations turn
                    // it (GAMMA's MP5 idles with it on auto).
                    for (u16 id=0;id<count && selector.found && !bone;++id)
                        if (vr::SelectorBone(model.LL_BoneName_dbg(id)) && model.LL_GetData(id).GetParentID()<count &&
                            vr::MatchSelector(pieces(id,id+1),spec).found) { own=id; bone=true; }
                }
                else if (aimed)
                {
                    selector=vr::FindSelector(bone ? pieces(own,own+1) : body,V(centre),bore);
                    if (selector.found && !bone) selector.pieces=vr::WholePieces(all,selector.pieces);
                    selector.found=selector.found && !selector.pieces.empty();
                }
                if (selector.found) break;
            }
            if (selector.found && !bone) found->selector_points=points(selector.pieces);
            else if (selector.found)
            {
                found->selector_bone=model.LL_BoneName_dbg(own);
                found->selector_bind=bind[own];
                found->selector_parent.invert(bind[model.LL_GetData(own).GetParentID()]);
            }
            selector.pieces.clear();
        }
        Note("small parts: bolt catch %s, fire selector %s%s (%.1f ms)",
            found->catch_points.size() ? "drawn moving" : want_catch ? "not found" : m_profile.catch_bone.size() ? "has a bone" : "none",
            selectors.empty() ? "not known" : found->selector.found ? "drawn moving" : "not found",
            found->selector_bone.size() ? " (its own bone)" : "",timer.GetElapsed_sec()*1000.f);
        result=found;
    }
    m_small_parts=result;
    if (result->catch_points.size()) m_profile.release_point=result->catch_press;
}

void CVrWeaponInteraction::MeasureCatch(IKinematics& model)
{
    // The part holding the action open, by what the weapon's own animations
    // do with it (vr::CatchEvidence): lifted at the start of the empty reload
    // or in the empty idle, with the bolt back, and home with the bolt. One
    // only named so (vr::CatchName) and never moved is pressed in 1.5 mm.
    // None found (a 1911's is part of its frame): nothing moves.
    m_profile.catch_bone=nullptr;
    m_profile.catch_rest=m_profile.catch_held=m_profile.catch_pressed=Fidentity;
    const u16 count=model.LL_BoneCount();
    const u16 cycle=BoneNamed(model,m_profile.cycle_bone);
    if (m_profile.break_action || cycle>=count || m_profile.cycle_travel<=0.f) return;
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count) return;
    const u16 trigger=FindTrigger(model), receiver=ReceiverBone(model,trigger);
    const u16 magazine=BoneNamed(model,m_profile.mag_bone);
    const u16 handle=BoneNamed(model,m_profile.handle_bone);
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    const VrSampledClip* idle=clips.Bones()==count ? clips.Idle() : nullptr;
    const auto rear=[&](const VrSampledClip& clip, int step)
    {
        return RearInReceiver(clip.At(step,receiver),clip.At(step,cycle),bind,cycle,receiver);
    };
    // The bolt held back at the first step of one of these.
    const VrSampledClip* open=nullptr;
    LPCSTR open_key=nullptr;
    int open_steps=0;
    if (idle)
        for (LPCSTR key:{"anm_reload_empty","anm_idle_empty"})
        {
            const VrSampledClip* clip=clips.Clip(key,360);
            if (!clip || !clip->Steps() || rear(*clip,0)<0.6f*m_profile.cycle_travel) continue;
            open=clip; open_key=key;
            open_steps=std::min(clip->Steps(),ClipSteps(clip->length,360));
            break;
        }
    // Its first step with the bolt home again; none in the empty idle.
    int home=-1;
    for (int step=1;open && step<open_steps && home<0;++step)
        if (rear(*open,step)<0.25f*m_profile.cycle_travel) home=step;
    const auto local=[&](const VrSampledClip& clip, int step, u16 id) -> Fmatrix
    {
        Fmatrix inverse; inverse.invert(clip.At(step,model.LL_GetData(id).GetParentID()));
        return Fmatrix().mul_43(inverse,clip.At(step,id));
    };
    const auto turn=[](const Fmatrix& a, const Fmatrix& b)
    {
        const float cosine=(a.i.dotproduct(b.i)+a.j.dotproduct(b.j)+a.k.dotproduct(b.k)-1.f)*0.5f;
        return rad2deg(acosf(clampr(cosine,-1.f,1.f)));
    };
    const float bore=BoreX();
    u16 found=BI_NONE;
    int best=0;  // 1 named and still, 2 moved, 3 named and moved
    vr::CatchEvidence what;
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        const u16 parent=model.LL_GetData(id).GetParentID();
        Fbox box;
        if (parent>=count || id==trigger || id==receiver || OnOneChain(model,id,cycle) ||
            (handle<count && OnOneChain(model,id,handle)) || (magazine<count && OnOneChain(model,id,magazine)) ||
            vr::AttachmentName(name) || vr::ShellName(name) || vr::MagazineRoundName(name) || NameHas(name,"hammer") ||
            NameHas(name,"trigger") || NameHas(name,"sight") || NameHas(name,"lens") || NameHas(name,"bipod") ||
            !MeasureBone(model,id,box,false)) continue;
        // Beside the action, not at the end of a stock or a barrel.
        Fvector centre; box.getcenter(centre);
        if (m_profile.trigger_point && centre.distance_to(*m_profile.trigger_point)>0.3f) continue;
        const bool named=vr::CatchName(name);
        vr::CatchEvidence e;
        e.left=bore-box.min.x;
        e.size=std::max(box.max.x-box.min.x,std::max(box.max.y-box.min.y,box.max.z-box.min.z));
        Fmatrix rest, held;
        if (open)
        {
            rest=local(*idle,0,id);
            held=local(*open,0,id);
            e.turn_deg=turn(rest,held);
            e.shift=rest.c.distance_to(held.c);
            // Still up a fifth of a second before the bolt is home, down
            // by as long after.
            if (home>=0 && e.turn_deg>EPS_L)
                e.returns=turn(rest,local(*open,std::max(0,home-12),id))>=0.5f*e.turn_deg &&
                    turn(rest,local(*open,std::min(open_steps-1,home+12),id))<=0.5f*e.turn_deg;
        }
        const int grade=named ? (open && vr::CatchMoves(e) ? 3 : 1) : open && vr::CatchUnnamed(e) ? 2 : 0;
        if (grade<=best) continue;
        best=grade; found=id; what=e;
        if (grade>=2)
        {
            m_profile.catch_rest=rest;
            m_profile.catch_held=held;
            // Pressed: on past its rest, the way it goes home.
            const float over=vr::CatchOvertravel(e.turn_deg);
            Fmatrix& pressed=m_profile.catch_pressed;
            pressed=rest;
            pressed.j.mad(Fvector().sub(rest.j,held.j),over).normalize_safe();
            pressed.k.mad(Fvector().sub(rest.k,held.k),over);
            pressed.k.mad(pressed.j,-pressed.k.dotproduct(pressed.j)).normalize_safe();
            pressed.i.crossproduct(pressed.j,pressed.k);
            pressed.c.mad(Fvector().sub(rest.c,held.c),over);
        }
        else
        {
            Fmatrix inverse; inverse.invert(bind[parent]);
            m_profile.catch_rest.mul_43(inverse,bind[id]);
            m_profile.catch_held=m_profile.catch_pressed=m_profile.catch_rest;
            const float height=box.max.y-box.min.y, depth=box.max.z-box.min.z;
            if (!PistolHandgun() && height>=0.018f && height<=0.037f && depth<=0.0165f && height>=1.5f*depth)
            {
                // An AR-15's paddle: it stands out at the top with the bolt
                // held open, on a pin along the weapon (VrSmallParts.h).
                const bool right=centre.x>bore;
                const vr::V3 pin=vr::CatchPin(V(box.min),V(box.max),right);
                const auto turned=[&](float deg)
                {
                    Fmatrix local; local.mul_43(ToMatrix(vr::CatchTurn(pin,right ? -deg : deg)),bind[id]);
                    local.mulA_43(inverse);
                    return local;
                };
                m_profile.catch_held=turned(vr::catch_held_deg);
                m_profile.catch_pressed=turned(vr::catch_pressed_deg);
            }
            else
            {
                // Down on a pistol's slide stop, into the receiver on a catch.
                Fvector way;
                if (PistolHandgun()) way.set(0.f,-0.0015f,0.f);
                else way.set(centre.x>bore ? -0.0015f : 0.0015f,0.f,0.f);
                inverse.transform_dir(way);
                m_profile.catch_pressed.c.add(way);
            }
        }
    }
    if (found==BI_NONE) return;
    m_profile.catch_bone=model.LL_BoneName_dbg(found);
    if (best>=2) Note("bolt catch or slide stop: %s, up %.1f deg and %.1f mm with the action open (%s)",
        m_profile.catch_bone.c_str(),what.turn_deg,what.shift*1000.f,open_key);
    else Note("bolt catch or slide stop: %s, moved by no animation: %s",m_profile.catch_bone.c_str(),
        m_profile.catch_held.c.similar(m_profile.catch_rest.c,EPS_S) && turn(m_profile.catch_rest,m_profile.catch_held)<1.f ?
            "only pressed in" : "turned on its pin");
}

void CVrWeaponInteraction::DetectShells(IKinematics& model, u16 trigger)
{
    // A launcher with a drum is neither barrels nor a tube: the game's own
    // reload (only two chambers can be loaded by hand).
    if (smart_cast<CWeaponRG6*>(&m_weapon) && m_weapon.iMagazineSize>2)
    {
        Note("launcher holding %d rounds; the game's own reload",m_weapon.iMagazineSize);
        return;
    }
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    // Barrels reach the muzzle, or the model's front: a sawn-off inherits
    // the full-length gun's fire point.
    BoneBounds whole;
    for (u16 id=0;id<count;++id) model.EnumBoneVertices(whole,id);
    const float muzzle_z=whole.count ? std::min(m_profile.muzzle.z,whole.box.max.z) : m_profile.muzzle.z;
    const float trigger_z=trigger!=BI_NONE ? m_profile.trigger_point.value_or(Fvector{}).z : 0.f;
    // What the weapon's own animations move: how far each part slides
    // straight back and turns, relative to its parent, over its shots, pump
    // strokes, opening, closing and reloads. A pump is a part they slide
    // back; break-action barrels are a part they swing open. A semi-automatic
    // shotgun's fore-end or a tube gun's barrel never moves, so neither is
    // taken for one by its name or shape alone.
    LPCSTR hud=m_weapon.HudSection().c_str();
    xr_vector<float> back(count,0.f), turn(count,0.f);
    bool sampled=false;
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    const xr_vector<Fmatrix> bind_local=BindLocal(model,bind);
    if (clips.Bones()==count && bind.size()>=count)
        for (LPCSTR key:{"anm_shots","anm_shot","anm_shot_1","anm_shot_2","anm_pump","anm_open","anm_close",
            "anm_close_empty","anm_add_cartridge","anm_reload","anm_reload_1","anm_reload_2","anm_reload_empty"})
        {
            const VrSampledClip* clip=clips.Clip(key,180);
            if (!clip) continue;
            sampled=true;
            const int steps=ClipSteps(clip->length,180);
            for (int step=0;step<steps;++step)
            {
                for (u16 id=0;id<count;++id)
                {
                    const u16 parent=model.LL_GetData(id).GetParentID();
                    if (parent>=count) continue;
                    const Fmatrix& rest=bind_local[id];
                    Fmatrix now;
                    now.mul_43(Fmatrix().invert(clip->At(step,parent)),clip->At(step,id));
                    Fvector moved; moved.sub(now.c,rest.c);
                    bind[parent].transform_dir(moved);
                    if (-moved.z>2.f*_sqrt(moved.x*moved.x+moved.y*moved.y)) back[id]=std::max(back[id],-moved.z);
                    Fquaternion a, b; a.set(rest); b.set(now);
                    const float dot=_abs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w);
                    turn[id]=std::max(turn[id],2.f*acosf(clampr(dot,0.f,1.f)));
                }
            }
        }
    const bool bm16=smart_cast<CWeaponBM16*>(&m_weapon)!=nullptr;
    // Break-action: a bone carrying shell meshes whose subtree reaches the
    // muzzle (the barrels), which the animations swing open 15 degrees or
    // more (or a BM-16-class gun whose animations show none). Its origin is
    // the hinge.
    // A BM-16-class gun whose animations show no turn (some TOZ-34 sawn-off
    // models) still breaks open: a second pass takes the bone carrying the
    // shells to the muzzle without the turn.
    for (int pass=0;pass<2 && !m_profile.break_action;++pass)
    for (u16 hinge=0;hinge<count && !m_profile.break_action;++hinge)
    {
        if (model.LL_GetData(hinge).GetParentID()==BI_NONE) continue;
        if (sampled ? (turn[hinge]<deg2rad(15.f) && !(bm16 && pass==1)) : !bm16) continue;
        int shells=0;
        Fbox box;
        for (u16 id=0;id<count && shells<2;++id)
            if (id!=hinge && Descends(model,id,hinge) && RoundName(model.LL_BoneName_dbg(id)) &&
                MeasureBone(model,id,box,true))
            {
                m_profile.shell_bones[shells]=model.LL_BoneName_dbg(id);
                box.getcenter(m_profile.shell_center[shells++]);
            }
        if (!shells || !MeasureBone(model,hinge,box,true) || box.max.z<muzzle_z-0.12f) continue;
        // The part carrying the trigger is the gun, tilted by its reload.
        if (trigger!=BI_NONE && Descends(model,trigger,hinge))
        {
            m_profile.shell_bones[0]=m_profile.shell_bones[1]="";
            continue;
        }
        if (shells==1)
        {
            m_profile.shell_bones[1]=m_profile.shell_bones[0];
            m_profile.shell_center[1]=m_profile.shell_center[0];
        }
        m_profile.break_action=true;
        m_profile.hinge_bone=model.LL_BoneName_dbg(hinge);
        m_profile.hinge_point=bind[hinge].c;
        m_profile.hinge_angle=sampled && turn[hinge]>=deg2rad(15.f) ? clampr(turn[hinge],deg2rad(25.f),deg2rad(60.f)) :
            deg2rad(35.f);
        Note("break-action, barrels on %s open %.0f deg",
            m_profile.hinge_bone.c_str(),rad2deg(m_profile.hinge_angle));
    }
    const bool launcher=smart_cast<CWeaponRG6*>(&m_weapon)!=nullptr;
    if (!m_profile.break_action && (bm16 || launcher))
    {
        // The barrels: the bone (not the receiver chain carrying the
        // trigger) whose own mesh reaches the muzzle and has the most of it.
        u16 barrels=BI_NONE; unsigned most=0;
        for (u16 id=0;id<count;++id)
        {
            if (model.LL_GetData(id).GetParentID()==BI_NONE || (trigger!=BI_NONE && Descends(model,trigger,id))) continue;
            BoneBounds part;
            EnumSubtreeVertices(model,id,part);
            if (!part.count || part.box.max.z<muzzle_z-0.12f || part.count<=most) continue;
            // Turning in its animations (or none sampled at all) when it can.
            if (sampled && turn[id]<deg2rad(5.f) && !bm16) continue;
            most=part.count; barrels=id;
        }
        BoneBounds part;
        EnumSubtreeVertices(model,barrels,part);
        if (barrels!=BI_NONE && part.count)
        {
            // Chambers at the barrels' breech: side by side or over and
            // under, as the barrels are wider or taller (one for a launcher).
            Fvector size, centre; part.box.getsize(size); part.box.getcenter(centre);
            const float breech=part.box.min.z+0.03f;
            if (launcher || m_weapon.iMagazineSize<2)
                for (int c2=0;c2<2;++c2) m_profile.shell_center[c2].set(centre.x,centre.y,breech);
            else if (size.x>size.y)
            {
                m_profile.shell_center[0].set(centre.x-size.x*0.25f,centre.y,breech);
                m_profile.shell_center[1].set(centre.x+size.x*0.25f,centre.y,breech);
            }
            else
            {
                m_profile.shell_center[0].set(centre.x,centre.y+size.y*0.25f,breech);
                m_profile.shell_center[1].set(centre.x,centre.y-size.y*0.25f,breech);
            }
            // Rounds carried by the receiver's bone (an M79's grenade, a
            // Gunslinger TOZ-34's two shells) are still in the barrels: they
            // open with them. Up to one per chamber, each given the chamber
            // it sits in: the higher of an over-and-under pair, or the left
            // of a side-by-side one, is the first (as the chambers above).
            // Taking only the first found left the other barrel's shell
            // drawn loaded whatever it held, and closed when opened.
            u16 found[2]={BI_NONE,BI_NONE};
            Fvector at[2];
            for (u16 id=0;id<count && found[1]==BI_NONE;++id)
            {
                LPCSTR name=model.LL_BoneName_dbg(id);
                Fbox box; Fvector middle;
                if (Descends(model,id,barrels) || !MeasureBone(model,id,box,true) || !RoundName(name)) continue;
                box.getcenter(middle);
                Fbox near_barrels=part.box; near_barrels.grow(0.03f);
                if (!near_barrels.contains(middle)) continue;
                // A second one in the same place is the same chamber's.
                if (found[0]!=BI_NONE && middle.distance_to(at[0])<0.01f) continue;
                const int slot=found[0]==BI_NONE ? 0 : 1;
                found[slot]=id; at[slot]=middle;
            }
            if (found[0]!=BI_NONE)
            {
                const bool over_under=!(size.x>size.y);
                const bool swap=found[1]!=BI_NONE && !launcher && m_weapon.iMagazineSize>=2 &&
                    (over_under ? at[1].y>at[0].y : at[1].x<at[0].x);
                if (swap) { std::swap(found[0],found[1]); std::swap(at[0],at[1]); }
                if (found[1]==BI_NONE || launcher || m_weapon.iMagazineSize<2) { found[1]=found[0]; at[1]=at[0]; }
                for (int c2=0;c2<2;++c2)
                {
                    m_profile.shell_bones[c2]=model.LL_BoneName_dbg(found[c2]);
                    m_profile.shell_center[c2]=at[c2];
                }
                m_profile.shell_box_half.set(0.025f,0.025f,0.05f);
                if (found[1]!=found[0])
                    Note("shells %s and %s in the two chambers",m_profile.shell_bones[0].c_str(),
                        m_profile.shell_bones[1].c_str());
            }
            m_profile.break_action=true;
            m_profile.hinge_bone=model.LL_BoneName_dbg(barrels);
            m_profile.hinge_point=bind[barrels].c;
            m_profile.hinge_angle=sampled && turn[barrels]>=deg2rad(15.f) ?
                clampr(turn[barrels],deg2rad(25.f),deg2rad(60.f)) : deg2rad(35.f);
            Note("break-action (barrels found by shape), barrels on %s open %.0f deg",
                m_profile.hinge_bone.c_str(),rad2deg(m_profile.hinge_angle));
        }
        else
        {
            Warn("break-action gun, but no barrels part found; the game's own reload");
            return;
        }
    }
    if (m_profile.break_action)
    {
        // Another round part in the same chamber (within 1 cm), which would
        // stay drawn in an emptied barrel: GAMMA's TOZ-34 sawn-off has
        // cartridgeup/dn and shellup/dn in the same places.
        for (int c=0;c<2;++c)
        {
            m_profile.shell_twins[c]="";
            if (!m_profile.shell_bones[c].size() || (c==1 && m_profile.shell_bones[1]==m_profile.shell_bones[0]))
                continue;
            float nearest=0.01f;
            for (u16 id=0;id<count;++id)
            {
                LPCSTR name=model.LL_BoneName_dbg(id);
                Fbox box; Fvector middle;
                if (!name || !RoundName(name) || m_profile.shell_bones[0]==name || m_profile.shell_bones[1]==name ||
                    (c==1 && m_profile.shell_twins[0]==name) || !MeasureBone(model,id,box,true)) continue;
                box.getcenter(middle);
                const float distance=middle.distance_to(m_profile.shell_center[c]);
                if (distance<nearest) { nearest=distance; m_profile.shell_twins[c]=name; }
            }
            if (m_profile.shell_twins[c].size())
                Note("chamber %d: %s drawn with %s",c,m_profile.shell_twins[c].c_str(),m_profile.shell_bones[c].c_str());
        }
        if (m_profile.shell_bones[1]==m_profile.shell_bones[0]) m_profile.shell_twins[1]=m_profile.shell_twins[0];
        // Parts bound elsewhere that the reload swings open with the barrels
        // (a sawn-off barrel drawn inside the long one): where the barrels
        // turn furthest, each keeps its rest place against them (within
        // 2 mm), so they open with them rather than stay closed, seen.
        const u16 barrels=model.LL_BoneID(m_profile.hinge_bone.c_str());
        int found=0;
        if (sampled && barrels<count && model.LL_GetData(barrels).GetParentID()<count)
        {
            const u16 holder=model.LL_GetData(barrels).GetParentID();
            const VrSampledClip* best_clip=nullptr; int best_step=-1; float most=deg2rad(10.f);
            for (LPCSTR key:{"anm_reload","anm_reload_1","anm_reload_2","anm_reload_empty","anm_open"})
                if (const VrSampledClip* clip=clips.Clip(key,180))
                    for (int step=0;step<clip->Steps();++step)
                    {
                        Fmatrix now; now.mul_43(Fmatrix().invert(clip->At(step,holder)),clip->At(step,barrels));
                        Fquaternion a, b; a.set(bind_local[barrels]); b.set(now);
                        const float angle=2.f*acosf(clampr(_abs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w),0.f,1.f));
                        if (angle>most) { most=angle; best_clip=clip; best_step=step; }
                    }
            const Fmatrix to_barrels=Fmatrix().invert(bind[barrels]);
            for (u16 id=0;best_clip && id<count && found<2;++id)
            {
                Fbox box;
                if (Descends(model,id,barrels) || Descends(model,barrels,id) ||
                    model.LL_GetData(id).GetParentID()>=count || (trigger!=BI_NONE && Descends(model,trigger,id)) ||
                    !MeasureBone(model,id,box,true)) continue;
                bool carried=false;
                for (const shared_str& shell:m_profile.shell_bones)
                    if (shell.size()) carried=carried || Descends(model,id,model.LL_BoneID(shell.c_str()));
                for (int p=0;p<found;++p)
                    carried=carried || Descends(model,id,model.LL_BoneID(m_profile.hinge_parts[p].c_str()));
                if (carried) continue;
                Fmatrix now, rest;
                now.mul_43(Fmatrix().invert(best_clip->At(best_step,barrels)),best_clip->At(best_step,id));
                rest.mul_43(to_barrels,bind[id]);
                if (now.c.distance_to(rest.c)>0.002f || now.k.dotproduct(rest.k)<0.999f) continue;
                m_profile.hinge_parts[found++]=model.LL_BoneName_dbg(id);
                Note("%s swings open with the barrels",model.LL_BoneName_dbg(id));
            }
        }
        return;
    }
    // Tube: one shell at a time through a port ahead of the trigger guard.
    // A shell mesh posed for the reload animation provides the held shell;
    // other loose shells (for example at the ejection port) are hidden.
    m_profile.tube=true;
    m_profile.loading_port=m_profile.trigger_point.value_or(Fvector{});
    m_profile.loading_port.add(Fvector().set(0.f,-0.012f,0.07f));
    // A loading gate: the part a round pushes aside as it goes in, which the
    // weapon's anm_add_cartridge turns (GAMMA's Winchester 1873: "lock" on the
    // receiver's right side, 27 degrees). Not a round, not the gun itself.
    // Rounds go in there rather than under the receiver ahead of the trigger.
    if (const VrSampledClip* add=clips.Bones()==count && bind.size()>=count ? clips.Clip("anm_add_cartridge",180) : nullptr)
    {
        u16 gate=BI_NONE;
        float widest=deg2rad(15.f);
        const int steps=ClipSteps(add->length,180);
        for (u16 id=0;id<count;++id)
        {
            const u16 parent=model.LL_GetData(id).GetParentID();
            LPCSTR name=model.LL_BoneName_dbg(id);
            Fbox own;
            if (parent>=count || !name || id==trigger || RoundName(name) || (trigger!=BI_NONE && Descends(model,trigger,id)) ||
                !MeasureBone(model,id,own,false)) continue;
            float most=0.f;
            for (int step=0;step<steps;++step)
            {
                Fmatrix now; now.mul_43(Fmatrix().invert(add->At(step,parent)),add->At(step,id));
                Fquaternion a, b; a.set(bind_local[id]); b.set(now);
                most=std::max(most,2.f*acosf(clampr(_abs(a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w),0.f,1.f)));
            }
            if (most>widest) { widest=most; gate=id; }
        }
        Fbox box;
        if (gate!=BI_NONE && MeasureBone(model,gate,box,false))
        {
            box.getcenter(m_profile.loading_port);
            Note("loading gate %s turns %.0f deg in anm_add_cartridge: rounds go in at (%.3f %.3f %.3f)",
                model.LL_BoneName_dbg(gate),rad2deg(widest),m_profile.loading_port.x,m_profile.loading_port.y,
                m_profile.loading_port.z);
        }
    }
    int hidden=0;
    for (u16 id=0;id<count;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        Fbox box;
        if (!ShellName(name) || !MeasureBone(model,id,box,true)) continue;
        if (!m_profile.shell_bones[1].size() && !NameHasAny(name,VrNames().spent_case_bones))
        {
            m_profile.shell_bones[1]=name;
            box.getcenter(m_profile.shell_center[1]);
            m_profile.shell_box_half.set(0.011f,0.011f,0.034f);
        }
        if (hidden<3) m_profile.hidden_parts[hidden++]=name;
    }
    // Pump: a fore-end the animations slide back 3 cm or more, named as
    // one or else a long part ahead of the trigger. Without animations only
    // a named one counts.
    const auto slides=[&](u16 id) { return sampled ? back[id]>=0.03f : true; };
    u16 pump=BI_NONE, fore_end=BI_NONE;
    bool named_still=false;
    for (u16 id=0;id<count && pump==BI_NONE;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        if (!NameHas(name,"pomp") && !NameHas(name,"pump") && !NameHas(name,"forend") && !NameHas(name,"cevie"))
            continue;
        Fbox own;
        // Named, with a mesh of its own, and no animation slides it (GAMMA's
        // SPAS-12, whose shots cycle its bolt): a fore-end all the same.
        if (slides(id)) pump=id;
        else if (MeasureBone(model,id,own,false)) { pump=id; named_still=true; }
    }
    for (u16 id=0;id<count && pump==BI_NONE && sampled;++id)
    {
        Fbox box;
        if (model.LL_GetData(id).GetParentID()==BI_NONE || !MeasureBone(model,id,box,false)) continue;
        LPCSTR name=model.LL_BoneName_dbg(id);
        if (NameHas(name,"scope") || NameHas(name,"silencer") || NameHas(name,"launcher") ||
            ShellName(name)) continue;
        // Below the bore (round the magazine tube), not a bolt in the receiver.
        Fvector centre; box.getcenter(centre);
        const bool under=m_profile.muzzle.square_magnitude()<EPS_S || centre.y<m_profile.muzzle.y-0.015f;
        if (!(box.min.z>trigger_z+0.04f && box.max.z-box.min.z>0.12f && box.max.z<muzzle_z && under)) continue;
        if (slides(id)) { pump=id; continue; }
        // A fore-end hung from a part the strokes slide (GAMMA's Remington
        // 870 and KS-23: bolt_foregrip under bolt): still against its
        // parent, it was no pump, and the bolt it rides cycled itself on
        // every shot. That part is the pump, held at this fore-end. Not the
        // receiver chain carrying the trigger.
        for (u16 a=model.LL_GetData(id).GetParentID(); a<count && model.LL_GetData(a).GetParentID()<count;
            a=model.LL_GetData(a).GetParentID())
        {
            if (a==trigger || (trigger!=BI_NONE && Descends(model,trigger,a))) break;
            if (back[a]>=0.03f) { pump=a; fore_end=id; break; }
        }
    }
    Fbox box;
    if (pump!=BI_NONE && MeasureBone(model,fore_end!=BI_NONE ? fore_end : pump,box,false))
    {
        m_profile.pump_bone=model.LL_BoneName_dbg(pump);
        box.getcenter(m_profile.pump_grab);
        xr_vector<Fvector> points;
        PointCollector collector(points);
        model.EnumBoneVertices(collector,fore_end!=BI_NONE ? fore_end : pump);
        Fvector sum; sum.set(0,0,0); unsigned used=0;
        const float bore=m_profile.muzzle.square_magnitude()>EPS_S ? m_profile.muzzle.y : box.max.y;
        for (const Fvector& p:points)
            if (p.z>trigger_z+0.08f && p.y<bore-0.01f) { sum.add(p); ++used; }
        if (used>=10) m_profile.pump_grab=sum.div(float(used));
        m_profile.pump_travel=sampled && !named_still ? clampr(back[pump],0.04f,0.12f) : 0.08f;
        m_profile.pump_still=sampled && named_still;
        Note("pump %s%s%s, %.0f mm stroke%s, held at (%.3f %.3f %.3f)",
            m_profile.pump_bone.c_str(),fore_end!=BI_NONE ? " carrying the fore-end " : "",
            fore_end!=BI_NONE ? model.LL_BoneName_dbg(fore_end) : "",m_profile.pump_travel*1000.f,
            m_profile.pump_still ? " (no animation slides it: its bolt is measured too)" : "",
            m_profile.pump_grab.x,m_profile.pump_grab.y,m_profile.pump_grab.z);
    }
}

void CVrWeaponInteraction::BuildCloud(IKinematics& model, xr_vector<Fvector>& cloud) const
{
    // Static and slide parts only: the magazine, chambered shells and
    // optional attachments do not form the surface the hands grip.
    cloud.clear();
    CloudCollector collector(cloud);
    const u16 magazine=m_profile.detachable ? model.LL_BoneID(m_profile.mag_bone.c_str()) : u16(BI_NONE);
    for (u16 id=0;id<model.LL_BoneCount();++id)
    {
        bool skip=(magazine!=BI_NONE && Descends(model,id,magazine)) ||
            m_profile.ReloadMagazineBone(id,model.LL_BoneCount());
        for (u16 bone=id;!skip && bone!=BI_NONE && bone<model.LL_BoneCount();
             bone=model.LL_GetData(bone).GetParentID())
        {
            LPCSTR name=model.LL_BoneName_dbg(bone);
            skip=ShellName(name) || AttachmentName(name);
            if (model.LL_GetData(bone).GetParentID()==bone) break;
        }
        if (!skip) model.EnumBoneVertices(collector,id);
    }
    // Keep the per-frame finger test bounded on very dense meshes.
    if (cloud.size()>6000)
    {
        const size_t stride=cloud.size()/6000+1;
        size_t kept=0;
        for (size_t i=0;i<cloud.size();i+=stride) cloud[kept++]=cloud[i];
        cloud.resize(kept);
    }
}

bool CVrWeaponInteraction::SampleInsertPath(IKinematics& model, u16 magazine, vr::InsertPath& path) const
{
    // The magazine's pose relative to the receiver through the reload, as a
    // transform of the seated magazine (identity when seated). Its last
    // approach to the seat is the way in: straight for a box magazine,
    // rocked in for an AK's, slid up a rail for a drum.
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count || magazine>=count) return false;
    const u16 parent=model.LL_GetData(magazine).GetParentID();
    if (parent>=count) return false;
    xr_vector<Fmatrix> track;
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    LPCSTR key=nullptr;
    const VrSampledClip* reload=clips.Bones()==count ? clips.Reload(360,key) : nullptr;
    if (reload)
    {
        Fmatrix to_seat; to_seat.invert(bind[magazine]);
        const int steps=ClipSteps(reload->length,360);
        track.reserve(steps);
        for (int step=0;step<steps;++step)
        {
            Fmatrix relative, now, root;
            relative.mul_43(Fmatrix().invert(reload->At(step,parent)),reload->At(step,magazine));
            now.mul_43(bind[parent],relative);
            root.mul_43(now,to_seat);
            track.push_back(root);
        }
    }
    if (track.size()<8) return false;
    const Fvector seat=F(path.lead);
    const auto lead=[&](const Fmatrix& m) { return Point(m,seat); };
    // The last arrival at the seat.
    int arrive=-1;
    for (int n=int(track.size())-1;n>0 && arrive<0;--n)
        if (lead(track[n]).distance_to(seat)<0.002f && lead(track[n-1]).distance_to(seat)>=0.002f) arrive=n;
    if (arrive<0) return false;
    // Back from it until the lead is clear of the mouth, or the animation
    // cuts (a fresh magazine appearing in the hand).
    const float wanted=std::max(m_profile.extraction,0.03f)+0.01f;
    xr_vector<Fmatrix> approach;
    approach.push_back(Fmatrix().identity());
    float reached=0.f;
    for (int n=arrive-1;n>=0 && reached<wanted;--n)
    {
        if (lead(track[n]).distance_to(lead(track[n+1]))>0.03f) break;
        approach.push_back(track[n]);
        reached=std::max(reached,lead(track[n]).distance_to(seat));
    }
    if (reached<std::max(0.6f*m_profile.extraction,0.02f)) return false;
    // 32 poses evenly spaced along the lead's path.
    xr_vector<float> along(approach.size(),0.f);
    for (size_t n=1;n<approach.size();++n)
        along[n]=along[n-1]+lead(approach[n]).distance_to(lead(approach[n-1]));
    path.poses.clear();
    size_t segment=0;
    for (int i=0;i<32;++i)
    {
        const float at=along.back()*float(i)/31.f;
        while (segment+2<approach.size() && along[segment+1]<at) ++segment;
        const float length=along[segment+1]-along[segment];
        const float u=length>EPS_S ? clampr((at-along[segment])/length,0.f,1.f) : 0.f;
        path.poses.push_back(vr::Blend(ToFrame(approach[segment]),ToFrame(approach[segment+1]),u));
    }
    return true;
}

// A weapon's contact fields, built on a thread of their own: the frame only
// collects the triangles and samples the insertion path, which need the
// model, and the weapon picks the result up when it is ready.
struct VrContactJob
{
    std::atomic<bool> ready{false};
    std::shared_ptr<const VrWeaponContact> result;
};
namespace vrwi
{
// Each contact build's own number (VrWeaponContact::version).
std::atomic<unsigned> g_contact_versions{0};
vr::ContactWorkers& ContactJobs()
{
    static vr::ContactWorkers workers;
    return workers;
}
}

void CVrWeaponInteraction::PollContact()
{
    if (!m_contact_job || !m_contact_job->ready.load(std::memory_order_acquire)) return;
    m_contact=m_contact_job->result;
    m_contact_job.reset();
}

void CVrWeaponInteraction::BuildContact(IKinematics& model)
{
    // Shared for the session by every weapon measured the same (MeasuredKey,
    // as the measurements it is built from): keyed by section and visual
    // alone, two variants sharing a visual with different magazines shared
    // the first one's magazine surface.
    static xr_map<xr_string,std::shared_ptr<VrContactJob>> cache;
    const xr_string key=MeasuredKey();
    if (auto found=cache.find(key); found!=cache.end()) { m_contact_job=found->second; PollContact(); return; }
    CTimer timer; timer.Start();
    auto contact=std::make_shared<VrWeaponContact>();
    contact->version=++g_contact_versions;
    const u16 count=model.LL_BoneCount();
    const u16 magazine=m_profile.detachable ? model.LL_BoneID(m_profile.mag_bone.c_str()) : u16(BI_NONE);
    const bool pump=PumpGun();
    const shared_str& moving_name=pump ? m_profile.pump_bone : m_profile.cycle_bone;
    const u16 moving=BoneNamed(model,moving_name);
    // The cycling part and a charging handle that moves on its own (an HK's,
    // not hung from the bolt) are left out of the receiver's surface: drawn
    // where they rest, the way in would be found against a pulled handle.
    const u16 handle=!pump && m_profile.handle_bone.size() ? model.LL_BoneID(m_profile.handle_bone.c_str()) : u16(BI_NONE);
    const bool separate_handle=handle!=BI_NONE && handle!=moving && !(moving!=BI_NONE && Descends(model,handle,moving));
    std::vector<vr::Tri> receiver, held;
    TriangleCollector to_receiver(receiver), to_magazine(held);
    // The magazine as VR draws it: its contents at rest (belt links).
    const xr_vector<Fmatrix>* rest=m_profile.MagazineRest();
    xr_vector<Fmatrix> bind;
    if (rest) model.LL_GetBindTransform(bind);
    const float magazine_height=magazine!=BI_NONE ? MagazineHeight(model,magazine) : 0.f;
    for (u16 id=0;id<count;++id)
    {
        // As BuildCloud: no loose shells or optional attachments. Hinged
        // parts (covers) are left out: posed open they would leave a
        // phantom closed surface.
        bool skip=m_profile.ReloadMagazineBone(id,count);
        for (u16 bone=id;!skip && bone!=BI_NONE && bone<count;bone=model.LL_GetData(bone).GetParentID())
        {
            LPCSTR name=model.LL_BoneName_dbg(bone);
            skip=ShellName(name) || AttachmentName(name);
            for (int part=0;!skip && part<m_profile.part_count;++part)
                skip=m_profile.part_bones[part].size() && !xr_strcmp(m_profile.part_bones[part].c_str(),name);
            if (model.LL_GetData(bone).GetParentID()==bone) break;
        }
        if (skip) continue;
        if (magazine!=BI_NONE && InMagazine(model,id,magazine,magazine_height))
            EnumRestVertices(model,to_magazine,id,magazine,rest,bind);
        else if (magazine!=BI_NONE && Descends(model,id,magazine)) continue;  // a spare
        else if (moving!=BI_NONE && Descends(model,id,moving)) continue;
        else if (separate_handle && Descends(model,id,handle)) continue;
        else model.EnumBoneVertices(to_receiver,id);
    }
    bool path_animated=false;
    if (magazine!=BI_NONE)
    {
        // A magazine without its own mesh still has a way in (its box's),
        // only no surface to collide or grip.
        vr::InsertPath& path=contact->path;
        if (held.size()>=4) contact->magazine.Build(vr::SurfaceSamples(held,0.004f,1024));
        // The lead: the centre of the magazine's top (feed) slab.
        const vr::V3 axis=vr::Normalized(V(m_profile.well_axis));
        float top=-flt_max, bottom=flt_max;
        for (const vr::V3& p:contact->magazine.samples)
        { top=std::max(top,vr::Dot(p,axis)); bottom=std::min(bottom,vr::Dot(p,axis)); }
        vr::V3 lead; int leads=0;
        for (const vr::V3& p:contact->magazine.samples)
            if (vr::Dot(p,axis)>=top-0.15f*(top-bottom)) { lead=lead+p; ++leads; }
        path.lead=leads ? lead*(1.f/float(leads)) :
            V(m_profile.mag_base)+axis*(2.f*m_profile.mag_box_half.y);
        const bool animated=SampleInsertPath(model,magazine,path);
        path_animated=animated;
        if (!animated)
        {
            // Straight out along the measured well axis.
            const float length=std::max(m_profile.extraction,0.03f)+0.01f;
            path.poses.clear();
            for (int i=0;i<32;++i)
            {
                vr::Frame f;
                f.c=axis*(-length*float(i)/31.f);
                path.poses.push_back(f);
            }
        }
        path.Finish();
        Note("magazine path %s, %.0f mm",
            animated ? "from the reload animation" : "along the well axis",path.length*1000.f);
    }
    auto job=std::make_shared<VrContactJob>();
    cache[key]=job;
    m_contact_job=job;
    const vr::V3 axis=vr::Normalized(V(m_profile.well_axis));
    // The way in made physical (VrMagazineWayIn.h): chosen on the thread,
    // where the receiver's field is built.
    vr::WayInInput way_in;
    way_in.animated=path_animated;
    way_in.axis=axis;
    way_in.centre_x=BoreX();
    way_in.handgun=Handgun();
    way_in.keep=m_profile.explicit_well_axis;
    const bool choose_way=magazine!=BI_NONE;
    // The part on this thread (gathering triangles, sampling the reload's
    // way in); the fields are built on the worker.
    VrNoteWork("contact geometry (game thread part)",m_weapon.cNameSect().c_str(),timer.GetElapsed_sec()*1000.f);
    vrwi::ContactJobs().Start([job,contact,timer,axis,way_in,choose_way,section=std::string(m_profile.section.c_str()),
        receiver=std::move(receiver),held=std::move(held)]() mutable
    {
    // The receiver's distance field is needed only here, to find the
    // magazine's way in and where it enters the well: built, used and
    // freed with this job. Nothing at run time reads it.
    vr::ContactField receiver_field;
    receiver_field.Build(receiver,0.0025f,0.012f);
    if (choose_way && contact->path.Valid() && !contact->magazine.samples.empty())
    {
        vr::WayInInput in=way_in;
        in.raw=contact->path;
        const float old_length=in.raw.length;
        vr::InsertPath old=in.raw;
        old.MeasureMouth(receiver_field,contact->magazine.samples);
        vr::WayInResult way=vr::ChooseWayIn(in,receiver_field,contact->magazine.samples);
        // Where the magazine really enters the receiver.
        way.path.MeasureMouth(receiver_field,contact->magazine.samples);
        vr::FinishWayIn(way,in.extra);
        contact->path=way.path;
        const vr::InsertPath& p=contact->path;
        if (p.rock!=0.f) Msg("* [VR way-in] %s: a shallow well, its magazine rocks in (%s first)",section.c_str(),
            p.rock<0.f ? "front" : "rear");
        const float at=std::min(1.f,std::max(0.f,p.mouth));
        const vr::V3 t=p.Tangent(at), t_old=old.Tangent(std::min(1.f,std::max(0.f,old.mouth)));
        Msg("* [VR way-in] %s: %s%s; mouth %.0f mm of %.0f mm%s%s; covered %.0f mm; in the well: turn %.1f deg, "
            "off line %.1f mm, across %.1f mm; way in (%.2f %.2f %.2f), was (%.2f %.2f %.2f), mouth %.0f of %.0f mm",
            section.c_str(),vr::WayInName(way.kind),way.centred ? "" : " (off the centre plane: kept)",
            p.mouth*p.length*1000.f,p.length*1000.f,way.mouth_from_depth ? " (from the covered depth)" : "",
            way.extended ? ", carried past" : "",way.enclosed*1000.f,way.pitch_deg,way.deviation*1000.f,
            way.raw_lateral*1000.f,-t.x,-t.y,-t.z,-t_old.x,-t_old.y,-t_old.z,
            old.mouth*old_length*1000.f,old_length*1000.f);
    }
    else contact->path.MeasureMouth(receiver_field,contact->magazine.samples);
    // A hand takes the seated magazine by what shows of it: its surface
    // below where it enters the receiver (at least its bottom 2 cm).
    if (contact->path.Valid() && !contact->magazine.samples.empty())
    {
        const vr::InsertPath& path=contact->path;
        float bottom=flt_max;
        for (const vr::V3& p:contact->magazine.samples) bottom=std::min(bottom,vr::Dot(p-path.lead,axis));
        const float inside=std::min(path.mouth*path.length,-bottom-0.02f);
        for (const vr::V3& p:contact->magazine.samples)
            if (-vr::Dot(p-path.lead,axis)>=inside) contact->grab_samples.push_back(p);
    }
    if (contact->path.Valid())
        Msg("* [VR weapon] %s: magazine enters the receiver %.0f mm along its way in",section.c_str(),
            (1.f-contact->path.mouth)*contact->path.length*1000.f);
    // A hand holding the magazine closes on it (VrHandFit.h); the weapon's
    // body needs no hand surface.
    contact->magazine_mesh.Build(held);
    contact->build_ms=timer.GetElapsed_sec()*1000.f;
    Msg("* [VR weapon] %s: contact geometry: %u receiver triangles, way-in field %u KB (freed), "
        "magazine %u samples, hand mesh %u KB; %.0f ms",section.c_str(),unsigned(receiver.size()),
        unsigned(receiver_field.Bytes()/1024),unsigned(contact->magazine.samples.size()),
        unsigned(contact->magazine_mesh.Bytes()/1024),contact->build_ms);
    job->result=contact;
    job->ready.store(true,std::memory_order_release);
    });
}

void CVrWeaponInteraction::MeasureGeometry(IKinematics& model)
{
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    const u16 trigger=FindTrigger(model);
    if (!m_profile.trigger_point && trigger!=BI_NONE)
    {
        Fbox box;
        if (MeasureBone(model,trigger,box,false)) box.getcenter(m_profile.trigger_point.emplace());
        else m_profile.trigger_point=bind[trigger].c;
    }
    BuildCloud(model,m_model_data.cloud);
    MeasureOptics(model);
    // The bore runs through the muzzle; the thumb must stay below it.
    m_profile.bore_height=m_profile.muzzle.square_magnitude()>EPS_S ? m_profile.muzzle.y-0.004f :
        (m_profile.trigger_point ? m_profile.trigger_point->y+0.045f : 0.04f);
    // Grip: the mesh points behind the trigger guard and below the trigger.
    // Their mean is the grip centre and their lateral spread its half-width.
    // The rake is the slope between the upper and lower halves; sparse or
    // stock-blended meshes give implausible slopes, so only 0..45 degrees
    // is trusted. Checked offline on 12 stock models (PM, USP, AK-74, MP5,
    // SVD, Saiga, BM16, TOZ-34, 870, MP-133, SPAS-12, Protecta).
    m_profile.grip_from_mesh=false;
    m_profile.grip_wrist_lift=0.f;
    if (m_profile.trigger_point && !m_model_data.cloud.empty())
    {
        const Fvector& t=*m_profile.trigger_point;
        xr_vector<Fvector> region;
        for (const Fvector& p:m_model_data.cloud)
            if (p.y<t.y-0.02f && p.y>t.y-0.12f && p.z<t.z-0.03f && p.z>t.z-0.16f && _abs(p.x-t.x)<0.045f)
                region.push_back(p);
        if (region.size()>=8)
        {
            Fvector centre; centre.set(0,0,0);
            for (const Fvector& p:region) centre.add(p);
            centre.div(float(region.size()));
            Fvector upper, lower; upper.set(0,0,0); lower.set(0,0,0);
            unsigned upper_count=0, lower_count=0;
            xr_vector<float> spread;
            for (const Fvector& p:region)
            {
                if (p.y>centre.y) { upper.add(p); ++upper_count; }
                else { lower.add(p); ++lower_count; }
                spread.push_back(_abs(p.x-centre.x));
            }
            float rake=18.f;
            if (upper_count && lower_count)
            {
                upper.div(float(upper_count)); lower.div(float(lower_count));
                const float measured=rad2deg(atan2f(upper.z-lower.z,upper.y-lower.y));
                if (measured>=0.f && measured<=45.f) rake=measured;
            }
            std::sort(spread.begin(),spread.end());
            // A stock's wrist (Mosin, K98, BM-16, hunting rifles) has no
            // mesh low under the trigger but its own underside: that mean
            // sat on the underside and the hand under the stock. Measured on
            // the weapon's whole height there (up to 1.5 cm under the bore),
            // a centre in its lowest quarter goes to the middle. A pistol
            // grip's centre is mid-grip and stays.
            // A pistol grip reaches well below the trigger (8-11 cm); a stock
            // wrist ends 4-6 cm under it. Read as a wrist, pistol grips were
            // raised 25-53 mm on 1,060 GAMMA models: the hand sat too high.
            unsigned deep=0;
            for (const Fvector& p:region) if (p.y<t.y-0.07f) ++deep;
            const bool pistol_grip=deep>=8;
            if (!pistol_grip && m_profile.muzzle.square_magnitude()>EPS_S)
            {
                const float top=m_profile.muzzle.y-0.015f;
                float low=flt_max, high=-flt_max;
                for (const Fvector& p:m_model_data.cloud)
                    if (_abs(p.z-centre.z)<0.012f && _abs(p.x-centre.x)<0.02f && p.y<top && p.y>top-0.15f)
                    { low=std::min(low,p.y); high=std::max(high,p.y); }
                if (low<high && high-low>=0.02f && centre.y-low<0.25f*(high-low))
                {
                    Note("grip centre %.3f on the underside of a %.0f mm wrist; middle %.3f",
                        centre.y,(high-low)*1000.f,0.5f*(low+high));
                    m_profile.grip_wrist_lift=0.5f*(low+high)-centre.y;
                    centre.y=0.5f*(low+high);
                }
            }
            m_profile.hand_grip_center=centre;
            m_profile.grip_from_mesh=true;
            m_profile.hand_grip_angle=rake;
            m_profile.hand_grip_radius=clampr(spread[size_t(0.9f*float(spread.size()-1))],0.008f,0.03f);
            // Only where no grip was placed (AutoProfile places it, and
            // clears `automatic` first).
            if (!m_profile.grip_offset.square_magnitude())
                m_profile.grip_offset=centre;
        }
    }
    // The support hand's place on a derived long gun when the animation's
    // left hand is not used (ForendPoint): round the fore-end halfway from
    // the grip to the muzzle, at the middle of the mesh's height there (the
    // fist closes round it). The grip's height plus 2 cm sat 5-10 cm under
    // the fore-end of guns held by a stock's wrist (BM-16, Remington 700),
    // whose grip is far below the bore. `derived`, not `automatic`:
    // AutoProfile clears that before this runs, which left it never measured.
    m_profile.forend_point.reset();
    if (m_profile.derived && m_profile.two_handed && !Handgun() && !m_model_data.cloud.empty() &&
        m_profile.muzzle.square_magnitude()>EPS_S)
    {
        const Fvector grip=m_profile.hand_grip_center.value_or(m_profile.grip_offset);
        const float centre_x=m_profile.trigger_point ? m_profile.trigger_point->x : grip.x;
        const float z=0.5f*(grip.z+m_profile.muzzle.z);
        if (m_profile.muzzle.z>grip.z+0.25f)
        {
            float low=flt_max, high=-flt_max;
            unsigned used=0;
            for (const Fvector& p:m_model_data.cloud)
                if (_abs(p.z-z)<0.02f && _abs(p.x-centre_x)<0.04f && p.y<m_profile.muzzle.y+0.03f &&
                    p.y>m_profile.muzzle.y-0.08f)
                { low=std::min(low,p.y); high=std::max(high,p.y); ++used; }
            if (used>=8 && high-low>0.01f)
            {
                m_profile.forend_point=Fvector().set(centre_x,0.5f*(low+high),z);
                Note("fore-end at (%.3f %.3f %.3f), mesh %.0f mm deep (support offset %.3f %.3f %.3f)",
                    m_profile.forend_point->x,m_profile.forend_point->y,
                    m_profile.forend_point->z,(high-low)*1000.f,m_profile.support_offset.x,
                    m_profile.support_offset.y,m_profile.support_offset.z);
            }
        }
    }
    // Magazine well axis from the magazine mesh itself: the line from the
    // centre of its lowest slab to the centre of its highest (feed) slab.
    // Insertion and the held pose follow it; nothing is assumed per weapon.
    const u16 magazine=m_profile.detachable ? model.LL_BoneID(m_profile.mag_bone.c_str()) : u16(BI_NONE);
    const xr_vector<Fmatrix>* rest=m_profile.MagazineRest();
    Fbox box;
    if (magazine!=BI_NONE && MeasureMagazine(model,magazine,box,rest,&bind))
    {
        SlabCentroids slabs;
        const float height=box.max.y-box.min.y;
        slabs.low=box.min.y+height*0.15f;
        slabs.high=box.max.y-height*0.15f;
        const float magazine_height=MagazineHeight(model,magazine);
        for (u16 id=0;id<model.LL_BoneCount();++id)
            if (InMagazine(model,id,magazine,magazine_height)) EnumRestVertices(model,slabs,id,magazine,rest,bind);
        if (slabs.bottom_count && slabs.top_count)
        {
            slabs.bottom.div(float(slabs.bottom_count));
            slabs.top.div(float(slabs.top_count));
            Fvector axis; axis.sub(slabs.top,slabs.bottom);
            const float length=axis.magnitude();
            if (length>0.02f)
            {
                axis.div(length);
                if (axis.y<0.8f) axis.set(0.f,1.f,0.f);
                // A pistol magazine is straight, but its floorplate and the
                // top cartridge's nose push the end centroids forward, which
                // stands the axis up and guides the magazine through the front
                // of the grip. Its rear wall gives the true rake.
                if (Handgun())
                {
                    MagazineWalls walls;
                    walls.low=box.min.y+height*0.2f;
                    walls.high=box.max.y-height*0.2f;
                    for (u16 id=0;id<model.LL_BoneCount();++id)
                        if (InMagazine(model,id,magazine,magazine_height)) model.EnumBoneVertices(walls,id);
                    float slope=0.f;
                    if (walls.Slope(true,slope) && _abs(atanf(slope))<deg2rad(35.f))
                    {
                        const float chord=rad2deg(atan2f(axis.z,axis.y));
                        axis.set(0.f,1.f,slope);
                        axis.normalize();
                        Note("magazine well rake %.1f deg from its rear wall (end centres %.1f)",
                            rad2deg(atanf(slope)),chord);
                    }
                }
                // A magazine seated on the bore's plane goes in in that plane.
                const float centre_x=BoreX();
                Fvector middle; box.getcenter(middle);
                if (!m_profile.explicit_well_axis && _abs(middle.x-centre_x)<0.015f && _abs(axis.x)>EPS_S)
                {
                    axis.x=0.f;
                    axis.normalize_safe();
                }
                if (m_profile.explicit_well_axis) axis=m_profile.well_axis;
                else m_profile.well_axis=axis;
                Note("magazine axis (%.2f %.2f %.2f) from its mesh%s",
                    axis.x,axis.y,axis.z,m_profile.explicit_well_axis ? " (profile)" : "");
                // Base: the bottom slab centre carried down to the lowest point.
                // (An axis from the reload animation may run sideways, a box
                // slid off a rail: then straight down to the lowest point.)
                // One going in downward onto the receiver (a P90's top
                // magazine) is held and pushed by its top.
                Fvector base=slabs.bottom;
                if (axis.y<-0.3f) { base=slabs.top; base.y=box.max.y; }
                else if (axis.y>0.3f) base.mad(axis,-(slabs.bottom.y-box.min.y)/axis.y);
                else base.y=box.min.y;
                m_profile.mag_base=base;
            }
        }
    }
    if (!m_dump) BuildContact(model);
}



void WaitVrContactJobs() { vrwi::ContactJobs().Wait(); }
