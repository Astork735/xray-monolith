#include "stdafx.h"
#include "VrWeaponInteraction.h"
#include "VrWeaponPose.h"
#include "VrReloadDerivation.h"
#include "VrSupportAction.h"
#include "VrRecoil.h"
#include "VrWeaponNames.h"
#include "VrBodySlots.h"
#include "VrSaveLedger.h"
#include "VrThrownRound.h"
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
#include "../xrEngine/Fmesh.h"
#include "../xrEngine/SkeletonMotions.h"
#include "../xrEngine/CameraManager.h"
#include "PostprocessAnimator.h"
#include "ActorEffector.h"
#include "WeaponShotgun.h"
#include "WeaponBM16.h"
#include "WeaponRG6.h"
#include "WeaponRPG7.h"
#include "WeaponMagazinedWGrenade.h"
#include "../Include/xrRender/KinematicsAnimated.h"
#include "../Include/xrRender/MotionRefs.h"
#include "VrMeasurementKey.h"
#include "ClimableObject.h"
#include "../xrphysics/Extendedgeom.h"
#include "../xrPhysics/PhysicsShell.h"
#include "CharacterPhysicsSupport.h"
#include "PHMovementControl.h"
#include "xrServer_Objects_ALife_Items.h"
#include "NET_Queue.h"

#include "VrWeaponInteractionInternal.h"
#include <array>
// The desktop wheel zoom's step count when a weapon names none (console_commands.cpp).
extern float n_zoom_step_count;
using namespace vrwi;

namespace vrwi
{
// A HUD motion that is the weapon at rest in the hands as the desktop shows
// it (anm_idle, anm_idle_empty, a launcher's anm_idle_g...), not aimed,
// moving, sprinting, crouched or the bored fidget.
bool PlainIdleMotion(LPCSTR name)
{
    return name && !strncmp(name,"anm_idle",8) && !strstr(name,"aim") && !strstr(name,"moving") &&
        !strstr(name,"sprint") && !strstr(name,"crouch") && !strstr(name,"bore");
}
xr_list<VrFloorMagazine> g_floor_magazines;
void RetireFloorMagazine(VrFloorMagazine& magazine)
{
    magazine.cartridges.clear();
    if (magazine.shell) destroy_physics_shell(magazine.shell);
    magazine.shell=nullptr;
    ReleaseModel(magazine.visual);
}
VrFloorMagazine* FloorMagazineIn(int hand)
{
    for (auto& magazine:g_floor_magazines)
        if (magazine.hand==hand) return &magazine;
    return nullptr;
}
// A box dropped, sold or handed over whose ownership event the client has
// not applied yet (it does on its next update): still in the inventory,
// but leaving it, and rounds put into it would leave with it.
bool OwnershipLeavePending(const CWeaponAmmo& box)
{
    CLevel& level=Level();
    if (!level.game_events) return false;
    const u16 owner=box.parent_id(), id=box.object_id();
#ifdef SPAWN_ANTIFREEZE
    xrSRWLockGuard guard(level.prefetch_lock);
#endif
    for (const NET_Event& event:level.game_events->queue)
    {
        if (event.ID!=M_EVENT || event.destination!=owner || event.data.size()<sizeof(u16) ||
            (event.type!=GE_OWNERSHIP_REJECT && event.type!=GE_TRADE_SELL)) continue;
        u16 item;
        CopyMemory(&item,event.data.data(),sizeof(item));
        if (item==id) return true;
    }
    return false;
}
// Rounds that fit go into the owner's part-filled boxes of their type; the
// rest are left in `left` per type.
void TopUpBoxes(CInventoryOwner* owner, const xr_vector<CCartridge>& rounds,
    xr_vector<std::pair<shared_str,u32>>& left)
{
    for (const CCartridge& cartridge:rounds)
    {
        bool placed=false;
        if (owner)
            for (auto* item:owner->inventory().m_all)
                if (auto* box=item->cast_weapon_ammo();
                    box && box->cNameSect()==cartridge.m_ammoSect && !OwnershipLeavePending(*box) &&
                    vr::TopUpAmmoBox(box))
                { placed=true; break; }
        if (placed) continue;
        auto it=std::find_if(left.begin(),left.end(),[&](const auto& entry) { return entry.first==cartridge.m_ammoSect; });
        if (it!=left.end()) ++it->second;
        else left.push_back({cartridge.m_ammoSect,1});
    }
}
// A floor magazine's rounds into the actor's backpack: no weapon is needed.
// The rest are new boxes in the inventory, split by box size, saved as
// CWeapon::SpawnAmmo's boxes are (no stored name: the game names each box
// by its section either way).
void ReturnRoundsToActor(CActor& actor, const xr_vector<CCartridge>& rounds)
{
    xr_vector<std::pair<shared_str,u32>> left;
    TopUpBoxes(&actor,rounds,left);
    for (const auto& entry:left)
    {
        CSE_Abstract* entity=Level().spawn_item(entry.first.c_str(),actor.Position(),
            actor.ai_location().level_vertex_id(),actor.ID(),true);
        auto* ammo=smart_cast<CSE_ALifeItemAmmo*>(entity);
        if (!ammo) { F_entity_Destroy(entity); continue; }
        entity->set_name_replace("");
        // A pack's ammunition without box_size: the box the server entity
        // made (CSE_ALifeItemAmmo reads it the same way), else one box.
        ammo->m_boxSize=(u16)READ_IF_EXISTS(pSettings,r_s32,entry.first,"box_size",ammo->m_boxSize);
        for (u32 count=entry.second;count;)
        {
            const u32 box=std::min<u32>(count,ammo->m_boxSize ? ammo->m_boxSize : count);
            ammo->a_elapsed=u16(box);
            NET_Packet P;
            entity->Spawn_Write(P,TRUE);
            Level().Send(P,net_flags(TRUE));
            count-=box;
        }
        F_entity_Destroy(entity);
    }
}
}

bool VrHandgun(CWeapon& weapon)
{
    // Whether the weapon is held in one hand: its class, not its
    // hand_dependence, which many rifles (the AK-74M among them) set to 1.
    // Revolvers share their base with shotguns and launchers, not pistols.
    // A pistol class with a long gun's kind (GAMMA's PKM and PKP are WP_PM,
    // kind w_rifle) is a long gun. Any other kind keeps the class: GAMMA's
    // pistol-class Kedr, PPSh and SR-2M are w_pistol, a machine pistol may be
    // w_smg.
    // Asked many times a frame (holster reach for both slot weapons and both
    // hands, rings and holster drawing per eye): remembered per section,
    // which fixes both the class and the kind. Keyed by the interned name's
    // address (the system config holds every section name for the session),
    // not by a shared_str: a static one would outlive the string container.
    static xr_map<const void*,bool> known;
    const void* key=weapon.cNameSect()._get();
    if (key)
        if (const auto found=known.find(key); found!=known.end()) return found->second;
    LPCSTR kind=READ_IF_EXISTS(pSettings,r_string,weapon.cNameSect(),"kind","");
    const bool long_kind=!xr_strcmp(kind,"w_rifle") || !xr_strcmp(kind,"w_sniper") || !xr_strcmp(kind,"w_shotgun");
    const bool handgun=!long_kind &&
        (smart_cast<CWeaponPistol*>(&weapon)!=nullptr || smart_cast<CWeaponRevolver*>(&weapon)!=nullptr);
    if (key) known[key]=handgun;
    return handgun;
}

namespace
{
// Every interaction, for the claim sweep (VrUpdateHandClaims). Game thread.
xr_vector<CVrWeaponInteraction*>& Interactions()
{
    static xr_vector<CVrWeaponInteraction*> all;
    return all;
}
}
CVrWeaponInteraction::CVrWeaponInteraction(CWeapon* weapon) : m_weapon(*weapon)
{
    m_supported=LoadProfile();
    m_hand=vr::SideFromIndex(vr::DominantHand());
    Interactions().push_back(this);
    // A derived profile is measured once the weapon is the player's (see
    // Interact), never for every weapon in the level.
}
CVrWeaponInteraction::~CVrWeaponInteraction()
{
    auto& all=Interactions();
    all.erase(std::remove(all.begin(),all.end(),this),all.end());
    Destroy();
    ReleaseScopePost();
}
namespace
{
// A weapon a script is about to make from the one in a hand (GAMMA's
// magnifier switch clones the weapon as another section): once it is in a
// weapon slot, it is put in that hand, from the slot the old one had. Only
// that clone: a weapon of the section the player already carried (a spare
// in the other slot or the backpack) is never taken for it.
struct VrExpectedWeapon
{
    shared_str section;
    int hand=-1;
    u32 until=0;
    u16 slot=NO_ACTIVE_SLOT;
    u16 actor=u16(-1), source=u16(-1);
    // The player's weapons of that section when it was asked for.
    xr_vector<u16> carried;
} g_vr_expected_weapon;
// The new weapon the request waits for: of its section, neither the one it
// replaces nor one already carried then.
bool VrExpectedClone(const VrExpectedWeapon& expected, const CWeapon& weapon)
{
    return weapon.cNameSect()==expected.section && !weapon.getDestroy() && weapon.ID()!=expected.source &&
        std::find(expected.carried.begin(),expected.carried.end(),weapon.ID())==expected.carried.end();
}
}
void VrExpectWeapon(CActor& actor, const CWeapon& source, const shared_str& section, int hand, u16 slot)
{
    auto& expected=g_vr_expected_weapon;
    expected.section=section;
    expected.hand=hand;
    expected.slot=slot;
    expected.until=Device.dwTimeGlobal+3000;
    expected.actor=actor.ID();
    expected.source=source.ID();
    expected.carried.clear();
    for (PIItem item:actor.inventory().m_all)
        if (auto* weapon=smart_cast<CWeapon*>(item); weapon && weapon->cNameSect()==section)
            expected.carried.push_back(weapon->ID());
}
void VrUpdateHandClaims(CActor& actor)
{
    for (CVrWeaponInteraction* interaction:Interactions()) interaction->UpdateHandClaim(actor);
    auto& expected=g_vr_expected_weapon;
    if (expected.hand<0) return;
    // Off the headset (desktop fallback) or another actor: no longer wanted.
    if (!g_vr_owns_present || actor.ID()!=expected.actor)
    {
        Msg("* [VR weapon] %s: the magnifier hand-over cancelled (VR left)",expected.section.c_str());
        expected.hand=-1;
        return;
    }
    if (int(Device.dwTimeGlobal-expected.until)>0)
    {
        Msg("! [VR weapon] %s did not arrive in 3 s; the magnifier was not flipped",expected.section.c_str());
        expected.hand=-1;
        return;
    }
    CInventory& inventory=actor.inventory();
    CWeapon* found=nullptr;
    u16 at=NO_ACTIVE_SLOT;
    for (u16 slot:{INV_SLOT_2,INV_SLOT_3})
        if (auto* weapon=smart_cast<CWeapon*>(inventory.ItemFromSlot(slot)))
            if (VrExpectedClone(expected,*weapon)) { found=weapon; at=slot; break; }
    // Arrived in the backpack (its slot still held by the old one as it
    // came; GAMMA puts it back only when slot 3 holds something): into the
    // old one's slot once that is free.
    if (!found)
        for (PIItem item:inventory.m_ruck)
            if (auto* weapon=smart_cast<CWeapon*>(item))
                if (VrExpectedClone(expected,*weapon))
                {
                    const u16 slot=expected.slot;
                    if (slot!=INV_SLOT_2 && slot!=INV_SLOT_3) break;
                    if (inventory.ItemFromSlot(slot) || !inventory.CanPutInSlot(weapon,slot)) return;
                    if (!inventory.Slot(slot,weapon,true)) return;
                    found=weapon; at=slot;
                    break;
                }
    if (!found) return;
    found->VrSetWeaponHand(expected.hand);
    // In the hand that held the old one: drawn now, as the old one was.
    if (!inventory.ActiveItem() && inventory.GetNextActiveSlot()!=at) inventory.Activate(at);
    Msg("* [VR weapon] %s: in the %s hand from slot %u",expected.section.c_str(),expected.hand ? "right" : "left",
        unsigned(at));
    expected.hand=-1;
}
static void ServiceThrownRounds();
void VrUpdateWeaponProps()
{
    ServiceThrownRounds();
    // Only weapons with VR state have props; a weapon without it has none.
    // The whole inventory (hundreds of items in GAMMA) was walked for them
    // every frame, and a dropped weapon's cases were never retired.
    for (CVrWeaponInteraction* interaction:Interactions()) interaction->UpdateProps();
}
// Drawn for each eye. What weapons draw beside the one in the hand: thrown
// shells and dropped magazines (only a weapon the player has held has VR
// state, Interactions()), and the holsters: the two weapon slots, and a
// weapon on its way into a hand. A GAMMA inventory (300+ items) was walked
// for them twice per eye, and every backpack weapon got VR state from it.
void VrRenderWeaponProps(CActor& actor)
{
    for (CVrWeaponInteraction* interaction:Interactions()) interaction->RenderLooseMagazines();
    CWeapon* drawn[2]={nullptr,nullptr};
    int n=0;
    for (u16 slot:{INV_SLOT_2,INV_SLOT_3})
        if (auto* weapon=smart_cast<CWeapon*>(actor.inventory().ItemFromSlot(slot)))
        {
            weapon->VrRenderHolster();
            drawn[n++]=weapon;
        }
    const auto& pickup=actor.m_vr_pickup;
    if (pickup.wield_id!=u16(-1) && !pickup.wield_stow)
        if (auto* weapon=smart_cast<CWeapon*>(Level().Objects.net_Find(pickup.wield_id)))
            if (weapon->H_Parent()==&actor && weapon!=drawn[0] && weapon!=drawn[1]) weapon->VrRenderHolster();
}
void VrRenderWeaponMagazines()
{
    for (CVrWeaponInteraction* interaction:Interactions()) interaction->RenderBasicMagazines();
}

bool CVrWeaponInteraction::Mode() const
{
    // Asked many times a frame: the local actor by pointer, without a cast.
    const CObject* parent=m_weapon.H_Parent();
    return m_supported && g_vr_owns_present && IsGameTypeSingle() && g_actor && parent &&
        parent==static_cast<const CObject*>(g_actor) && parent==Level().CurrentControlEntity() &&
        m_weapon.VrPhysicalMechanismAvailable();
}

Fvector CVrWeaponInteraction::GripLocal() const
{
    // Where the controller sits on the weapon: the palm of the first-person
    // animation's weapon hand when there is one (mirrored for a left hand),
    // so the drawn hand lies on the real hand; otherwise the measured grip.
    // The hands are sampled by RefreshAuthoredHands, never here.
    if (vr::AnimatedGrip() && !m_model_data.cloud.empty())
    {
        if (m_hands.authored[1].valid && m_hands.palm_trusted)
        {
            // Mirrored about the bore, which need not be the model's x=0.
            const Fvector& palm=m_hands.authored[1].palm;
            return m_hand==Side::Right ? palm : AcrossBore(palm);
        }
    }
    return m_profile.grip_offset;
}

namespace
{
// Msg's own 2048-byte limit, for the whole line.
void WeaponLog(char mark, const shared_str& section, LPCSTR format, va_list args)
{
    string2048 text;
    _vsnprintf(text,sizeof(text)-1,format,args);
    text[sizeof(text)-1]=0;
    Msg("%c [VR weapon] %s: %s",mark,section.c_str(),text);
}
}
void CVrWeaponInteraction::Note(LPCSTR format, ...) const
{
    va_list args; va_start(args,format);
    WeaponLog('*',m_profile.section,format,args);
    va_end(args);
}
void CVrWeaponInteraction::Warn(LPCSTR format, ...) const
{
    va_list args; va_start(args,format);
    WeaponLog('!',m_profile.section,format,args);
    va_end(args);
}

void CVrWeaponInteraction::MeshAround(const Fvector& point, float up, float down, bool& above, bool& below) const
{
    // Under the bore line: not the barrels or sights above it. Vertices lie
    // only on surfaces, so this tells round the solid from beside it, not
    // where its middle is.
    const float top=m_profile.muzzle.square_magnitude()>EPS_S ? m_profile.muzzle.y-0.005f : point.y+up;
    above=below=false;
    for (const Fvector& p:m_model_data.cloud)
    {
        if (_abs(p.z-point.z)>0.012f || _abs(p.x-point.x)>0.03f || p.y>top) continue;
        const float rise=p.y-point.y;
        if (rise>0.f) above=above || rise<=up;
        else below=below || -rise<down;
        if (above && below) return;
    }
}
float CVrWeaponInteraction::CloudDistanceSq(const Fvector& point) const
{
    float nearest=flt_max;
    for (const Fvector& p:m_model_data.cloud) nearest=std::min(nearest,p.distance_to_sqr(point));
    return nearest;
}
bool CVrWeaponInteraction::AnimatedSupportHand() const
{
    if (m_supporting && m_support_free && !m_support_cup) return false;
    return vr::AnimatedGrip() && !m_model_data.cloud.empty() && m_hands.palm_trusted && m_hands.authored[0].valid;
}
bool CVrWeaponInteraction::OnWeapon(const Fvector& point, bool* mesh) const
{
    bool above, below;
    MeshAround(point,0.08f,0.05f,above,below);
    if (mesh) *mesh=above || below;
    return above && below;
}
bool CVrWeaponInteraction::FistClosesOn(const Fvector& centre) const
{
    // A fore-end or a vertical grip within 4 cm both ways. A barrel 5 cm
    // over empty air (ahead of an SMG's magazine) or the receiver beside a
    // vertical grip is not, though OnWeapon's mesh is.
    bool above, below;
    MeshAround(centre,0.04f,0.04f,above,below);
    return above && below;
}
Fvector CVrWeaponInteraction::SupportSlide() const
{
    Fvector none; none.set(0.f,0.f,0.f);
    if (!m_supporting || m_support_cup || !m_hands.authored[0].valid || RearSupport() || m_model_data.cloud.empty()) return none;
    if (m_slide_along==m_support_along) return m_slide;
    m_slide_along=m_support_along;
    m_slide=none;
    // Where the hand closed: along the line from the weapon hand's grip to
    // the muzzle, in weapon space.
    const Fvector grip=GripLocal();
    Fvector dir; dir.sub(m_profile.muzzle,grip);
    if (dir.square_magnitude()<0.15f*0.15f) return m_slide;
    dir.normalize();
    // The centre of the animation's fist, on the support hand's side (a
    // left-handed hold mirrors it about the bore, as AuthoredHand draws it).
    const Fvector palm=m_hand==Side::Right ? m_hands.authored[0].palm : AcrossBore(m_hands.authored[0].palm);
    const float target=grip.z+dir.z*m_support_along;
    const float dz=target-palm.z;
    if (_abs(dz)<0.03f) return m_slide;
    // From the animation's place toward where the hand closed, 1 cm a step:
    // the stretch the fist closes round (FistClosesOn) without a break, a
    // gap allowed only before it (an animated hand on the magazine, which
    // the mesh cloud leaves out). Past its end the hand was off the front
    // of a vertical grip, in the air. The hand is about 8 cm wide: its
    // centre stays 3 cm inside the stretch's end, or in the middle of one
    // shorter than a hand (a vertical grip: it does not slide along it).
    // Along the bore only: the palm is pressed onto the surface where it lands
    // when drawn (player_hud_legs.cpp); a height from the nearest mesh points
    // lifted it off the handguard or sank it in.
    const float sign=dz>0.f ? 1.f : -1.f, want=_abs(dz), margin=0.03f;
    float first=-1.f, last=-1.f;
    for (int step=0;step<=45;++step)
    {
        const float s=0.01f*float(step);
        if (s>want+margin) break;
        Fvector at=palm; at.z+=sign*s;
        if (FistClosesOn(at)) { if (first<0.f) first=s; last=s; }
        else if (first>=0.f) break;
    }
    if (first<0.f) return m_slide;
    const float slide=last-first<2.f*margin ? 0.5f*(first+last) : std::max(first,std::min(want,last-margin));
    if (slide<0.03f) return m_slide;
    m_slide.set(0.f,0.f,sign*slide);
    return m_slide;
}
bool CVrWeaponInteraction::HandOnMesh(const Fmatrix& world, const Fvector& hand, float reach) const
{
    if (m_model_data.cloud.empty()) return true;
    const Fvector local=Local(world,hand);
    const float limit=reach*reach;
    for (const Fvector& p:m_model_data.cloud) if (p.distance_to_sqr(local)<=limit) return true;
    return false;
}
std::optional<Fvector> CVrWeaponInteraction::ForendPoint() const
{
    if (!m_profile.forend_point) return std::nullopt;
    // The animation's left hand holds the weapon where its idle does; only
    // without it (a stock-wrist gun whose animated hand is far from the
    // measured grip, or animated grips off) is the mesh's fore-end used.
    if (AnimatedSupportHand()) return std::nullopt;
    return m_profile.forend_point;
}
bool CVrWeaponInteraction::Transform(Fmatrix& world) const
{
    if (!Mode() || m_holstered) return false;
    return HeldPose(world);
}
bool CVrWeaponInteraction::CarriedPose(Fmatrix& world) const
{
    Fmatrix hand;
    if (!vr::HandTransform(HandOf(Role::Weapon),false,hand)) return false;
    world.mul_43(hand,m_carry);
    return true;
}
bool CVrWeaponInteraction::CarriedHandOverride(Fmatrix& grip) const
{
    Fmatrix world;
    if (!m_carried || !m_carry_free || !Transform(world)) return false;
    grip.mul_43(world,m_support_hand);
    return true;
}
// Where the weapon hand holds it, whether or not it is drawn yet (a weapon
// taken by hand is shown there while its activation is on its way).
bool CVrWeaponInteraction::HeldPose(Fmatrix& world) const
{
    DecayRecoil();
    HeldPoseKey key;
    key.frame=Device.dwFrame;
    key.carried=m_carried; key.supporting=m_supporting; key.cup=m_support_cup; key.break_hand=m_break_hand;
    key.open=BarrelsOpen(); key.pumping=m_pumping; key.pump=m_pump; key.hand=vr::Index(m_hand);
    key.hold=m_support_hold.has_value();
    if (key.hold) key.hold_at=*m_support_hold;
    key.recoil[0]=m_recoil_pitch; key.recoil[1]=m_recoil_yaw; key.recoil[2]=m_recoil_back;
    key.grip=GripLocal();
    if (key==m_held_key)
    {
        world=m_held_pose;
        return m_held_valid;
    }
    m_held_valid=ComputeHeldPose(m_held_pose);
    world=m_held_pose;
    // The first call may take the support hand's hold point: keyed after it.
    key.hold=m_support_hold.has_value();
    if (key.hold) key.hold_at=*m_support_hold;
    m_held_key=key;
    return m_held_valid;
}
bool CVrWeaponInteraction::ComputeHeldPose(Fmatrix& world) const
{
    // Passed to the other hand: it keeps the weapon where it took it.
    if (m_carried) return CarriedPose(world);
    Fmatrix grip,aim;
    if (!vr::HandTransform(HandOf(Role::Weapon),false,grip) || !vr::HandTransform(HandOf(Role::Weapon),true,aim)) return false;
    world=aim;
    world.c.set(0,0,0);
    if (m_break_hand)
    {
        // The support hand works the barrels; it no longer steers the gun.
        Fmatrix rotated; rotated.mul_43(world,m_break_receiver);
        world=rotated;
        world.c.set(0,0,0);
    }
    else if (m_supporting && !m_support_cup && !BarrelsOpen())
    {
        // Fore-end hold: the weapon hand stays put and the line from the grip
        // to where the support hand closed on the weapon passes through the
        // support hand, so the gun keeps the angle it had when taken. Steered
        // by a fixed point down the fore-end, a hand on the magazine well
        // turned the gun down toward it. A cup grip below the weapon hand
        // leaves the aim to the weapon hand.
        Fmatrix support_hand;
        Fvector have;
        const bool support_valid=vr::HandTransform(HandOf(Role::Support),false,support_hand);
        if (!m_support_hold && support_valid)
        {
            // Its place on the weapon as the weapon hand alone holds it now.
            Fvector from; from.sub(support_hand.c,grip.c);
            Fvector local; local.set(from.dotproduct(world.i),from.dotproduct(world.j),from.dotproduct(world.k));
            m_support_hold=Fvector().add(local,GripLocal());
        }
        if (m_support_hold)
        {
            have.sub(*m_support_hold,GripLocal());
            // The hand rides the fore-end back as it is pumped.
            if (m_pumping) have.z-=m_pump;
        }
        else have.sub(ForendPoint().value_or(m_profile.support_offset),GripLocal());
        // A hold within 4 cm of the grip gives no line to steer by: the weapon
        // hand aims (the gun would swing to wherever the hands' few
        // millimetres of tracking noise point).
        if (support_valid && have.square_magnitude()>=0.0016f)
        {
            Fvector want; want.sub(support_hand.c,grip.c);
            world.transform_dir(have);
            if (want.square_magnitude()>0.0016f && have.square_magnitude()>EPS_S)
            {
                want.normalize(); have.normalize();
                Fvector axis; axis.crossproduct(have,want);
                const float sine=axis.magnitude();
                if (sine>0.0001f)
                {
                    axis.div(sine);
                    Fmatrix rotation, rotated;
                    rotation.rotation(axis,atan2f(sine,have.dotproduct(want)));
                    rotated.mul_43(rotation,world);
                    world=rotated;
                    world.c.set(0,0,0);
                }
            }
        }
    }
    // Recoil turns the weapon about the grip, muzzle up and aside, and
    // pushes it back along the bore.
    DecayRecoil();
    if (m_recoil_pitch>1e-5f || _abs(m_recoil_yaw)>1e-5f)
    {
        const Fvector i=world.i, j=world.j, k=world.k;
        world.k.set(k).mul(_cos(m_recoil_pitch)).mad(j,_sin(m_recoil_pitch));
        world.j.set(j).mul(_cos(m_recoil_pitch)).mad(k,-_sin(m_recoil_pitch));
        world.k.mul(_cos(m_recoil_yaw)).mad(i,_sin(m_recoil_yaw)).normalize();
        world.i.crossproduct(world.j,world.k).normalize();
        world.j.crossproduct(world.k,world.i).normalize();
    }
    Fvector offset=GripLocal();
    world.transform_dir(offset);
    world.c.sub(grip.c,offset);
    world.c.mad(world.k,-m_recoil_back);
    return true;
}

void CVrWeaponInteraction::DecayRecoil() const
{
    const u32 now=Device.dwTimeGlobal;
    if (now==m_recoil_time) return;
    const float dt=_min(float(now-m_recoil_time)*0.001f,0.25f);
    m_recoil_time=now;
    const float keep=expf(-m_recoil_settle*dt);
    m_recoil_pitch*=keep; m_recoil_yaw*=keep; m_recoil_back*=keep;
}

namespace
{
// [vr_ballistics] in configs\vr\vr_weapon_mechanics.ltx, read once: an ammo
// section prefix = bullet g, powder g, muzzle m/s (or recoilless).
const std::vector<vr::BallisticsEntry>& BallisticsTable()
{
    static std::vector<vr::BallisticsEntry> table;
    static bool loaded=false;
    if (loaded) return table;
    loaded=true;
    CInifile* ini=VrMechanicsOverrides();
    if (!ini || !ini->section_exist("vr_ballistics")) return table;
    for (const CInifile::Item& item:ini->r_section("vr_ballistics").Data)
    {
        vr::BallisticsEntry entry;
        entry.prefix=item.first.c_str();
        if (!item.second.size() || !vr::ParseBallistics(item.second.c_str(),entry.load))
        {
            Msg("! [VR recoil] vr_weapon_mechanics.ltx [vr_ballistics] %s: not \"bullet g, powder g, m/s\" or "
                "recoilless; the game's data is used",entry.prefix.c_str());
            continue;
        }
        table.push_back(entry);
    }
    Msg("* [VR recoil] %u calibres' real loads from vr_weapon_mechanics.ltx",unsigned(table.size()));
    return table;
}
}
float CVrWeaponInteraction::BoreHeight()
{
    // The bore at the muzzle above the middle of the butt: the weapon's
    // rearmost 2 cm of mesh (no magazine, shells or attachments).
    const xr_vector<Fvector>& cloud=m_model_data.cloud;
    if (cloud.empty() || m_profile.muzzle.square_magnitude()<EPS_S) return 0.f;
    if (m_rise_cloud==cloud.data()) return m_bore_height;
    m_rise_cloud=cloud.data();
    float rear=FLT_MAX;
    for (const Fvector& p:cloud) rear=_min(rear,p.z);
    float low=FLT_MAX, high=-FLT_MAX;
    for (const Fvector& p:cloud)
        if (p.z<=rear+0.02f) { low=_min(low,p.y); high=_max(high,p.y); }
    m_bore_height=low<=high ? m_profile.muzzle.y-0.5f*(low+high) : 0.f;
    return m_bore_height;
}

void CVrWeaponInteraction::OnShot()
{
    // 120% of the setting is the base kick (the setting 1 kicks as 1.5 did).
    const float scale=1.2f*vr::Recoil();
    if (!Mode() || scale<=0.f) return;
    DecayRecoil();
    // The kick is the free-recoil velocity of the weapon and the hand moving
    // with it, against an AK74's: the shot's impulse over their mass.
    // - Impulse: the bullet's momentum plus the propellant gas's
    //   (vr::ShotImpulse), from the calibre's real load in the override
    //   ltx's [vr_ballistics]: the game's bullet_speed is a gameplay value
    //   (GAMMA: 9x39 at 500 m/s, subsonic in reality; buckshot at 200-340),
    //   and a cartridge's whole mass counts its case (a rifle round's
    //   bullet and powder are half of it, a shotshell's three quarters).
    //   A calibre the table does not name: the cartridge's mass (its box's
    //   weight over the box size) times the weapon's bullet_speed, against
    //   5.45x39's 10.2 g at 880 m/s. A recoilless launcher kicks least.
    // - Mass: the weapon's weight plus about 1 kg of hand and forearm that
    //   recoil with it; reference 3.3 + 1 kg.
    // - A muzzle brake (an override's muzzle_brake) takes its share off.
    // - The climb: the bore's height above the butt is the lever the shot
    //   turns the weapon by (vr::RiseFactor), measured on the model.
    // Supported: an AK74 kicks 1.2 degrees, a PM about 1.3, an SVD 2.0, a
    // 12-gauge 2.1. Without the support hand on it a weapon kicks harder, the
    // more so the longer it is (the lever on the wrist): a pistol 20% more,
    // a 0.6 m SMG 2 times its supported kick, a 0.9 m rifle 2.5 times, a
    // 1.2 m one 3 times;
    // a long gun also throws further aside, climbs further and settles more
    // slowly in one hand. A suppressor takes 15% off.
    const char* ammo=m_weapon.m_ammoTypes.empty() ? "" :
        m_weapon.m_ammoTypes[std::min<size_t>(m_weapon.m_ammoType,m_weapon.m_ammoTypes.size()-1)].c_str();
    constexpr float ref_cartridge=0.0102f, ref_velocity=880.f, ref_mass=3.3f, coupled_mass=1.f;
    float cartridge=ref_cartridge;
    if (*ammo && pSettings->section_exist(ammo))
    {
        const float box=READ_IF_EXISTS(pSettings,r_float,ammo,"box_size",0.f);
        const float weight=READ_IF_EXISTS(pSettings,r_float,ammo,"inv_weight",0.f);
        if (box>=1.f && weight>0.f) cartridge=clampr(weight/box,0.002f,0.25f);
    }
    float velocity=m_weapon.GetBulletSpeed()>1.f ? clampr(m_weapon.GetBulletSpeed(),100.f,2000.f) : ref_velocity;
    float calibre=cartridge*velocity/(ref_cartridge*ref_velocity);
    const vr::BallisticsEntry* load=*ammo ? vr::FindBallistics(BallisticsTable(),ammo) : nullptr;
    if (load)
    {
        calibre=vr::ShotImpulse(load->load)/vr::ReferenceImpulse();
        cartridge=load->load.bullet;
        velocity=load->load.velocity;
    }
    calibre*=1.f-m_mechanics.muzzle_brake;
    const float mass=(ref_mass+coupled_mass)/(_max(m_weapon.Weight(),0.3f)+coupled_mass);
    const bool two_handed=!Handgun();
    // Handguns have no butt: their climb stays as it was.
    const float rise=two_handed ? vr::RiseFactor(BoreHeight()) : 1.f;
    float length=0.f;
    if (IRenderVisual* visual=m_weapon.Visual())
    {
        Fvector size; visual->getVisData().box.getsize(size);
        length=_max(size.x,_max(size.y,size.z));
    }
    const float one_hand=two_handed ? 0.67f*(2.f+clampr((length-0.6f)/0.6f,0.f,1.f)) : 1.2f;
    // A two-handed weapon held in both hands kicks as before the stronger
    // base (two thirds of it); held in one hand it takes the full base.
    const float hands=m_supporting ? (two_handed ? 0.67f : 0.87f) : (two_handed ? one_hand : 0.87f*one_hand);
    // Extreme data (a mod's box weights, an anti-materiel rifle) within
    // 0.15 to 5 AK74s; the climb caps below still apply.
    const float kick=clampr(calibre*mass,0.15f,5.f)*hands*(m_weapon.IsSilencerAttached() ? 0.85f : 1.f);
    const float up=scale*deg2rad(1.5f)*kick*rise;
    if (vr::ContactDebug()>0)
        Msg("* [VR recoil] %s: %s, %s, length %.2f m, %s %.1f g at %.0f m/s (impulse x%.2f%s), "
            "weight x%.2f, hands x%.2f, kick %.2f, bore %.0f mm above the butt (rise x%.2f), climb %.1f deg",
            m_profile.section.c_str(),two_handed ? "two-handed" : "one-handed",
            m_supporting ? "supported" : "one hand",length,load ? (load->load.recoilless ? "recoilless" : "bullet") :
            "cartridge",cartridge*1000.f,velocity,calibre,load ? ", real load" : ", game data",mass,hands,kick,
            BoreHeight()*1000.f,rise,rad2deg(up));
    const bool unsteady=!m_supporting && two_handed;
    const float aside=scale*deg2rad(unsteady ? 0.7f : 0.4f)*kick*::Random.randF(-1.f,1.f);
    m_recoil_settle=unsteady ? 5.f : m_supporting ? 14.f : 12.f;
    m_recoil_pitch=_min(m_recoil_pitch+up,deg2rad(unsteady ? 60.f : 20.f)*scale);
    const float wander=deg2rad(unsteady ? 20.f : 6.f)*scale;
    m_recoil_yaw=clampr(m_recoil_yaw+aside,-wander,wander);
    m_recoil_back=_min(m_recoil_back+0.006f*kick*scale,(unsteady ? 0.12f : 0.06f)*scale);
    vr::HandHaptic(HandOf(Role::Weapon),clampr(0.15f+0.25f*kick,0.f,1.f));
    if (m_supporting) vr::HandHaptic(HandOf(Role::Support),clampr(0.1f+0.15f*kick,0.f,0.7f));
}

bool CVrWeaponInteraction::GenericTransform(Fmatrix& world) const
{
    if (Mode() || !g_vr_owns_present || !IsGameTypeSingle() || !vr::GameplayActive()) return false;
    auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!actor || actor!=Level().CurrentControlEntity() ||
        actor->inventory().ActiveItem()!=&m_weapon ||
        actor->cam_Active()!=actor->cam_FirstEye()) return false;
    if (m_carried) return CarriedPose(world);
    Fmatrix grip;
    if (!vr::HandTransform(HandOf(Role::Weapon),false,grip) || !vr::HandTransform(HandOf(Role::Weapon),true,world)) return false;
    // A two-handed hold aims through the support controller itself, from
    // either hand: the drawn support hand snaps onto the barrel line, so it
    // cannot steer. Only the right hand steered: a left-held weapon ignored
    // its support hand.
    Fmatrix support;
    const bool steered=m_supporting && !m_support_cup && vr::HandTransform(HandOf(Role::Support),false,support);
    Fmatrix hand, finger;
    // NPC weapon offsets are authored for the right hand bone; a left-held
    // world model uses the controller placement below instead.
    if (HandOf(Role::Weapon)==1 && actor->m_legs_controller.vr_weapon_hand(1,hand,finger))
    {
        // Hold the world model as an NPC does: frame the tracked right hand
        // bone like CWeapon::UpdateXForm, then apply the weapon's own
        // position/orientation offset so its grip sits in the palm. One-hand
        // weapons point along hand-to-finger; two-hand weapons, whose offset
        // assumes the left hand on the fore-end, point along the aim ray.
        Fvector D;
        if (steered) D.sub(support.c,hand.c);
        else if (m_weapon.HandDependence()==hd1Hand) D.sub(finger.c,hand.c);
        else D=world.k;
        if (D.square_magnitude()>EPS_S)
        {
            D.normalize();
            Fvector R; R.crossproduct(hand.j,D);
            if (R.square_magnitude()>EPS_S)
            {
                R.normalize();
                Fvector N; N.crossproduct(D,R); N.normalize_safe();
                Fmatrix attach; attach.identity();
                attach.i=R; attach.j=N; attach.k=D; attach.c=hand.c;
                world.mul_43(attach,m_weapon.m_Offset);
                return true;
            }
        }
    }
    // No outfit arms, or held in the left hand (the NPC offset is authored
    // for a right hand bone): placed from the controller, and steered by the
    // support hand as above.
    if (steered)
    {
        Fvector D; D.sub(support.c,grip.c);
        if (D.square_magnitude()>EPS_S)
        {
            D.normalize();
            Fvector R; R.crossproduct(world.j,D);
            if (R.square_magnitude()>EPS_S)
            {
                R.normalize();
                world.i=R; world.k=D; world.j.crossproduct(D,R).normalize_safe();
            }
        }
    }
    Fvector offset; offset.set(0.f,-0.025f,0.08f);
    world.transform_dir(offset);
    world.c.add(grip.c,offset);
    return true;
}
const Fvector& CVrWeaponInteraction::MuzzleLocal() const
{
    return Mode() ? m_profile.muzzle : m_weapon.vLoadedFirePoint;
}
bool CVrWeaponInteraction::Aiming() const
{
    Fmatrix head, world;
    if (!vr::HeadTransform(head) || !AimTransform(world)) return false;
    const Fvector muzzle=Point(world,MuzzleLocal());
    Fvector to; to.sub(head.c,muzzle);
    // Behind the muzzle (a pistol at arm's length to a rifle's cheek weld),
    // within a sight's height of the bore, and looking along it.
    const float along=to.dotproduct(world.k);
    if (along>-0.15f || along<-1.2f) return false;
    Fvector across; across.mad(to,world.k,-along);
    return across.magnitude()<0.11f && head.k.dotproduct(world.k)>0.9f;
}

bool CVrWeaponInteraction::HandFrame(Fmatrix& frame) const
{
    Fmatrix world, grip;
    if (m_carried || !vr::HandTransform(HandOf(Role::Weapon),false,grip) || !Transform(world)) return false;
    // Pistol grips rake back from the bore; the hand wraps the grip axis.
    const float angle=deg2rad(m_profile.hand_grip_angle);
    frame.identity();
    frame.j.set(world.j).mul(_cos(angle)).mad(world.k,_sin(angle));
    frame.k.set(world.k).mul(_cos(angle)).mad(world.j,-_sin(angle));
    frame.i.crossproduct(frame.j,frame.k);
    // A measured grip centre keeps the palm on the mesh's grip regardless of
    // where the controller point (grip_offset) was calibrated.
    frame.c=m_profile.hand_grip_center ? Point(world,*m_profile.hand_grip_center) : grip.c;
    return true;
}

bool CVrWeaponInteraction::TriggerPoint(Fvector& world) const
{
    Fmatrix weapon;
    const std::optional<Fvector>& trigger=m_profile.trigger_point ? m_profile.trigger_point : m_hands.hand_trigger;
    if (!trigger || !Transform(weapon)) return false;
    world=Point(weapon,*trigger);
    return true;
}
namespace
{
// Whether the player may fire now, as the desktop fire key is authorized
// (CActor::IR_OnKeyboardPress, kWPN_FIRE): not talking, alive, no hold on
// the player's input (a controller's: CControlledActor lets only the knife
// fire, and guns are never in its slot), and no _G.CActor_Fire refusal.
// Unprofiled weapons fire through that key already.
bool ActorMayFire(CActor& actor)
{
    if (actor.Remote() || actor.IsTalking() || !actor.g_Alive() || actor.input_external_handler_installed())
        return false;
    ::luabind::functor<bool> fire;
    return !ai().script_engine().functor("_G.CActor_Fire",fire) || fire();
}
}
int CVrWeaponInteraction::HandOf(Role role) const
{
    Side side=m_hand;
    if (g_actor && g_vr_owns_present)
    {
        const vr::HandOccupancy& owner=VrHands(*g_actor);
        Side held;
        if (owner.WeaponSide(held) && owner.At(held).id==m_weapon.ID()) side=held;
    }
    return vr::Index(vr::SideOf(role,side));
}
void CVrWeaponInteraction::PullTrigger()
{
    auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!actor || !ActorMayFire(*actor)) return;
    // As the desktop fire key: in safe mode the first pull only leaves it.
    if (actor->is_safemode())
    {
        actor->set_safemode(false);
        return;
    }
    // A revolver: the pull turns the next chamber under the hammer; only a
    // live round there fires (a case or an empty chamber clicks).
    if (m_profile.cylinder && !m_cylinder.Pull())
    {
        m_weapon.OnEmptyClick();
        vr::HandHaptic(HandOf(Role::Weapon),0.05f);
        return;
    }
    // The weapon fires its list's last cartridge: that chamber's own.
    if (m_profile.cylinder)
        vr::BringRoundToBack(m_weapon.m_magazine,m_cylinder.RoundIn(m_cylinder.index),
            [](const CCartridge& round) { return int(round.m_LocalAmmoType); });
    // Launcher mode: launched as the desktop's fire key does, only loaded
    // (an empty one reloaded itself) and with its barrel shut.
    if (LauncherMode())
    {
        if (m_weapon.m_magazine.empty() || !LauncherClosed()) m_weapon.OnEmptyClick();
        else m_weapon.Action(kWPN_FIRE,CMD_START);
        return;
    }
    // An open bolt cocked on an empty gun (no magazine, or an empty one):
    // the trigger lets it off its sear and it runs home on nothing, as the
    // real one does; it is racked again before the next magazine fires.
    if (m_profile.open_bolt && !m_racking && m_open.CanFire() && m_weapon.m_magazine.empty())
    {
        m_open.LetOff();
        PlayHandling(SoundSlideForward,m_weapon.get_LastFP());
        vr::HandHaptic(HandOf(Role::Weapon),0.1f);
        if (vr::ContactDebug()>0) Note("trigger: open bolt let off its sear, home on an empty chamber");
        return;
    }
    // The action still cycling from the last shot: fire when it is in
    // battery instead of clicking on an empty chamber.
    if (m_profile.chamber && m_mechanism.cycling) { m_fire_queued=Device.dwTimeGlobal; return; }
    m_weapon.FireStart();
}

void CVrWeaponInteraction::SwapHands(Edges& next, bool support_grip)
{
    // The weapon hand and the support hand trade roles. Velocities are
    // tracked per role, so they start afresh.
    m_hand=vr::Other(m_hand);
    if (g_actor)
    {
        vr::HandOccupancy& owner=VrHands(*g_actor);
        Side held;
        if (owner.WeaponSide(held) && owner.At(held).id==m_weapon.ID() && held!=m_hand && !owner.HandOver() &&
            vr::ContactDebug()>0)
            Msg("* [VR hands] mismatch: %s passed to the %s hand, which the owner says holds %s",
                m_weapon.cNameSect().c_str(),m_hand==Side::Right ? "right" : "left",
                vr::HoldingName(owner.Kind(m_hand)));
    }
    m_have_hand[0]=m_have_hand[1]=false;
    m_hand_epoch=0;
    // A held trigger belongs to the previous role until released and pulled
    // again. A queued shot must not follow the weapon into the other hand.
    const float trigger=vr::HandTrigger(HandOf(Role::Weapon));
    m_fire_trigger.Block();
    m_fire_trigger.Step(trigger);
    m_fire_queued=0;
    m_input.Reset();
    m_input.Step(vr::GameplayInputEpoch(),true,vr::TriggerPulled(trigger) ||
        vr::HandButton(HandOf(Role::Weapon)) || vr::HandSecondaryButton(HandOf(Role::Weapon)));
    vr::HandHaptic(vr::Index(m_hand),0.15f);
    // Seed the new roles once: a held trigger is not a fresh support action.
    next.trigger=false; next.grip[0]=support_grip; next.grip[1]=true;
    next.mag_trigger=vr::TriggerPulled(vr::HandTrigger(HandOf(Role::Support)));
}
bool CVrWeaponInteraction::HandOver(Edges& next)
{
    // At the handle the receiving hand wields it; a fore-end hand keeps its
    // carry hold, so letting go of the firing grip cannot fire from the barrel.
    Fmatrix world, support, weapon_hand;
    if (!AimTransform(world) || !vr::HandTransform(HandOf(Role::Support),false,support) ||
        !vr::HandTransform(HandOf(Role::Weapon),false,weapon_hand)) return false;
    const bool wield=vr::HandAtWeaponGrip(Pick(support.c),Pick(weapon_hand.c),Pick(world.k));
    if (!wield)
    {
        Fmatrix inverse; inverse.invert(support);
        m_carry.mul_43(inverse,world);
    }
    // A hold of its own (not the animation's): the weapon stays where it is
    // against the controller and the hand stays drawn on that hold (as far as
    // it had settled), so neither turns and the hand does not change to the
    // animated grip.
    m_carry_free=!wield && m_supporting && m_support_free && !m_support_cup;
    if (m_carry_free) m_support_hand=SupportHoldLocal();
    // The hand keeps the hold it was drawn with: the weapon stays where it
    // is against the controller, so the drawn hand does not move.
    m_carry_authored=!wield && !m_carry_free && m_supporting && !m_support_cup && !BarrelsOpen() && vr::AnimatedGrip() &&
        m_hand==Side::Right && m_hands.authored[0].valid && m_hands.palm_trusted && !m_hands.hands_local.empty();
    m_carry_slide=m_carry_authored ? SupportSlide() : Fvector().set(0.f,0.f,0.f);
    // Keep the fist on a retracted pump. Carrying freezes its stroke: the
    // same hand still holds it, but the free hand must not drive the pump.
    m_carry_pump=!wield && m_pumping;
    if (m_carry_authored && m_carry_pump) m_carry_slide.z-=m_pump;
    m_pumping=false;
    m_carried=!wield;
    m_supporting=m_support_cup=m_break_hand=false;
    ReleaseLauncherGrip("the weapon passed to that hand");
    m_support_hold.reset();
    SwapHands(next,false);
    return true;
}

void CVrWeaponInteraction::TakeBack(Edges& next)
{
    // The free hand closed on the grip again: it holds the weapon, and the
    // hand that carried it stays where it is as the support hand. The gun is
    // steered by where that hand has it now (as carried), so it does not snap
    // to the new weapon hand's aim.
    Fmatrix carried, holding;
    if (CarriedPose(carried) && vr::HandTransform(HandOf(Role::Weapon),false,holding)) m_support_hold=Local(carried,holding.c);
    else m_support_hold.reset();
    // HeldPose subtracts pump travel from this neutral support anchor.
    // The hand kept the pump at its current stroke while carrying it.
    m_pumping=m_carry_pump;
    if (m_pumping && m_support_hold) m_support_hold->z+=m_pump;
    m_carried=false;
    m_supporting=true;
    m_support_cup=m_support_barrels=false;
    m_support_raised=false;
    // Carried by a hold of its own: it stays that hold as the support hand.
    m_support_free=m_carry_free;
    if (m_carry_free)
    {
        m_support_closed=m_support_hand;
        m_support_grab_time=0;
    }
    m_carry_free=false;
    SwapHands(next,true);
    Fmatrix world, weapon_hand, support;
    if (AimTransform(world) && vr::HandTransform(HandOf(Role::Weapon),false,weapon_hand) &&
        vr::HandTransform(HandOf(Role::Support),false,support))
    {
        const Fvector muzzle=Point(world,MuzzleLocal());
        m_support_along=SupportAlong(weapon_hand.c,muzzle,support.c);
        if (m_pumping)
        {
            m_pump_start=Local(world,support.c).z+m_pump;
            m_support_along+=m_pump;
        }
    }
    // The hand that carried it stays where it held the fore-end.
    if (m_carry_authored)
    {
        m_slide_along=m_support_along;
        m_slide=m_carry_slide;
        if (m_pumping) m_slide.z+=m_pump;
    }
    m_carry_authored=false;
    m_carry_pump=false;
}

bool CVrWeaponInteraction::CollisionBoxes(Fmatrix& world, const xr_vector<Fobb>*& boxes)
{
    // The measured mesh (weapon without magazine, shells and attachments),
    // 95% of its extent: the HUD model's bounds also span hands and
    // animation room. A long gun gets a receiver box and a barrel box ahead
    // of the trigger, so it does not sweep one fat box.
    if (Transform(world))
    {
        if (m_collision_boxes.empty() && !m_model_data.cloud.empty())
        {
            const float split=m_profile.trigger_point ? m_profile.trigger_point->z+0.08f : flt_max;
            Fbox parts[2]; parts[0].invalidate(); parts[1].invalidate();
            for (const Fvector& point:m_model_data.cloud) parts[point.z>split ? 1 : 0].modify(point);
            for (Fbox& part:parts)
            {
                if (!part.is_valid()) continue;
                Fvector size; part.getsize(size);
                if (size.x<0.005f || size.y<0.005f || size.z<0.005f) continue;
                Fobb box; box.m_rotate.identity();
                part.getcenter(box.m_translate);
                box.m_halfsize.set(size).mul(0.475f);
                m_collision_boxes.push_back(box);
            }
        }
        boxes=&m_collision_boxes;
        return !m_collision_boxes.empty();
    }
    if (!GenericTransform(world) || !m_weapon.Visual()) return false;
    Fbox bounds=m_weapon.Visual()->getVisData().box;
    Fvector size; bounds.getsize(size);
    if (size.x<EPS_S || size.y<EPS_S || size.z<EPS_S) return false;
    m_generic_box.resize(1);
    m_generic_box[0].m_rotate.identity();
    bounds.getcenter(m_generic_box[0].m_translate);
    m_generic_box[0].m_halfsize.set(size).mul(0.475f);
    boxes=&m_generic_box;
    return true;
}

bool CVrWeaponInteraction::Prepare()
{
    if (!g_player_hud || !Mode()) return false;
    // Its HUD model's textures load on the renderer's worker first: made at
    // once, a GAMMA model's stalled the frame up to 0.65 s. Asked again a
    // second later, it is measured once they are in.
    if (!m_visual && !VrPrewarmVisual(m_profile.visual,m_weapon.cNameSect().c_str())) return true;
    if (!EnsureVisual()) return false;
    const bool ready=m_authored_sampled && m_authored_hands==g_player_hud->section_name();
    RefreshAuthoredHands();
    return !ready;
}

bool CVrWeaponInteraction::PouchHasAmmo() const
{
    // Nothing left to draw: no rounds of the weapon's calibres in the
    // inventory and no loaded spare magazine stowed.
    if (ReserveAvailable()) return true;
    for (int index=0;index<2;++index)
        if (index!=m_mechanism.inserted && index!=m_mechanism.held && !m_mechanism.magazines[index].empty())
            return true;
    return false;
}

void CVrWeaponInteraction::PlayHandling(int sound, const Fvector& position)
{
    // Stock weapons only carry whole-reload sounds. Magazine and bolt steps
    // use clips cut from the PM (pistols) and AK-74 (everything else) reload
    // sounds (gamedata/sounds/vr); the rest short generic sounds. A pump's
    // two strokes are the Winchester 1300's own open and close pair (a
    // weapon's snd_close_weapon is often its draw or whole reload end). A weapon
    // section can name its own (snd_vr_mag_in, snd_vr_mag_out,
    // snd_vr_slide_back, snd_vr_slide_forward, snd_vr_pump_back,
    // snd_vr_pump_forward, snd_vr_break_open, snd_vr_break_close,
    // snd_vr_shell_in, snd_vr_cover_open, snd_vr_cover_close, snd_vr_belt_in,
    // snd_vr_fire_mode, snd_vr_cylinder_eject, snd_vr_round_out,
    // snd_vr_catch: the bolt catch or slide stop's click). The
    // fire-mode click is the AK-74's selector, for weapons without a
    // snd_switch_mode of their own. A revolver emptied rattles as a handful of
    // rounds does (the inventory's ammunition sound); one round or case taken
    // out of a chamber, its shortest one.
    static LPCSTR const keys[SoundCount]={"mag_out","mag_in","slide_back","slide_forward",
        "pump_back","pump_forward","break_open","break_close","shell_in",
        "cover_open","cover_close","belt_in","fire_mode","cylinder_eject","round_out","catch"};
    static LPCSTR const rifle[SoundCount]={"vr\\rifle_mag_out","vr\\rifle_mag_in",
        "vr\\rifle_bolt_back","vr\\rifle_bolt_forward",
        "weapons\\winchester1300\\w1300_open","weapons\\winchester1300\\w1300_close",
        "weapons\\winchester1300\\w1300_open","weapons\\generic_close","weapons\\gen_grenload",
        "weapons\\winchester1300\\w1300_open","weapons\\generic_close","vr\\rifle_mag_in",
        "weapons\\ak74\\ak74_switch","interface\\items\\inv_items_ammo_4","interface\\items\\inv_items_ammo_1",
        "weapons\\hk416\\hk416_switch"};
    // A pistol's differ only in its magazine and slide.
    static LPCSTR const pistol[SoundBeltIn+1]={"vr\\pistol_mag_out","vr\\pistol_mag_in",
        "weapons\\winchester1300\\w1300_open","weapons\\pm\\pm_close",
        nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,"vr\\pistol_mag_in"};
    if (sound<0 || sound>=SoundCount) return;
    if (!m_handling_loaded[sound])
    {
        m_handling_loaded[sound]=true;
        string64 key; xr_sprintf(key,"snd_vr_%s",keys[sound]);
        const shared_str& section=m_weapon.cNameSect();
        LPCSTR fallback=PistolHandgun() && sound<=SoundBeltIn && pistol[sound] ? pistol[sound] : rifle[sound];
        LPCSTR name=pSettings->line_exist(section,key) ? pSettings->r_string(section,key) : fallback;
        // Stock sounds, if the VR clips (gamedata/sounds/vr) are not installed.
        static LPCSTR const stock[SoundCount]={"weapons\\gen_grenload","weapons\\generic_close",
            "weapons\\winchester1300\\w1300_open","weapons\\generic_close",
            "weapons\\winchester1300\\w1300_open","weapons\\winchester1300\\w1300_close",
            "weapons\\winchester1300\\w1300_open","weapons\\generic_close","weapons\\gen_grenload",
            "weapons\\winchester1300\\w1300_open","weapons\\generic_close","weapons\\generic_close",
            "weapons\\generic_close","weapons\\gen_grenload","weapons\\gen_grenload","weapons\\generic_empty"};
        string_path path;
        if (!name || !*name || !FS.exist(path,"$game_sounds$",name,".ogg"))
        {
            Msg("! [VR weapon] %s: handling sound %s not found, using %s",section.c_str(),
                name ? name : "",stock[sound]);
            name=stock[sound];
        }
        if (FS.exist(path,"$game_sounds$",name,".ogg"))
            m_handling[sound].create(name,st_Effect,sg_SourceType);
    }
    if (m_handling[sound]._handle()) m_handling[sound].play_at_pos(m_weapon.H_Parent(),position);
}

xr_map<xr_string,std::shared_ptr<const CVrWeaponInteraction::SampledHands>>& CVrWeaponInteraction::SampledHandsCache()
{
    static xr_map<xr_string,std::shared_ptr<const SampledHands>> cache;
    return cache;
}

bool CVrWeaponInteraction::LauncherFitted() const
{
    return dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon) && m_weapon.IsGrenadeLauncherAttached();
}
void CVrWeaponInteraction::RefreshAuthoredHands()
{
    // Measured first (MeasureGeometry): the hands are checked against the
    // weapon's mesh and grip.
    if (!g_player_hud || !m_visual || m_model_data.cloud.empty()) return;
    bool sampled=false;
    // Sampled again when the launcher is fitted or taken off: the game holds
    // the weapon by another idle then (an AEK-971's hand moves to the GP-25).
    const int launcher=int(LauncherFitted());
    if (!m_authored_sampled || m_authored_hands!=g_player_hud->section_name() || m_hands_launcher!=launcher)
    {
        CTimer timer; timer.Start();
        m_hands_launcher=launcher;
        // A derived weapon's copies share them (an audited profile is one of
        // three stock weapons; it samples its own).
        xr_string key;
        if (m_profile.derived)
            key=MeasuredKey().append("|").append(g_player_hud->section_name().c_str()).append(launcher ? "|gl" : "");
        const auto found=key.size() ? SampledHandsCache().find(key) : SampledHandsCache().end();
        if (found!=SampledHandsCache().end())
        {
            m_authored_sampled=true;
            m_authored_hands=g_player_hud->section_name();
            m_hands=*found->second;
            Note("first-person hands %s as an earlier copy's",
                m_authored_hands.c_str());
        }
        else if (key.size() && LoadHandsFromDisk())
        {
            m_authored_sampled=true;
            m_authored_hands=g_player_hud->section_name();
            Note("first-person hands %s from the disk cache in %.1f ms",
                m_authored_hands.c_str(),timer.GetElapsed_sec()*1000.f);
            SampledHandsCache()[key]=std::make_shared<SampledHands>(m_hands);
        }
        else
        {
            SampleAuthoredHands();
            if (key.size()) SaveHandsToDisk();
            Note("first-person hands %s sampled in %.1f ms",
                m_authored_hands.c_str(),timer.GetElapsed_sec()*1000.f);
            VrNoteWork("sampling the first-person hands",m_weapon.cNameSect().c_str(),timer.GetElapsed_sec()*1000.f);
            if (key.size())
                SampledHandsCache()[key]=std::make_shared<SampledHands>(m_hands);
        }
        sampled=true;
    }
    // A capture of the game's own hold, from an earlier session or build.
    if (sampled && !m_hands.live) ApplyLiveHands();
    // The sight does not depend on the hands, only on the scope fitted (and
    // the hands' aiming line as its last fallback).
    const bool scope_now=m_weapon.IsScopeAttached();
    // What the game shows changes on every shot of a GAMMA gun hiding its
    // rounds: measured again only when that changes which glass it shows.
    const u64 shown_now=HudBonesShown();
    bool glass_changed=false;
    if (m_sight_measured && m_sight_shown!=shown_now)
    {
        m_sight_shown=shown_now;
        glass_changed=ShownGlass()!=m_sight_glass_shown;
    }
    if (sampled || !m_sight_measured || m_sight_scope!=scope_now || glass_changed)
    {
        m_sight_measured=true;
        m_sight_scope=scope_now;
        m_sight_shown=shown_now;
        MeasureSight();
    }
}

bool CVrWeaponInteraction::ExtractAuthoredHand(int side, IKinematics& model, const Fmatrix& to_drawn, Fvector* index_tip)
{
    const char s=side ? 'r' : 'l';
    // Thumb, index and middle finger joints of the first-person hands.
    string64 names[3][3];
    for (int joint=0;joint<3;++joint)
    {
        const char* suffix[3]={"","1","2"};
        xr_sprintf(names[0][joint],"%c_finger0%s",s,suffix[joint]);
        xr_sprintf(names[1][joint],"bip01_%c_finger1%s",s,suffix[joint]);
        xr_sprintf(names[2][joint],"bip01_%c_finger2%s",s,suffix[joint]);
    }
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    u16 ids[3][3];
    bool found=true;
    for (int f=0;f<3;++f)
        for (int j=0;j<3;++j)
            found=(ids[f][j]=model.LL_BoneID(names[f][j]))!=BI_NONE && found;
    string16 hand_name; xr_sprintf(hand_name,"%c_hand",s);
    const u16 hand=model.LL_BoneID(hand_name);
    if (!found || hand==BI_NONE || ids[0][0]>=bind.size()) return false;
    const auto at=[&](u16 id) { Fvector p; to_drawn.transform_tiny(p,model.LL_GetTransform(id).c); return p; };
    AuthoredHandRef& ref=m_hands.authored[side];
    const Fvector wrist=at(hand), index=at(ids[1][0]), middle=at(ids[2][0]);
    ref.knuckles.add(index,middle).mul(0.5f);
    Fvector knuckles; knuckles.sub(ref.knuckles,wrist);
    Fvector index_side; index_side.sub(index,middle);
    knuckles.normalize_safe();
    index_side.mad(knuckles,-index_side.dotproduct(knuckles)).normalize_safe();
    ref.basis[0]=knuckles; ref.basis[1]=index_side;
    ref.basis[2].crossproduct(knuckles,index_side);
    // The handle centre in the fist: behind the knuckles toward the wrist and
    // in from the palm (basis[2] is the palm normal of a right hand, the back
    // of a left one).
    ref.palm=ref.knuckles;
    ref.palm.mad(knuckles,-0.045f).mad(ref.basis[2],side ? 0.025f : -0.025f);
    for (int f=0;f<3;++f)
        for (int j=0;j<3;++j)
        {
            Fvector& dir=ref.finger[f][j];
            if (j<2) dir.sub(at(ids[f][j+1]),at(ids[f][j]));
            else
            {
                // The last segment has no child joint: it continues the
                // bone's own bind direction from its parent.
                Fmatrix bind_rotation=bind[ids[f][2]]; bind_rotation.c.set(0,0,0);
                Fmatrix bind_inverse; bind_inverse.invert(bind_rotation);
                Fvector local, along;
                along.sub(bind[ids[f][2]].c,bind[ids[f][1]].c);
                bind_inverse.transform_dir(local,along);
                Fmatrix posed=model.LL_GetTransform(ids[f][2]);
                posed.transform_dir(along,local);
                to_drawn.transform_dir(dir,along);
            }
            dir.normalize_safe();
        }
    // A hand the animation keeps off the weapon (a one-handed idle) gives no
    // reference for it.
    ref.valid=CloudDistanceSq(ref.knuckles)<0.12f*0.12f;
    // The weapon hand's index fingertip: a little past its last joint, along
    // it, where the pad meets the trigger.
    if (index_tip)
    {
        *index_tip=at(ids[1][2]);
        index_tip->mad(ref.finger[1][2],0.012f);
    }
    return true;
}

void CVrWeaponInteraction::SampleAuthoredHands()
{
    // The first-person animations already hold every weapon the way an
    // animator posed it: index on the trigger, thumb along the frame, the
    // other hand on the fore-end or cupping a pistol grip. Play the weapon's
    // idle on a private copy of the first-person hands at its first frame and
    // record both hands relative to the weapon, as player_hud places it
    // (anchor bone, then item_position/item_orientation).
    if (!g_player_hud) return;
    const shared_str& hands=g_player_hud->section_name();
    m_authored_sampled=true;
    m_authored_hands=hands;
    // Everything from scratch, the live capture's flag too: kept from another
    // outfit's hands, it stopped this one being captured.
    m_hands=SampledHands{};
    m_sampled_hand_valid=false;
    const shared_str& section=m_weapon.HudSection();
    if (!hands.size() || !section.size() || !pSettings->section_exist(section) ||
        !pSettings->line_exist(hands,"visual") || !pSettings->line_exist(section,"item_position") ||
        !pSettings->line_exist(section,"item_orientation")) return;
    player_hud_motion_container* motions=g_player_hud->get_hand_motions(section.c_str());
    // With a launcher fitted the game holds it by anm_idle_w_gl (an AEK-971's
    // support hand on its GP-25), where the HUD has one.
    player_hud_motion* idle=motions && LauncherFitted() ? motions->find_motion("anm_idle_w_gl") : nullptr;
    if (!idle || idle->m_animations.empty()) idle=motions ? motions->find_motion("anm_idle") : nullptr;
    if (!idle || idle->m_animations.empty()) return;
    shared_str anchor_name;
    if (!HudAnchor(hands,section,anchor_name)) return;
    IRenderVisual* visual=::Render->model_Create(pSettings->r_string(hands,"visual"));
    auto* animated=visual ? visual->dcast_PKinematicsAnimated() : nullptr;
    auto* model=visual ? visual->dcast_PKinematics() : nullptr;
    const u16 anchor=model ? model->LL_BoneID(anchor_name) : BI_NONE;
    // The weapon's own copy, made once for the idle and both reload sweeps
    // below (each plays its motion on it from the start).
    IRenderVisual* item_copy=nullptr;
    const auto weapon_copy=[&]() -> IRenderVisual*
    {
        if (item_copy) return item_copy;
        item_copy=::Render->model_Create(m_profile.visual.c_str());
        // As attachable_hud_item::anim_play plays it: the root bone held at
        // the origin, whatever the motion does to it. Animated here, its
        // motion moved the receiver the hands are mapped onto, and the
        // sampled hand missed the gun by as much (a GAMMA TT-33's by over
        // 12 cm, where the game's own hands hold it).
        if (IKinematics* kinematics=item_copy ? item_copy->dcast_PKinematics() : nullptr)
        {
            CBoneInstance& root=kinematics->LL_GetBoneInstance(kinematics->LL_GetBoneRoot());
            root.set_callback_overwrite(TRUE);
            root.mTransform.identity();
        }
        return item_copy;
    };
    // A reload swept to its end, not for a fixed 8 s: most are 2-4 s.
    const auto sweep_frames=[](float length) { return length>0.f ? std::min(480,int(length*60.f)+2) : 480; };
    Fmatrix to_item, offset; to_item.identity(); offset.identity();
    Fvector right_index_tip{};
    bool right_index=false;
    // From the weapon as its idle animates it onto the weapon as drawn: its
    // receiver as sampled with the hands (below), as the live capture maps it.
    Fmatrix hands_to_drawn; hands_to_drawn.identity();
    if (animated && model && anchor!=BI_NONE)
    {
        PlayHandsMotion(*animated,idle->m_animations[0].mid);
        EvaluateBones(*animated,*model,0.f);
        xr_vector<Fmatrix> bind;
        model->LL_GetBindTransform(bind);
        Fvector ypr=pSettings->r_fvector3(section,"item_orientation");
        ypr.mul(PI/180.f);
        offset.setHPB(ypr.x,ypr.y,ypr.z);
        offset.translate_over(pSettings->r_fvector3(section,"item_position"));
        Fmatrix item; item.mul_43(model->LL_GetTransform(anchor),offset);
        to_item.invert(item);
        // The weapon as the game animates it under these hands, on the same
        // frame (player_hud plays both: the hud line's item motion, else the
        // hands' name, else "idle"). The hand rides its receiver (the
        // trigger's parent chain), which VR draws at its bind place, so its
        // place there is exact whatever the idle does to the rest of the
        // model. Sampled apart (AutoProfile's idle, its nearest-mesh carrier
        // bone), the hands missed the gun on 463 GAMMA models (a Vector's
        // index finger 24 cm from its trigger).
        Fmatrix receiver_frame; receiver_frame.identity();
        bool receiver_valid=false;
        {
            IRenderVisual* item_visual=weapon_copy();
            auto* item_animated=item_visual ? item_visual->dcast_PKinematicsAnimated() : nullptr;
            auto* item_model=item_visual ? item_visual->dcast_PKinematics() : nullptr;
            if (item_animated && item_model)
            {
                const shared_str item_name=idle->m_base_name!=idle->m_additional_name ? idle->m_additional_name :
                    idle->m_animations[0].name;
                MotionID item_motion=item_animated->ID_Cycle_Safe(item_name);
                if (!item_motion.valid()) item_motion=item_animated->ID_Cycle_Safe("idle");
                xr_vector<Fmatrix> item_bind;
                item_model->LL_GetBindTransform(item_bind);
                const u16 receiver=ReceiverBone(*item_model);
                if (item_motion.valid() && receiver<item_bind.size())
                {
                    PlayOnAllParts(*item_animated,item_motion);
                    EvaluateBones(*item_animated,*item_model,0.f);
                    receiver_frame.mul_43(item_bind[receiver],Fmatrix().invert(item_model->LL_GetTransform(receiver)));
                    receiver_valid=true;
                }
            }
        }
        // Riding the receiver, as the live capture maps the game's own hands;
        // without it (no motion for the weapon), as sampled.
        if (receiver_valid) hands_to_drawn=receiver_frame;
        m_hands.carry=receiver_valid ? 3 : 0;
        to_item.mulA_43(hands_to_drawn);
        // The hold is never moved as a whole onto the measured grip: on 384
        // GAMMA models that moved it 15-59 cm, sideways too (the weapon
        // floating off the hand). A hand that does not hold the weapon is
        // left untrusted below, and the measured grip and the arm IK hold it.
        for (int side=0;side<2;++side)
            if (ExtractAuthoredHand(side,*model,to_item,side ? &right_index_tip : nullptr) && side)
                right_index=true;
        if (const u16 hand=model->LL_BoneID("r_hand"); hand!=BI_NONE)
        {
            m_sampled_hand.mul_43(to_item,model->LL_GetTransform(hand));
            m_sampled_hand_valid=true;
        }
    }
    // Keep every bone's local pose and each hand's place on the weapon: the
    // arms model uses the same skeleton (see player_legs_controller).
    m_hands.hands_local.clear(); m_hands.maghand_local.clear();
    m_hands.visual=pSettings->r_string(hands,"visual");
    const auto locals=[&](xr_vector<Fmatrix>& out)
    {
        const u16 count=model->LL_BoneCount();
        out.resize(count);
        for (u16 id=0;id<count;++id)
        {
            const u16 parent=model->LL_GetData(id).GetParentID();
            out[id]=model->LL_GetTransform(id);
            if (parent<count)
            {
                Fmatrix inverse; inverse.invert(model->LL_GetTransform(parent));
                out[id].mulA_43(inverse);
            }
        }
    };
    if (animated && model && anchor!=BI_NONE && (m_hands.authored[0].valid || m_hands.authored[1].valid))
    {
        locals(m_hands.hands_local);
        for (int side=0;side<2;++side)
        {
            const u16 hand=model->LL_BoneID(side ? "r_hand" : "l_hand");
            if (hand!=BI_NONE) m_hands.hand_in_item[side].mul_43(to_item,model->LL_GetTransform(hand));
        }
        // The sight line: where the flat-screen camera is when aiming down
        // the sights, in weapon space. player_hud places the weapon at
        // camera * aim offset * hands attach * anchor bone * item offset,
        // with the hands in their aiming idle.
        player_hud_motion* aim=motions->find_motion("anm_idle_aim");
        if (aim && !aim->m_animations.empty())
        {
            PlayHandsMotion(*animated,aim->m_animations[0].mid);
            EvaluateBones(*animated,*model,0.f);
        }
        if (attachable_hud_item* hud=m_weapon.HudItemData())
        {
            const hud_item_measures& measures=hud->m_measures;
            Fvector turn=measures.m_hands_attach[1]; turn.mul(PI/180.f);
            Fmatrix attach; attach.setHPB(turn.x,turn.y,turn.z);
            attach.translate_over(measures.m_hands_attach[0]);
            const Fvector& aim_rot=measures.m_hands_offset[1][1];
            Fmatrix aim_offset; aim_offset.identity(); aim_offset.rotateX(aim_rot.x);
            Fmatrix axis_turn; axis_turn.identity(); axis_turn.rotateY(aim_rot.y); aim_offset.mulA_43(axis_turn);
            axis_turn.identity(); axis_turn.rotateZ(aim_rot.z); aim_offset.mulA_43(axis_turn);
            aim_offset.translate_over(measures.m_hands_offset[0][1]);
            Fmatrix item_aim; item_aim.mul_43(model->LL_GetTransform(anchor),offset);
            Fmatrix in_hands; in_hands.mul_43(attach,item_aim);
            Fmatrix in_camera; in_camera.mul_43(aim_offset,in_hands);
            Fmatrix camera; camera.invert(in_camera);
            camera.mulA_43(hands_to_drawn);
            Fvector direction=camera.k; direction.normalize_safe();
            if (direction.z>0.9f)
            {
                m_hands.aim_eye=camera.c;
                m_hands.aim_dir=direction;
                m_hands.aim_valid=true;
            }
        }
        // The magazine hold: play the reload on the hands and the weapon
        // together and take the frame where the left hand carries the
        // magazine about 4 cm below its seat, on its way into the well.
        player_hud_motion* reload=motions->find_motion("anm_reload");
        if (!reload || reload->m_animations.empty()) reload=motions->find_motion("anm_reload_empty");
        const u16 left=model->LL_BoneID("l_hand");
        if (m_profile.detachable && m_profile.mag_bone.size() && reload && !reload->m_animations.empty() &&
            left!=BI_NONE)
        {
            IRenderVisual* item_visual=weapon_copy();
            auto* item_animated=item_visual ? item_visual->dcast_PKinematicsAnimated() : nullptr;
            auto* item_model=item_visual ? item_visual->dcast_PKinematics() : nullptr;
            const u16 mag=item_model ? item_model->LL_BoneID(m_profile.mag_bone.c_str()) : BI_NONE;
            const shared_str item_name=reload->m_base_name!=reload->m_additional_name ?
                reload->m_additional_name : reload->m_animations[0].name;
            const MotionID item_motion=item_animated ? item_animated->ID_Cycle_Safe(item_name) : MotionID();
            if (item_animated && mag!=BI_NONE && item_motion.valid())
            {
                xr_vector<Fmatrix> item_bind;
                item_model->LL_GetBindTransform(item_bind);
                Fmatrix unbind; unbind.invert(item_bind[mag]);
                // The magazine the hand carries may be a spare the reload
                // brings in (an AKS-74U's "magazin_2"), the seated one being
                // hidden meanwhile: any magazine-named part about its size
                // counts, and the held magazine is drawn where that one is.
                xr_vector<u16> carried;
                carried.push_back(mag);
                {
                    Fbox own;
                    Fvector own_size; own_size.set(0,0,0);
                    if (MeasureMagazine(*item_model,mag,own)) own.getsize(own_size);
                    for (u16 id=0;id<item_model->LL_BoneCount();++id)
                    {
                        Fbox box;
                        if (id==mag || !NameHas(item_model->LL_BoneName_dbg(id),"mag") ||
                            !MeasureBone(*item_model,id,box,false)) continue;
                        Fvector size; box.getsize(size);
                        if (_abs(size.y-own_size.y)<=0.5f*own_size.y) carried.push_back(id);
                    }
                }
                float reload_length=0.f;
                PlayHandsMotion(*animated,reload->m_animations[0].mid,&reload_length);
                PlayOnAllParts(*item_animated,item_motion);
                const int reload_frames=sweep_frames(reload_length);
                float best=flt_max;
                // Hands that name their fingers otherwise have no hold frame.
                const u16 index_bone=model->LL_BoneID("bip01_l_finger1"), middle_bone=model->LL_BoneID("bip01_l_finger2");
                // The hand must really carry it: its palm on the magazine (within
                // 3 cm of its box) and still against it from the frame before
                // while the magazine moves. The wrist within 15 cm of the
                // magazine's centre took frames where the hand only reached for
                // it (an RPK's, a VSK-94's): held so, it floated off the fingers.
                xr_vector<Fvector> last_palm(carried.size()), last_root(carried.size());
                xr_vector<u8> have_last(carried.size(),0);
                for (int frame=0;frame<reload_frames && index_bone!=BI_NONE && middle_bone!=BI_NONE;++frame)
                {
                    const float dt=frame ? 1.f/60.f : 0.f;
                    EvaluateBones(*animated,*model,dt);
                    EvaluateBones(*item_animated,*item_model,dt);
                    Fmatrix item_now; item_now.mul_43(model->LL_GetTransform(anchor),offset);
                    const Fmatrix& hand_now=model->LL_GetTransform(left);
                    // The palm, as m_hands.maghand_palm below, in the hands' space.
                    Fvector palm;
                    {
                        const Fvector& index=model->LL_GetTransform(index_bone).c;
                        const Fvector& middle=model->LL_GetTransform(middle_bone).c;
                        Fvector knuckles; knuckles.add(index,middle).mul(0.5f);
                        Fvector forward; forward.sub(knuckles,hand_now.c).normalize_safe();
                        Fvector side; side.sub(index,middle);
                        side.mad(forward,-side.dotproduct(forward)).normalize_safe();
                        Fvector normal; normal.crossproduct(forward,side);
                        palm=knuckles; palm.mad(forward,-0.045f).mad(normal,-0.025f);
                    }
                    Fmatrix root;
                    float error=flt_max;
                    for (size_t n=0;n<carried.size();++n)
                    {
                        const u16 part=carried[n];
                        const Fmatrix& mag_now=item_model->LL_GetTransform(part);
                        Fvector moved; moved.sub(mag_now.c,item_bind[mag].c);
                        const float depth=moved.dotproduct(m_profile.well_axis);
                        Fmatrix root_item; root_item.mul_43(mag_now,unbind);
                        Fmatrix candidate; candidate.mul_43(item_now,root_item);
                        Fvector in_root; Fmatrix().invert(candidate).transform_tiny(in_root,palm);
                        const bool rigid=have_last[n] && in_root.distance_to(last_palm[n])<=0.004f &&
                            candidate.c.distance_to(last_root[n])>=0.002f;
                        last_palm[n]=in_root; last_root[n]=candidate.c; have_last[n]=1;
                        // How far the palm is outside the magazine's box.
                        Fvector off;
                        off.sub(in_root,m_profile.mag_box_center);
                        for (int a=0;a<3;++a) off[a]=std::max(0.f,_abs(off[a])-m_profile.mag_box_half[a]);
                        const float reach=off.magnitude();
                        if (depth< -0.09f || depth> -0.015f || reach>0.03f || !rigid) continue;
                        // Nearest 4 cm below the seat, with the palm on it.
                        const float score=_abs(depth+0.04f)+reach;
                        if (score<error) { error=score; root=candidate; }
                    }
                    if (error>=best) continue;
                    best=error;
                    Fmatrix to_root; to_root.invert(root);
                    m_hands.maghand_in_root.mul_43(to_root,hand_now);
                    locals(m_hands.maghand_local);
                    // The hand's anatomical frame and palm, in hand-bone space.
                    Fmatrix to_hand; to_hand.invert(hand_now);
                    Fvector index, middle;
                    to_hand.transform_tiny(index,model->LL_GetTransform(index_bone).c);
                    to_hand.transform_tiny(middle,model->LL_GetTransform(middle_bone).c);
                    Fvector knuckles; knuckles.add(index,middle).mul(0.5f);
                    Fvector forward=knuckles; forward.normalize_safe();
                    Fvector side; side.sub(index,middle);
                    side.mad(forward,-side.dotproduct(forward)).normalize_safe();
                    m_hands.maghand_basis[0]=forward; m_hands.maghand_basis[1]=side;
                    m_hands.maghand_basis[2].crossproduct(forward,side);
                    m_hands.maghand_palm=knuckles;
                    m_hands.maghand_palm.mad(forward,-0.045f).mad(m_hands.maghand_basis[2],-0.025f);
                }
                if (best==flt_max) m_hands.maghand_local.clear();
            }
        }
    }
    // Where the reload's left hand is when it has the cycling part (or a
    // separate charging handle) furthest back: it is on the handle there.
    m_hands.handle_hand_valid=false;
    const shared_str& worked=m_profile.handle_bone.size() ? m_profile.handle_bone : m_profile.cycle_bone;
    // Not for a handgun: its slide is taken by its rear serrations.
    if (!Handgun() && animated && model && anchor!=BI_NONE && motions && worked.size() &&
        model->LL_BoneID("l_hand")!=BI_NONE)
    {
        player_hud_motion* empty=motions->find_motion("anm_reload_empty");
        if (!empty || empty->m_animations.empty()) empty=motions->find_motion("anm_reload");
        IRenderVisual* item_visual=empty && !empty->m_animations.empty() ? weapon_copy() : nullptr;
        auto* item_animated=item_visual ? item_visual->dcast_PKinematicsAnimated() : nullptr;
        auto* item_model=item_visual ? item_visual->dcast_PKinematics() : nullptr;
        const u16 part=item_model ? item_model->LL_BoneID(worked.c_str()) : BI_NONE;
        const u16 receiver=item_model ? ReceiverBone(*item_model) : u16(0);
        const shared_str item_name=empty && empty->m_base_name!=empty->m_additional_name ?
            empty->m_additional_name : (empty ? empty->m_animations[0].name : shared_str());
        const MotionID item_motion=item_animated ? item_animated->ID_Cycle_Safe(item_name) : MotionID();
        if (item_animated && part!=BI_NONE && item_motion.valid())
        {
            xr_vector<Fmatrix> item_bind;
            item_model->LL_GetBindTransform(item_bind);
            const u16 left=model->LL_BoneID("l_hand");
            const u16 index=model->LL_BoneID("bip01_l_finger1"), middle=model->LL_BoneID("bip01_l_finger2");
            float empty_length=0.f;
            PlayHandsMotion(*animated,empty->m_animations[0].mid,&empty_length);
            PlayOnAllParts(*item_animated,item_motion);
            float furthest=0.02f;
            for (int frame=0,frames=sweep_frames(empty_length);frame<frames;++frame)
            {
                const float dt=frame ? 1.f/60.f : 0.f;
                EvaluateBones(*animated,*model,dt);
                EvaluateBones(*item_animated,*item_model,dt);
                const float back=RearInReceiver(*item_model,item_bind,part,receiver);
                if (back<=furthest) continue;
                furthest=back;
                // The palm: behind the knuckles toward the wrist.
                Fvector wrist=model->LL_GetTransform(left).c, knuckles=wrist;
                if (index!=BI_NONE && middle!=BI_NONE)
                    knuckles.add(model->LL_GetTransform(index).c,model->LL_GetTransform(middle).c).mul(0.5f);
                Fvector along; along.sub(knuckles,wrist);
                Fvector palm=knuckles;
                if (along.square_magnitude()>EPS_S) palm.mad(along.normalize(),-0.03f);
                Fmatrix item_now; item_now.mul_43(model->LL_GetTransform(anchor),offset);
                Fmatrix to_item; to_item.invert(item_now);
                Fvector in_item; to_item.transform_tiny(in_item,palm);
                // Into the receiver's rest frame (the reload may tilt it).
                Fmatrix rel; rel.invert(item_model->LL_GetTransform(receiver)); rel.mulA_43(item_bind[receiver]);
                rel.transform_tiny(m_hands.handle_hand,in_item);
                // Back where the handle rests: the hand is followed back by
                // the slide as it is pulled.
                m_hands.handle_hand.z+=back;
                m_hands.handle_hand_valid=true;
            }
        }
        // Only a place on the part itself: within 3.5 cm of its mesh (a
        // pistol, never sampled, is taken by its rear serrations: the CZ 52's
        // and CZ 75's reload hands were 3 cm aside and 5 cm under the slide).
        float off_part=flt_max;
        Fvector on_part=m_hands.handle_hand;
        if (m_hands.handle_hand_valid && item_model && part!=BI_NONE)
        {
            xr_vector<Fvector> points;
            PointCollector collector(points);
            EnumSubtreeVertices(*item_model,part,collector);
            for (const Fvector& p:points)
                if (const float d=p.distance_to(m_hands.handle_hand); d<off_part) { off_part=d; on_part=p; }
        }
        // A hand beside the handle (a FAMAS's, on top under the carry handle,
        // the palm 7 cm aside of it) takes it at the part's nearest point:
        // dropped, the bullpup's long bolt was taken at its rear, behind the
        // trigger. Only where the part's own point is behind the trigger: an
        // AK-103's reload hand 6 cm off its carrier gave the carrier's front,
        // above the fore-end, as a second handle 15 cm ahead of the real one.
        const bool own_point_behind=m_profile.trigger_point && m_profile.cycle_grab.z<m_profile.trigger_point->z;
        if (m_hands.handle_hand_valid && off_part>0.035f && off_part<=0.08f && own_point_behind)
        {
            Msg("* [VR weapon] %s: the reload's hand at (%.3f %.3f %.3f) is %.0f mm beside the %s; taken at its nearest point",
                m_weapon.cNameSect().c_str(),m_hands.handle_hand.x,m_hands.handle_hand.y,m_hands.handle_hand.z,
                off_part*1000.f,worked.c_str());
            m_hands.handle_hand=on_part;
            off_part=0.f;
        }
        if (m_hands.handle_hand_valid && off_part>0.035f)
        {
            Msg("* [VR weapon] %s: the reload's hand at (%.3f %.3f %.3f) is off the part; the %s is taken at its mesh's point",
                m_weapon.cNameSect().c_str(),m_hands.handle_hand.x,m_hands.handle_hand.y,m_hands.handle_hand.z,worked.c_str());
            m_hands.handle_hand_valid=false;
        }
        if (m_hands.handle_hand_valid)
            Msg("* [VR weapon] %s: the reload's hand takes the %s at (%.3f %.3f %.3f); the mesh's point is (%.3f %.3f %.3f)",
                m_weapon.cNameSect().c_str(),worked.c_str(),m_hands.handle_hand.x,m_hands.handle_hand.y,m_hands.handle_hand.z,
                m_profile.cycle_grab.x,m_profile.cycle_grab.y,m_profile.cycle_grab.z);
    }
    if (item_copy) ::Render->model_Delete(item_copy);
    if (visual) ::Render->model_Delete(visual);
    JudgeAuthoredHand(right_index,right_index_tip);
    Msg("* [VR weapon] %s: magazine hold from the reload animation: %s",m_weapon.cNameSect().c_str(),
        m_hands.maghand_local.empty() ? "no" : "yes");
    Msg("* [VR weapon] %s: first-person grip %s%s", m_weapon.cNameSect().c_str(),
        m_hands.authored[1].valid ? "right" : "-", m_hands.authored[0].valid ? " left" : "");
}

void CVrWeaponInteraction::JudgeAuthoredHand(bool right_index, const Fvector& right_index_tip)
{
    // The animated weapon hand against the measured grip, or the estimate
    // from the trigger: far apart, the measured grip holds the weapon and the
    // arms are posed by IK (GripLocal, AuthoredBones, AuthoredHand).
    m_hands.index_trigger=-1.f;
    m_hands.hand_trigger.reset();
    if (m_hands.authored[1].valid)
    {
        const Fvector measured=m_profile.hand_grip_center.value_or(m_profile.grip_offset);
        m_hands.palm_trusted=m_hands.authored[1].palm.distance_to(measured)<=0.08f;
        // An animated palm inside the weapon's solid (round a stock's wrist)
        // holds it, however far the measured grip (the mean of the mesh under
        // the trigger, a stock-wrist gun's underside) is: the BM-16's,
        // Remington 700's and M79's hands were 5-10 cm under their stocks.
        if (!m_hands.palm_trusted && m_hands.authored[1].palm.distance_to(measured)<=0.15f && OnWeapon(m_hands.authored[1].palm))
        {
            m_hands.palm_trusted=true;
            Note("the animation's hand is round the weapon: it holds it");
        }
        // Its index finger on the trigger: the hand holds the weapon as it is
        // fired, however far the mesh's grip estimate is (a Bizon's, a
        // Kiparis's, a FAL's measured grip was 10-27 cm off the hand).
        if (right_index && m_profile.trigger_point)
        {
            // The finger in line with the trigger but short of it (GAMMA's
            // TOZ-66, wpn_bm16*: the arms animation holds the hand 12.7 cm
            // behind the trigger, the fingertip 30 mm short of it): the hand
            // slides forward along the bore until the finger meets it, so the
            // weapon sits that much further back in the real hand. Along the
            // bore only, and only with the finger within 2.5 cm of the
            // trigger's line: a trigger point found above the real trigger
            // (a Type 63's, 64 mm) never lifts the hand off the grip.
            Fvector tip=right_index_tip;
            {
                Fvector to; to.sub(*m_profile.trigger_point,tip);
                const float across=_sqrt(to.x*to.x+to.y*to.y);
                if (to.z>0.012f && to.z<=0.05f && across<=0.025f)
                {
                    Fvector slide; slide.set(0.f,0.f,to.z-0.008f);
                    AuthoredHandRef& hand=m_hands.authored[1];
                    hand.palm.add(slide); hand.knuckles.add(slide);
                    for (auto& finger:hand.finger) for (Fvector& joint:finger) joint.add(slide);
                    m_hands.hand_in_item[1].c.add(slide);
                    tip.add(slide);
                    Note("the animation's index finger stops %.0f mm short of the trigger (%.0f mm across its line): "
                        "the hand slides %.0f mm forward along the bore onto it",to.z*1000.f,across*1000.f,slide.z*1000.f);
                }
            }
            m_hands.index_trigger=tip.distance_to(*m_profile.trigger_point);
            if (!m_hands.palm_trusted && m_hands.index_trigger<=0.04f)
            {
                m_hands.palm_trusted=true;
                Note("the animation's index finger is on the trigger (%.0f mm): its hand holds it, %.0f mm from the "
                    "measured grip",m_hands.index_trigger*1000.f,m_hands.authored[1].palm.distance_to(measured)*1000.f);
            }
        }
        // No trigger found on the model (a SIG 552's): a hand on the mesh
        // holds it, and its index fingertip is where the trigger is.
        else if (right_index && !m_profile.trigger_point &&
            CloudDistanceSq(m_hands.authored[1].knuckles)<0.025f*0.025f)
        {
            m_hands.palm_trusted=true;
            m_hands.hand_trigger=right_index_tip;
            Note("no trigger found on the model: the animation's hand holds it, its index finger marks the trigger "
                "(%.3f %.3f %.3f)",right_index_tip.x,right_index_tip.y,right_index_tip.z);
        }
        Note("hand from the animation (%.3f %.3f %.3f), grip measured (%.3f %.3f %.3f)%s",
            m_hands.authored[1].palm.x,m_hands.authored[1].palm.y,m_hands.authored[1].palm.z,
            measured.x,measured.y,measured.z,
            m_hands.palm_trusted ? "" : "; too far apart, the measured grip is used");
    }
}

void CVrWeaponInteraction::CaptureLiveHands()
{
    if (m_hands.live || !g_player_hud || !m_visual || m_model_data.cloud.empty() || !vr::AnimatedGrip()) return;
    // The game's hands as the desktop shows them: the weapon alone in them
    // (a detector in the other hand plays its motion on fewer partitions),
    // idle, no scripted hand motion, the same hands model the hold is for.
    attachable_hud_item* item=m_weapon.IsAttachedToHUD() ? m_weapon.HudItemData() : nullptr;
    // Only the plain idle the hold is keyed by (VrHoldStamp): GAMMA's aim,
    // moving, sprint and crouch idles are the idle state too and hold the gun
    // elsewhere. A TT-33 taken while blending into one had its hand 5 cm low
    // and the index finger 64 mm off the trigger. A new motion waits again.
    const shared_str motion=m_weapon.m_current_motion;
    if (motion!=m_live_motion) { m_live_motion=motion; m_live_idle_since=0; m_live_still=0; }
    const bool steady=item && item->m_model && m_weapon.GetState()==CHUDState::eIdle &&
        vrwi::PlainIdleMotion(motion.c_str()) &&
        // The idle for the launcher as it is now (anm_idle_w_gl fitted).
        (strstr(motion.c_str(),"_w_gl")!=nullptr)==LauncherFitted() &&
        !g_player_hud->attached_item(1) && g_player_hud->script_anim_part==u8(-1) &&
        g_player_hud->m_model && g_player_hud->m_model_2 && m_authored_sampled &&
        m_authored_hands==g_player_hud->section_name();
    if (!steady) { m_live_idle_since=0; m_live_still=0; return; }
    if (!m_live_idle_since) { m_live_idle_since=Device.dwTimeGlobal; m_live_still=0; return; }
    IKinematics& item_model=*item->m_model;
    IKinematics* right=g_player_hud->m_model->dcast_PKinematics();
    IKinematics* left=g_player_hud->m_model_2->dcast_PKinematics();
    if (!right || !left) return;
    // The receiver (the trigger's parent chain, drawn by VR at its bind
    // place) as the game animates it now, onto that bind place. Found once:
    // the game's copy is the same model file as VR's.
    const u16 count=item_model.LL_BoneCount();
    if (m_live_receiver>=count)
    {
        xr_vector<Fmatrix> item_bind;
        item_model.LL_GetBindTransform(item_bind);
        const u16 receiver=ReceiverBone(item_model);
        if (receiver>=item_bind.size()) return;
        m_live_receiver=receiver;
        m_live_receiver_bind=item_bind[receiver];
    }
    const u16 receiver=m_live_receiver;
    Fmatrix receiver_fix; receiver_fix.mul_43(m_live_receiver_bind,Fmatrix().invert(item_model.LL_GetTransform(receiver)));
    // Hands model space -> world (player_hud's transforms) -> the weapon's
    // own space -> as VR draws it.
    Fmatrix to_weapon; to_weapon.invert(item->m_item_transform);
    const auto to_drawn_from=[&](const Fmatrix& hands_world)
    {
        Fmatrix in_weapon; in_weapon.mul_43(to_weapon,hands_world);
        Fmatrix drawn; drawn.mul_43(receiver_fix,in_weapon);
        return drawn;
    };
    const Fmatrix to_right=to_drawn_from(g_player_hud->m_transform);
    const Fmatrix to_left=to_drawn_from(g_player_hud->m_transform_2);
    // Taken once the game's hand holds still on the weapon (the idle's blend
    // in is over; during it the hand slides on the gun more than 1.5 mm a
    // frame): two frames in a row within 1.5 mm and half a degree; after a
    // second of the plain idle whatever it shows (a blend out of the aim can
    // still be sliding the hand at 0.4 s).
    {
        const u16 hand=right ? right->LL_BoneID("r_hand") : u16(BI_NONE);
        if (hand==BI_NONE) return;
        Fmatrix now; now.mul_43(to_right,right->LL_GetTransform(hand));
        const bool still=now.c.distance_to(m_live_last.c)<=0.0015f && now.k.dotproduct(m_live_last.k)>=_cos(deg2rad(0.5f)) &&
            now.j.dotproduct(m_live_last.j)>=_cos(deg2rad(0.5f));
        m_live_last=now;
        m_live_still=still ? m_live_still+1 : 0;
        const u32 idle_ms=Device.dwTimeGlobal-m_live_idle_since;
        if (m_live_still<2 && idle_ms<1000) return;
    }
    const SampledHands sampled=m_hands;
    Fvector tip{};
    const bool has_right=ExtractAuthoredHand(1,*right,to_right,&tip);
    const bool has_left=ExtractAuthoredHand(0,*left,to_left,nullptr);
    if (!has_right)
    {
        m_hands=sampled;
        m_hands.live=true;
        return;
    }
    // A passing pose (sprinting, the weapon lowered, the support hand off a
    // gun the idle holds in two hands) is not the hold: tried again later.
    if (CloudDistanceSq(m_hands.authored[1].knuckles)>0.05f*0.05f ||
        (sampled.authored[0].valid && !m_hands.authored[0].valid))
    {
        m_hands=sampled;
        m_live_idle_since=Device.dwTimeGlobal;
        m_live_still=0;
        // A weapon whose idle never holds it so keeps the sampled hold.
        if (++m_live_rejected>=20)
        {
            m_hands.live=true;
            Warn("the game's own hands never held it steadily on the gun (20 tries); the sampled hold is kept");
        }
        return;
    }
    const u16 right_hand=right->LL_BoneID("r_hand"), left_hand=left->LL_BoneID("l_hand");
    if (right_hand!=BI_NONE) m_hands.hand_in_item[1].mul_43(to_right,right->LL_GetTransform(right_hand));
    if (has_left && left_hand!=BI_NONE) m_hands.hand_in_item[0].mul_43(to_left,left->LL_GetTransform(left_hand));
    // Every bone's local pose, for the exact-bones arms: the right arm from
    // the right arms model, the left arm (under l_clavicle) from the left.
    {
        const u16 bones=right->LL_BoneCount();
        const u16 left_arm=right->LL_BoneID("l_clavicle");
        const bool same_skeleton=left->LL_BoneCount()==bones;
        const auto local=[](IKinematics& model, u16 id)
        {
            Fmatrix out=model.LL_GetTransform(id);
            const u16 parent=model.LL_GetData(id).GetParentID();
            if (parent<model.LL_BoneCount()) out.mulA_43(Fmatrix().invert(model.LL_GetTransform(parent)));
            return out;
        };
        m_hands.hands_local.resize(bones);
        for (u16 id=0;id<bones;++id)
            m_hands.hands_local[id]=same_skeleton && left_arm!=BI_NONE && Descends(*right,id,left_arm) ?
                local(*left,id) : local(*right,id);
    }
    // How far the sampled hold was from the game's own.
    const float moved=sampled.hand_in_item[1].c.distance_to(m_hands.hand_in_item[1].c);
    const float turned=rad2deg(acosf(clampr(sampled.authored[1].basis[0].dotproduct(m_hands.authored[1].basis[0]),-1.f,1.f)));
    const float moved_left=has_left && sampled.authored[0].valid ?
        sampled.hand_in_item[0].c.distance_to(m_hands.hand_in_item[0].c) : -1.f;
    JudgeAuthoredHand(true,tip);
    // The game's own hand is taken as it is: the first-person animation is
    // the truth for where the hand holds the weapon. It was once moved onto
    // a trigger point derived from bone names; on a Type 63 that point lay
    // 64 mm above the real trigger and lifted the hand off the grip. The
    // derived trigger is only a diagnostic here.
    if (m_profile.trigger_point && m_hands.index_trigger>0.045f)
        Note("the game's hand has its index finger %.0f mm from the derived trigger point; the hand is kept as the game holds it",
            m_hands.index_trigger*1000.f);
    // The game holds the weapon so: the hand is on it by definition.
    m_hands.palm_trusted=true;
    m_hands.live=true;
    Note("hold taken from the game's own hands after %u ms idle: the sampled weapon hand was %.0f mm and %.0f deg off "
        "it, the support hand %.0f mm; index fingertip %.0f mm from the trigger",Device.dwTimeGlobal-m_live_idle_since,
        moved*1000.f,turned,moved_left*1000.f,m_hands.index_trigger*1000.f);
    // The support hand's slide along the fore-end is worked out again.
    m_slide_along=-1.f;
    m_support_hold.reset();
    if (m_profile.derived)
    {
        const xr_string key=MeasuredKey().append("|").append(g_player_hud->section_name().c_str());
        SampledHandsCache()[key]=std::make_shared<SampledHands>(m_hands);
        SaveHandsToDisk();
    }
    SaveLiveHands();
}

namespace vrwi
{
// A sight's glass mesh in a weapon model: Anomaly's LFO lens, reticle and
// dot shaders (models\lfo_*), reticle and red-lens textures, 3D scope
// lenses. dot: the mesh is a red dot.
bool SightGlass(LPCSTR shader, LPCSTR texture, bool& dot, bool& soft)
{
    shader=shader ? shader : ""; texture=texture ? texture : "";
    // The names: [vr_derivation] in configs\vr\vr_weapon_mechanics.ltx.
    const VrNameTables& names=VrNames();
    dot=ContainsAny(shader,names.red_dot_shaders) || ContainsAny(texture,names.red_dot_textures);
    // The soft black lens is a magnified scope's exit-pupil shadow (AUG,
    // SUSAT, G36); red dots have none. GAMMA's 3D shader scopes (3DSS) draw
    // their image on an eyepiece mesh with models\scope_reticle* (its
    // scopelense 3); their scope_back and scope_zwrite meshes are not glass.
    soft=ContainsAny(shader,names.soft_lens_shaders);
    return dot || soft || ContainsAny(shader,names.glass_shaders) || ContainsAny(texture,names.glass_textures);
}
// The glass meshes of one sight, when a weapon has more than one (a red dot
// over a scope, a canted dot beside one): grouped by where they sit across
// the bore, not along it, so a scope's lenses stay one sight however long
// its tube. Glass within 2 cm across is one sight; the sight is the group
// nearest the bore's centre plane (centre_x: not x = 0 on every model; the
// SIG 550 Custom's bore is 8 cm aside), the lower of two there (a scope
// under its piggyback dot).
// roles (optional, per box): 1 a red dot's glass (dot or reflex reticle), 2 a
// scope's (its reticle eyepiece or soft lens), 0 either. A dot whose glass
// sits off the line of a scope's eyepiece in the same group (a Leupold
// D-EVO's red dot, 1.1 cm over its periscope's eyepiece) is a sight of its
// own: within 2 cm of each other, both were one scope and the dot was never
// shown. A dot on the eyepiece's line (an EOTech behind its G33 magnifier)
// stays with it.
xr_vector<xr_vector<size_t>> SightGlassGroups(const xr_vector<Fbox>& boxes, float centre_x,
    const xr_vector<int>* roles=nullptr)
{
    const size_t count=boxes.size();
    xr_vector<xr_vector<size_t>> groups;
    if (count<2)
    {
        if (count) { groups.emplace_back(); groups.back().push_back(0); }
        return groups;
    }
    xr_vector<size_t> group(count);
    for (size_t i=0;i<count;++i) group[i]=i;
    const auto root=[&](size_t i){ while (group[i]!=i) i=group[i]=group[group[i]]; return i; };
    for (size_t i=0;i<count;++i)
        for (size_t j=i+1;j<count;++j)
        {
            Fvector a, b;
            boxes[i].getcenter(a); boxes[j].getcenter(b);
            if (_abs(a.x-b.x)<=0.02f && _abs(a.y-b.y)<=0.02f) group[root(i)]=root(j);
        }
    xr_vector<xr_vector<size_t>> found;
    for (size_t i=0;i<count;++i)
    {
        if (root(i)!=i) continue;
        found.emplace_back();
        for (size_t j=0;j<count;++j) if (root(j)==i) found.back().push_back(j);
    }
    if (roles && roles->size()==count)
    {
        const size_t original=found.size();
        for (size_t g=0;g<original;++g)
        {
            // The scope's eyepiece (its rearmost scope glass) and the dot's
            // glass together.
            const Fbox* eyepiece=nullptr;
            Fbox dots; dots.invalidate();
            for (size_t i:found[g])
            {
                if ((*roles)[i]==2 && (!eyepiece || boxes[i].min.z<eyepiece->min.z)) eyepiece=&boxes[i];
                if ((*roles)[i]==1) dots.merge(boxes[i]);
            }
            if (!eyepiece || !dots.is_valid()) continue;
            Fvector eye_centre, dot_centre;
            eyepiece->getcenter(eye_centre); dots.getcenter(dot_centre);
            const float half=0.5f*std::min(eyepiece->max.x-eyepiece->min.x,eyepiece->max.y-eyepiece->min.y);
            const float across=_sqrt(_sqr(dot_centre.x-eye_centre.x)+_sqr(dot_centre.y-eye_centre.y));
            if (across<=std::max(0.5f*half,0.003f)) continue;
            // Apart: the dot's glass, and glass of either kind nearer it.
            xr_vector<size_t> scope_part, dot_part;
            for (size_t i:found[g])
            {
                Fvector c; boxes[i].getcenter(c);
                const float to_dot=_sqr(c.x-dot_centre.x)+_sqr(c.y-dot_centre.y);
                const float to_eye=_sqr(c.x-eye_centre.x)+_sqr(c.y-eye_centre.y);
                const bool dot=(*roles)[i]==1 || ((*roles)[i]==0 && to_dot<to_eye);
                (dot ? dot_part : scope_part).push_back(i);
            }
            found[g]=scope_part;
            found.push_back(dot_part);
        }
    }
    // In order: the nearest the centre plane first, the lower of two there.
    xr_vector<std::pair<size_t,Fvector>> roots;
    for (size_t g=0;g<found.size();++g)
    {
        Fbox merged; merged.invalidate();
        for (size_t j:found[g]) merged.merge(boxes[j]);
        Fvector centre; merged.getcenter(centre);
        centre.x-=centre_x;
        roots.emplace_back(g,centre);
    }
    std::stable_sort(roots.begin(),roots.end(),[](const std::pair<size_t,Fvector>& a, const std::pair<size_t,Fvector>& b)
    {
        if (_abs(a.second.x)<_abs(b.second.x)-0.01f) return true;
        if (_abs(b.second.x)<_abs(a.second.x)-0.01f) return false;
        return a.second.y<b.second.y;
    });
    for (const auto& r:roots) groups.push_back(found[r.first]);
    return groups;
}
// A scope part's eyepiece: the rear 4 cm of its mesh, the upper 5 cm of
// each 1 cm slice (a mount hangs below the tube), the median slice centre.
// Checked offline on the PSO-1 of the AK-74M and the G3SG1's scope.
bool ScopeEyepiece(const xr_vector<Fvector>& points, Fvector& centre, float& radius, float& front)
{
    if (points.size()<50) return false;
    float back=flt_max; front=-flt_max;
    for (const Fvector& point:points) { back=std::min(back,point.z); front=std::max(front,point.z); }
    if (front-back<0.04f) return false;
    xr_vector<float> xs, ys;
    float size=flt_max;
    for (int slice=0;slice<4;++slice)
    {
        const float low=back+0.01f*slice, high=low+0.01f;
        float top=-flt_max;
        for (const Fvector& point:points) if (point.z>=low && point.z<high) top=std::max(top,point.y);
        if (top==-flt_max) continue;
        float x1=flt_max, x2=-flt_max, y1=flt_max, y2=-flt_max;
        for (const Fvector& point:points)
            if (point.z>=low && point.z<high && point.y>top-0.05f)
            {
                x1=std::min(x1,point.x); x2=std::max(x2,point.x);
                y1=std::min(y1,point.y); y2=std::max(y2,point.y);
            }
        xs.push_back(0.5f*(x1+x2)); ys.push_back(0.5f*(y1+y2));
        size=std::min(size,std::min(x2-x1,y2-y1));
    }
    if (xs.empty()) return false;
    std::sort(xs.begin(),xs.end()); std::sort(ys.begin(),ys.end());
    centre.set(xs[xs.size()/2],ys[ys.size()/2],back);
    radius=0.5f*size;
    return true;
}
}

void CVrWeaponInteraction::MeasureOptics(IKinematics& model)
{
    // The sight's own geometry: its glass meshes (by shader and texture)
    // and the scope parts' mesh (wpn_scope bones, left out of the grip
    // cloud). VR leaves the glass meshes out of the picture (they are
    // drawn for the flat-screen camera) and draws its own lens and dot.
    m_model_data.glass.clear(); m_model_data.glass_kind.clear(); m_model_data.glass_reticle.clear(); m_model_data.lens_meshes.clear();
    m_model_data.glass_dot=m_model_data.glass_soft=false;
    m_model_data.laser.clear();
    m_model_data.optic_cloud.clear();
    CloudCollector collector(m_model_data.optic_cloud);
    xr_vector<u16> fittings;
    for (u16 id=0;id<model.LL_BoneCount();++id)
    {
        bool scope=false;
        for (u16 bone=id;!scope && bone!=BI_NONE && bone<model.LL_BoneCount();
             bone=model.LL_GetData(bone).GetParentID())
        {
            scope=NameHas(model.LL_BoneName_dbg(bone),"scope");
            if (model.LL_GetData(bone).GetParentID()==bone) break;
        }
        if (!scope) continue;
        // Not what sits under or over the tube: a riser or mount (the Gauss
        // rifle's scope_raiser pulled its eyepiece down) or a cap.
        LPCSTR name=model.LL_BoneName_dbg(id);
        const bool fitting=NameWord(name,"raiser") || NameWord(name,"riser") || NameWord(name,"mount") ||
            NameWord(name,"rail") || NameWord(name,"cover") || NameWord(name,"cap");
        if (fitting) fittings.push_back(id);
        else model.EnumBoneVertices(collector,id);
    }
    // A scope modelled on such a bone alone (its tube on wpn_scope_mount) is
    // all fitting: it is the scope then, and none of it is hidden.
    const bool fitted=m_model_data.optic_cloud.empty() && fittings.size();
    if (fitted)
        for (u16 id:fittings) model.EnumBoneVertices(collector,id);
    // Caps and covers on the scope, and 3DSS's lens-hide bone (its glass
    // over the eyepiece, hidden by native aiming).
    for (shared_str& name:m_model_data.scope_hidden) name="";
    int hidden=0;
    for (u16 id=0;id<model.LL_BoneCount() && hidden<2 && !fitted;++id)
    {
        LPCSTR name=model.LL_BoneName_dbg(id);
        if (NameHas(name,"scope") && (NameWord(name,"cover") || NameWord(name,"cap")))
            m_model_data.scope_hidden[hidden++]=name;
    }
    const shared_str& own=m_weapon.cNameSect();
    if (pSettings->line_exist(own,"lewd_lens_hide_bone"))
    {
        LPCSTR bone=pSettings->r_string(own,"lewd_lens_hide_bone");
        if (bone && *bone && model.LL_BoneID(bone)!=BI_NONE) m_model_data.scope_hidden[2]=bone;
    }
    m_model_data.mesh_shaders="";
    IRenderVisual* visual=model.dcast_RenderVisual();
    xr_vector<IRenderVisual*>* children=visual ? visual->get_children() : nullptr;
    if (!children) return;
    string512 shaders="";
    for (u16 child_index=0;child_index<children->size();++child_index)
    {
        IRenderVisual* child=(*children)[child_index];
        LPCSTR shader=child ? child->getDebugShader() : nullptr;
        if (!shader || !*shader) continue;
        if (!strstr(shaders,shader) && xr_strlen(shaders)+xr_strlen(shader)+3<sizeof(shaders))
        {
            if (*shaders) xr_strcat(shaders,", ");
            xr_strcat(shaders,shader);
        }
        // A laser's beam (drawn by its own shader when the laser is on).
        if (ContainsAny(shader,VrNames().laser_shaders))
        {
            m_model_data.laser.push_back(child->getVisData().box);
            continue;
        }
        bool dot=false, soft=false;
        LPCSTR texture=child->getDebugTexture();
        if (!SightGlass(shader,texture,dot,soft))
        {
            // An ordinary mesh with a lens texture: the glass of a scope
            // built into the model (wpn_fn2000_lens). Only used for a
            // weapon the config or glass already makes a scope.
            if (texture && strstr(texture,"lens")) m_model_data.lens_meshes.push_back(child->getVisData().box);
            continue;
        }
        const Fbox& glass_box=child->getVisData().box;
        m_model_data.glass.push_back(glass_box);
        // A reflex reticle projected at infinity, and the angle it spans.
        const float reflex=vr::ReflexSpan(shader);
        // Its outline from its own vertices across its box (the glass faces
        // along the bore): a rectangle (a digital sight's screen) or a disc
        // or ellipse. By its box's proportions alone, a near-square screen
        // was drawn as a disc inside its rectangle.
        bool rectangular=false;
        {
            xr_vector<Fvector> points;
            PointCollector outline(points);
            model.EnumChildVertices(outline,child_index);
            Fvector middle, size; glass_box.getcenter(middle); glass_box.getsize(size);
            if (size.x>1e-4f && size.y>1e-4f && points.size())
            {
                xr_vector<std::array<float,2>> across(points.size());
                for (size_t i=0;i<points.size();++i)
                    across[i]={2.f*(points[i].x-middle.x)/size.x,2.f*(points[i].y-middle.y)/size.y};
                rectangular=vr::OutlineRectangular(across,int(across.size()));
            }
        }
        m_model_data.glass_kind.push_back(u8((dot ? 1 : 0) | (soft ? 2 : 0) | (reflex>0.f ? 4 : 0) |
            (reflex>0.f && reflex<0.18f ? 8 : 0) | (vr::ReflexAtlas(shader) ? 16 : 0) | (rectangular ? 32 : 0)));
        // A 3D shader scope's eyepiece or a reflex sight's reticle mesh: its
        // texture is the reticle.
        const bool reticle=ContainsAny(shader,VrNames().reticle_shaders) || reflex>0.f;
        m_model_data.glass_reticle.push_back(texture && *texture && reticle ? shared_str(texture) : shared_str());
        m_model_data.glass_dot=m_model_data.glass_dot || dot;
        m_model_data.glass_soft=m_model_data.glass_soft || soft;
    }
    m_model_data.mesh_shaders=shaders;
}

u64 CVrWeaponInteraction::HudBonesShown() const
{
    // Only a weapon with sight glass: what the game hides or shows of it
    // (GAMMA's scripts hide parts by upgrade) changes the sight.
    if (m_model_data.glass.empty()) return 0;
    attachable_hud_item* item=m_weapon.IsAttachedToHUD() ? m_weapon.HudItemData() : nullptr;
    IKinematics* hud=item ? item->m_model : nullptr;
    if (!hud) return 0;
    u64 hash=0xcbf29ce484222325ull;
    for (u16 id=0;id<hud->LL_BoneCount();++id)
    {
        hash^=hud->LL_GetBoneVisible(id) ? 1u : 0u;
        hash*=0x100000001b3ull;
    }
    return hash;
}

xr_vector<size_t> CVrWeaponInteraction::ShownGlass() const
{
    // VR measures its own copy of the HUD model with every part shown; the
    // game's copy hides the parts it does not show (a sight on a launcher
    // bone with no launcher: GAMMA's SIG 550 Custom has an RMR there, beside
    // the dot it shows). Its meshes with no shown bone are its invisible
    // children: the glass among them is left out. Meshes are matched by
    // their bounds (the same model in both copies).
    xr_vector<size_t> glass;
    for (size_t i=0;i<m_model_data.glass.size();++i) glass.push_back(i);
    attachable_hud_item* item=m_weapon.IsAttachedToHUD() ? m_weapon.HudItemData() : nullptr;
    IKinematics* hud=item ? item->m_model : nullptr;
    IRenderVisual* visual=hud ? hud->dcast_RenderVisual() : nullptr;
    if (!visual || glass.empty()) return glass;
    // The lists are sorted when the bones are next calculated.
    hud->CalculateBones_Invalidate();
    hud->CalculateBones(TRUE);
    xr_vector<IRenderVisual*>* hidden=visual->get_children_invisible();
    if (!hidden || hidden->empty()) return glass;
    const auto same=[](const Fbox& a, const Fbox& b)
    { return a.min.similar(b.min,0.0005f) && a.max.similar(b.max,0.0005f); };
    glass.erase(std::remove_if(glass.begin(),glass.end(),[&](size_t index)
    {
        for (IRenderVisual* child:*hidden)
            if (child && same(child->getVisData().box,m_model_data.glass[index])) return true;
        return false;
    }),glass.end());
    return glass;
}

void CVrWeaponInteraction::MeasureSight()
{
    // Each sight the weapon shows: one per group of glass (SightGlassGroups,
    // the main one first), and a sight with a dot and a magnifying lens on
    // one line twice, magnified and with the magnifier aside.
    m_sight_options.clear();
    const xr_vector<size_t> shown=ShownGlass();
    m_sight_glass_shown=shown;
    if (shown.size()<m_model_data.glass.size())
        Note("%u of %u sight glass meshes are on parts the game hides; left out",
            unsigned(m_model_data.glass.size()-shown.size()),unsigned(m_model_data.glass.size()));
    xr_vector<Fbox> shown_glass;
    xr_vector<int> roles;
    const bool kinds=m_model_data.glass_kind.size()==m_model_data.glass.size() &&
        m_model_data.glass_reticle.size()==m_model_data.glass.size();
    for (size_t index:shown)
    {
        shown_glass.push_back(m_model_data.glass[index]);
        if (!kinds) continue;
        // A red dot's glass (dot lens or reflex reticle), a scope's (a soft
        // lens, or an eyepiece whose texture is its reticle), or either.
        const u8 kind=m_model_data.glass_kind[index];
        roles.push_back((kind & (1|4)) ? 1 : ((kind & 2) || m_model_data.glass_reticle[index].size()) ? 2 : 0);
    }
    const xr_vector<xr_vector<size_t>> groups=SightGlassGroups(shown_glass,BoreX(),kinds ? &roles : nullptr);
    if (groups.size()>1)
        Note("glass in %u sights; the main one is nearest the bore's centre (x %.3f); the eye's line picks one",
            unsigned(groups.size()),BoreX());
    for (size_t g=0;g<std::max<size_t>(groups.size(),1) && g<3;++g)
    {
        const xr_vector<size_t> none;
        const xr_vector<size_t>& chosen=g<groups.size() ? groups[g] : none;
        MeasureSightOption(shown,chosen,0);
        if (!m_sight.valid) continue;
        m_sight.group=int(g);
        if (!m_sight_dual) { m_sight_options.push_back(m_sight); continue; }
        // Magnified first (the game's own aim), then the dot alone.
        const SightInfo plain=m_sight;
        MeasureSightOption(shown,chosen,1);
        if (m_sight.valid) { m_sight.group=int(g); m_sight.mode=1; m_sight_options.push_back(m_sight); }
        m_sight_options.push_back(plain);
        m_sight_options.back().mode=2;
    }
    m_sight=SightInfo();
    m_sight.type=SightIron;
    m_sight_group=0;
    if (m_sight_options.size()) m_sight=m_sight_options.front();
    ChooseSight();
}

void CVrWeaponInteraction::ChooseSight()
{
    // The group whose line the head is on (a G36's dot is 4 cm over its
    // scope: the head rises to it), 5 mm in favour of the one in use; in
    // it, the magnified or plain mode last chosen (SwitchSightMode).
    if (m_sight_options.size()<2) return;
    Fmatrix head, world;
    if (vr::HeadTransform(head) && Transform(world))
    {
        float best=flt_max;
        int chosen=m_sight_group;
        for (const SightInfo& sight:m_sight_options)
        {
            if (sight.mode==2) continue;
            Fvector local_window, local_dir;
            SightPlace(sight,local_window,local_dir);
            Fvector direction; world.transform_dir(direction,local_dir);
            Fvector to; to.sub(Point(world,local_window),head.c);
            const float behind=to.dotproduct(direction);
            if (behind<-0.02f) continue;
            Fvector offset; offset.mul(direction,behind).sub(to);
            const float score=offset.magnitude()-(sight.group==m_sight_group ? 0.005f : 0.f);
            if (score<best) { best=score; chosen=sight.group; }
        }
        m_sight_group=chosen;
    }
    for (const SightInfo& sight:m_sight_options)
        if (sight.group==m_sight_group && (sight.mode==0 || (sight.mode==1)==m_sight_magnified))
        {
            m_sight=sight;
            return;
        }
}

bool CVrWeaponInteraction::SightSwitchPoint(Fvector& local, float* reach) const
{
    // A magnifier with its dot: the support trigger at the sight (the
    // magnifier's place, behind the dot's glass) flips it aside or back.
    if (reach) *reach=0.06f;
    for (const SightInfo& sight:m_sight_options)
        if (sight.mode && sight.group==m_sight_group) { local=sight.window; return true; }
    // GAMMA's magnifiers (EOTech with G33...) are another weapon section
    // each way (wpn_x_e0t2_magd and _off): the sight in use is the
    // magnifier, or the dot it was flipped from beside. Taken anywhere on
    // it, a little more than its glass.
    if (m_sight.valid && m_sight.type!=SightIron && MagnifierSection().size())
    {
        local=m_sight.window;
        if (reach) *reach=0.08f;
        return true;
    }
    return false;
}

shared_str CVrWeaponInteraction::MagnifierSection() const
{
    const shared_str& section=m_weapon.cNameSect();
    if (m_magnifier_checked==section) return m_magnifier_target;
    m_magnifier_checked=section;
    m_magnifier_target=nullptr;
    ::luabind::functor<::luabind::object> next;
    if (ai().script_engine().functor("magnifier_switch.get_new_section",next))
    {
        const ::luabind::object result=next(section.c_str());
        if (result && result.type()==LUA_TSTRING) m_magnifier_target=::luabind::object_cast<LPCSTR>(result);
    }
    if (m_magnifier_target.size())
        Msg("* [VR weapon] %s: magnifier flips to %s (support trigger at the sight)",section.c_str(),
            m_magnifier_target.c_str());
    return m_magnifier_target;
}

void CVrWeaponInteraction::SwitchSightMode()
{
    // GAMMA's magnifier: its own switch replaces the weapon with the other
    // section, as its key does; the new weapon is put in this hand.
    const shared_str target=MagnifierSection();
    bool dual=false;
    for (const SightInfo& sight:m_sight_options) dual=dual || sight.mode;
    if (!dual && target.size())
    {
        CActor* actor=smart_cast<CActor*>(m_weapon.H_Parent());
        ::luabind::functor<::luabind::object> flip;
        if (!actor || actor->inventory().ActiveItem()!=&m_weapon ||
            !ai().script_engine().functor("magnifier_switch.switch_magnifier",flip)) return;
        // One flip at a time: the clone replaces this weapon a few frames on.
        if (Device.dwTimeGlobal-m_magnifier_flipped<1000) return;
        m_magnifier_flipped=Device.dwTimeGlobal;
        VrExpectWeapon(*actor,m_weapon,target,HandOf(Role::Weapon),m_weapon.CurrSlot());
        // This weapon, its section and the one to make, as its key does
        // through the active item. It returns nothing either way (the log
        // called every working flip refused): the new weapon's arrival, or
        // VrExpectWeapon's timeout, tells.
        flip(m_weapon.lua_game_object(),m_weapon.cNameSect().c_str(),target.c_str());
        vr::HandHaptic(HandOf(Role::Support),0.1f);
        Note("magnifier flip asked of GAMMA's switch by the support trigger: %s",target.c_str());
        return;
    }
    m_sight_magnified=!m_sight_magnified;
    ChooseSight();
    vr::HandHaptic(HandOf(Role::Support),0.1f);
    Note("sight %s (the support trigger at the sight)",m_sight_magnified ? "magnified" : "with the magnifier aside");
}

void CVrWeaponInteraction::MeasureSightOption(const xr_vector<size_t>& shown, const xr_vector<size_t>& chosen, int mode)
{
    // What sight the weapon has and where. Anomaly builds most scoped and
    // red-dot weapons as their own sections (wpn_ak74m_ps01, wpn_ak74m_pka,
    // wpn_p90_eot), usually with scope_status 0; integrated sights (AUG)
    // only set a zoom. The place comes from the model: its glass meshes,
    // else the rear of its scope part. Sights look along the bore (+z).
    // The flat-screen aiming line (m_hands.aim_eye/m_hands.aim_dir from
    // SampleAuthoredHands) is only a fallback: it is the HUD camera, not
    // where an eye would be. Measured again on a scope change, from scratch.
    m_sight=SightInfo();
    m_sight.type=SightIron;
    const shared_str section=m_weapon.cNameSect();
    shared_str addon;
    if (m_weapon.get_ScopeStatus()==ALife::eAddonAttachable && m_weapon.IsScopeAttached())
        addon=m_weapon.GetScopeName();
    else if (pSettings->line_exist(section,"scopes"))
    {
        LPCSTR list=pSettings->r_string(section,"scopes");
        const size_t length=xr_strlen(section.c_str());
        for (int index=0;index<_GetItemCount(list);++index)
        {
            string128 item; _GetItem(list,index,item);
            const size_t size=xr_strlen(item);
            if (size && length>size+1 && section.c_str()[length-size-1]=='_' &&
                !xr_strcmp(section.c_str()+length-size,item)) { addon=item; break; }
        }
    }
    // Weapons that come with a red dot, by name (wpn_ak74m_pka, wpn_p90_eot).
    static LPCSTR const reflex_names[]={"_pka","_kobra","_eot","_ekp","_aimpoint","_compm","_okp",
        "_rmr","_holo","_reflex","_1p87","_srs","_deltapoint","_docter"};
    bool reflex_named=false;
    for (LPCSTR name:reflex_names) reflex_named=reflex_named || strstr(section.c_str(),name)!=nullptr;
    float zoom=READ_IF_EXISTS(pSettings,r_float,section,"scope_zoom_factor",0.f);
    if (zoom<=0.f && addon.size() && pSettings->section_exist(addon))
        zoom=READ_IF_EXISTS(pSettings,r_float,addon,"scope_zoom_factor",0.f);
    const bool lens=m_weapon.IsSecondVPZoomPresent();
    const bool fixed=m_weapon.get_ScopeStatus()==ALife::eAddonPermanent;
    // The glass of this sight (chosen: indices into shown, the glass the
    // game shows) and its rearmost mesh (a scope's eyepiece).
    m_sight_dual=false;
    // A red dot or a scope by this sight's own glass (an ACOG with a hidden
    // red dot beside it was taken for a red dot).
    xr_vector<Fbox> sight_glass;
    xr_vector<u8> sight_kind;
    bool glass_dot=false, glass_soft=false, all_dot=true;
    const bool kinds=m_model_data.glass_kind.size()==m_model_data.glass.size();
    for (size_t index:chosen)
    {
        const size_t mesh=shown[index];
        sight_glass.push_back(m_model_data.glass[mesh]);
        const u8 kind=kinds ? m_model_data.glass_kind[mesh] :
            u8((m_model_data.glass_dot ? 1 : 0) | (m_model_data.glass_soft ? 2 : 0));
        sight_kind.push_back(kind);
        glass_dot=glass_dot || (kind & 1);
        glass_soft=glass_soft || (kind & 2);
        all_dot=all_dot && (kind & 1);
    }
    Fbox glass; glass.invalidate();
    const Fbox* rear_glass=nullptr;
    bool rear_rectangular=false;
    for (size_t i=0;i<sight_glass.size();++i)
    {
        const Fbox& box=sight_glass[i];
        glass.merge(box);
        if (!rear_glass || box.min.z<rear_glass->min.z) { rear_glass=&box; rear_rectangular=(sight_kind[i]&32)!=0; }
    }
    const float span=rear_glass ? glass.max.z-glass.min.z : 0.f;
    Fvector cup; float cup_radius=0.f, part_front=0.f;
    const bool part=ScopeEyepiece(m_model_data.optic_cloud,cup,cup_radius,part_front);
    // The zoom factor is the zoomed field of view (x0.75 in the camera):
    // under 60 degrees, or a 3D lens, is a magnified scope. Glass along
    // 5 cm or more is a scope tube, and a soft black lens a scope's exit
    // pupil (the G36's has no zoom in its config); a red dot otherwise.
    const bool zoomed=lens || (zoom>0.f && zoom<60.f);
    // Glass that is all red dot and reflex lens is a collimator however long:
    // a PK-A's lens and reticle sit 5 cm apart and it was taken for a scope.
    bool scope=rear_glass ? (span>=0.05f && !all_dot) || glass_soft || (zoomed && !glass_dot) : zoomed;
    // A dot and a 3D magnifying lens on one short line (GAMMA's SCAR with
    // its holographic sight and G33 magnifier): both, by the mode.
    m_sight_dual=rear_glass && glass_dot && lens && !glass_soft && span<0.05f;
    if (m_sight_dual && mode==1) scope=true;
    // A scope built into the model: its lens-textured glass, the rearmost.
    const Fbox* lens_mesh=nullptr;
    for (const Fbox& box:m_model_data.lens_meshes)
        if (!lens_mesh || box.min.z<lens_mesh->min.z) lens_mesh=&box;
    if (scope)
    {
        m_sight.type=SightScope;
        m_sight.lens_fov=lens ? m_weapon.GetSecondVPFov() : (zoom>0.f ? zoom*0.75f : g_fov/4.f);
        m_sight.magnification=std::max(1.f,g_fov/std::max(m_sight.lens_fov,1.f));
        // A variable scope (scope_dynamic_zoom): the desktop's wheel range,
        // from the widest zoomed field it allows (the engine's own
        // GetEffectiveMinScopeZoomFactor) to scope_zoom_factor's, in its
        // zoom_step_count steps. Turned on its ring (TurnZoomRing).
        const float base=m_weapon.GetScopeZoomFactor();
        if (!lens && zoom>0.f && m_weapon.m_bHandleZoomParameters && m_weapon.IsDynamicZoom() && base>0.f)
        {
            const float widest=m_weapon.GetEffectiveMinScopeZoomFactor();
            if (widest>base*1.05f)
            {
                m_sight.zoom_low=std::max(1.f,m_sight.magnification*base/widest);
                const float steps=m_weapon.GetZoomStepCount()>0.f ? m_weapon.GetZoomStepCount() : n_zoom_step_count;
                m_sight.zoom_steps=std::max(1,int(steps+0.5f));
                if (m_sight.zoom_low>=m_sight.magnification*0.97f) m_sight.zoom_low=0.f;
            }
        }
    }
    else if (rear_glass || reflex_named || addon.size() || fixed || zoom>=60.f)
    {
        m_sight.type=SightCollimator;
        m_sight.magnification=1.f;
    }
    else return;
    m_sight.rear=scope ? 0.07f : 0.15f;
    LPCSTR source;
    float front=-flt_max;
    // A scope's rear glass far smaller than the eyepiece of its tube is a
    // reticle plane set inside it (an SVD Lynx's 1P59 crosshair), not the
    // window: the image then sat off the tube and much too small.
    const bool inset=scope && rear_glass && part &&
        0.5f*std::min(rear_glass->max.x-rear_glass->min.x,rear_glass->max.y-rear_glass->min.y)<0.4f*cup_radius;
    if (inset)
    {
        m_sight.window=cup;
        m_sight.dir.set(0.f,0.f,1.f);
        m_sight.radius=clampr(cup_radius*0.8f,0.008f,0.025f);
        front=std::max(glass.max.z,part_front);
        m_sight.half[0]=m_sight.half[1]=cup_radius*0.8f;
        source="scope part (its glass is a small inset plane)";
    }
    else if (rear_glass)
    {
        // A scope's eyepiece is its rearmost glass; a red dot's glass is
        // all of its meshes together.
        const Fbox& box=scope ? *rear_glass : glass;
        box.getcenter(m_sight.window);
        if (scope) m_sight.window.z=box.min.z;
        m_sight.dir.set(0.f,0.f,1.f);
        const float half=0.5f*std::min(box.max.x-box.min.x,box.max.y-box.min.y);
        m_sight.radius=clampr(half,scope ? 0.008f : 0.012f,0.03f);
        front=glass.max.z;
        if (part) front=std::max(front,part_front);
        m_sight.half[0]=0.5f*(box.max.x-box.min.x);
        m_sight.half[1]=0.5f*(box.max.y-box.min.y);
        source="glass meshes";
    }
    else if (lens_mesh && scope)
    {
        lens_mesh->getcenter(m_sight.window);
        m_sight.window.z=lens_mesh->min.z;
        m_sight.dir.set(0.f,0.f,1.f);
        const float half=0.5f*std::min(lens_mesh->max.x-lens_mesh->min.x,lens_mesh->max.y-lens_mesh->min.y);
        m_sight.radius=clampr(half,0.008f,0.025f);
        front=lens_mesh->max.z;
        if (part) front=std::max(front,part_front);
        m_sight.half[0]=0.5f*(lens_mesh->max.x-lens_mesh->min.x);
        m_sight.half[1]=0.5f*(lens_mesh->max.y-lens_mesh->min.y);
        source="lens mesh";
    }
    else if (part && scope)
    {
        m_sight.window=cup;
        m_sight.dir.set(0.f,0.f,1.f);
        m_sight.radius=clampr(cup_radius*0.8f,0.008f,0.025f);
        front=part_front;
        m_sight.half[0]=m_sight.half[1]=cup_radius*0.8f;
        source="scope part";
    }
    else if (m_hands.aim_valid)
    {
        m_sight.dir=m_hands.aim_dir;
        m_sight.window=m_hands.aim_eye; m_sight.window.mad(m_sight.dir,m_sight.rear);
        m_sight.radius=scope ? 0.016f : 0.015f;
        m_sight.half[0]=m_sight.half[1]=m_sight.radius;
        source="flat-screen aiming line";
        // A scope built into the model with no glass, lens or scope part
        // (G43, SIG 550 sniper, TRG, TOZ-34 Mark 4): its tube lies round the
        // aiming line. The flat-screen camera sits well behind the eyepiece,
        // so the window 7 cm ahead of it floated ~15 cm short of the scope.
        // The tube's rear end is the eyepiece: the upper half of the mesh
        // within 3 cm of the line (not a mount or cheek piece below it).
        if (scope && !m_model_data.cloud.empty())
        {
            float back=flt_max, front_z=-flt_max;
            unsigned used=0;
            for (const Fvector& p:m_model_data.cloud)
            {
                Fvector v; v.sub(p,m_hands.aim_eye);
                const float t=v.dotproduct(m_hands.aim_dir);
                if (t<0.03f || t>0.6f) continue;
                Fvector off=v; off.mad(m_hands.aim_dir,-t);
                if (off.magnitude()>0.03f || off.y<-0.005f) continue;
                back=std::min(back,p.z); front_z=std::max(front_z,p.z);
                ++used;
            }
            if (used>=40 && front_z-back>=0.06f && _abs(m_hands.aim_dir.z)>0.5f)
            {
                float radius=0.f;
                for (const Fvector& p:m_model_data.cloud)
                {
                    if (p.z<back || p.z>back+0.01f) continue;
                    Fvector v; v.sub(p,m_hands.aim_eye);
                    const float t=v.dotproduct(m_hands.aim_dir);
                    Fvector off=v; off.mad(m_hands.aim_dir,-t);
                    if (off.magnitude()<=0.03f && off.y>=-0.005f) radius=std::max(radius,off.magnitude());
                }
                m_sight.window=m_hands.aim_eye;
                m_sight.window.mad(m_hands.aim_dir,(back-m_hands.aim_eye.z)/m_hands.aim_dir.z);
                m_sight.radius=clampr(radius*0.8f,0.008f,0.025f);
                front=front_z;
                m_sight.half[0]=m_sight.half[1]=m_sight.radius;
                source="scope tube round the flat-screen aiming line";
            }
        }
    }
    else { m_sight.type=SightIron; return; }
    // The lens covers the window: its own width and height (a rectangular
    // digital sight's screen is drawn as one, not as the disc of its
    // narrower side).
    for (float& half:m_sight.half) half=clampr(half,0.008f,0.06f);
    // Its shape: a scope's eyepiece glass by its own outline (a rectangle or
    // a disc or ellipse, OutlineRectangular), at its own width and height;
    // without glass, by its proportions (one side 25% longer: a rectangle).
    float shape[2];
    vr::LensShape(m_sight.half[0],m_sight.half[1],shape,m_sight.rect);
    if (rear_glass && kinds && !xr_strcmp(source,"glass meshes")) m_sight.rect=rear_rectangular;
    // A reflex sight's own reticle mesh (an EOTech's ring and dot).
    if (!scope && kinds && m_model_data.glass_reticle.size()==m_model_data.glass.size())
        for (size_t index:chosen)
        {
            const size_t mesh=shown[index];
            if (!(m_model_data.glass_kind[mesh]&4) || !m_model_data.glass_reticle[mesh].size()) continue;
            m_sight.reflex=m_model_data.glass_reticle[mesh];
            m_sight.reflex_span=(m_model_data.glass_kind[mesh]&8) ? 0.16f : 0.2f;
            m_sight.reflex_atlas=(m_model_data.glass_kind[mesh]&16)!=0;
            Msg("* [VR weapon] %s: reflex reticle %s, %.0f mrad across",section.c_str(),m_sight.reflex.c_str(),
                m_sight.reflex_span*1000.f);
            break;
        }
    m_sight.eye=m_sight.window; m_sight.eye.mad(m_sight.dir,-m_sight.rear);
    m_sight.valid=true;
    // A sight on a part that opens (GAMMA's M249 sights on its top cover):
    // its lens was drawn where the closed part had it, in the air beside
    // the opened sight.
    m_sight.part=SightPart(sight_glass);
    if (m_sight.part>=0)
        Note("sight %s rides on part %s",addon.size() ? addon.c_str() : "built in",
            m_profile.part_names[m_sight.part].c_str());
    // How far the weapon reaches along the line (the scope's camera sits
    // past it), from the nominal eye.
    float reach=front>-flt_max ? front-m_sight.eye.z : 0.f;
    for (const Fvector& point:m_model_data.cloud)
    {
        Fvector to; to.sub(point,m_sight.eye);
        const float along=to.dotproduct(m_sight.dir);
        to.mad(m_sight.dir,-along);
        if (to.magnitude()<0.05f) reach=std::max(reach,along);
    }
    m_sight.front=std::max(reach,m_sight.rear+0.15f);
    if (scope) MeasureScopeOptics(shown,chosen);
    // Its reticles load in the background now, not on the first look
    // through it (vr_scope_lens).
    vr_texture_prefetch(m_sight.reticle.c_str());
    vr_texture_prefetch(m_sight.reflex.c_str());
    if (scope) vr_texture_prefetch(m_weapon.VrScopeReticle().c_str());
    string64 power;
    if (m_sight.zoom_low>0.f)
        xr_sprintf(power,"%.1f-%.1fx (%d steps, %s focal plane)",m_sight.zoom_low,m_sight.magnification,m_sight.zoom_steps,
            m_sight.ffp ? "first" : "second");
    else xr_sprintf(power,"%.1fx",m_sight.magnification);
    Msg("* [VR weapon] %s: sight %s%s (%s), zoom %.0f, %s, glass %.1f cm wide, lens %.1f x %.1f cm%s at %.3f %.3f %.3f, from the %s",
        section.c_str(),scope ? "scope" : "collimator",m_sight_dual ? (mode==1 ? " (magnifier)" : " (dot, magnifier aside)") : "",
        addon.size() ? addon.c_str() : "built in",
        zoom,power,m_sight.radius*200.f,m_sight.half[0]*200.f,m_sight.half[1]*200.f,m_sight.rect ? " (screen)" : "",
        m_sight.window.x,m_sight.window.y,m_sight.window.z,source);
    if (!rear_glass && !part && !lens_mesh)
        Msg("* [VR weapon] %s: no sight glass or scope part found; mesh shaders: %s",section.c_str(),
            m_model_data.mesh_shaders.size() ? m_model_data.mesh_shaders.c_str() : "none");
}

bool CVrWeaponInteraction::EyeOnSight(const Fvector& eye, Fmatrix& world, Fvector& direction,
    Fvector& window, Fvector& offset, float& behind) const
{
    // Where an eye is relative to the sight's glass: how far behind it
    // along the sight, and its offset across the sight.
    if (!m_sight.valid || m_sight.type==SightIron || !Transform(world)) return false;
    Fvector local_window, local_dir;
    SightPlace(m_sight,local_window,local_dir);
    world.transform_dir(direction,local_dir);
    window=Point(world,local_window);
    Fvector to; to.sub(window,eye);
    behind=to.dotproduct(direction);
    offset.mul(direction,behind).sub(to);
    return true;
}

int CVrWeaponInteraction::SightPart(const xr_vector<Fbox>& glass) const
{
    IKinematics* model=m_visual ? m_visual->dcast_PKinematics() : nullptr;
    if (!model || glass.empty() || !m_profile.part_count) return -1;
    // The glass's own vertices: those of a part's bones inside its boxes.
    struct Inside : SEnumVerticesCallback
    {
        const xr_vector<Fbox>& boxes;
        int count=0;
        explicit Inside(const xr_vector<Fbox>& b) : boxes(b) {}
        void operator()(const Fvector& p) override
        {
            for (const Fbox& box:boxes)
                if (Fbox(box).grow(0.001f).contains(p)) { ++count; return; }
        }
    };
    int best=-1, most=2;
    for (int i=0;i<m_profile.part_count;++i)
    {
        const u16 bone=model->LL_BoneID(m_profile.part_bones[i].c_str());
        if (bone>=model->LL_BoneCount()) continue;
        Inside inside(glass);
        ForSubtree(*model,bone,[&](u16 id) { model->EnumBoneVertices(inside,id); });
        if (inside.count>most) { most=inside.count; best=i; }
    }
    return best;
}

void CVrWeaponInteraction::SightPlace(const SightInfo& sight, Fvector& window, Fvector& dir) const
{
    window=sight.window; dir=sight.dir;
    if (sight.part<0 || sight.part>=m_profile.part_count) return;
    const float value=m_parts[sight.part].value;
    if (_abs(value)<1e-5f) return;
    const Fmatrix motion=PartMotion(m_profile.parts[sight.part],value);
    motion.transform_tiny(window,sight.window);
    motion.transform_dir(dir,sight.dir);
}

void CVrWeaponInteraction::RenderSight()
{
    // Drawn into each eye (Device holds that eye's camera).
    if (!vr::GameplayActive()) return;
    Fmatrix world; Fvector direction, window, offset; float behind=0.f;
    const Fvector& eye=Device.vCameraPosition;
    // A collimator works from any distance behind its glass: a sight on the
    // handguard or barrel (a tactical one) is easily 0.6 m or more from the
    // eye at arm's length, where its dot was not drawn. A scope's image is
    // too small to use that far back.
    // A scope's eyepiece is drawn from as far too: without its view (the
    // head off its axis, or too far back for the view), as dark glass, as a
    // real scope looks from there; it was left see-through.
    const float reach=2.f;
    // The weapon's other scopes, not the one the head is on (a G36's scope
    // under the dot it is aiming through): their glass meshes are left out
    // of the VR picture like every sight's, so each eyepiece is drawn as
    // dark glass, as an unused scope looks; it was seen through into the
    // tube. One per sight; a magnifier's dot-alone mode has no eyepiece.
    if (m_sight_options.size()>1 && Transform(world))
        for (const SightInfo& other:m_sight_options)
        {
            if (!other.valid || other.type!=SightScope || other.group==m_sight_group) continue;
            Fvector local_window, local_dir;
            SightPlace(other,local_window,local_dir);
            Fvector along; world.transform_dir(along,local_dir);
            const Fvector glass=Point(world,local_window);
            const float back=Fvector().sub(glass,eye).dotproduct(along);
            if (back<0.015f || back>reach) continue;
            Fvector across, upward;
            across.crossproduct(world.j,along).normalize_safe();
            upward.crossproduct(along,across);
            vr::DrawScopeLens(glass,Fvector().mul(across,other.half[0]),Fvector().mul(upward,other.half[1]),0.f,
                other.rect);
        }
    if (!EyeOnSight(eye,world,direction,window,offset,behind) || behind>reach) return;
    if (m_sight.type==SightCollimator && Device.vCameraDirection.dotproduct(direction)<0.8f) return;
    Fvector right, up;
    right.crossproduct(world.j,direction).normalize_safe();
    up.crossproduct(direction,right);
    const float lateral=offset.magnitude();
    if (m_sight.type==SightCollimator)
    {
        // A collimator's dot is focused at infinity along the sight: from
        // anywhere behind the glass it is seen in that same direction, so
        // it stays on the target as the head moves, and only by an eye
        // whose view along the sight passes through the glass. Drawn 10 m
        // out over the scene (the glass is in front of everything else).
        // Anywhere behind the weapon's front: the glass position along the
        // sight does not change what a collimator shows. The window gets
        // 4 mm of slack for tracking and the headset's eye position.
        const float window_radius=std::max(m_sight.half[0],m_sight.half[1])+0.004f;
        if (lateral>window_radius || behind<m_sight.rear-m_sight.front+0.05f) return;
        const float edge=clampr((window_radius-lateral)/0.004f,0.f,1.f);
        // Its own reticle at the angle it spans, seen only through the
        // window; else the plain 4 mrad dot.
        const bool textured=m_sight.reflex.size() && m_sight.reflex_span>0.f;
        const float spread=textured ? 0.5f*m_sight.reflex_span : 0.004f;
        LPCSTR texture=textured ? m_sight.reflex.c_str() : nullptr;
        // Drawn where this eye's view along the sight crosses the glass,
        // at the same 4 mrad size, and depth tested there: the frame or a
        // hand in front of the glass hides it (the glass meshes themselves
        // are left out of the VR picture). An eye at or past the glass
        // sees it 10 m out over everything.
        if (behind>0.035f)
        {
            Fvector dot=eye; dot.mad(direction,behind-0.002f);
            const float half=spread*(behind-0.002f);
            // The window in the quad's own coordinates (x right, y down,
            // -1..1), clipping a textured reticle to the glass: its own size
            // and outline (an ellipse given as a negative width). With 4 mm
            // spare and a squarish outline it spread over a small round
            // window's frame (a 1P63's).
            const float clip[4]={-offset.dotproduct(right)/half,offset.dotproduct(up)/half,
                (m_sight.rect ? 1.f : -1.f)*m_sight.half[0]/half,m_sight.half[1]/half};
            vr::DrawReflexDot(dot,Fvector().mul(right,half),Fvector().mul(up,half),edge,true,texture,
                textured ? clip : nullptr,m_sight.reflex_atlas);
        }
        else
        {
            Fvector dot=eye; dot.mad(direction,10.f);
            vr::DrawReflexDot(dot,Fvector().mul(right,10.f*spread),Fvector().mul(up,10.f*spread),edge,false,texture,
                nullptr,m_sight.reflex_atlas);
        }
        return;
    }
    // A scope passes its image through an exit pupil behind the eyepiece:
    // on axis the image fills the lens, off axis a shadow closes in from
    // that side (gone 2.5 cm off), and right at the glass it goes dark.
    // Further back the lens simply looks smaller and, at the same
    // magnification, shows less of the scene (RequestScopeView), which is
    // the tunnel a real scope gives; a headset cannot get an eye as close
    // as a cheek weld does, so there is no extra eye-relief cut.
    if (behind<0.015f) return;
    const float brightness=clampr((behind-0.015f)/0.015f,0.f,1.f);
    // The image is drawn vr_scope_size times the glass (a headset keeps
    // the eye further back than a cheek weld would).
    const float scale=vr::ScopeLensScale();
    vr::DrawScopeLens(window,Fvector().mul(right,m_sight.half[0]*scale),Fvector().mul(up,m_sight.half[1]*scale),
        brightness,m_sight.rect);
}

void CVrWeaponInteraction::RequestScopeView() const
{
    // Ask the stereo renderer for the magnified view while the head is
    // behind the eyepiece and looking along the sight: from just past the
    // weapon, as wide as the lens appears from the eye divided by the
    // magnification (vr_scope_zoom scales the game's flat-screen zoom).
    if (m_sight.type!=SightScope) return;
    Fmatrix head_world;
    if (!vr::HeadTransform(head_world)) return;
    const Fvector head=head_world.c, looking=head_world.k;
    Fmatrix world; Fvector direction, window, offset; float behind=0.f;
    if (!EyeOnSight(head,world,direction,window,offset,behind)) return;
    if (behind<=0.f || behind>0.4f || offset.magnitude()>0.07f || looking.dotproduct(direction)<0.8f)
    {
        // Why not, when the head is near the scope (every 3 s at most).
        if (head.distance_to(window)<0.5f && Device.dwTimeGlobal-m_scope_refused_time>3000)
        {
            m_scope_refused_time=Device.dwTimeGlobal;
            Msg("* [VR weapon] %s: no scope view: head %.0f cm behind the eyepiece (0-40), %.1f cm off the line (<7), looking %.2f along it (>0.80)",
                m_weapon.cNameSect().c_str(),behind*100.f,offset.magnitude()*100.f,looking.dotproduct(direction));
        }
        return;
    }
    // The lens as drawn (RenderSight) and how it shows the picture: a
    // digital sight's display (its glass a rectangle, or a 3DSS screen
    // reticle) on its surface; an optical scope's image and reticle at
    // infinity, in a field of a fixed angle (its eyepiece at its eye relief,
    // vr::ScopeFieldTan), seen through its exit pupil (vr_scope_lens traces
    // each eye's rays to it). Nothing in it depends on where the head is: the
    // head only decides how much of the field it sees. Sized from the head's
    // distance, the reticle grew and shrank as the head moved.
    const float half_width=m_sight.half[0]*vr::ScopeLensScale(), half_height=m_sight.half[1]*vr::ScopeLensScale();
    const bool screen=m_sight.rect || (m_sight.reticle.size() &&
        (m_sight.reticle_type==vr::ReticleScreen || m_sight.reticle_type==vr::ReticleFlatScreen));
    const float field=vr::ScopeFieldTan(half_width,half_height,screen);
    // A variable scope at its ring's power (ScopePower).
    const float magnification=std::max(ScopePower()*vr::ScopeZoomScale(),1.f);
    const float highest=std::max(m_sight.magnification*vr::ScopeZoomScale(),1.f);
    Fmatrix camera; camera.identity();
    camera.k=direction;
    camera.i.crossproduct(world.j,direction).normalize_safe();
    camera.j.crossproduct(direction,camera.i);
    camera.c=window; camera.c.mad(direction,m_sight.front-m_sight.rear+0.03f);
    // The scope's own reticle and image: a 3D shader scope's eyepiece
    // (MeasureScopeOptics), else the flat-screen scope texture, through the
    // flat-screen scope's night-vision effector when it has one.
    vr::ScopeOptics optics;
    shared_str flat;
    SPPInfo post, eyes;
    bool has_post=false;
    if (m_sight.magnifier && m_sight.reflex.size())
    {
        // The red dot's reticle through the magnifier (MeasureScopeOptics).
        optics.reticle=m_sight.reflex.c_str();
        optics.source=vr::ReticleSource::Reflex;
        optics.atlas=m_sight.reflex_atlas;
        for (int i=0;i<3;++i) optics.lens_color[i]=m_sight.lens_color[i];
        optics.image=m_sight.image;
        ReleaseScopePost();
    }
    else if (m_sight.reticle.size())
    {
        optics.reticle=m_sight.reticle.c_str();
        optics.source=vr::ReticleSource::Mesh;
        optics.reticle_size=m_sight.reticle_size;
        optics.reticle_type=m_sight.reticle_type;
        for (int i=0;i<3;++i) optics.lens_color[i]=m_sight.lens_color[i];
        optics.image=m_sight.image;
        ReleaseScopePost();
    }
    else
    {
        Frect part;
        flat=m_weapon.VrScopeReticle(&part,&optics.reticle_shape);
        if (flat.size())
        {
            optics.reticle=flat.c_str();
            optics.source=vr::ReticleSource::Flat;
            optics.part=part.width()>0.f && part.height()>0.f;
            optics.rect[0]=part.x1; optics.rect[1]=part.y1; optics.rect[2]=part.x2; optics.rect[3]=part.y2;
        }
        // Its effector runs with its flat-screen texture, as on the desktop.
        has_post=flat.size() && ScopePostProcess(post,eyes);
        if (!flat.size()) ReleaseScopePost();
    }
    // The reticle at the angle it has on the desktop, as the part of its
    // texture's height across the field (both as half-angle tangents):
    // - a 3DSS eyepiece's projected at infinity, size / (10 x attach_scale)
    //   radians as the eye sees it (vr::S3dsReticleSpan), at every power in
    //   the second focal plane, growing with the power in the first (a 3DSS
    //   screen's fills its screen instead);
    // - a flat-screen texture spans the sight's zoomed field at its highest
    //   power, and keeps that size in the field at every power.
    const float field_true=field/highest;
    // - a red dot's reticle through a magnifier spans its own angle of the
    //   scene, so the power it is seen at (the view's) makes it larger.
    if (optics.source==vr::ReticleSource::Reflex)
        optics.reticle_crop=vr::MagnifiedReflexCrop(field,magnification,m_sight.reflex_span);
    else if (optics.source==vr::ReticleSource::Mesh)
    {
        const float span=deg2rad(vr::S3dsReticleSpan(m_sight.reticle_size,m_sight.attach_scale,m_sight.ffp ?
            vr::S3dsFfpGrowth(ScopePower(),m_sight.zoom_low>0.f ? m_sight.zoom_low : m_sight.magnification) : 1.f));
        optics.reticle_crop=field/std::max(tanf(0.5f*span),1e-4f);
    }
    else optics.reticle_crop=field_true/std::max(tanf(deg2rad(0.5f*m_sight.lens_fov)),1e-4f);
    vr::LensShape(m_sight.half[0],m_sight.half[1],optics.lens_shape,optics.rect_lens);
    optics.rect_lens=m_sight.rect;
    optics.screen=screen;
    optics.field_tan=field;
    optics.eye_relief=vr::scope_eye_relief;
    vr::ExitPupil(magnification,optics.pupil);
    // Which sight this is, for the lens to show only a view rendered for it
    // (vr::ScopeViewLive): the weapon, the sight on it and its mode, and what
    // it is (a scope swapped onto the same mount has another reticle, dot or
    // power).
    {
        u32 id=2166136261u;
        const auto mix=[&id](u64 value) { for (int i=0;i<8;++i) { id=(id^u32(value&0xff))*16777619u; value>>=8; } };
        mix(m_weapon.ID()); mix(u64(m_sight.group)); mix(u64(m_sight.mode));
        mix(u64(reinterpret_cast<uintptr_t>(m_sight.reticle.c_str())));
        mix(u64(reinterpret_cast<uintptr_t>(m_sight.reflex.c_str())));
        mix(u64(reinterpret_cast<uintptr_t>(flat.c_str())));
        u32 power; std::memcpy(&power,&m_sight.magnification,sizeof(power)); mix(power);
        optics.sight=id;
    }
    // The view: the field at the power; the lens' detail for the field's
    // angle as the eye sees it.
    const float view_fov=vr::ScopeViewFov(field,magnification);
    const float seen=rad2deg(2.f*atanf(field));
    // What the lens shows, once per change.
    string512 shown;
    xr_sprintf(shown,"reticle %s%s%s, image %s%s%s",vr::ReticleSourceName(optics.source),
        optics.reticle ? " " : "",optics.reticle ? optics.reticle : "",vr::ScopeImageName(optics.image),
        has_post ? ", night-vision effector " : "",has_post ? m_scope_post_section.c_str() : "");
    if (!m_scope_optics_logged.size() || xr_strcmp(m_scope_optics_logged,shown))
    {
        m_scope_optics_logged=shown;
        Msg("* [VR weapon] %s: scope optics: %s",m_weapon.cNameSect().c_str(),shown);
    }
    vr::SetScopeView(camera,view_fov,seen,&optics,has_post ? &post : nullptr,has_post ? &eyes : nullptr);
}

void CVrWeaponInteraction::SyncZoomRing() const
{
    if (m_sight.zoom_low<=0.f) return;
    if (m_zoom_t>=0.f && m_zoom_for==m_weapon.cNameSect() && m_zoom_low_for==m_sight.zoom_low) return;
    m_zoom_for=m_weapon.cNameSect();
    m_zoom_low_for=m_sight.zoom_low;
    // From the weapon's own zoom: the desktop's last, else its lowest power
    // (where the desktop starts a variable scope).
    const float base=m_weapon.GetScopeZoomFactor(), current=m_weapon.GetZoomFactor();
    const float power=base>0.f && current>=base*0.99f ? m_sight.magnification*base/current : m_sight.zoom_low;
    m_zoom_t=vr::ZoomFraction(power,m_sight.zoom_low,m_sight.magnification);
}
float CVrWeaponInteraction::ScopePower() const
{
    if (m_sight.zoom_low<=0.f) return m_sight.magnification;
    SyncZoomRing();
    return vr::ZoomPower(m_zoom_t,m_sight.zoom_low,m_sight.magnification);
}
float CVrWeaponInteraction::ZoomRingDistance(const Fvector& local) const
{
    if (m_sight.type!=SightScope || m_sight.zoom_low<=0.f) return FLT_MAX;
    // A real scope's power ring sits just ahead of its eyepiece: its surface
    // from 1 cm behind the eyepiece glass to 10 cm ahead of it.
    Fvector to; to.sub(local,m_sight.window);
    const float along=to.dotproduct(m_sight.dir);
    Fvector across; across.mad(to,m_sight.dir,-along);
    const float tube=std::max(m_sight.half[0],m_sight.half[1])*1.2f;
    const float outside=along<-0.01f ? -0.01f-along : (along>0.1f ? along-0.1f : 0.f);
    const float radial=std::max(0.f,across.magnitude()-tube);
    return _sqrt(radial*radial+outside*outside);
}
void CVrWeaponInteraction::StartZoomRing(const Handling& h)
{
    if (m_sight.type!=SightScope || m_sight.zoom_low<=0.f || !h.support_valid) return;
    SyncZoomRing();
    // The ring turns with the hand about the scope: followed by the hand's
    // axis most square to the scope's, in the weapon's frame (turning the
    // weapon itself turns no ring).
    Fmatrix inverse; inverse.invert(h.world);
    const Fvector* axes[3]={&h.support_hand.i,&h.support_hand.j,&h.support_hand.k};
    float best=2.f;
    for (int a=0;a<3;++a)
    {
        Fvector local; inverse.transform_dir(local,*axes[a]); local.normalize_safe();
        const float along=_abs(local.dotproduct(m_sight.dir));
        if (along<best) { best=along; m_zoom_axis=a; m_zoom_from=local; }
    }
    m_zoom_turning=true;
    m_zoom_detent=vr::ZoomDetent(m_zoom_t,m_sight.zoom_steps);
    // The hand stays where it took the ring, its palm just off the tube
    // (it drifted with the controller, and there was no telling whether it
    // held the ring).
    {
        Fvector to; to.sub(Local(h.world,h.support_hand.c),m_sight.window);
        const float along=clampr(to.dotproduct(m_sight.dir),-0.01f,0.1f);
        Fvector across; across.mad(to,m_sight.dir,-to.dotproduct(m_sight.dir));
        const float tube=std::max(m_sight.half[0],m_sight.half[1])*1.2f;
        const float distance=across.magnitude();
        if (distance<1e-4f) across.set(0.f,1.f,0.f); else across.div(distance);
        m_zoom_hand_local.mad(m_sight.window,m_sight.dir,along).mad(across,clampr(distance,tube+0.015f,tube+0.04f));
        m_zoom_hand_t=m_zoom_t;
    }
    // The hand is on the scope, off the fore-end.
    m_supporting=m_support_cup=false;
    vr::HandHaptic(HandOf(Role::Support),0.1f);
    m_fire_mode_feedback.ShowPower(ScopePower(),Device.dwTimeGlobal);
    if (vr::ContactDebug()>0)
        Note("scope ring taken at %.1fx (%.1f-%.1fx)",ScopePower(),m_sight.zoom_low,m_sight.magnification);
}
void CVrWeaponInteraction::TurnZoomRing(const Handling& h)
{
    if (!m_zoom_turning) return;
    // Let go: the trigger released, the sight changed, the hand on another task.
    if (!h.support_valid || !h.mag_trigger || m_sight.type!=SightScope || m_sight.zoom_low<=0.f ||
        m_mechanism.held>=0 || m_racking)
    {
        m_zoom_turning=false;
        return;
    }
    Fmatrix inverse; inverse.invert(h.world);
    const Fvector* axes[3]={&h.support_hand.i,&h.support_hand.j,&h.support_hand.k};
    Fvector now; inverse.transform_dir(now,*axes[m_zoom_axis]); now.normalize_safe();
    const float axis[3]={m_sight.dir.x,m_sight.dir.y,m_sight.dir.z};
    const float from[3]={m_zoom_from.x,m_zoom_from.y,m_zoom_from.z}, to[3]={now.x,now.y,now.z};
    // Clockwise seen from behind raises the power.
    const float turn=vr::TurnAbout(axis,from,to);
    m_zoom_from=now;
    const float was=m_zoom_t;
    m_zoom_t=clampr(m_zoom_t+turn/vr::zoom_ring_travel,0.f,1.f);
    if (m_zoom_t==was) return;
    // Felt: a click at each of the desktop's wheel steps, a stop at either end.
    const int detent=vr::ZoomDetent(m_zoom_t,m_sight.zoom_steps);
    if (m_zoom_t<=0.f || m_zoom_t>=1.f) vr::HandHaptic(HandOf(Role::Support),0.25f);
    else if (detent!=m_zoom_detent) vr::HandHaptic(HandOf(Role::Support),0.08f);
    m_zoom_detent=detent;
    // The weapon's own zoom follows: the desktop, scripts and the next draw
    // start from it.
    const float power=ScopePower();
    const float base=m_weapon.GetScopeZoomFactor();
    if (base>0.f) m_weapon.SetZoomFactor(base*m_sight.magnification/power);
    m_fire_mode_feedback.ShowPower(power,Device.dwTimeGlobal);
}

namespace
{
// The camera's post-process as it applies it (protected in CCameraManager),
// read through a pointer to the member.
struct VrCameraPost : CCameraManager
{
    static const SPPInfo& Of(const CCameraManager& cameras) { return cameras.*(&VrCameraPost::pp_affected); }
};
}

bool CVrWeaponInteraction::ScopePostProcess(SPPInfo& post, SPPInfo& eyes) const
{
    // A flat-screen scope with scope_nightvision (GAMMA: scope_nightvision_1gen
    // .. 3gen, scope_contrast) gets that effector while zoomed, over the
    // whole screen (CWeapon::UpdateCL: only with its scope texture showing;
    // the caller checks that it has one).
    // VR never zooms the game's camera: the effector runs here, privately,
    // and colours the scope's view alone, mixed with the camera's own as
    // the camera mixes effectors (CCameraManager::UpdatePPEffectors).
    LPCSTR section=m_weapon.GetZoomPostprocess();
    CActor* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!section || !*section || !actor || !pSettings->section_exist(section) ||
        !pSettings->line_exist(section,"pp_eff_name"))
    {
        ReleaseScopePost();
        return false;
    }
    if (!m_scope_post || !m_scope_post_section.size() || xr_strcmp(m_scope_post_section,section))
    {
        ReleaseScopePost();
        m_scope_post=xr_new<CPostprocessAnimator>();
        m_scope_post->SetCyclic(READ_IF_EXISTS(pSettings,r_bool,section,"pp_eff_cyclic",true));
        m_scope_post->bOverlap=READ_IF_EXISTS(pSettings,r_bool,section,"pp_eff_overlap",false);
        m_scope_post->Load(pSettings->r_string(section,"pp_eff_name"));
        m_scope_post_section=section;
    }
    SPPInfo own=pp_zero;
    m_scope_post->Process(own);
    eyes=VrCameraPost::Of(actor->Cameras());
    if (m_scope_post->bOverlap)
    {
        post=eyes;
        post.add(own);
        post.sub(pp_identity);
        post.normalize();
    }
    else post=own;
    if (!positive(post.noise.grain)) post.noise.grain=pp_identity.noise.grain;
    return true;
}

void CVrWeaponInteraction::ReleaseScopePost() const
{
    xr_delete(m_scope_post);
    m_scope_post_section=nullptr;
}

void CVrWeaponInteraction::MeasureScopeOptics(const xr_vector<size_t>& shown, const xr_vector<size_t>& chosen)
{
    // A 3D shader scope (GAMMA's 3DSS) draws its reticle and its image on
    // its eyepiece mesh (models\scope_reticle), which VR leaves out of the
    // picture. The mesh's texture is the reticle; its s3ds_* keys, read
    // where z_3d_scopes.script reads them, give the reticle's size and
    // processor, the image (night vision, thermal) and the lens' colour.
    if (m_model_data.glass_reticle.size()!=m_model_data.glass.size()) return;
    const Fbox* rear=nullptr;
    for (size_t index:chosen)
    {
        if (index>=shown.size()) continue;
        const size_t mesh=shown[index];
        if (mesh>=m_model_data.glass.size() || !m_model_data.glass_reticle[mesh].size()) continue;
        if (mesh<m_model_data.glass_kind.size() && (m_model_data.glass_kind[mesh]&4)) continue;
        const Fbox& box=m_model_data.glass[mesh];
        if (!rear || box.min.z<rear->min.z) { rear=&box; m_sight.reticle=m_model_data.glass_reticle[mesh]; }
    }
    if (!m_sight.reticle.size()) return;
    // A magnifier behind a red dot (GAMMA's EOTech with its G33): 3DSS gives
    // its eyepiece the blank texture, and on the desktop the dot's reticle is
    // seen magnified through it with the screen. VR's view is rendered
    // without the weapon, so the lens showed no reticle at all: the dot's
    // own reticle is drawn in it (RequestScopeView).
    if (vr::BlankReticle(m_sight.reticle.c_str()) && m_model_data.glass_kind.size()==m_model_data.glass.size())
        for (size_t index:chosen)
        {
            if (index>=shown.size()) continue;
            const size_t mesh=shown[index];
            if (mesh>=m_model_data.glass.size() || !(m_model_data.glass_kind[mesh]&4) ||
                !m_model_data.glass_reticle[mesh].size()) continue;
            m_sight.reflex=m_model_data.glass_reticle[mesh];
            m_sight.reflex_span=(m_model_data.glass_kind[mesh]&8) ? 0.16f : 0.2f;
            m_sight.reflex_atlas=(m_model_data.glass_kind[mesh]&16)!=0;
            m_sight.magnifier=true;
            Msg("* [VR weapon] %s: magnifier: the red dot's reticle %s (%.0f mrad) is seen through it",
                m_weapon.cNameSect().c_str(),m_sight.reflex.c_str(),m_sight.reflex_span*1000.f);
            break;
        }
    const shared_str section=m_weapon.cNameSect();
    // The last installed upgrade (the script keeps only its values), the
    // weapon (not with modular attachments), its sight, then the defaults.
    shared_str upgrade;
    for (const shared_str& item:m_weapon.get_upgrades()) upgrade=item;
    const bool modular=READ_IF_EXISTS(pSettings,r_bool,section,"modular_attachments",false);
    string128 sight="";
    if (modular)
    {
        if (m_weapon.IsScopeAttached()) xr_strcpy(sight,m_weapon.GetScopeName().c_str());
    }
    else
        vr::S3dsSightSection(section.c_str(),READ_IF_EXISTS(pSettings,r_string,section,"parent_section",nullptr),
            sight,sizeof(sight));
    const char* layers[4]={upgrade.c_str(),modular ? nullptr : section.c_str(),sight,"s3ds_defaults"};
    const auto has=[](const char* name, const char* key)
    { return pSettings->section_exist(name) && pSettings->line_exist(name,key); };
    const auto value=[&](const char* key) -> LPCSTR
    {
        const int at=vr::S3dsLayer(key,layers,4,has);
        return at<0 ? nullptr : pSettings->r_string(layers[at],key);
    };
    // 3DSS's own default size is 4 (s3ds_defaults).
    m_sight.reticle_size=4.f;
    if (LPCSTR size=value("s3ds_reticle_size")) m_sight.reticle_size=std::max(0.1f,float(atof(size)));
    if (LPCSTR type=value("s3ds_reticle_type")) m_sight.reticle_type=atoi(type);
    if (LPCSTR image=value("s3ds_image_type")) m_sight.image=vr::ScopeImageFromType(atoi(image));
    if (LPCSTR ffp=value("s3ds_ffp")) m_sight.ffp=atof(ffp)>0.5;
    // As z_3d_scopes.script reads it (MAS_SCALE).
    m_sight.attach_scale=std::max(0.05f,READ_IF_EXISTS(pSettings,r_float,m_weapon.HudSection(),"attach_scale",1.f));
    if (LPCSTR color=value("s3ds_lens_color"))
    {
        float rgb[3];
        if (pSettings->line_exist("s3ds_colors",color) && vr::ParseColor3(pSettings->r_string("s3ds_colors",color),rgb))
            for (int i=0;i<3;++i) m_sight.lens_color[i]=rgb[i];
    }
    Msg("* [VR weapon] %s: 3D scope eyepiece: reticle %s, size %.2f, type %d, image %s, lens colour %.2f %.2f %.2f",
        section.c_str(),m_sight.reticle.c_str(),m_sight.reticle_size,m_sight.reticle_type,
        vr::ScopeImageName(m_sight.image),m_sight.lens_color[0],m_sight.lens_color[1],m_sight.lens_color[2]);
}

bool CVrWeaponInteraction::MagazineInHand(Fmatrix& root) const
{
    // The magazine the support hand has: guided on the well, or held.
    Fmatrix world;
    if (!m_profile.detachable || !Transform(world)) return false;
    if (m_mechanism.held>=0)
    {
        root=SolvedMagazine(world);
        return true;
    }
    return false;
}

bool CVrWeaponInteraction::AuthoredBones(int side, VrHandBones& bones) const
{
    // Right-handed holds only: a pose cannot be mirrored bone for bone.
    Fmatrix world;
    // Carried by the support hand alone after the weapon hand let go: that
    // hand as it held the fore-end (it was drawn open at the controller,
    // under the stock, and jumped back when the weapon hand took the grip).
    if (m_carried && m_carry_authored && side==HandOf(Role::Weapon))
    {
        if (!vr::AnimatedGrip() || !Mode() || !Transform(world) || m_hands.hands_local.empty()) return false;
        Fmatrix hand=m_hands.hand_in_item[0];
        hand.c.add(m_carry_slide);
        bones.visual=m_hands.visual;
        bones.hand.mul_43(world,hand);
        bones.locals=&m_hands.hands_local;
        return true;
    }
    if (!vr::AnimatedGrip() || !Mode() || m_hand!=Side::Right || m_carried || !Transform(world) || m_model_data.cloud.empty())
        return false;
    if (m_hands.hands_local.empty()) return false;
    // An animated hand far from the grip is drawn by the arm IK instead.
    if (!m_hands.palm_trusted) return false;
    bones.visual=m_hands.visual;
    if (side)
    {
        if (!m_hands.authored[1].valid) return false;
        bones.hand.mul_43(world,m_hands.hand_in_item[1]);
        bones.locals=&m_hands.hands_local;
        return true;
    }
    // The left hand holds a magazine as the reload does, or the weapon as
    // the idle does.
    // Not a magazine taken out of the weapon: the hand holds it where it
    // closed on it, and the animation's hold would jump 10-20 cm off it.
    Fmatrix root;
    if (!m_hands.maghand_local.empty() && !m_mag_grabbed && MagazineInHand(root))
    {
        bones.hand.mul_43(root,m_hands.maghand_in_root);
        bones.locals=&m_hands.maghand_local;
        return true;
    }
    if (!m_supporting || m_launcher_held || (m_support_free && !m_support_cup) || !m_hands.authored[0].valid) return false;
    // The authored hand is on the fore-end: with the barrels open, only a
    // hand that holds them is drawn there, riding the hinge.
    if (BarrelsOpen() && !m_support_barrels) return false;
    if (BarrelsOpen())
    {
        Fmatrix moved, barrels;
        HingeWorld(world,moved);
        barrels.mul_43(moved,world);
        bones.hand.mul_43(barrels,m_hands.hand_in_item[0]);
    }
    else
    {
        // Where the real hand closed on the fore-end, not only where the
        // idle holds it: held further forward, the arm was stretched to the
        // animation's place.
        Fmatrix hand=m_hands.hand_in_item[0];
        const Fvector slide=SupportSlide();
        hand.c.add(slide);
        if (m_support_raised) hand.c.y+=m_support_raised_y;
        bones.hand.mul_43(world,hand);
        bones.slid=slide.square_magnitude()>EPS_S;
    }
    if (m_pumping) bones.hand.c.mad(world.k,-m_pump);
    bones.locals=&m_hands.hands_local;
    return true;
}

bool CVrWeaponInteraction::AuthoredHand(int side, VrHandPose& pose) const
{
    // Only measured weapons are drawn with the first-person model the
    // animation was made for; NPC world models use a different mesh.
    Fmatrix world;
    const bool weapon_hand=side==vr::Index(m_hand);
    // Carried by a hold of its own: drawn as that hand holds it.
    if (weapon_hand && m_carried && m_carry_free) return false;
    if (!vr::AnimatedGrip() || !Mode() || (!weapon_hand && (!m_supporting || m_launcher_held || (m_support_free && !m_support_cup))) || !Transform(world) ||
        m_model_data.cloud.empty()) return false;
    if (!m_hands.palm_trusted) return false;
    if (!weapon_hand && m_pumping) world.c.mad(world.k,-m_pump);
    // The fore-end hand rides the hinged barrels; one on the receiver is
    // not drawn on them.
    if (!weapon_hand && BarrelsOpen())
    {
        if (!m_support_barrels) return false;
        Fmatrix moved, barrels;
        HingeWorld(world,moved);
        barrels.mul_43(moved,world);
        world=barrels;
    }
    // A weapon passed to the support hand stays held the way that hand held it.
    const int source=weapon_hand && !m_carried ? 1 : 0;
    const AuthoredHandRef& ref=m_hands.authored[source];
    if (!ref.valid) return false;
    const bool mirror=side!=source;
    const auto direction=[&](Fvector v) { if (mirror) v.x=-v.x; world.transform_dir(v); return v; };
    Fvector knuckles=mirror ? AcrossBore(ref.knuckles) : ref.knuckles;
    pose.visual=m_hands.visual;
    if (!weapon_hand && !BarrelsOpen())
    {
        const Fvector slide=SupportSlide();
        knuckles.add(slide);
        if (m_support_raised) knuckles.y+=m_support_raised_y;
        pose.slid=slide.square_magnitude()>EPS_S;
    }
    pose.knuckles=Point(world,knuckles);
    pose.basis[0]=direction(ref.basis[0]);
    pose.basis[1]=direction(ref.basis[1]);
    pose.basis[2].crossproduct(pose.basis[0],pose.basis[1]);
    for (int f=0;f<3;++f)
        for (int j=0;j<3;++j) pose.finger[f][j]=direction(ref.finger[f][j]);
    return true;
}

bool CVrWeaponInteraction::RearSupport() const
{
    if (!vr::AnimatedGrip() || m_model_data.cloud.empty()) return false;
    if (!m_hands.authored[0].valid || !m_hands.authored[1].valid) return false;
    return m_hands.authored[0].palm.z<m_hands.authored[1].palm.z-0.08f;
}
float CVrWeaponInteraction::SupportAlong(const Fvector& grip, const Fvector& muzzle,
    const Fvector& support)
{
    Fvector axis; axis.sub(muzzle,grip);
    if (axis.square_magnitude()<0.15f*0.15f) return 0.f;
    axis.normalize();
    return Fvector().sub(support,grip).dotproduct(axis);
}
int CVrWeaponInteraction::SupportNear(const Fvector& grip, const Fvector& muzzle,
    const Fvector& forward, const Fvector& support) const
{
    // Any weapon can be held in two hands, with no per-weapon data: the
    // support hand closing at the grip cups the weapon hand (2); anywhere on
    // the barrel line ahead of it, it takes the fore-end (1).
    Fvector axis; axis.sub(muzzle,grip);
    float length=axis.magnitude();
    if (length<0.15f) { axis=forward; length=0.6f; }
    else axis.div(length);
    Fvector to; to.sub(support,grip);
    const float along=to.dotproduct(axis);
    // A long gun held at or ahead of its grip (the magazine well, a compact
    // SMG's magazine just ahead of the trigger guard) is held two-handed and
    // steered by both; within 12 cm (and under 4 cm ahead, a Kiparis's) that
    // was taken for a cup and the gun stayed one-handed. A handgun, or a hand
    // behind a long gun's grip, cups it.
    const bool handgun=Handgun(), rear=RearSupport();
    // A weapon held from behind (below) is held there 8 cm or more behind its
    // grip, not cupped: an RPG-7's rear hold 10 cm back was taken for a cup,
    // and the support hand no longer steered it.
    if (support.distance_to(grip)<0.12f && (handgun || along<0.f) && !(rear && along<=-0.08f)) return 2;
    // On the barrel line, within 12 cm of it: a long gun's from its grip, a
    // handgun's from 10 cm ahead of it, to 5 cm past the muzzle. A weapon
    // held from behind (an RPG-7's rear grip) takes the support hand 8 to
    // 50 cm behind the weapon hand instead of ahead of it.
    const bool on_line=rear ? along<=-0.08f && along>=-0.5f :
        along>=(handgun ? 0.1f : 0.f) && along<=length+0.05f;
    if (!on_line) return 0;
    to.mad(axis,-along);
    return to.magnitude()<0.12f ? 1 : 0;
}
void CVrWeaponInteraction::HingePose(Fmatrix& hinge) const
{
    hinge.identity();
    if (!m_profile.break_action || m_break_angle<=0.f) return;
    // Barrels drop about the hinge's lateral (+X) axis: +angle turns +Z to -Y.
    Fvector axis; axis.set(1.f,0.f,0.f);
    hinge.rotation(axis,m_break_angle);
    Fvector moved; hinge.transform_dir(moved,m_profile.hinge_point);
    hinge.c.sub(m_profile.hinge_point,moved);
}
void CVrWeaponInteraction::HingeWorld(const Fmatrix& world, Fmatrix& moved) const
{
    Fmatrix hinge, inverse, local;
    HingePose(hinge);
    inverse.invert(world);
    local.mul_43(hinge,inverse);
    moved.mul_43(world,local);
}
void CVrWeaponInteraction::SetBreakOpen(bool open, const Fmatrix& world, Role by)
{
    m_break_open=open;
    m_break_time=Device.dwTimeGlobal;
    if (open)
    {
        m_lever_armed=false;
        // Opened, the barrels free a misfired shell, as a rack does a
        // magazine weapon's (VR-24): a full gun could not be cleared.
        m_weapon.bMisfire=m_weapon.bClearJamOnly=false;
        m_weapon.FireEnd();
    }
    else
    {
        m_break_state=unsigned(m_weapon.m_magazine.size());
        m_break_state_set=true;
    }
    PlayHandling(open ? SoundBreakOpen : SoundBreakClose,Point(world,m_profile.hinge_point));
    vr::HandHaptic(HandOf(by),open ? 0.25f : 0.3f);
}
float CVrWeaponInteraction::HingeAngle(const Fmatrix& world, const Fvector& point) const
{
    Fmatrix inverse; inverse.invert(world);
    Fvector local; inverse.transform_tiny(local,point);
    local.sub(m_profile.hinge_point);
    return atan2f(-local.y,local.z);
}
void CVrWeaponInteraction::ResetParts()
{
    // At rest: parts closed, the belt on the tray when the weapon holds
    // rounds. Nothing of this is saved; a loaded save starts here.
    for (int i=0;i<m_profile.part_count;++i) vr::ResetPart(m_profile.parts[i],m_parts[i]);
    m_belt=vr::BeltState{};
    m_belt.seated=!m_weapon.m_magazine.empty();
    m_parts_inserted=m_mechanism.inserted;
    m_parts_ready=true;
}
vr::ReloadFacts CVrWeaponInteraction::Facts() const
{
    vr::ReloadFacts facts;
    for (int i=0;i<m_profile.part_count;++i)
    { facts.open[i]=m_parts[i].open; facts.closed[i]=m_parts[i].closed; }
    facts.belt_seated=!m_profile.belt.used || m_belt.seated;
    facts.magazine_in=!m_profile.detachable || m_mechanism.inserted>=0;
    return facts;
}
bool CVrWeaponInteraction::RuleAllows(const vr::GateList& gates, LPCSTR what)
{
    int blocked=-1;
    if (vr::GatesPass(gates,Facts(),&blocked)) return true;
    if (Device.dwTimeGlobal-m_rule_logged>1000 && blocked>=0)
    {
        m_rule_logged=Device.dwTimeGlobal;
        const vr::Gate& gate=gates.gates[blocked];
        LPCSTR need=gate.kind==vr::GateBeltSeated ? "the belt on the feed tray" :
            gate.kind==vr::GateMagazineIn ? "the magazine in" : nullptr;
        string128 part;
        if (!need)
        {
            xr_sprintf(part,"the %s %s",m_profile.part_names[gate.part].c_str(),
                gate.kind==vr::GatePartOpen ? "open" : "closed");
            need=part;
        }
        Note("%s needs %s",what,need);
        vr::HandHaptic(HandOf(Role::Support),0.05f);
    }
    return false;
}
template<class F> void CVrWeaponInteraction::ForListedBelt(IKinematics& model, F f) const
{
    // A belt of rounds each hung from the box (a GAMMA PKM's), not a chain:
    // its loose end is every round from the free one to the tray, each with
    // what hangs from it. A chained belt's is the free link's subtree.
    const xr_vector<u16>& links=m_profile.belt_chain_ids;
    const u16 count=model.LL_BoneCount();
    const u16 free=BoneNamed(model,m_profile.belt_free_bone);
    if (!m_profile.belt.used || links.size()<2 || free>=count || m_profile.belt_link_of.size()!=count) return;
    if (links[1]>=count || model.LL_GetData(links[1]).GetParentID()==links[0]) return;
    const s16 from=m_profile.belt_link_of[free];
    if (from<0) return;
    for (size_t n=size_t(from);n<links.size();++n)
        if (links[n]<count) f(links[n]);
}
bool CVrWeaponInteraction::BeltFeeds() const
{
    // A belt laid on the tray and let go; a belt in its box (no tray to lay
    // it on) while the box is in.
    if (m_profile.belt_chain_ids.size()<2) return false;
    if (m_profile.belt.used) return m_belt.seated && m_belt.hand<0;
    return m_mechanism.inserted>=0 && !m_inserting;
}
bool CVrWeaponInteraction::BeltHidden() const
{
    // The loose end hangs out of sight in the box until it is laid on the
    // tray or carried there.
    return m_profile.belt.used && m_profile.belt_free_bone.size() && !m_belt.seated && m_belt.hand<0;
}
bool CVrWeaponInteraction::UpdateParts(const Fmatrix& world, bool support_valid, const Fmatrix& support_hand,
    bool grip, bool grip_edge, float rack_distance)
{
    if (!m_profile.part_count && !m_profile.belt.used) return false;
    const int hand=HandOf(Role::Support);
    Fmatrix inverse; inverse.invert(world);
    Fvector local; inverse.transform_tiny(local,support_hand.c);
    vr::PartInput in;
    in.tracked=support_valid; in.grip=grip;
    // A hand holding a magazine or racking takes nothing. One steadying the
    // weapon does: on a PKM its fore-end hold reaches back over the
    // receiver, and a pull there on the cover did nothing.
    in.grip_edge=grip_edge && m_mechanism.held<0 && !m_racking && !m_shell_held;
    in.hand={local.x,local.y,local.z};
    in.dt=clampr(Device.fTimeDelta,0.f,0.1f);
    // Of the parts in reach, a part the reload needs (a cover gating the
    // magazine) before one it does not, then the nearest: a PKM's
    // ejection-port cover took every pull from its top cover.
    int nearest=-1;
    if (in.grip_edge)
    {
        const auto gating=[&](int part)
        {
            for (const vr::GateList* list:{&m_profile.rules.magazine,&m_profile.rules.belt,
                &m_profile.rules.fire,&m_profile.rules.chamber})
                for (int g=0;g<list->count;++g)
                    if (list->gates[g].part==part &&
                        (list->gates[g].kind==vr::GatePartOpen || list->gates[g].kind==vr::GatePartClosed)) return true;
            return false;
        };
        float best=FLT_MAX;
        bool best_gates=false;
        for (int i=0;i<m_profile.part_count;++i)
        {
            if (m_parts[i].hand>=0) continue;
            const float reach=vr::PartReach(m_profile.parts[i],m_parts[i],in.hand);
            if (reach>m_profile.parts[i].grab_radius) continue;
            // The charging handle nearer the hand than this part: the pull is
            // for the handle. An RPK's top cover spans the receiver, and its
            // reach around it took every pull meant for the handle beside it.
            if (rack_distance<reach) continue;
            const bool gates=gating(i);
            if ((gates && !best_gates) || (gates==best_gates && reach<best))
            { best=reach; best_gates=gates; nearest=i; }
        }
    }
    bool holding=false;
    for (int i=0;i<m_profile.part_count;++i)
    {
        const vr::PartDef& def=m_profile.parts[i];
        vr::PartState& state=m_parts[i];
        vr::PartInput part_in=in;
        part_in.grip_edge=in.grip_edge && i==nearest;
        // The hand first, then the part settles (in that order).
        unsigned events=vr::StepPart(def,state,hand,part_in);
        events|=vr::SettlePart(def,state,in.dt);
        // Taken by a hand that held the fore-end: it leaves the fore-end.
        if (events&vr::PartGrabbed) m_supporting=m_support_cup=false;
        const vr::V3 a=vr::PartAnchor(def,state);
        const Fvector at=Point(world,Fvector().set(a.x,a.y,a.z));
        if (events&vr::PartGrabbed) vr::HandHaptic(hand,0.12f);
        if (events&vr::PartSlipped) vr::HandHaptic(hand,0.2f);
        if (events&vr::PartOpened) { PlayHandling(SoundCoverOpen,at); vr::HandHaptic(hand,0.2f); }
        if (events&vr::PartClosed) { PlayHandling(SoundCoverClose,at); vr::HandHaptic(hand,0.3f); }
        if (events&(vr::PartOpened|vr::PartClosed))
            Note("%s %s",m_profile.part_names[i].c_str(),
                events&vr::PartOpened ? "open" : "closed");
        if (state.hand==hand) { holding=true; in.grip_edge=false; }
    }
    if (m_profile.belt.used)
    {
        const bool may=vr::GatesPass(m_profile.rules.belt,Facts());
        const unsigned events=vr::StepBelt(m_profile.belt,m_belt,hand,in,may,may);
        const Fvector tray=Point(world,Fvector().set(m_profile.belt.tray.x,m_profile.belt.tray.y,m_profile.belt.tray.z));
        if (events&vr::BeltTaken) { vr::HandHaptic(hand,0.12f); m_supporting=m_support_cup=false; }
        if (events&vr::BeltDropped) vr::HandHaptic(hand,0.06f);
        if (events&vr::BeltSeated)
        {
            PlayHandling(SoundBeltIn,tray);
            vr::HandHaptic(hand,0.25f);
            Note("belt on the feed tray");
        }
        if (m_belt.hand==hand) holding=true;
    }
    return holding;
}
Fmatrix CVrWeaponInteraction::PartMotion(const vr::PartDef& def, float value)
{
    float m[3][3];
    vr::PartRotation(def,value,m);
    Fmatrix motion; motion.identity();
    motion.i.set(m[0][0],m[0][1],m[0][2]);
    motion.j.set(m[1][0],m[1][1],m[1][2]);
    motion.k.set(m[2][0],m[2][1],m[2][2]);
    const vr::V3 at=vr::PartMove(def,value,def.pivot);
    Fvector pivot; pivot.set(def.pivot.x,def.pivot.y,def.pivot.z);
    Fvector turned; motion.transform_dir(turned,pivot);
    motion.c.set(at.x,at.y,at.z).sub(turned);
    return motion;
}
bool CVrWeaponInteraction::PoseParts(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    const u16 count=model.LL_BoneCount();
    bool moved=false;
    const auto apply=[&](const vr::PartDef& def, float value, u16 bone)
    {
        MoveSubtree(model,poses,bone,PartMotion(def,value));
        moved=true;
    };
    for (int i=0;i<m_profile.part_count;++i)
    {
        if (_abs(m_parts[i].value)<1e-5f) continue;
        const u16 bone=model.LL_BoneID(m_profile.part_bones[i].c_str());
        if (bone<count) apply(m_profile.parts[i],m_parts[i].value,bone);
        // A launcher's round sits in its barrel: it rides the barrel open
        // (an M203's grenade hangs off the launcher, not the barrel, and
        // stayed at the closed breech behind an opened barrel).
        if (i==m_profile.launcher_part && m_profile.launcher_round_bone.size())
        {
            const u16 round=model.LL_BoneID(m_profile.launcher_round_bone.c_str());
            if (round<count && bone<count && round!=bone && !Descends(model,round,bone))
                apply(m_profile.parts[i],m_parts[i].value,round);
        }
    }
    // A carried belt end swings about its first link toward the hand.
    const u16 free=BoneNamed(model,m_profile.belt_free_bone);
    if (m_belt.hand>=0 && free<count && free<poses.size())
    {
        const Fvector joint=poses[free].c;
        Fvector from, to;
        from.set(m_profile.belt.tray.x,m_profile.belt.tray.y,m_profile.belt.tray.z).sub(joint);
        to.set(m_belt.carried.x,m_belt.carried.y,m_belt.carried.z).sub(joint);
        if (from.square_magnitude()>EPS_S && to.square_magnitude()>EPS_S)
        {
            from.normalize(); to.normalize();
            Fvector axis; axis.crossproduct(from,to);
            const float sine=axis.magnitude();
            if (sine>1e-4f)
            {
                vr::PartDef swing;
                swing.kind=vr::PartHinge;
                swing.pivot={joint.x,joint.y,joint.z};
                // PartRotation turns right-handed about its axis: the cross
                // product here follows the engine's left-handed rule.
                axis.div(sine);
                const float angle=atan2f(sine,from.dotproduct(to));
                swing.axis={axis.x,axis.y,axis.z};
                const vr::V3 test=vr::PartMove(swing,angle,{joint.x+from.x,joint.y+from.y,joint.z+from.z});
                Fvector reached; reached.set(test.x,test.y,test.z).sub(joint);
                const float turn=reached.dotproduct(to)>0.99f ? angle : -angle;
                // Every loose round of a belt of rounds; a chain's subtree.
                bool listed=false;
                ForListedBelt(model,[&](u16 id) { apply(swing,turn,id); listed=true; });
                if (!listed) apply(swing,turn,free);
            }
        }
    }
    return moved;
}
void CVrWeaponInteraction::MeasurePartMotion(IKinematics& model)
{
    // A hinge without an axis in the profile takes it from the weapon's own
    // reload: play anm_reload (or anm_reload_empty) on a private copy and
    // find the frame that moves the part's grab point furthest. Points of
    // the part off its pivot give the axis (each moves square to it; the
    // bone's own axes, so they are never on one line), the bone's origin the
    // pivot, and the grab point's turn the opening angle.
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    std::unique_ptr<VrClipSampler> own_clips;
    for (int i=0;i<m_profile.part_count;++i)
    {
        if (!m_profile.part_from_animation[i]) continue;
        m_profile.part_from_animation[i]=false;
        vr::PartDef& def=m_profile.parts[i];
        const u16 bone=model.LL_BoneID(m_profile.part_bones[i].c_str());
        if (bone>=count || bone>=bind.size())
        {
            // Rules naming a missing part could never pass and would stop
            // the weapon firing: without its parts, it has no rules either.
            Warn("part %s: bone %s missing; moving parts and reload rules disabled",
                m_profile.part_names[i].c_str(),m_profile.part_bones[i].c_str());
            m_profile.part_count=0;
            m_profile.rules=vr::ReloadRules{};
            m_profile.belt.used=false;
            // Nor are their bones VR's to pose (PrepareParts).
            for (auto& name:m_profile.part_bones) name=nullptr;
            m_profile.belt_free_bone=nullptr;
            break;
        }
        const Fvector grab{def.grab.x,def.grab.y,def.grab.z};
        def.pivot={bind[bone].c.x,bind[bone].c.y,bind[bone].c.z};
        // The grab point and three points along the bone's own axes, 10 cm
        // from its origin, in model space at rest.
        Fvector rest_points[4], local_points[4];
        rest_points[0]=grab;
        for (int a=0;a<3;++a)
        {
            Fvector offset{}; offset[a]=0.1f;
            bind[bone].transform_tiny(rest_points[a+1],offset);
        }
        {
            Fmatrix to_bind; to_bind.invert(bind[bone]);
            for (int n=0;n<4;++n) to_bind.transform_tiny(local_points[n],rest_points[n]);
        }
        // One sampler for every part (each made a copy of its own).
        VrClipSampler& clips=Clips(own_clips);
        float best=0.f;
        Fvector best_points[4]{};
        LPCSTR source="";
        if (clips.Bones()==count)
            for (LPCSTR key:{"anm_reload","anm_reload_empty"})
            {
                const VrSampledClip* clip=clips.Clip(key,360);
                if (!clip) continue;
                const int steps=ClipSteps(clip->length,360);
                for (int step=0;step<steps;++step)
                {
                    // Relative to the receiver: the whole gun moves in the animation.
                    Fmatrix placed=clip->At(step,bone);
                    const u16 parent=model.LL_GetData(bone).GetParentID();
                    if (parent<count)
                    {
                        Fmatrix rest; rest.mul_43(bind[parent],Fmatrix().invert(clip->At(step,parent)));
                        placed.mulA_43(rest);
                    }
                    Fvector moved[4];
                    for (int n=0;n<4;++n) placed.transform_tiny(moved[n],local_points[n]);
                    const float d=moved[0].distance_to(grab);
                    if (d>best) { best=d; for (int n=0;n<4;++n) best_points[n]=moved[n]; source=key; }
                }
                if (best>0.02f) break;
            }
        vr::V3 before[4], after[4];
        for (int n=0;n<4;++n)
        {
            before[n]={rest_points[n].x,rest_points[n].y,rest_points[n].z};
            after[n]={best_points[n].x,best_points[n].y,best_points[n].z};
        }
        const vr::V3 axis=vr::AxisFromMotion(before,after,4);
        if (best>0.02f && vr::Length(axis)>0.5f)
        {
            def.axis=axis;
            // The sign that opens it the way the animation does.
            float angle=vr::PartWrap(vr::PartCoordinate(def,after[0])-vr::PartCoordinate(def,def.grab));
            if (angle<0.f) { def.axis=(axis*-1.f); angle=-angle; }
            def.max=clampr(angle,deg2rad(20.f),deg2rad(120.f));
            def.open_at=0.8f*def.max;
            Note("part %s: hinge axis (%.2f %.2f %.2f) pivot (%.3f %.3f %.3f) open %.0f deg, from %s",
                m_profile.part_names[i].c_str(),def.axis.x,def.axis.y,def.axis.z,
                def.pivot.x,def.pivot.y,def.pivot.z,rad2deg(def.max),source);
        }
        else
            Note("part %s: no motion in the reload animation; hinge about +X at its bone, %.0f deg",
                m_profile.part_names[i].c_str(),rad2deg(def.max));
    }
}
Fvector CVrWeaponInteraction::ChamberWorld(const Fmatrix& world, int chamber) const
{
    Fmatrix hinge; HingePose(hinge);
    Fvector local; hinge.transform_tiny(local,m_profile.shell_center[chamber]);
    return Point(world,local);
}
struct CVrWeaponInteraction::HeldRound
{
    vr::TriMesh mesh;
    Fvector centre{}, half{0.01f,0.01f,0.05f};
    // Its long axis in its model (0 x, 1 y, 2 z), turned to point where the
    // hand points: an RPG-7's rocket model lies along x, and was held across
    // the fist.
    int long_axis=2;
};
bool CVrWeaponInteraction::ShellHandPose(Fmatrix& pose) const
{
    // In the closed fist, nose forward (where the hand points, for pushing
    // it into a port): its middle at the controller's handle centre, which
    // the fingers wrap (GripField closes them on its surface). Held 2 cm
    // above the handle with nothing to close on, the round floated over an
    // empty fist.
    Fmatrix grip;
    if (!vr::HandTransform(HandOf(Role::Support),false,grip) || !vr::HandTransform(HandOf(Role::Support),true,pose)) return false;
    pose.c.set(0,0,0);
    OrientRound(pose);
    Fvector centre; pose.transform_dir(centre,RoundCentre());
    pose.c.sub(grip.c,centre);
    return true;
}
void CVrWeaponInteraction::OrientRound(Fmatrix& pose) const
{
    if (!m_round || m_round->long_axis==2) return;
    const Fvector i=pose.i, j=pose.j, k=pose.k;
    if (m_round->long_axis==0) { pose.i=k; pose.j=j; pose.k.invert(i); }
    else { pose.i=i; pose.j=k; pose.k.invert(j); }
}
bool CVrWeaponInteraction::GuidedRoundPose(Fmatrix& pose) const
{
    // On its line at its place along it, pointing in; out of the hand onto
    // it (and back) as far as it is in, so it never jumps there.
    Fmatrix world;
    if (m_round_slide.in<=0.f || !Transform(world)) return false;
    Fvector axis; world.transform_dir(axis,m_round_line.axis); axis.normalize_safe();
    Fvector at; at.mad(Point(world,m_round_line.seat),axis,-(m_round_line.length-m_round_slide.along));
    if (m_round_line.launcher && HeldRoundFromModel())
    {
        // It is drawn as it sits in the launcher: the weapon's frame, moved
        // back along the bore by what is still to go.
        pose=world;
        pose.c.add(Fvector().sub(at,Point(world,RoundCentre())));
    }
    else
    {
        pose.identity();
        pose.k=axis;
        pose.j.mad(world.j,axis,-axis.dotproduct(world.j)).normalize_safe();
        pose.i.crossproduct(pose.j,pose.k);
        OrientRound(pose);
        Fvector centre; pose.transform_dir(centre,RoundCentre());
        pose.c.sub(at,centre);
    }
    const float t=m_round_slide.OnLine(m_round_line.out);
    Fmatrix hand;
    if (t>=1.f || !ShellHandPose(hand)) return true;
    Fquaternion a,b,q;
    a.set(hand); b.set(pose);
    q.slerp(a,b,t);
    Fvector middle; middle.lerp(Point(hand,RoundCentre()),at,t);
    pose.rotation(q);
    Fvector centre; pose.transform_dir(centre,RoundCentre());
    pose.c.sub(middle,centre);
    return true;
}
float CVrWeaponInteraction::RoundLength() const
{
    if (!m_round) return m_profile.cylinder ? 0.035f : 0.07f;
    return clampr(2.f*m_round->half[m_round->long_axis],0.02f,0.12f);
}
vr::RoundSlideEvent CVrWeaponInteraction::SlideRound(const Fmatrix& world, bool holding, const Fvector& held,
    float radius, float leave)
{
    const Fvector local=Local(world,held);
    const float at[3]={local.x,local.y,local.z};
    const float seat[3]={m_round_line.seat.x,m_round_line.seat.y,m_round_line.seat.z};
    const float way[3]={m_round_line.axis.x,m_round_line.axis.y,m_round_line.axis.z};
    const vr::RoundSlideEvent event=vr::StepRoundSlide(m_round_slide,at,seat,way,m_round_line.length-m_round_line.out,
        m_round_line.out,radius,leave,holding,clampr(Device.fTimeDelta,0.f,0.05f));
    if (event==vr::RoundSlideTaken) { m_slide_tick=m_round_slide.along; vr::HandHaptic(HandOf(Role::Support),0.08f); }
    if (event==vr::RoundSlideLeft) vr::HandHaptic(HandOf(Role::Support),0.04f);
    // A faint tick as it slides.
    if (m_round_slide.guided && _abs(m_round_slide.along-m_slide_tick)>=0.012f)
    { m_slide_tick=m_round_slide.along; vr::HandHaptic(HandOf(Role::Support),0.03f); }
    return event;
}
Fvector CVrWeaponInteraction::RoundCentre() const
{
    return m_round ? m_round->centre : m_profile.shell_center[1];
}
void CVrWeaponInteraction::MeasureHeldRound(IRenderVisual* visual, const shared_str& name, LPCSTR bone)
{
    if (!visual || !name.size()) return;
    xr_string key=name.c_str();
    key.append("|").append(bone ? bone : "");
    if (m_round && m_round_key==key) return;
    static xr_map<xr_string,std::shared_ptr<const HeldRound>> cache;
    m_round_key=key;
    if (auto found=cache.find(key); found!=cache.end()) { m_round=found->second; return; }
    std::vector<vr::Tri> tris;
    if (IKinematics* model=visual->dcast_PKinematics())
    {
        TriangleCollector collector(tris);
        if (bone && *bone) ForSubtree(*model,model->LL_BoneID(bone),[&](u16 id) { model->EnumBoneVertices(collector,id); });
        else for (u16 id=0;id<model->LL_BoneCount();++id) model->EnumBoneVertices(collector,id);
    }
    Fbox box; box.invalidate();
    for (const vr::Tri& t:tris) { box.modify(F(t.a)); box.modify(F(t.b)); box.modify(F(t.c)); }
    // A model without a skeleton (a static cartridge): its bounds as a box.
    if (tris.empty() && visual->getVisData().box.is_valid())
    {
        box=visual->getVisData().box;
        Fvector p[8];
        for (int n=0;n<8;++n)
            p[n].set(n&1 ? box.max.x : box.min.x,n&2 ? box.max.y : box.min.y,n&4 ? box.max.z : box.min.z);
        AddBoxFaces(tris,p);
    }
    auto round=std::make_shared<HeldRound>();
    Fvector size; size.set(0.f,0.f,0.f);
    if (!tris.empty())
    {
        box.getcenter(round->centre);
        size.sub(box.max,box.min);
        round->half.mul(size,0.5f);
        round->mesh.Build(tris,0.005f);
        // Clearly longer one way than the others: that way is its length.
        for (int axis=0;axis<2;++axis)
            if (size[axis]>1.5f*size[(axis+1)%3] && size[axis]>1.5f*size[(axis+2)%3]) round->long_axis=axis;
    }
    else round->centre=m_profile.shell_center[1];
    if (vr::ContactDebug()>0)
        Note("held round %s%s%s: %u triangles, %.0f x %.0f x %.0f mm, middle (%.3f %.3f %.3f)",name.c_str(),
            bone && *bone ? ", bone " : "",bone && *bone ? bone : "",unsigned(tris.size()),
            size.x*1000.f,size.y*1000.f,size.z*1000.f,round->centre.x,round->centre.y,round->centre.z);
    m_round=cache[key]=round;
}
void CVrWeaponInteraction::SyncChambers()
{
    const unsigned rounds=std::min(unsigned(m_weapon.m_magazine.size()),2u);
    if (!m_break_initialized)
    {
        m_break_initialized=true;
        for (unsigned c=0;c<2;++c) m_chambers[c]=c<rounds ? 1 : 0;
        return;
    }
    // A native or scripted reload filled barrels; a shot spent the last
    // live barrel. Only the count is authoritative, so saves stay ordinary.
    unsigned live=unsigned(m_chambers[0]==1)+unsigned(m_chambers[1]==1);
    for (int c=0;c<2 && live<rounds;++c) if (m_chambers[c]!=1) { m_chambers[c]=1; ++live; }
    for (int c=1;c>=0 && live>rounds;--c) if (m_chambers[c]==1) { m_chambers[c]=2; --live; }
}
void VrIgnorePlayerContacts(CPhysicsShell* shell); // VrHandBodies.cpp
void VrPassPlayerBodies(CPhysicsShell* shell); // VrHandBodies.cpp
namespace vrwi
{
// A small loose box (a case, a magazine) thrown into the world from `pose`.
CPhysicsShell* CreateBoxShell(const Fvector& center, const Fvector& half, float mass,
    const Fmatrix& pose, const Fvector& velocity, const Fvector& angular)
{
    CPhysicsShell* shell=P_create_Shell();
    CPhysicsElement* element=P_create_Element();
    Fobb box; box.m_rotate.identity();
    box.m_translate=center;
    box.m_halfsize=half;
    element->add_Box(box); shell->add_Element(element);
    shell->setMass(mass);
    shell->set_PhysicsRefObject(nullptr);
    shell->Activate(pose,velocity,angular);
    shell->SetAirResistance(0.002f,0.01f);
    shell->set_DynamicLimits(5.f,20.f);
    shell->SetSmall(); shell->EnableCollision();
    VrIgnorePlayerContacts(shell);
    return shell;
}
}
namespace
{
// How a live round leaves the port, once the server has made its item.
struct RoundThrow { Fmatrix pose; Fvector velocity, angular; };
vr::ThrownRounds<RoundThrow> g_thrown_rounds;
}
static void ServiceThrownRounds()
{
    if (const unsigned lost=g_thrown_rounds.Expire(Device.dwTimeGlobal,2000))
        Msg("! [VR weapon] %u live rounds thrown out of a port never appeared",lost);
}
// Ammunition appeared in the world (CWeaponAmmo::net_Spawn). A round worked
// out of a chamber leaves the port with the weapon's motion. Left where it
// appeared, it was born inside the hands' own bodies and shoved away, or put
// down on the AI map's floor, which can be under the ground.
void VrRoundSpawned(CPhysicsShellHolder& round, const Fvector& at)
{
    RoundThrow thrown;
    if (!g_thrown_rounds.Take(round.cNameSect()._get(),at.x,at.y,at.z,thrown)) return;
    CPhysicsShell* shell=round.PPhysicsShell();
    if (!shell || !shell->isActive())
    {
        Msg("! [VR weapon] a live round thrown out of the port has no physics (%s)",round.cNameSect().c_str());
        return;
    }
    // Its middle at the port, whatever its model's origin is.
    if (IRenderVisual* visual=round.Visual())
    {
        Fvector middle;
        thrown.pose.transform_dir(middle,visual->getVisData().sphere.P);
        thrown.pose.c.sub(middle);
    }
    VrPassPlayerBodies(shell);
    shell->SetGlTransformDynamic(thrown.pose);
    round.XFORM().set(thrown.pose);
    round.spatial_move();
    if (!shell->isEnabled()) shell->Enable();
    shell->set_LinearVel(thrown.velocity);
    shell->set_AngularVel(thrown.angular);
}
bool CVrWeaponInteraction::ThrowRound(const Fmatrix& world)
{
    if (m_weapon.m_magazine.empty()) return false;
    // The ejection port; without one on the model the loading port (both open
    // onto the chamber), or where the slide or handle is held.
    const Fvector* const ports[]={&m_profile.shell_point,&m_profile.loading_port,&m_profile.cycle_grab};
    const Fvector* const port=vr::UsablePort(ports,std::size(ports));
    const Fvector at=port ? Point(world,*port) : world.c;
    // The weapon's last round (back()): the one in the chamber.
    const shared_str section=m_weapon.m_magazine.back().m_ammoSect;
    RoundThrow thrown;
    thrown.pose=world;
    thrown.pose.c=at;
    // Up and out of the right-hand port, as a case is.
    thrown.velocity=m_hand_velocity[1];
    thrown.velocity.mad(world.j,0.6f).mad(world.i,0.5f);
    thrown.angular=m_hand_angular[1];
    g_thrown_rounds.Add(section._get(),at.x,at.y,at.z,Device.dwTimeGlobal,thrown);
    m_weapon.SpawnAmmo(1,section.c_str(),0xffff,&at);
    m_weapon.m_magazine.pop_back();
    m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
    Note("live round thrown out of the port (%u left)",unsigned(m_weapon.m_magazine.size()));
    return true;
}
void CVrWeaponInteraction::PushProp(DropProp prop)
{
    // At most 16 lie about (a revolver's six or more rounds and cases at
    // once), each for 20 s: the oldest goes first.
    if (m_props.size()>=16) { RetireProp(m_props.front()); m_props.pop_front(); }
    prop.expires=Device.dwTimeGlobal+20000;
    m_props.push_back(prop);
}
void CVrWeaponInteraction::EjectShell(int chamber, const Fmatrix& world)
{
    if (!m_profile.shell_bones[chamber].size()) return;
    Fmatrix hinge; HingePose(hinge);
    Fmatrix pose; pose.mul_43(world,hinge);
    // The ejector throws the case up and back out of the open breech.
    Fvector velocity=m_hand_velocity[1];
    velocity.mad(world.j,0.9f).mad(world.k,-1.6f);
    DropProp prop;
    prop.shell=CreateBoxShell(m_profile.shell_center[chamber],m_profile.shell_box_half,0.03f,
        pose,velocity,m_hand_angular[1]);
    prop.part=m_profile.shell_bones[chamber];
    PushProp(prop);
}

void CVrWeaponInteraction::DropCase(const Fmatrix& world, const Fvector& velocity)
{
    // Stock pump and bolt guns (Remington 870, Mosin, MP-133) show the case
    // leaving in their shot animation; some keep shell particles parked off
    // the model (the MP-133's shell_point -50,-50,-50). Worked by hand in VR,
    // the model's own case is thrown from the port whenever it has one.
    static xr_set<xr_string> logged;
    const bool own_case=m_profile.case_bone.size()!=0;
    if (logged.insert(m_profile.section.c_str()).second)
        Note("spent case %s",
            own_case ? "thrown as the model's own case" :
            m_weapon.m_sShellParticles.size() ? "shown by shell particles" : "not shown (no case mesh, no particles)");
    if (!own_case)
    {
        Fvector port=m_profile.shell_point;
        if (port.square_magnitude()<EPS_S) port=m_profile.loading_port;
        m_weapon.OnShellDrop(Point(world,port),velocity);
        return;
    }
    Fvector half;
    half.set(std::max(m_profile.case_half.x,0.004f),std::max(m_profile.case_half.y,0.004f),
        std::max(m_profile.case_half.z,0.004f));
    // Up and out of the right-hand port.
    Fvector thrown=velocity;
    thrown.mad(world.j,0.6f).mad(world.i,0.5f);
    // Born just outside the receiver on the ejection side: inside it, the
    // held weapon's own body (vr_weapon_physics) threw the 30 g case out of
    // sight at once (MP-133).
    Fmatrix start=world;
    start.c.mad(world.i,std::max(0.02f,half.x+0.015f)).mad(world.j,0.01f);
    DropProp prop;
    prop.shell=CreateBoxShell(m_profile.case_center,half,0.03f,start,thrown,m_hand_angular[1]);
    if (!prop.shell)
    {
        Warn("the spent case's physics shell was not created");
        m_weapon.OnShellDrop(Point(world,m_profile.case_center),velocity);
        return;
    }
    prop.part=m_profile.case_bone;
    prop.own_box=true;
    prop.box_center=m_profile.case_center;
    prop.box_half=half;
    PushProp(prop);
}

bool VrNearSide(Fvector& point, float margin)
{
    Fvector head;
    if (!vr::HeadPosition(head)) return false;
    Fvector direction; direction.sub(point,head);
    const float distance=direction.magnitude();
    collide::rq_result wall;
    if (distance<EPS_S || !Level().ObjectSpace.RayPick(head,direction.div(distance),distance,
        collide::rqtStatic,wall,nullptr)) return false;
    point.mad(head,direction,_max(0.f,wall.range-margin));
    return true;
}

bool CVrWeaponInteraction::FireDependencies(firedeps& deps) const
{
    Fmatrix world;
    Fvector direction;
    if (Transform(world))
    {
        deps.vLastFP=Point(world,m_profile.muzzle);
        // The HUD's own silencer and launcher points, where it gives them.
        deps.vLastFP2=m_profile.has_muzzle2 ? Point(world,m_profile.muzzle2) : deps.vLastFP;
        deps.vLastFPSilencer=m_profile.has_muzzle_silencer ? Point(world,m_profile.muzzle_silencer) : deps.vLastFP;
        deps.vLastSP=Point(world,m_profile.shell_point);
        // Along the bore: zeroing waits for a hands-on sight adjustment.
        direction=world.k;
    }
    else if (GenericTransform(world))
    {
        // Unprofiled weapons fire from their tracked world model, using the
        // same third-person points as an NPC rather than the hidden HUD.
        deps.vLastFP=Point(world,m_weapon.vLoadedFirePoint);
        deps.vLastFP2=Point(world,m_weapon.vLoadedFirePoint2);
        deps.vLastFPSilencer=Point(world,m_weapon.vLoadedFirePointSilencer);
        deps.vLastSP=Point(world,m_weapon.vLoadedShellPoint);
        direction=world.k;
    }
    else return false;
    // With a physical weapon, a barrel pushed into a wall fires into that
    // wall, not from its far side.
    if (vr::PhysicalWeapon())
    {
        VrNearSide(deps.vLastFP,0.02f);
        VrNearSide(deps.vLastFP2,0.02f);
        VrNearSide(deps.vLastFPSilencer,0.02f);
    }
    deps.vLastFD=direction;
    deps.m_FireParticlesXForm=world;
    deps.m_FireParticlesXForm.c=deps.vLastFP;
    return true;
}

bool CVrWeaponInteraction::ValidateModel(IKinematics& model)
{
    // Parts that only change how the weapon is drawn or worked: a name the
    // model does not have (an audited profile's, on another asset) is
    // dropped with one line, and only that part is lost.
    const auto optional=[&](shared_str& name, LPCSTR what)
    {
        if (!name.size() || model.LL_BoneID(name.c_str())!=BI_NONE) return;
        Warn("missing %s bone %s; left as the model shows it",
            what,name.c_str());
        name="";
    };
    optional(m_profile.rounds_bone,"rounds");
    optional(m_profile.handle_bone,"charging handle");
    optional(m_profile.pump_bone,"pump");
    optional(m_profile.dust_cover_bone,"dust cover");
    optional(m_profile.belt_free_bone,"belt end");
    for (shared_str& name:m_profile.hidden_parts) optional(name,"hidden part");
    // A moving part keeps its rules: its grab point still works it, only
    // its mesh does not move.
    for (int part=0;part<m_profile.part_count;++part)
        if (m_profile.part_bones[part].size() && model.LL_BoneID(m_profile.part_bones[part].c_str())==BI_NONE)
            Warn("missing part bone %s; the part is worked but not drawn moving",m_profile.part_bones[part].c_str());
    if (!m_profile.detachable && !m_profile.cycle_travel && !m_profile.break_action) return true;
    if (m_profile.detachable && model.LL_BoneID(m_profile.mag_bone.c_str())==BI_NONE)
    {
        Warn("missing magazine bone %s; physical magazine disabled",m_profile.mag_bone.c_str());
        m_profile.detachable=false;
    }
    if (m_profile.cycle_travel && m_profile.cycle_bone.size() &&
        model.LL_BoneID(m_profile.cycle_bone.c_str())==BI_NONE)
    {
        Warn("missing cycling bone %s; cycling disabled",m_profile.cycle_bone.c_str());
        m_profile.cycle_travel=0;
        m_profile.detachable=false;
        m_profile.chamber=false;
    }
    for (const auto& name:m_profile.mag_extra_bones)
        if (name.size() && model.LL_BoneID(name.c_str())==BI_NONE)
        {
            Warn("missing magazine part %s; physical magazine disabled",name.c_str());
            m_profile.detachable=false;
        }
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (m_profile.break_action)
    {
        const u16 hinge=model.LL_BoneID(m_profile.hinge_bone.c_str());
        bool shells=true;
        for (int c=0;c<2;++c)
        {
            Fbox box;
            // Barrels found by shape have no shell parts of their own.
            if (!m_profile.shell_bones[c].size()) continue;
            const u16 id=model.LL_BoneID(m_profile.shell_bones[c].c_str());
            if (id==BI_NONE || !MeasureBone(model,id,box,true)) { shells=false; continue; }
            box.getcenter(m_profile.shell_center[c]);
        }
        if (hinge!=BI_NONE && hinge<bind.size()) m_profile.hinge_point=bind[hinge].c;
        if (hinge==BI_NONE || !shells || m_profile.hinge_angle<=0.f)
        {
            Warn("break-action bones missing; interactive loading disabled");
            m_profile.break_action=false;
        }
    }
    return true;
}

void CVrWeaponInteraction::Pose(IKinematics& model, xr_vector<Fmatrix>& poses,
    bool magazine_only, bool rounds, PoseCache* storage, unsigned round_count)
{
    PoseCache local;
    auto& cache=storage ? *storage : local;
    const bool modular=m_weapon.VrModularAttachments();
    const bool scope=!modular && m_weapon.get_ScopeStatus()!=ALife::eAddonDisabled &&
        (!m_weapon.ScopeAttachable() || m_weapon.IsScopeAttached());
    const bool silencer=m_weapon.get_SilencerStatus()!=ALife::eAddonDisabled &&
        (!m_weapon.SilencerAttachable() || m_weapon.IsSilencerAttached());
    const bool launcher=m_weapon.get_GrenadeLauncherStatus()!=ALife::eAddonDisabled &&
        (!m_weapon.GrenadeLauncherAttachable() || m_weapon.IsGrenadeLauncherAttached());
    model.Callback(CollapseHiddenBones,nullptr);
    const bool pump=PumpGun();
    if (!vr::ApplyWeaponPose(model,poses,BonePose,bctCustom,
        pump ? m_profile.pump_bone.c_str() : m_profile.cycle_bone.c_str(),
        pump ? m_pump : (m_profile.cycle_from_reload ? m_handle_slide : m_profile.open_bolt ?
            OpenBoltSlide() : std::max(m_mechanism.slide,m_cycle_visual_slide)),m_profile.rounds_bone.c_str(),
        {m_profile.mag_bone.c_str(),m_profile.rounds_bone.c_str()},magazine_only,
        m_mechanism.inserted>=0 || !m_profile.detachable,rounds,nullptr,
        {scope ? nullptr : "wpn_scope",silencer ? nullptr : "wpn_silencer",
            launcher ? nullptr : "wpn_launcher",
            modular && m_weapon.IsScopeAttached() ? "wpn_scoped_hide" : nullptr,
            modular && !m_weapon.IsScopeAttached() ? "wpn_scoped_unhide" : nullptr,
            m_profile.break_action && !m_chambers[0] ? m_profile.shell_bones[0].c_str() : nullptr,
            m_profile.break_action && !m_chambers[1] && m_profile.shell_bones[1]!=m_profile.shell_bones[0] ?
                m_profile.shell_bones[1].c_str() : nullptr,
            m_profile.break_action && !m_chambers[0] ? m_profile.shell_twins[0].c_str() : nullptr,
            m_profile.break_action && !m_chambers[1] && m_profile.shell_twins[1]!=m_profile.shell_twins[0] ?
                m_profile.shell_twins[1].c_str() : nullptr,
            m_profile.hidden_parts[0].c_str(),m_profile.hidden_parts[1].c_str(),
            m_profile.hidden_parts[2].c_str(),BeltHidden() ? m_profile.belt_free_bone.c_str() : nullptr,
            m_model_data.scope_hidden[0].c_str(),m_model_data.scope_hidden[1].c_str(),m_model_data.scope_hidden[2].c_str()},
        {m_profile.mag_extra_bones[0].c_str(),m_profile.mag_extra_bones[1].c_str()},
        pump ? nullptr : m_profile.handle_bone.c_str(),m_handle_slide,m_profile.reload_magazines,false,
        &cache,magazine_only ? Device.dwFrame : ~0u)) return;
    // Magazine contents laid out as the idle shows them (belt links); a
    // seated magazine's then follow the weapon's own animation (AnimateParts).
    // Only on a skeleton laid out as the weapon's (not a dedicated asset).
    const u16 bones=model.LL_BoneCount();
    if (m_profile.rest_contents.size() && m_profile.rest_local.size()==bones && poses.size()>=bones &&
        Descends(model,m_profile.rest_contents.front(),model.LL_BoneID(m_profile.mag_bone.c_str())))
        for (u16 id:m_profile.rest_contents)
            poses[id].mul_43(poses[model.LL_GetData(id).GetParentID()],m_profile.rest_local[id]);
    // What the native first-person model hides now (a fired rocket or
    // launcher grenade, a round or shell its reload took away) is hidden on
    // this copy too: it kept showing them, as it never sees native changes.
    if (!magazine_only) CopyNativeVisibility(model,cache.counted);
    // A revolver's chambers as VR holds them: a case for a live or fired
    // round, its bullet only for a live one, nothing in an empty chamber.
    if (!magazine_only && m_profile.cylinder) SyncCylinder();
    if (!magazine_only && m_profile.cylinder)
        for (int c=0;c<vr::max_chambers;++c)
        {
            if (!m_profile.chamber_bones[c].size()) continue;
            const vr::ChamberState state=c<m_cylinder.count ? m_cylinder.chambers[c] : vr::ChamberEmpty;
            const u16 round=model.LL_BoneID(m_profile.chamber_bones[c].c_str());
            if (round<model.LL_BoneCount()) model.LL_SetBoneVisible(round,state!=vr::ChamberEmpty,TRUE);
            const u16 tip=BoneNamed(model,m_profile.chamber_tips[c]);
            if (tip<model.LL_BoneCount()) model.LL_SetBoneVisible(tip,state==vr::ChamberLive,TRUE);
        }
    // The launcher's round shows while it is loaded: the game hides only a
    // bone named "grenade", and by the rifle's count while the rifle is
    // selected (GAMMA's Groza: grenade_red stayed in an empty launcher).
    if (!magazine_only && m_profile.launcher_round_bone.size())
        if (const auto* launcher=dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon))
        {
            const u16 id=model.LL_BoneID(m_profile.launcher_round_bone.c_str());
            const BOOL loaded=launcher->VrGrenadeCount()>0 && m_weapon.IsGrenadeLauncherAttached();
            if (id<model.LL_BoneCount() && model.LL_GetBoneVisible(id)!=loaded) model.LL_SetBoneVisible(id,loaded,TRUE);
        }
    // A belt of rounds' loose end hidden in the box with its free round
    // (the hidden names above take only that round's subtree).
    if (!magazine_only && BeltHidden())
        ForListedBelt(model,[&](u16 id) { if (model.LL_GetBoneVisible(id)) model.LL_SetBoneVisible(id,FALSE,TRUE); });
    // The case a hand-worked action shows in its chamber leaves when the
    // hand opens it (DropCase throws it); kept, it sat still in an open
    // GAMMA TOZ-106.
    if (!magazine_only && m_profile.thrown_mask.size()==bones &&
        (m_pump>0.005f || m_mechanism.slide>0.005f || m_action_u>0.02f))
        for (u16 id=0;id<bones;++id)
            if (m_profile.thrown_mask[id] && model.LL_GetBoneVisible(id))
                model.LL_SetBoneVisible(id,FALSE,TRUE);
    // A belt shows the rounds left: with fewer than its visible links, the
    // links nearest the box are gone (the belt's tail has fed toward the
    // tray), down to none. Each link's round is its own mesh, with no
    // rounds bone to hide (an M249's jointNN links showed a full belt on an
    // empty gun and an empty box). Not where the game hides them itself
    // (bullet_bones, copied above), and only on the weapon's own skeleton.
    const xr_vector<u16>& links=m_profile.belt_chain_ids;
    const u16 free_link=BoneNamed(model,m_profile.belt_free_bone);
    // Rounds the game counts itself (bullet_bones: GAMMA's PKM, M249, HK21):
    // VR shows the count it holds, on the weapon and on a magazine or box in
    // the hand alike, as the game's rule does: with n rounds the last n of
    // the list show. Copied from the game's model, which updates them only
    // from its ammunition panel and on its next state change, a PKM's last
    // round stayed on the tray after the last shot; and a box taken out showed
    // full, its links being an empty tail with no rounds on them.
    if (round_count!=~0u && m_weapon.bHasBulletsToHide && m_weapon.bullets_bones.size())
    {
        const size_t listed=m_weapon.bullets_bones.size();
        const size_t shown=std::min<size_t>(listed,round_count);
        for (size_t b=0;b+shown<listed;++b)
        {
            const shared_str& name=m_weapon.bullets_bones[b];
            const u16 id=BoneNamed(model,name);
            if (id<bones && model.LL_GetBoneVisible(id)) model.LL_SetBoneVisible(id,FALSE,TRUE);
        }
    }
    else if (round_count!=~0u && m_profile.belt.used && round_count<links.size() &&
        m_profile.belt_link_of.size()==bones && free_link<bones && m_profile.belt_link_of[free_link]>=0)
    {
        const size_t spent=links.size()-round_count;
        for (u16 id=0;id<bones;++id)
            if (const s16 link=m_profile.belt_link_of[id]; link>=0 && size_t(link)<spent && model.LL_GetBoneVisible(id))
                model.LL_SetBoneVisible(id,FALSE,FALSE);
    }
    // The other rounds it models: with n left, the top n of those in the
    // magazine; the chamber's only while one is chambered, any others while
    // the gun holds a round. Where the game or the belt rules above count
    // them, only an empty magazine hides them here.
    if (round_count!=~0u && m_profile.detachable)
    {
        const bool counted=(m_weapon.bHasBulletsToHide && m_weapon.bullets_bones.size()) || m_profile.belt.used ||
            !m_profile.belt_chain_ids.empty();
        const bool present=magazine_only || m_mechanism.inserted>=0;
        const auto show=[&](const shared_str& name, bool shown)
        {
            const u16 id=model.LL_BoneID(name.c_str());
            if (id<bones && !!model.LL_GetBoneVisible(id)!=shown) model.LL_SetBoneVisible(id,shown,FALSE);
        };
        const size_t listed=m_profile.round_bones.size();
        for (size_t n=0;n<listed;++n)
        {
            const bool shown=present && (counted ? round_count>0 : vr::MagazineRoundShown(n,listed,round_count));
            if (!counted || !shown) show(m_profile.round_bones[n],shown);
        }
        if (!magazine_only && !counted)
        {
            const bool loaded=!m_weapon.m_magazine.empty();
            if (!(m_mechanism.initialized && m_profile.chamber ? m_mechanism.chamber : loaded))
                for (const shared_str& name:m_profile.chamber_rounds) show(name,false);
            if (!loaded) for (const shared_str& name:m_profile.loose_rounds) show(name,false);
        }
    }
    if (!magazine_only) { AnimateParts(model,poses); PoseCatch(model,poses); PoseSmallParts(model,poses); }
    const u16 hinge_bone=magazine_only || !m_profile.break_action || m_break_angle<=0.f ?
        BI_NONE : model.LL_BoneID(m_profile.hinge_bone.c_str());
    if (!magazine_only) { PoseParts(model,poses); PoseActionPath(model,poses); PoseBeltFeed(model,poses); PoseLauncherRaise(model,poses);
        PoseCylinder(model,poses);
        if (m_profile.cylinder)
        {
            // The hinge once per visual; then where each chamber's round is
            // drawn now, for throwing it out from there.
            if (!m_hinge.measured || m_hinge.visual!=m_profile.visual) MeasureCylinderHinge(model,poses,cache.bind);
            const u16 count=model.LL_BoneCount();
            m_chamber_frames=cache.bind.size()>=count;
            for (int c=0;c<vr::max_chambers && m_chamber_frames;++c)
            {
                const u16 id=BoneNamed(model,m_profile.chamber_bones[c]);
                if (id<count && id<poses.size())
                    m_chamber_frame[c].mul_43(poses[id],Fmatrix().invert(cache.bind[id]));
            }
        } }
    // The bones are calculated once, after every pose and visibility change.
    if (hinge_bone!=BI_NONE)
    {
        Fmatrix hinge; HingePose(hinge);
        vr::SubtreeMarks<IKinematics> swings(model);
        swings.Add(hinge_bone);
        // Rounds not on the barrels' bone move with them too, and what swings
        // with the barrels though bound elsewhere.
        for (int n=0;n<2;++n)
        {
            swings.Add(BoneNamed(model,m_profile.shell_bones[n]));
            swings.Add(BoneNamed(model,m_profile.hinge_parts[n]));
        }
        for (u16 id=0;id<model.LL_BoneCount() && id<poses.size();++id)
            if (swings[id]) poses[id]=Fmatrix().mul_43(hinge,poses[id]);
    }
    model.CalculateBones_Invalidate();
    model.CalculateBones(true);
    vr::CollapseHiddenSkinning(model);
}

bool CVrWeaponInteraction::CopyNativeVisibility(IKinematics& model, std::vector<unsigned char>& counted) const
{
    attachable_hud_item* item=m_weapon.IsAttachedToHUD() ? m_weapon.HudItemData() : nullptr;
    IKinematics* hud=item ? item->m_model : nullptr;
    const u16 count=model.LL_BoneCount();
    if (!hud || hud==&model || hud->LL_BoneCount()!=count) return false;
    // Parts VR shows itself keep its state: the magazine, its rounds and
    // shells loaded by hand.
    u16 owned[8]={BI_NONE,BI_NONE,BI_NONE,BI_NONE,BI_NONE,BI_NONE,BI_NONE,BI_NONE};
    const shared_str* names[8]={&m_profile.mag_bone,&m_profile.mag_extra_bones[0],&m_profile.mag_extra_bones[1],
        &m_profile.rounds_bone,&m_profile.shell_bones[0],&m_profile.shell_bones[1],
        &m_profile.shell_twins[0],&m_profile.shell_twins[1]};
    for (int n=0;n<8;++n)
        if (names[n]->size()) owned[n]=model.LL_BoneID(names[n]->c_str());
    // Nor the rounds the game hides by its ammunition count (bullet_bones: a
    // GAMMA belt shortening as it fires): VR shows its own count (Pose).
    counted.clear();
    if (m_weapon.bHasBulletsToHide)
    {
        counted.assign(count,0);
        for (const shared_str& name:m_weapon.bullets_bones)
        {
            const u16 id=BoneNamed(model,name);
            if (id<count) counted[id]=1;
        }
    }
    bool changed=false;
    for (u16 id=0;id<count;++id)
    {
        if (hud->LL_GetBoneVisible(id) || !model.LL_GetBoneVisible(id)) continue;
        bool vr_part=false, by_count=false;
        for (u16 a=id; a<count && !vr_part && !by_count; a=model.LL_GetData(a).GetParentID())
        {
            by_count=counted.size()==count && counted[a];
            for (u16 o:owned) vr_part=vr_part || a==o;
        }
        if (vr_part || by_count) continue;
        model.LL_SetBoneVisible(id,FALSE,FALSE);
        changed=true;
    }
    return changed;
}

void CVrWeaponInteraction::PrepareParts(IKinematics& model)
{
    const u16 count=model.LL_BoneCount();
    if (m_overlay_order.size()==count) return;
    m_overlay_receiver.assign(count,0);
    m_overlay_owned.assign(count,0);
    for (u16 id=FindTrigger(model); id<count; id=model.LL_GetData(id).GetParentID())
        m_overlay_receiver[id]=true;
    m_overlay_receiver[model.LL_GetBoneRoot()]=true;
    // VR moves the magazine, shells and hinged barrels itself.
    for (const shared_str* name:{&m_profile.mag_bone,&m_profile.rounds_bone,&m_profile.mag_extra_bones[0],
        &m_profile.mag_extra_bones[1],&m_profile.shell_bones[0],&m_profile.shell_bones[1],
        &m_profile.shell_twins[0],&m_profile.shell_twins[1],&m_profile.hidden_parts[0],&m_profile.hidden_parts[1],&m_profile.hidden_parts[2],
        &m_profile.hinge_bone,&m_profile.belt_free_bone,&m_profile.part_bones[0],&m_profile.part_bones[1],
        &m_profile.part_bones[2],&m_profile.part_bones[3]})
        if (name->size())
        {
            const u16 id=model.LL_BoneID(name->c_str());
            if (id<count) m_overlay_owned[id]=true;
        }
    // Its rounds hung off the gun too: they leave with it.
    const u16 magazine=BoneNamed(model,m_profile.mag_bone);
    for (const shared_str& name:m_profile.round_bones)
    {
        const u16 id=model.LL_BoneID(name.c_str());
        if (id<count && magazine<count && !Descends(model,id,magazine)) m_overlay_owned[id]=true;
    }
    // Parents before children.
    xr_vector<u16> depth(count,0);
    m_overlay_order.clear();
    for (u16 id=0;id<count;++id)
    {
        for (u16 a=model.LL_GetData(id).GetParentID(); a<count && depth[id]<count; a=model.LL_GetData(a).GetParentID())
            ++depth[id];
        m_overlay_order.push_back(id);
    }
    std::sort(m_overlay_order.begin(),m_overlay_order.end(),[&](u16 a, u16 b) { return depth[a]<depth[b]; });
}

bool CVrWeaponInteraction::AnimateParts(IKinematics& model, xr_vector<Fmatrix>& poses)
{
    // Parts are posed relative to their parents, parents first, so each
    // rides on the VR pose of everything above it:
    // - triggers follow the finger (pulled pose sampled from the shot);
    // - a break-action shows the state of its loaded barrels the way its own
    //   idle animations do (cocking indicators, extractors), updated when the
    //   barrels close and as each barrel fires;
    // - other parts the first-person animation moves (bolt carrier, hammer,
    //   charging handle, dust cover) copy it, except the receiver chain that
    //   carries the trigger (the gun never kicks out of the hand) and what VR
    //   moves itself (magazine, shells, barrels, a known slide, bolt or pump).
    const u16 count=model.LL_BoneCount();
    if (poses.size()<count) return false;
    PrepareParts(model);
    IKinematics* hud=nullptr;
    if (m_weapon.IsAttachedToHUD())
        if (attachable_hud_item* item=m_weapon.HudItemData())
            if (item->m_model && item->m_model->LL_BoneCount()==count) hud=item->m_model;
    const u16 cycle=BoneNamed(model,m_profile.cycle_bone);
    const u16 pump=BoneNamed(model,m_profile.pump_bone);
    const u16 magazine=m_profile.detachable ? model.LL_BoneID(m_profile.mag_bone.c_str()) : BI_NONE;
    // A separate charging handle is VR's: it moves only when worked by hand
    // (ApplyWeaponPose), never with the native idle copied over it.
    const u16 handle=m_profile.handle_bone.size() && !PumpGun() ?
        model.LL_BoneID(m_profile.handle_bone.c_str()) : BI_NONE;
    const bool seated=m_mechanism.inserted>=0 && !m_inserting &&
        (!m_profile.belt.used || m_belt.seated);
    // A belt laid on the feed tray and let go feeds as the weapon's own shot
    // animation moves it; carried or hanging, its end is VR's.
    const u16 belt_end=m_profile.belt.used && m_profile.belt_free_bone.size() ?
        model.LL_BoneID(m_profile.belt_free_bone.c_str()) : BI_NONE;
    const bool belt_laid=belt_end!=BI_NONE && seated && m_belt.seated && m_belt.hand<0;
    // While firing, the links are VR's (PoseBeltFeed steps them): the game's
    // shot animation copied as well moved them twice, or alone not at all.
    const bool belt_feeding=BeltFeeds() &&
        m_profile.belt_link_of.size()==count && (m_belt_feed>0.f || m_weapon.GetState()==CWeapon::eFire);
    const bool thrown=m_profile.thrown_mask.size()==count;
    const bool states=m_profile.break_action && m_model_data.state_local[0].size()==count &&
        m_model_data.state_local[1].size()==count && m_model_data.state_local[2].size()==count;
    // Until the barrels are first closed or fired, show what is loaded.
    const unsigned state=std::min(m_break_state_set ? m_break_state : unsigned(m_weapon.m_magazine.size()),2u);
    // The trigger the next shot uses: the second of a double gun once the
    // first barrel is spent.
    const int pulled=m_profile.break_action && m_chambers[0]!=1 && m_model_data.trigger_bone[1]!=BI_NONE ? 1 : 0;
    bool changed=false;
    for (u16 id:m_overlay_order)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (parent>=count) continue;
        int trigger=-1;
        for (int t=0;t<2;++t) if (id==m_model_data.trigger_bone[t] && m_model_data.trigger_valid[t]) trigger=t;
        if (trigger>=0)
        {
            const float amount=trigger==pulled ? m_trigger_value : 0.f;
            poses[id].mul_43(poses[parent],BlendPose(m_model_data.bind_local[id],m_model_data.trigger_pull[trigger],amount));
            changed=true;
            continue;
        }
        if (states && m_model_data.state_part[id])
        {
            poses[id].mul_43(poses[parent],m_model_data.state_local[state][id]);
            changed=true;
            continue;
        }
        if (!hud || m_overlay_receiver[id]) continue;
        if (belt_feeding && m_profile.belt_link_of[id]>=0) continue;
        bool vr_driven=false, in_magazine=false;
        for (u16 a=id; a<count && !vr_driven; a=model.LL_GetData(a).GetParentID())
        {
            // Parts inside a seated magazine (a belt's links, a drum's
            // follower) move as the weapon's own animation moves them, as a
            // belt feeding on each shot; the magazine itself stays VR's.
            const bool inside_seated=(a==magazine && a!=id && seated) || (a==belt_end && belt_laid);
            in_magazine=in_magazine || inside_seated;
            // The cycling part is VR's, an open bolt's too (on its sear, home
            // after the last round: copied from the game it stood still in
            // the Uzi's idle and fired from anywhere). A separate handle is
            // VR's only while a hand works it; otherwise it follows the
            // game's own shot (an RPD's handle rides its bolt).
            const bool handle_worked=m_racking || m_handle_hooked || m_handle_slide>0.0005f;
            vr_driven=(m_overlay_owned[a] && !inside_seated) || a==cycle || a==pump ||
                (a==handle && handle_worked) || (thrown && m_profile.thrown_mask[a]);
        }
        if (vr_driven) continue;
        Fmatrix to_parent; to_parent.invert(hud->LL_GetTransform(parent));
        Fmatrix local; local.mul_43(to_parent,hud->LL_GetTransform(id));
        Fmatrix copied; copied.mul_43(poses[parent],local);
        // A magazine's contents an animation hides by taking them far away
        // (GAMMA's PKM: its empty idle puts the belt's rounds 1.5 m off, and
        // the game keeps that idle until its next state change, so a belt
        // laid on the tray vanished): they keep their rest place, and VR
        // shows them by its own count.
        if (in_magazine && copied.c.distance_to(poses[id].c)>0.25f) continue;
        poses[id]=copied;
        changed=true;
    }
    return changed;
}

void CVrWeaponInteraction::PoseCatch(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    // From VR's own lock, over what the first-person animation shows: that
    // one keeps the empty idle's raised catch after VR has let the bolt go.
    if (!m_profile.catch_bone.size() || !(m_mechanics.has_bolt_catch || m_mechanics.has_slide_stop)) return;
    const u16 id=model.LL_BoneID(m_profile.catch_bone.c_str()), count=model.LL_BoneCount();
    if (id>=count || poses.size()<count) return;
    const u16 parent=model.LL_GetData(id).GetParentID();
    if (parent>=count) return;
    const Fmatrix& to=m_catch_at<0.f ? m_profile.catch_pressed : m_profile.catch_held;
    Fmatrix posed; posed.mul_43(poses[parent],BlendPose(m_profile.catch_rest,to,std::min(1.f,_abs(m_catch_at))));
    PutBone(model,poses,id,posed);
}

void CVrWeaponInteraction::PoseSmallParts(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    if (!m_small_parts) return;
    const SmallParts& own=*m_small_parts;
    IRenderVisual* visual=model.dcast_RenderVisual();
    if (own.catch_points.size())
        vr_move_mesh_part(visual,0,&own.catch_points[0],u32(own.catch_points.size()),
            ToMatrix(vr::CatchTurn(own.catch_pin,vr::CatchDegrees(m_catch_at))));
    if (!own.selector.found || !m_selector_known) return;
    const Fmatrix turn=ToMatrix(vr::SelectorMove(own.selector,m_selector_at));
    if (own.selector_points.size())
    {
        vr_move_mesh_part(visual,1,&own.selector_points[0],u32(own.selector_points.size()),turn);
        return;
    }
    const u16 id=model.LL_BoneID(own.selector_bone.c_str()), count=model.LL_BoneCount();
    if (id>=count || poses.size()<count) return;
    const u16 parent=model.LL_GetData(id).GetParentID();
    if (parent>=count) return;
    Fmatrix local; local.mul_43(turn,own.selector_bind);
    local.mulA_43(own.selector_parent);
    poses[id].mul_43(poses[parent],local);
}

void CVrWeaponInteraction::MoveSelector()
{
    // The selector shows the fire mode the weapon is in. One that does not
    // switch keeps it as modelled.
    if (!m_small_parts || !m_small_parts->selector.found) return;
    auto* magazined=m_weapon.cast_weapon_magazined();
    if (!magazined || !magazined->HasFireModes() || magazined->m_aFireModes.size()<2)
    {
        m_selector_known=false;
        return;
    }
    const auto& modes=magazined->m_aFireModes;
    const vr::SelectorPart& selector=m_small_parts->selector;
    const float target=vr::SelectorPlace(selector,magazined->GetCurrentFireMode(),
        std::find(modes.begin(),modes.end(),s8(-1))!=modes.end());
    m_selector_at=m_selector_known ? vr::StepSelector(selector,m_selector_at,target,Device.fTimeDelta) : target;
    m_selector_known=true;
}

void CVrWeaponInteraction::WorkCatch(const Fmatrix& world, bool released)
{
    if (!m_mechanics.has_bolt_catch && !m_mechanics.has_slide_stop) return;
    if (released) vr::PressCatch(m_catch_motion);
    PlayHandling(SoundCatch,Point(world,m_profile.release_point));
}

void CVrWeaponInteraction::MeasureParts(IKinematics& model)
{
    // Poses for parts VR moves from state rather than from the live
    // first-person animation, sampled from the weapon's own animations on a
    // private copy of its HUD model: each trigger at its furthest point in
    // the shot, and a break-action's idle for 0, 1 and 2 loaded barrels.
    const u16 count=model.LL_BoneCount();
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count) return;
    m_model_data.bind_local.assign(count,Fidentity);
    for (u16 id=0;id<count;++id)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (parent>=count) { m_model_data.bind_local[id]=bind[id]; continue; }
        Fmatrix inverse; inverse.invert(bind[parent]);
        m_model_data.bind_local[id].mul_43(inverse,bind[id]);
    }
    m_model_data.trigger_bone[0]=FindTrigger(model);
    m_model_data.trigger_bone[1]=model.LL_BoneID("trigger2");
    m_model_data.trigger_valid[0]=m_model_data.trigger_valid[1]=false;
    m_break_state=unsigned(m_weapon.m_magazine.size());
    std::unique_ptr<VrClipSampler> own_clips;
    VrClipSampler& clips=Clips(own_clips);
    const auto local=[&](const VrSampledClip& clip, int at, u16 id) -> Fmatrix
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        Fmatrix result=clip.At(at,id);
        if (parent<count)
        {
            Fmatrix inverse; inverse.invert(clip.At(at,parent));
            result.mulA_43(inverse);
        }
        return result;
    };
    if (clips.Bones()==count)
    {
        float deviation[2]={0.002f,0.002f};
        for (LPCSTR key:{"anm_shots","anm_shot","anm_shot_1","anm_shot_2","anm_shot_l"})
        {
            const VrSampledClip* clip=clips.Frames(key,60);
            if (!clip) continue;
            for (int frame=0;frame<60;++frame)
            {
                for (int t=0;t<2;++t)
                {
                    const u16 id=m_model_data.trigger_bone[t];
                    if (id>=count) continue;
                    const Fmatrix posed=local(*clip,frame,id);
                    const Fmatrix& rest=m_model_data.bind_local[id];
                    const float turn=3.f-posed.i.dotproduct(rest.i)-posed.j.dotproduct(rest.j)-
                        posed.k.dotproduct(rest.k);
                    if (turn>deviation[t]) { deviation[t]=turn; m_model_data.trigger_pull[t]=posed; m_model_data.trigger_valid[t]=true; }
                }
            }
        }
        if (m_profile.break_action)
        {
            bool sampled=true;
            for (unsigned loaded=0;loaded<3 && sampled;++loaded)
            {
                string32 key; xr_sprintf(key,"anm_idle_%u",loaded);
                const VrSampledClip* clip=clips.Frames(key,1);
                sampled=clip!=nullptr;
                if (!sampled) break;
                m_model_data.state_local[loaded].resize(count);
                for (u16 id=0;id<count;++id) m_model_data.state_local[loaded][id]=local(*clip,0,id);
            }
            m_model_data.state_part.assign(count,0);
            const u16 hinge=model.LL_BoneID(m_profile.hinge_bone.c_str());
            int parts=0;
            for (u16 id=0;sampled && id<count;++id)
            {
                if (model.LL_GetData(id).GetParentID()>=count || id==hinge ||
                    id==m_model_data.trigger_bone[0] || id==m_model_data.trigger_bone[1]) continue;
                for (unsigned a=0;a<3 && !m_model_data.state_part[id];++a)
                    for (unsigned b=a+1;b<3 && !m_model_data.state_part[id];++b)
                    {
                        const Fmatrix& p=m_model_data.state_local[a][id];
                        const Fmatrix& q=m_model_data.state_local[b][id];
                        m_model_data.state_part[id]=p.c.distance_to(q.c)>0.0005f ||
                            3.f-p.i.dotproduct(q.i)-p.j.dotproduct(q.j)-p.k.dotproduct(q.k)>0.0005f;
                    }
                parts+=m_model_data.state_part[id];
            }
            if (!sampled) for (auto& states:m_model_data.state_local) states.clear();
            Note("%d parts follow the loaded barrels",parts);
        }
    }
}

void CVrWeaponInteraction::MeasureLauncher(IKinematics& model)
{
    // Where the support trigger selects an underbarrel launcher: its own
    // mesh; else its own trigger (a "trigger_gl", which FindTrigger passes
    // over); else where its reload (anm_reload_g) puts the part it moves
    // most, the grenade, at rest. Nothing found: no selector. A place 22 cm
    // ahead of the trigger was guessed before; on GAMMA's Groza Nimble that
    // is the fore-end, and the support hand taking it switched to the
    // launcher instead of steadying the gun.
    m_profile.launcher_grab.reset();
    const u16 count=model.LL_BoneCount();
    LPCSTR from="";
    const auto mesh_of=[&](auto&& pick, LPCSTR what)
    {
        BoneBounds part;
        for (u16 id=0;id<count;++id)
            if (LPCSTR name=model.LL_BoneName_dbg(id); name && pick(name)) model.EnumBoneVertices(part,id);
        if (!part.count) return;
        Fvector at; part.box.getcenter(at);
        m_profile.launcher_grab=at;
        from=what;
    };
    mesh_of([](LPCSTR name) { return NameHas(name,"launcher"); },"its mesh");
    if (!m_profile.launcher_grab)
        mesh_of([](LPCSTR name) { return NameHasAny(name,VrNames().trigger_bones) && strstr(name,"_gl"); },"its trigger");
    if (!m_profile.launcher_grab && m_weapon.IsGrenadeLauncherAttached())
    {
        std::unique_ptr<VrClipSampler> own;
        VrClipSampler& clips=Clips(own);
        const VrSampledClip* reload=clips.Bones()==count ? clips.Clip("anm_reload_g",360) : nullptr;
        const VrSampledClip* idle=clips.Bones()==count ? clips.Idle() : nullptr;
        const u16 trigger=FindTrigger(model);
        if (reload && idle && trigger<count)
        {
            // Against the receiver: its own place at rest in the idle, and
            // its farthest from it in the launcher's reload.
            const u16 receiver=ReceiverBone(model,trigger);
            const Fmatrix rest=Fmatrix().invert(idle->At(0,receiver));
            float most=0.05f;
            u16 grenade=BI_NONE;
            for (u16 id=0;id<count;++id)
            {
                if (model.LL_GetData(id).GetParentID()>=count) continue;
                bool chain=false;
                for (u16 a=trigger;a<count && !chain;a=model.LL_GetData(a).GetParentID()) chain=a==id;
                if (chain) continue;
                Fvector still; rest.transform_tiny(still,idle->At(0,id).c);
                for (int step=0;step<reload->Steps();++step)
                {
                    Fvector now; Fmatrix().invert(reload->At(step,receiver)).transform_tiny(now,reload->At(step,id).c);
                    if (const float moved=now.distance_to(still); moved>most) { most=moved; grenade=id; }
                }
            }
            Fbox box;
            if (grenade!=BI_NONE && MeasureBone(model,grenade,box,true))
            {
                Fvector at; box.getcenter(at);
                m_profile.launcher_grab=at;
                from=model.LL_BoneName_dbg(grenade);
            }
        }
    }
    if (!m_weapon.IsGrenadeLauncherAttached()) return;
    if (m_profile.launcher_grab)
        Note("launcher selector at %s (%.3f %.3f %.3f)",from,m_profile.launcher_grab->x,m_profile.launcher_grab->y,
            m_profile.launcher_grab->z);
    else Note("no launcher part found (no launcher bone, launcher trigger or reload motion): no selector on the weapon");
}

void CVrWeaponInteraction::MeasureLauncherLoad(IKinematics& model)
{
    // A launcher the hand loads with one round at a time: an underbarrel or
    // built-in one from its own reload (anm_reload_g, whether or not it is
    // attached now: the measurement is kept), a single-shot rocket launcher
    // (an RPG-7) from its reload. The round is what that reload moves
    // farthest against the receiver; the part holding it (the receiver, or
    // an M203's barrel) is its frame. Its last approach to where it ends up
    // in that part gives the way in; its nose meets the mouth half its length
    // before the seat. A holding part that slides in the reload is a barrel
    // the support hand opens to load and closes to fire.
    m_profile.launcher_load=false;
    m_profile.launcher_part=-1;
    m_profile.launcher_fire_grip.reset();
    m_profile.launcher_round_bone=nullptr;
    for (auto& name:m_profile.launcher_raise_bones) name=nullptr;
    const bool underbarrel=smart_cast<CWeaponMagazinedWGrenade*>(&m_weapon)!=nullptr;
    const bool rocket=!underbarrel && smart_cast<CWeaponRPG7*>(&m_weapon)!=nullptr;
    if (!underbarrel && !rocket) return;
    const u16 count=model.LL_BoneCount();
    std::unique_ptr<VrClipSampler> own;
    VrClipSampler& clips=Clips(own);
    if (clips.Bones()!=count) return;
    LPCSTR key=nullptr;
    const VrSampledClip* reload=nullptr;
    for (LPCSTR candidate:{"anm_reload_g","anm_reload","anm_reload_empty"})
    {
        if (underbarrel!=!strcmp(candidate,"anm_reload_g")) continue;
        if ((reload=clips.Clip(candidate,360))!=nullptr) { key=candidate; break; }
    }
    const u16 trigger=FindTrigger(model);
    if (!reload || trigger>=count)
    {
        Note("launcher loading: no %s to take it from; the game's own reload",underbarrel ? "anm_reload_g" : "reload");
        return;
    }
    const int steps=reload->Steps();
    const u16 receiver=ReceiverBone(model,trigger);
    xr_vector<Fmatrix> bind;
    model.LL_GetBindTransform(bind);
    if (bind.size()<count || steps<4) return;
    // Against the receiver, within the reload itself: farthest from where
    // the reload leaves it. Against the idle, a part the idle keeps
    // elsewhere (GAMMA's Groza: its spent case) looked as if it moved.
    const auto on_trigger_chain=[&](u16 id)
    {
        for (u16 a=trigger;a<count;a=model.LL_GetData(a).GetParentID()) if (a==id) return true;
        return false;
    };
    xr_vector<float> farthest(count,0.f);
    float most=0.05f;
    u16 round=BI_NONE;
    for (u16 id=0;id<count;++id)
    {
        if (model.LL_GetData(id).GetParentID()>=count || on_trigger_chain(id)) continue;
        Fvector last; Fmatrix().invert(reload->At(steps-1,receiver)).transform_tiny(last,reload->At(steps-1,id).c);
        // Only its approach after its last jump: a part put out of sight or
        // brought in from it between two frames (GAMMA's M4 Siber M203 hides
        // its old projectile 80 cm away; an RPG-7's rocket appears a metre
        // off) is not carried across that gap.
        xr_vector<Fvector> path(steps);
        int from=0;
        for (int step=0;step<steps;++step)
        {
            Fmatrix().invert(reload->At(step,receiver)).transform_tiny(path[step],reload->At(step,id).c);
            if (step && path[step].distance_to(path[step-1])>0.15f) from=step;
        }
        for (int step=from;step<steps-1;++step) farthest[id]=std::max(farthest[id],path[step].distance_to(last));
        Fbox own;
        if (farthest[id]>most && MeasureBone(model,id,own,true)) { most=farthest[id]; round=id; }
    }
    if (round==BI_NONE)
    {
        Note("launcher loading: %s moves no round; the game's own reload",key);
        return;
    }
    // The whole round: a projectile carried by its case (GAMMA's M4 Siber
    // M203: grenade2 under grenade) is the case and what it carries.
    for (u16 parent=model.LL_GetData(round).GetParentID();
         parent<count && parent!=receiver && !on_trigger_chain(parent) && farthest[parent]>=0.5f*most;
         parent=model.LL_GetData(round).GetParentID())
        round=parent;
    Fbox box;
    if (!MeasureBone(model,round,box,true)) return;
    const u16 holder=model.LL_GetData(round).GetParentID();
    // A barrel the reload slides straight (an M203's), against the receiver:
    // the holder or a part under it, not the round. The round goes into it
    // open and rides it shut, so its way in is measured in the barrel's frame.
    u16 barrel=BI_NONE;
    Fvector barrel_way{};
    float barrel_travel=0.f;
    for (u16 id=0;id<count;++id)
    {
        if ((id!=holder && !Descends(model,id,holder)) || id==round || Descends(model,id,round) || id==receiver ||
            on_trigger_chain(id)) continue;
        Fvector far_off{}; float travel=0.f;
        for (int step=0;step<steps;++step)
        {
            Fmatrix at; at.mul_43(Fmatrix().invert(reload->At(step,receiver)),reload->At(step,id));
            Fmatrix moved; moved.mul_43(bind[receiver],at);
            Fvector shift; shift.sub(moved.c,bind[id].c);
            const float turn=moved.k.distance_to(bind[id].k)+moved.j.distance_to(bind[id].j);
            if (shift.magnitude()>travel && turn<0.1f) { travel=shift.magnitude(); far_off=shift; }
        }
        Fbox own;
        if (travel>=0.02f && travel<=0.3f && travel>barrel_travel && MeasureBone(model,id,own,true))
        { barrel=id; barrel_travel=travel; barrel_way=far_off; }
    }
    const u16 frame=barrel!=BI_NONE ? barrel : holder;
    Fvector centre; box.getcenter(centre);
    Fvector centre_local; Fmatrix().invert(bind[round]).transform_tiny(centre_local,centre);
    // The round's middle in that frame, the frame at its bind place.
    const auto in_frame=[&](int step)
    {
        Fmatrix rel; rel.mul_43(Fmatrix().invert(reload->At(step,frame)),reload->At(step,round));
        Fvector p; rel.transform_tiny(p,centre_local);
        bind[frame].transform_tiny(p);
        return p;
    };
    const Fvector seated=in_frame(steps-1);
    int entry=-1;
    for (int step=steps-2;step>=0;--step)
        if (in_frame(step).distance_to(seated)>=0.08f) { entry=step; break; }
    if (entry<0)
    {
        Note("launcher loading: %s does not carry %s in (it moves %.0f mm in %s); the game's own reload",
            key,model.LL_BoneName_dbg(round),seated.distance_to(in_frame(0))*1000.f,model.LL_BoneName_dbg(frame));
        return;
    }
    Fvector axis; axis.sub(seated,in_frame(entry)).normalize_safe();
    // Along the bore: a launcher's bore runs with the rifle's. The hand's
    // arc toward the mouth (an M203's came in at 58 degrees) is not its way in.
    const Fvector traced=axis;
    if (_abs(axis.z)>=0.3f) axis.set(0.f,0.f,axis.z>0.f ? 1.f : -1.f);
    // Seated where VR draws it (its bind place), unless the reload leaves it
    // elsewhere (a round hidden at rest away from its seat).
    const bool bind_seat=seated.distance_to(centre)<=0.03f;
    m_profile.launcher_seat=bind_seat ? centre : seated;
    m_profile.launcher_axis=axis;
    Fvector size; box.getsize(size);
    m_profile.launcher_entry=0.5f*(_abs(axis.x)*size.x+_abs(axis.y)*size.y+_abs(axis.z)*size.z)+0.01f;
    m_profile.launcher_load=true;
    m_profile.launcher_round_bone=model.LL_BoneName_dbg(round);
    if (underbarrel) MeasureLauncherRaise(model,clips,round);
    // Where the support hand takes it to fire: its own trigger (a
    // "trigger_gl", "gl_trigger"); else the rear underside of its body, where
    // a GP-25's and an M203's triggers sit, ahead of the magazine; else its
    // round.
    {
        BoneBounds own_trigger, body;
        for (u16 id=0;id<count;++id)
        {
            LPCSTR name=model.LL_BoneName_dbg(id);
            if (!name || id==round || Descends(model,id,round)) continue;
            if (NameHasAny(name,VrNames().trigger_bones) && (strstr(name,"_gl") || strstr(name,"gl_")))
                model.EnumBoneVertices(own_trigger,id);
            else if (NameHas(name,"launcher")) model.EnumBoneVertices(body,id);
        }
        LPCSTR grip_from="its round";
        Fvector grip=m_profile.launcher_seat;
        if (own_trigger.count) { own_trigger.box.getcenter(grip); grip_from="its trigger"; }
        else if (body.count)
        {
            Fvector middle, extent; body.box.getcenter(middle); body.box.getsize(extent);
            grip.set(middle.x,body.box.min.y+0.3f*extent.y,body.box.min.z+0.15f*extent.z);
            grip_from="the rear underside of its body";
        }
        m_profile.launcher_fire_grip=grip;
        Note("launcher grip at %s (%.3f %.3f %.3f)",grip_from,grip.x,grip.y,grip.z);
    }
    // The barrel: a slider part the support hand opens to load and closes to
    // fire.
    Fbox barrel_box;
    if (barrel!=BI_NONE && m_profile.part_count<vr::max_parts && MeasureBone(model,barrel,barrel_box,true))
    {
        const int n=m_profile.part_count++;
        vr::PartDef& def=m_profile.parts[n];
        def=vr::PartDef{};
        def.kind=vr::PartSlider;
        def.pivot={bind[barrel].c.x,bind[barrel].c.y,bind[barrel].c.z};
        barrel_way.div(barrel_travel);
        def.axis={barrel_way.x,barrel_way.y,barrel_way.z};
        def.min=0.f; def.max=barrel_travel;
        def.open_at=0.8f*barrel_travel; def.closed_at=0.005f;
        Fvector middle; barrel_box.getcenter(middle);
        def.grab={middle.x,middle.y,middle.z}; def.grab_from=def.grab;
        def.box_min={barrel_box.min.x,barrel_box.min.y,barrel_box.min.z};
        def.box_max={barrel_box.max.x,barrel_box.max.y,barrel_box.max.z};
        def.grab_box=true;
        def.grab_radius=0.02f; def.release_distance=0.07f;
        def.max_speed=2.f;
        // An opened barrel stays where the hand left it.
        def.falls_closed=false;
        m_profile.part_bones[n]=model.LL_BoneName_dbg(barrel);
        m_profile.part_names[n]="launcher barrel";
        m_profile.part_from_animation[n]=false;
        m_profile.launcher_part=n;
    }
    Note("launcher loading from %s: %s goes in along (%.2f %.2f %.2f) (traced %.2f %.2f %.2f) to (%.3f %.3f %.3f)%s, "
        "mouth %.0f mm back%s%s",key,model.LL_BoneName_dbg(round),axis.x,axis.y,axis.z,traced.x,traced.y,traced.z,
        m_profile.launcher_seat.x,m_profile.launcher_seat.y,m_profile.launcher_seat.z,
        bind_seat ? "" : " (its place at the end of the reload)",m_profile.launcher_entry*1000.f,
        m_profile.launcher_part>=0 ? "; its barrel " : "",m_profile.launcher_part>=0 ? model.LL_BoneName_dbg(barrel) : "");
}
bool CVrWeaponInteraction::LauncherMode() const
{
    const auto* launcher=dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon);
    return launcher && launcher->m_bGrenadeMode;
}
bool CVrWeaponInteraction::LauncherLoading() const
{
    if (!m_profile.launcher_load) return false;
    if (dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon)) return LauncherMode();
    return m_mechanics.feed==vr::FeedKind::Muzzle && m_mechanics.vr_reload_supported;
}
void CVrWeaponInteraction::LauncherMouth(Fvector& mouth, Fvector& seat) const
{
    seat=m_profile.launcher_seat;
    mouth.mad(seat,m_profile.launcher_axis,-m_profile.launcher_entry);
    const int part=m_profile.launcher_part;
    if (part<0 || part>=m_profile.part_count) return;
    // Carried by the barrel where it is now.
    seat=F(vr::PartMove(m_profile.parts[part],m_parts[part].value,V(seat)));
    mouth=F(vr::PartMove(m_profile.parts[part],m_parts[part].value,V(mouth)));
}
bool CVrWeaponInteraction::LauncherClosed() const
{
    const int part=m_profile.launcher_part;
    return part<0 || part>=m_profile.part_count || m_parts[part].closed;
}
bool CVrWeaponInteraction::AnimatedHoldOnLauncher() const
{
    // The animation's support hand holds the launcher itself: its fist within
    // 6 cm of the launcher's round (GAMMA's M4 Siber idle on its M203 tube).
    // The AEK-971's idle on its GP-25 needs no body test since 0.23.2: its
    // hands are sampled from the idle matching the launcher (anm_idle_w_gl).
    if (!m_profile.launcher_load || !m_hands.authored[0].valid) return false;
    const Fvector& palm=m_hands.authored[0].palm;
    return palm.distance_to(m_profile.launcher_seat)<=0.06f;
}
bool CVrWeaponInteraction::InLauncherZone(const Fvector& local) const
{
    // Only round the launcher's own trigger (an M203's gl_trigger, a
    // GP-25's), within 3.5 cm of it: its tube and the handguard are the
    // fore-end, as everywhere else on the weapon.
    return m_profile.launcher_fire_grip && local.distance_to(*m_profile.launcher_fire_grip)<=0.035f;
}
bool CVrWeaponInteraction::SolveFreeHold(const Fmatrix& closed)
{
    // From where the controller closed (blended away in a tenth of a second
    // by SupportHandOverride) to the hold on the part under the palm.
    m_support_closed=closed;
    m_support_hand=closed;
    m_support_grab_time=Device.dwTimeGlobal;
    m_support_shape.reset();
    // Nothing measured: held where it closed.
    if (m_model_data.cloud.empty()) return true;
    vr::SupportHand hand;
    hand.centre=V(closed.c);
    hand.knuckles=V(Fvector().invert(closed.j));
    hand.axis=V(closed.k);
    const vr::SupportGripResult grip=vr::SolveSupportGrip(hand,HandOf(Role::Support)==1,vr::V3(0.f,0.f,1.f),
        [&](auto&& visit) { for (const Fvector& p:m_model_data.cloud) visit(V(p)); });
    if (!grip.valid)
    {
        if (vr::ContactDebug()>0)
            Note("support hand: nothing to hold where it closed (the back of the hand toward the weapon, or nothing "
                "in front of the palm): the hand stays free");
        return false;
    }
    // Each prism its own closed mesh (an inside test needs that), no field:
    // a few dozen triangles cost less to query than a field costs to build.
    auto shape=std::make_shared<VrSupportShape>();
    static unsigned versions=0;
    shape->version=++versions;
    for (int n=0;n<grip.prisms && shape->count<vr::support_grip::kMaxPrisms;++n)
    {
        const std::vector<vr::Tri> tris(grip.shape.begin()+grip.start[n],grip.shape.begin()+grip.start[n+1]);
        shape->prisms[shape->count].Build(tris,0.02f,false);
        if (!shape->prisms[shape->count].Empty()) ++shape->count;
    }
    m_support_shape=shape;
    Fmatrix& held=m_support_hand;
    held.identity();
    held.k=F(grip.hand.axis);
    held.j=F(grip.hand.knuckles);
    held.j.invert();
    held.i.crossproduct(held.j,held.k);
    held.c=F(grip.hand.centre);
    if (vr::ContactDebug()>0)
        Note("support hand: a hold of its own %s, turned %.0f deg round it, moved %.0f mm%s%s; part %.0f mm across, "
            "%.0f mm deep, %d points, %d prisms (%d for what stands out of it)",
            grip.along_bore ? "along the bore" : "along the hand",grip.turn*57.29578f,grip.moved*1000.f,
            grip.inside ? ", the controller inside it" : "",grip.blocked ? ", slid clear of what stands out of it" : "",
            grip.width*1000.f,grip.depth*1000.f,grip.points,shape->count,grip.obstacles);
    return true;
}
float CVrWeaponInteraction::ForendMiddleAt(float z, float fallback) const
{
    // Within 2 cm along the bore and 4 cm across it, from 6 cm under the bore
    // to 3 cm over it: the handguard round the barrel, not a launcher below.
    const float bore_y=m_profile.muzzle.y, bore_x=BoreX();
    float low=flt_max, high=-flt_max;
    unsigned used=0;
    for (const Fvector& p:m_model_data.cloud)
        if (_abs(p.z-z)<0.02f && _abs(p.x-bore_x)<0.04f && p.y>bore_y-0.06f && p.y<bore_y+0.03f)
        { low=std::min(low,p.y); high=std::max(high,p.y); ++used; }
    return used>=8 && high-low>0.01f ? 0.5f*(low+high) : fallback;
}
void CVrWeaponInteraction::MeasureLauncherRaise(IKinematics& model, VrClipSampler& clips, u16 round)
{
    // What the launcher's idle turns from the rifle's: a leaf sight raised
    // (GAMMA's Groza: launcher_scope folded 90 degrees in its idle, upright in
    // anm_idle_g), a safety turned off. Each part's pose against its parent
    // in either idle; not the round, nothing with no mesh, not a part that
    // moves away (only turned in place, 3 cm or less).
    const u16 count=model.LL_BoneCount();
    const VrSampledClip* rifle=clips.Idle();
    const VrSampledClip* launcher=clips.Bones()==count ? clips.Frames("anm_idle_g",1) : nullptr;
    if (!rifle || !launcher) return;
    struct Turned { u16 id; float angle; Fmatrix rest, up; };
    xr_vector<Turned> turned;
    for (u16 id=0;id<count;++id)
    {
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (parent>=count || id==round || Descends(model,id,round)) continue;
        Fmatrix rest, up;
        rest.mul_43(Fmatrix().invert(rifle->At(0,parent)),rifle->At(0,id));
        up.mul_43(Fmatrix().invert(launcher->At(0,parent)),launcher->At(0,id));
        // Turned (and carried a little: GAMMA's M4 Siber gl_sight swings 90
        // degrees about a pivot off its origin, 6 cm), a sight's or the
        // launcher's own part.
        if (rest.c.distance_to(up.c)>0.10f) continue;
        LPCSTR name=model.LL_BoneName_dbg(id);
        bool launcher_part=name && (NameHas(name,"sight") || NameHas(name,"scope") || NameHas(name,"gl") ||
            NameHas(name,"launcher") || NameHas(name,"pred"));
        for (u16 a=parent;a<count && !launcher_part;a=model.LL_GetData(a).GetParentID())
            if (LPCSTR up_name=model.LL_BoneName_dbg(a)) launcher_part=NameHas(up_name,"launcher");
        if (!launcher_part) continue;
        const float trace=rest.i.dotproduct(up.i)+rest.j.dotproduct(up.j)+rest.k.dotproduct(up.k);
        const float angle=acosf(clampr((trace-1.f)*0.5f,-1.f,1.f));
        Fbox box;
        if (angle<deg2rad(15.f) || !MeasureBone(model,id,box,true)) continue;
        turned.push_back({id,angle,rest,up});
    }
    std::sort(turned.begin(),turned.end(),[](const Turned& a, const Turned& b) { return a.angle>b.angle; });
    for (size_t n=0;n<turned.size() && n<2;++n)
    {
        m_profile.launcher_raise_bones[n]=model.LL_BoneName_dbg(turned[n].id);
        m_profile.launcher_raise_rest[n]=turned[n].rest;
        m_profile.launcher_raise_up[n]=turned[n].up;
        Note("%s turns %.0f deg in the launcher's idle: raised while the launcher is held",
            model.LL_BoneName_dbg(turned[n].id),rad2deg(turned[n].angle));
    }
}
void CVrWeaponInteraction::PoseLauncherRaise(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    // Each raised part between its rifle and launcher idle poses, against its
    // parent as posed now, carrying what hangs from it.
    const u16 count=model.LL_BoneCount();
    for (int n=0;n<2;++n)
    {
        const shared_str& name=m_profile.launcher_raise_bones[n];
        if (!name.size()) continue;
        const u16 id=model.LL_BoneID(name.c_str());
        if (id>=count || id>=poses.size()) continue;
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (parent>=count) continue;
        Fmatrix now; now.mul_43(poses[parent],BlendPose(m_profile.launcher_raise_rest[n],
            m_profile.launcher_raise_up[n],vr::SmoothStep(m_launcher_raise)));
        PutBone(model,poses,id,now);
    }
}
LPCSTR CVrWeaponInteraction::HeldRoundBone() const
{
    if (m_profile.launcher_round_bone.size() && (LauncherLoading() || Underbarrel()))
        return m_profile.launcher_round_bone.c_str();
    if (m_profile.cylinder && m_profile.chamber_bones[0].size()) return m_profile.chamber_bones[0].c_str();
    return nullptr;
}
void CVrWeaponInteraction::SyncCylinder()
{
    // The weapon's live rounds are the live chambers: set up again for another
    // chamber count (a draw), else matched where they are (the game's own
    // changes), so an open cylinder stays open and loaded chambers stay put.
    const int chambers=m_weapon.iMagazineSize;
    const int live=int(m_weapon.m_magazine.size());
    if (m_cylinder.count!=std::min(chambers,vr::max_chambers))
    {
        // Each chamber with its round's type, in firing order.
        xr_vector<int> types;
        for (const CCartridge& round:m_weapon.m_magazine) types.push_back(int(round.m_LocalAmmoType));
        m_cylinder.Reset(chambers,live,types.empty() ? nullptr : types.data());
        m_swing_angle=0.f;
    }
    else if (m_cylinder.Live()!=live)
    {
        Note("cylinder: %d live chambers but %d rounds in the weapon; matched",m_cylinder.Live(),live);
        m_cylinder.Match(live);
    }
    // Each live chamber names a round the list still has (vr::Cylinder::
    // Reconcile): the game's own changes take rounds off the list's end, not
    // out of the chambers Match empties.
    int types[vr::max_chambers];
    int n=0;
    for (const CCartridge& round:m_weapon.m_magazine)
        if (n<vr::max_chambers) types[n++]=int(round.m_LocalAmmoType);
    m_cylinder.Reconcile(types,n);
}
void CVrWeaponInteraction::InteractCylinder(CActor& actor, const Handling& h)
{
    SyncCylinder();
    const float dt=clampr(Device.fTimeDelta,0.f,0.1f);
    const Fvector centre=Point(h.world,m_profile.cylinder_open_centre);
    const bool hinged=m_hinge.valid && m_hinge.visual==m_profile.visual;
    const bool at_pouch=h.support_valid && Near(h.support_hand.c,VrPouchPoint(actor),vr_pouch_reach);
    // Worked by gestures only (the user, 2026-11-27: 0.25.0's hinge physics
    // was too unpredictable). A opens it; with the muzzle
    // 30 degrees up or more, a shake empties it; with the muzzle lower, a
    // flick of the wrist shuts it. Not while loading (a round in the support
    // hand, or within 0.8 s of one taken, put in or taken out, or of the
    // shake): the wrist's turn then is no flick.
    if (h.feed_button && !m_feed_button && m_cylinder.Open())
    {
        PlayHandling(SoundCoverOpen,centre);
        vr::HandHaptic(HandOf(Role::Weapon),0.3f);
        Note("cylinder opened by A");
    }
    const float muzzle_up=h.world.k.y;
    if (m_cylinder.open && m_cylinder_amount>=0.9f && m_cylinder.Count(vr::ChamberEmpty)<m_cylinder.count &&
        vr::ShakeEmpties(muzzle_up,m_hand_velocity[1].magnitude(),m_hand_angular[1].magnitude()))
    {
        EmptyCylinder(h.world,0.5f);
        // The shake's own swing back down is no flick: the wrist must rest first.
        m_cylinder.settled=false;
        vr::HandHaptic(HandOf(Role::Weapon),0.3f);
    }
    const bool loading=m_shell_held || Device.dwTimeGlobal-m_cylinder_busy<800;
    if (m_cylinder.Step(dt,loading ? 0.f : m_hand_angular[1].magnitude(),muzzle_up)<0)
    {
        PlayHandling(SoundCoverClose,centre);
        vr::HandHaptic(HandOf(Role::Weapon),0.3f);
        Note("cylinder shut by a flick");
    }
    m_cylinder_amount=clampr(m_cylinder_amount+(m_cylinder.open ? dt : -dt)/0.15f,0.f,1.f);
    // A part on a measured hinge turns along that hinge's arc (PoseCylinder).
    const float eased=vr::SmoothStep(m_cylinder_amount);
    m_swing_angle=hinged ? eased*m_hinge.max_angle : 0.f;
    // The support trigger on one chamber of the open cylinder (within 3 cm of
    // its round, the muzzle low): that round alone comes out, a live round
    // into the hand (it can go into another chamber, or back to the inventory
    // when let go), a fired case falls away. With the muzzle 50 degrees up or
    // more, the shake above empties it.
    int on_chamber=-1;
    if (m_cylinder.open && m_cylinder_amount>=0.9f && h.support_valid && h.mag_trigger && !m_mag_trigger && !m_shell_held)
    {
        float nearest=0.03f;
        for (int c=0;c<m_cylinder.count;++c)
        {
            if (m_cylinder.chambers[c]==vr::ChamberEmpty) continue;
            const float d=h.support_hand.c.distance_to(Point(h.world,m_profile.chamber_open[c]));
            if (d<nearest) { nearest=d; on_chamber=c; }
        }
    }
    if (on_chamber>=0 && h.world.k.y<vr::eject_muzzle_up)
    {
        const Fvector at=Point(h.world,m_profile.chamber_open[on_chamber]);
        if (m_cylinder.chambers[on_chamber]==vr::ChamberLive && !m_weapon.m_magazine.empty())
        {
            // Back to the inventory, and held: pushed into a chamber it is
            // taken from there again. The round of that chamber, not the
            // list's last (another chamber's, perhaps of another type).
            const int at=vr::PickRound(m_weapon.m_magazine,m_cylinder.RoundIn(on_chamber),
                [](const CCartridge& round) { return int(round.m_LocalAmmoType); });
            xr_vector<CCartridge> round(1,m_weapon.m_magazine[at]);
            m_weapon.m_magazine.erase(m_weapon.m_magazine.begin()+at);
            m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
            ReturnCartridges(round);
            m_shell_held=true;
            m_round_clear=false;
            m_supporting=m_support_cup=false;
            Note("round taken out of chamber %d",on_chamber+1);
        }
        else
        {
            // The case falls out of the chamber.
            Fvector velocity=m_hand_velocity[1];
            velocity.y-=0.2f;
            ThrowChamber(on_chamber,h.world,false,velocity);
            Note("case taken out of chamber %d",on_chamber+1);
        }
        m_cylinder.Unload(on_chamber);
        m_cylinder_busy=Device.dwTimeGlobal;
        PlayHandling(SoundRoundOut,at);
        vr::HandHaptic(HandOf(Role::Support),0.15f);
    }
    const bool press=(h.mag_trigger && !m_mag_trigger) || (h.grip[0] && !m_grip[0]);
    const bool room=m_cylinder.Count(vr::ChamberEmpty)>0;
    // A live round thrown out and lying about (or still falling): the support
    // hand takes it (either control within 6 cm), to load again if the
    // cylinder is open with room; it is already back in the inventory.
    if (!m_shell_held && h.support_valid && press && !at_pouch)
    {
        auto nearest=m_props.end();
        float best=0.06f;
        for (auto it=m_props.begin();it!=m_props.end();++it)
        {
            if (!it->live || !it->shell) continue;
            Fmatrix at; it->shell->GetGlobalTransformDynamic(&at);
            const float d=h.support_hand.c.distance_to(Point(at,it->box_center));
            if (d<best) { best=d; nearest=it; }
        }
        if (nearest!=m_props.end())
        {
            RetireProp(*nearest);
            m_props.erase(nearest);
            if (m_cylinder.open && room && m_weapon.VrHasShell())
            {
                m_shell_held=true; m_round_clear=true; m_supporting=m_support_cup=false;
                m_cylinder_busy=Device.dwTimeGlobal;
            }
            PlayHandling(SoundRoundOut,h.support_hand.c);
            vr::HandHaptic(HandOf(Role::Support),0.12f);
            Note("a loose round picked up%s",m_shell_held ? " to load" : "");
        }
    }
    // A round from the pouch (either support control there), with an empty
    // chamber to take it; let go, it goes back.
    if (!m_shell_held && h.support_valid && press && Near(h.support_hand.c,VrPouchPoint(actor),vr_pouch_reach) &&
        !VrHandsHoldItem(actor,HandOf(Role::Support)))
    {
        const bool has=m_weapon.VrHasShell();
        if (has && room)
        {
            m_shell_held=true; m_round_clear=true; m_supporting=m_support_cup=false;
            m_cylinder_busy=Device.dwTimeGlobal;
            vr::HandHaptic(HandOf(Role::Support),0.12f);
        }
        else vr::HandHaptic(HandOf(Role::Support),0.04f);
    }
    if (m_shell_held && (!h.support_valid || !h.mag_hold) && !m_round_slide.GoesHome(m_round_line.out)) m_shell_held=false;
    if (!m_shell_held || !m_cylinder.open || m_cylinder_amount<0.9f) { m_round_slide=vr::RoundSlide(); return; }
    // Pushed into an empty chamber of the open cylinder, along it.
    Fmatrix pose;
    const Fvector held=ShellHandPose(pose) ? Point(pose,RoundCentre()) : h.support_hand.c;
    if (!m_round_clear)
    {
        float nearest=flt_max;
        for (int c=0;c<m_cylinder.count;++c)
            nearest=std::min(nearest,held.distance_to(Point(h.world,m_profile.chamber_open[c])));
        m_round_clear=nearest>0.05f;
        return;
    }
    // Into the hole it is pushed into: the chamber whose axis the round is on
    // (vr::ChamberAt), and only if that one is empty; never the nearest empty
    // one within a few cm, which filled a neighbour of the hole it was in.
    // Its nose in, it stays in that one.
    float mouths[vr::max_chambers][3];
    for (int c=0;c<m_cylinder.count;++c)
    {
        const Fvector& m=m_profile.chamber_open[c];
        mouths[c][0]=m.x; mouths[c][1]=m.y; mouths[c][2]=m.z;
    }
    const float length=RoundLength()+0.004f;
    if (!m_round_slide.guided)
    {
        const Fvector local=Local(h.world,held);
        const float round[3]={local.x,local.y,local.z};
        const int c=vr::ChamberAt(mouths,m_cylinder.count,round,length+0.02f);
        float normal[3], spacing=0.f;
        if (c>=0 && m_cylinder.chambers[c]==vr::ChamberEmpty && vr::RingAxis(mouths,m_cylinder.count,normal,spacing))
        {
            m_round_line.launcher=false;
            m_round_line.chamber=c;
            m_round_line.seat=m_profile.chamber_open[c];
            // Nose first: toward the muzzle.
            m_round_line.axis.set(normal[0],normal[1],normal[2]);
            if (m_round_line.axis.z<0.f) m_round_line.axis.invert();
            m_round_line.length=length;
            m_round_line.out=0.5f*length;
        }
        else if (m_round_slide.in<=0.f) return;
        else { m_round_slide.LetGo(clampr(Device.fTimeDelta,0.f,0.05f)); return; }
    }
    const vr::RoundSlideEvent slid=SlideRound(h.world,h.support_valid && h.mag_hold,held,0.012f,0.03f);
    if (slid==vr::RoundSlideDropped) m_shell_held=false;
    const int c=m_round_line.chamber;
    if (slid!=vr::RoundSlideSeated || c<0 || c>=m_cylinder.count || m_cylinder.chambers[c]!=vr::ChamberEmpty ||
        !m_weapon.VrLoadShell()) return;
    m_round_slide=vr::RoundSlide();
    // VrLoadShell put the round at the list's end: this chamber's type.
    m_cylinder.Load(c,int(m_weapon.m_magazine.back().m_LocalAmmoType));
    m_cylinder_busy=Device.dwTimeGlobal;
    PlayHandling(SoundShellIn,held);
    m_shell_held=false;
    vr::HandHaptic(HandOf(Role::Support),0.2f);
    Note("round into chamber %d (%d live)",c+1,m_cylinder.Live());
}
void CVrWeaponInteraction::PoseCylinder(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    // Swung out as far as it is open: each part the reload moves to open it
    // turns from where it is toward its open pose against its parent,
    // carrying what hangs from it; rounds the cylinder holds without hanging
    // from it (a top-break's, bound to the frame) ride the cylinder.
    // Shut, each sits as the idle has it (where the RSh-12's cylinder is put).
    if (!m_profile.cylinder) return;
    const u16 count=model.LL_BoneCount();
    const u16 cylinder=model.LL_BoneID(m_profile.cylinder_bone.c_str());
    if (cylinder>=count || cylinder>=poses.size()) return;
    const Fmatrix cylinder_before=poses[cylinder];
    // On its hinge: the part turns about it by the swing's angle exactly (a
    // blend of the end poses cut the arc's corner); what else the reload
    // moves goes as far along as the part.
    const bool hinged=m_hinge.valid && m_hinge.visual==m_profile.visual;
    const float t=hinged ? clampr(m_swing_angle/m_hinge.max_angle,0.f,1.f) : vr::SmoothStep(m_cylinder_amount);
    for (int n=0;n<6;++n)
    {
        const shared_str& name=m_profile.open_bones[n];
        if (!name.size()) continue;
        const u16 id=model.LL_BoneID(name.c_str());
        if (id>=count || id>=poses.size()) continue;
        const u16 parent=model.LL_GetData(id).GetParentID();
        if (parent>=count) continue;
        const Fmatrix& rest=m_profile.open_rest[n];
        Fmatrix local;
        if (n==0 && hinged) local.mul_43(HingeTurn(m_hinge.axis_l,m_hinge.pivot_l,m_swing_angle),rest);
        else local=BlendPose(rest,m_profile.open_local[n],t);
        Fmatrix target; target.mul_43(poses[parent],local);
        PutBone(model,poses,id,target);
    }
    Fmatrix ride; ride.mul_43(poses[cylinder],Fmatrix().invert(cylinder_before));
    for (int c=0;c<vr::max_chambers;++c)
        for (const shared_str* name:{&m_profile.chamber_bones[c],&m_profile.chamber_tips[c]})
        {
            if (!name->size()) continue;
            const u16 id=model.LL_BoneID(name->c_str());
            if (id>=count || id>=poses.size() || Descends(model,id,cylinder)) continue;
            MoveSubtree(model,poses,id,ride);
        }
}
Fmatrix CVrWeaponInteraction::HingeTurn(const Fvector& axis, const Fvector& pivot, float angle)
{
    // Each basis vector turned about the axis (right-handed), and the pivot
    // kept where it is.
    const float c=_cos(angle), s=_sin(angle);
    Fmatrix m; m.identity();
    Fvector* rows[3]={&m.i,&m.j,&m.k};
    for (int e=0;e<3;++e)
    {
        Fvector v; v.set(e==0 ? 1.f : 0.f,e==1 ? 1.f : 0.f,e==2 ? 1.f : 0.f);
        const float along=v.dotproduct(axis);
        Fvector perp; perp.mad(v,axis,-along);
        Fvector side; side.crossproduct(axis,perp);
        rows[e]->set(axis).mul(along).mad(perp,c).mad(side,s);
    }
    Fvector turned; m.transform_dir(turned,pivot);
    m.c.sub(pivot,turned);
    return m;
}
void CVrWeaponInteraction::MeasureCylinderHinge(IKinematics& model, const xr_vector<Fmatrix>& poses,
    const xr_vector<Fmatrix>& bind)
{
    // The reload's opening of the cylinder (MeasureRevolver's open pose of
    // the part it moves most, against its parent) as a turn about one axis
    // through one point: a top-break's barrel tips about a hinge across the
    // frame, a swing-out's crane about one along the bore. Where that part's
    // weight is (its mesh with what hangs from it) is what gravity and the
    // gun's motion swing. A part that slides rather than turns gets no hinge:
    // flicks open and shut it.
    m_hinge=CylinderHinge{};
    m_hinge.measured=true;
    m_hinge.visual=m_profile.visual;
    const u16 count=model.LL_BoneCount();
    if (bind.size()<count || poses.size()<count) return;
    const auto boxed=[](const Fbox& box, Fvector& centre, Fvector& half)
    {
        box.getcenter(centre);
        box.getsize(half); half.mul(0.5f);
        half.set(std::max(half.x,0.003f),std::max(half.y,0.003f),std::max(half.z,0.003f));
    };
    for (int c=0;c<vr::max_chambers;++c)
    {
        const u16 id=BoneNamed(model,m_profile.chamber_bones[c]);
        Fbox box;
        if (id>=count) continue;
        if (MeasureBone(model,id,box,true)) boxed(box,m_hinge.live_center[c],m_hinge.live_half[c]);
        if (MeasureBone(model,id,box,false)) boxed(box,m_hinge.case_center[c],m_hinge.case_half[c]);
    }
    const u16 id=BoneNamed(model,m_profile.open_bones[0]);
    const u16 parent=id<count ? model.LL_GetData(id).GetParentID() : u16(BI_NONE);
    if (id>=count || parent>=count)
    {
        Note("revolver hinge: no opening part; it swings between the reload's poses");
        return;
    }
    Fmatrix turn; turn.mul_43(m_profile.open_local[0],Fmatrix().invert(m_profile.open_rest[0]));
    // The axis: what the turn leaves where it is, across the two most moved
    // basis vectors' displacement.
    Fvector moved[3];
    for (int e=0;e<3;++e)
    {
        Fvector v; v.set(e==0 ? 1.f : 0.f,e==1 ? 1.f : 0.f,e==2 ? 1.f : 0.f);
        turn.transform_dir(moved[e],v);
        moved[e].sub(v);
    }
    Fvector axis{}; float best=0.f;
    for (int a=0;a<3;++a)
        for (int b=a+1;b<3;++b)
        {
            Fvector n; n.crossproduct(moved[a],moved[b]);
            if (n.square_magnitude()>best) { best=n.square_magnitude(); axis=n; }
        }
    if (best<1e-8f)
    {
        Note("revolver hinge: %s does not turn to open; it swings between the reload's poses",m_profile.open_bones[0].c_str());
        return;
    }
    axis.normalize();
    Fvector u; u.crossproduct(axis,_abs(axis.y)<0.9f ? Fvector().set(0.f,1.f,0.f) : Fvector().set(1.f,0.f,0.f));
    u.normalize();
    Fvector w; w.crossproduct(axis,u);
    Fvector v; turn.transform_dir(v,u);
    float c=v.dotproduct(u), s=v.dotproduct(w);
    float angle=atan2f(s,c);
    if (angle<0.f) { axis.invert(); w.invert(); s=-s; angle=-angle; }
    // The pivot: the point the turn leaves on its axis.
    const float tx=turn.c.dotproduct(u), ty=turn.c.dotproduct(w);
    const float den=_sqr(1.f-c)+_sqr(s);
    Fvector pivot; pivot.set(0.f,0.f,0.f);
    if (den>1e-6f) pivot.mad(u,((1.f-c)*tx-s*ty)/den).mad(w,(s*tx+(1.f-c)*ty)/den);
    Fvector off; turn.transform_tiny(off,pivot); off.sub(pivot);
    const float fit=_sqrt(std::max(0.f,off.square_magnitude()-_sqr(off.dotproduct(axis))));
    const Fmatrix& frame=poses[parent];
    m_hinge.axis_l=axis; m_hinge.pivot_l=pivot; m_hinge.max_angle=angle;
    frame.transform_dir(m_hinge.axis,axis); m_hinge.axis.normalize_safe();
    frame.transform_tiny(m_hinge.pivot,pivot);
    Fbox box;
    if (MeasureBone(model,id,box,true))
    {
        Fvector centre; box.getcenter(centre);
        Fvector own; Fmatrix().invert(bind[id]).transform_tiny(own,centre);
        Fvector rest; m_profile.open_rest[0].transform_tiny(rest,own);
        frame.transform_tiny(m_hinge.mass,rest);
    }
    else HingeTurn(m_hinge.axis,m_hinge.pivot,-angle).transform_tiny(m_hinge.mass,m_profile.cylinder_open_centre);
    m_hinge.top_break=_abs(m_hinge.axis.x)>=0.7f;
    HingeTurn(m_hinge.axis,m_hinge.pivot,angle).transform_dir(m_hinge.rear_open,Fvector().set(0.f,0.f,-1.f));
    Fvector arm; arm.sub(m_hinge.mass,m_hinge.pivot); arm.mad(m_hinge.axis,-arm.dotproduct(m_hinge.axis));
    m_hinge.valid=angle>=deg2rad(15.f) && fit<=0.01f;
    Note("revolver hinge: %s %s %.0f deg about (%.2f %.2f %.2f) through (%.3f %.3f %.3f), its weight %.0f mm off it; "
        "fit %.1f mm%s",m_profile.open_bones[0].c_str(),m_hinge.top_break ? "tips (top-break)" : "swings out",
        rad2deg(angle),m_hinge.axis.x,m_hinge.axis.y,m_hinge.axis.z,m_hinge.pivot.x,m_hinge.pivot.y,m_hinge.pivot.z,
        arm.magnitude()*1000.f,fit*1000.f,m_hinge.valid ? "" : "; no hinge, it swings between the reload's poses");
}
void CVrWeaponInteraction::ThrowChamber(int chamber, const Fmatrix& world, bool live, const Fvector& velocity)
{
    if (chamber<0 || chamber>=vr::max_chambers || !m_chamber_frames || !m_hinge.measured ||
        !m_profile.chamber_bones[chamber].size()) return;
    const Fvector& centre=live ? m_hinge.live_center[chamber] : m_hinge.case_center[chamber];
    const Fvector& half=live ? m_hinge.live_half[chamber] : m_hinge.case_half[chamber];
    if (half.square_magnitude()<EPS_S) return;
    // From where the chamber's round is drawn, tumbling a little.
    Fmatrix pose; pose.mul_43(world,m_chamber_frame[chamber]);
    Fvector spin=m_hand_angular[1];
    spin.add(Fvector().set(::Random.randF(-8.f,8.f),::Random.randF(-8.f,8.f),::Random.randF(-8.f,8.f)));
    DropProp prop;
    prop.shell=CreateBoxShell(centre,half,live ? 0.015f : 0.008f,pose,velocity,spin);
    if (!prop.shell) return;
    prop.part=m_profile.chamber_bones[chamber];
    if (!live) prop.hide=m_profile.chamber_tips[chamber];
    prop.live=live;
    prop.own_box=true;
    prop.box_center=centre;
    prop.box_half=half;
    PushProp(prop);
}
void CVrWeaponInteraction::EmptyCylinder(const Fmatrix& world, float speed)
{
    // Out of the back of the chambers, wherever the open cylinder has them
    // facing; each round and case flies on its own, live rounds back to the
    // inventory (a support hand can take one lying about to load).
    Fvector rear;
    if (m_hinge.valid) world.transform_dir(rear,
        Fvector().set(HingeTurn(m_hinge.axis,m_hinge.pivot,m_swing_angle).k).invert());
    else rear.set(world.k).invert();
    rear.normalize_safe();
    xr_vector<CCartridge> rounds;
    int live=0, spent=0;
    for (int c=0;c<m_cylinder.count;++c)
    {
        const vr::ChamberState state=m_cylinder.chambers[c];
        if (state==vr::ChamberEmpty) continue;
        const bool round=state==vr::ChamberLive && !m_weapon.m_magazine.empty();
        if (round)
        {
            // This chamber's own round (the list keeps no chamber order).
            const int at=vr::PickRound(m_weapon.m_magazine,m_cylinder.RoundIn(c),
                [](const CCartridge& cartridge) { return int(cartridge.m_LocalAmmoType); });
            rounds.push_back(m_weapon.m_magazine[at]);
            m_weapon.m_magazine.erase(m_weapon.m_magazine.begin()+at);
            ++live;
        }
        else ++spent;
        Fvector velocity=m_hand_velocity[1];
        velocity.mad(rear,speed*::Random.randF(0.8f,1.2f));
        velocity.add(Fvector().set(::Random.randF(-0.15f,0.15f),::Random.randF(-0.1f,0.1f),::Random.randF(-0.15f,0.15f)));
        ThrowChamber(c,world,round,velocity);
        m_cylinder.chambers[c]=vr::ChamberEmpty;
    }
    m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
    if (!rounds.empty()) ReturnCartridges(rounds);
    m_cylinder_busy=Device.dwTimeGlobal;
    PlayHandling(SoundCylinderEject,Point(world,m_profile.cylinder_open_centre));
    Note("cylinder emptied: %d rounds and %d cases out",live,spent);
}
bool CVrWeaponInteraction::LauncherLoadOpen() const
{
    const int part=m_profile.launcher_part;
    return part<0 || part>=m_profile.part_count || m_parts[part].open;
}
bool CVrWeaponInteraction::Underbarrel() const
{
    const auto* launcher=dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon);
    return launcher && !launcher->m_bGrenadeMode && m_profile.launcher_load && m_weapon.IsGrenadeLauncherAttached();
}
shared_str CVrWeaponInteraction::HeldRoundSection() const
{
    if (Underbarrel())
        if (const auto* launcher=dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon)) return launcher->VrGrenadeSection();
    return m_weapon.m_ammoTypes.empty() ? shared_str() : m_weapon.m_ammoTypes[PouchAmmo()];
}
void CVrWeaponInteraction::ReleaseLauncherGrip(LPCSTR why)
{
    if (!m_launcher_held) return;
    m_launcher_held=false;
    if (vr::ContactDebug()>0 && why) Note("launcher grip let go: %s",why);
}
void CVrWeaponInteraction::UpdateLauncherGrip(CActor& actor, const Handling& h)
{
    // The support hand's Grip closing within 3.5 cm of the launcher's grip
    // takes the launcher: it holds the weapon there, as on the fore-end,
    // and its trigger is the launcher's. Elsewhere the Grip takes the
    // fore-end as before.
    // The launcher's sight rises while it is held (a quarter second).
    m_launcher_raise=clampr(m_launcher_raise+(m_launcher_held ? 4.f : -4.f)*Device.fTimeDelta,0.f,1.f);
    if (!Underbarrel() || !m_profile.launcher_fire_grip) { ReleaseLauncherGrip("no launcher"); return; }
    if (m_launcher_held)
    {
        // Kept however the wrist turns: only the Grip opening, tracking
        // lost, the hold ended or the hands genuinely parting let go.
        const float span=h.support_hand.c.distance_to(h.weapon_hand.c);
        LPCSTR why=!h.support_valid ? "tracking lost" : !h.grip[0] ? "Grip released" :
            !m_supporting ? "the hold ended" : m_mechanism.held>=0 || m_shell_held ? "the hand took something" :
            _abs(span-m_launcher_span)>0.2f ? "the hands parted" : nullptr;
        if (why)
        {
            ReleaseLauncherGrip(why);
            if (h.grip[0] && h.support_valid) m_supporting=m_support_cup=false;
            vr::HandHaptic(HandOf(Role::Support),0.08f);
        }
        return;
    }
    // Over the launcher's grip, before the Grip closes: a tick as the hand
    // comes into it, so which grab it will be is felt, not guessed.
    const bool free_hand=h.support_valid && !m_supporting && m_mechanism.held<0 && !m_shell_held && !m_racking &&
        !VrHandsHoldItem(actor,HandOf(Role::Support));
    const bool hover=free_hand && InLauncherZone(Local(h.world,h.support_hand.c));
    if (hover && !m_launcher_hover) vr::HandHaptic(HandOf(Role::Support),0.06f);
    m_launcher_hover=hover;
    if (!h.support_valid || !h.grip[0] || m_grip[0] || h.on_part || m_mechanism.held>=0 || m_shell_held || m_racking ||
        VrHandsHoldItem(actor,HandOf(Role::Support)) || Near(h.support_hand.c,VrPouchPoint(actor),vr_pouch_reach)) return;
    const Fvector local=Local(h.world,h.support_hand.c);
    const bool zone=InLauncherZone(local);
    if (vr::ContactDebug()>0)
        Note("support grip at (%.3f %.3f %.3f): %s (its trigger %.0f mm away)",local.x,local.y,local.z,
            zone ? "the launcher" : "not the launcher",local.distance_to(*m_profile.launcher_fire_grip)*1000.f);
    if (!zone) return;
    DetectSupport(h.weapon_hand.c,Point(h.world,m_profile.muzzle),h.world.k,h.support_hand.c);
    m_supporting=true;
    m_support_cup=m_support_barrels=false;
    m_launcher_held=true;
    m_launcher_span=h.support_hand.c.distance_to(h.weapon_hand.c);
    m_launcher_hand.mul_43(Fmatrix().invert(h.world),h.support_hand);
    vr::HandHaptic(HandOf(Role::Support),0.15f);
    if (vr::ContactDebug()>0) Note("launcher taken by the support hand (%d loaded)",
        dynamic_cast<CWeaponMagazinedWGrenade&>(m_weapon).VrGrenadeCount());
}
void CVrWeaponInteraction::FireLauncher(const Handling& h, bool weapon_trigger)
{
    // The launcher hand's trigger fires the launcher, never the rifle; with
    // the weapon hand's trigger already down this pull does nothing.
    if (!m_launcher_held || !h.mag_trigger || m_mag_trigger || weapon_trigger) return;
    auto* launcher=dynamic_cast<CWeaponMagazinedWGrenade*>(&m_weapon);
    auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!launcher || !actor || !ActorMayFire(*actor)) return;
    if (actor->is_safemode()) { actor->set_safemode(false); return; }
    if (launcher->VrGrenadeCount()<1 || !LauncherClosed() || !launcher->VrFireLauncher())
    {
        m_weapon.OnEmptyClick();
        vr::HandHaptic(HandOf(Role::Support),0.05f);
        return;
    }
    vr::HandHaptic(HandOf(Role::Support),0.6f);
    vr::HandHaptic(HandOf(Role::Weapon),0.4f);
    if (vr::ContactDebug()>0) Note("launcher fired by the support hand");
}
void CVrWeaponInteraction::InteractLauncher(CActor& actor, const Handling& h)
{
    // One round at a time from the pouch, only while the launcher has room
    // for it (as shells are taken): with either support-hand control there,
    // or, for a launcher beside a selected rifle, with the Grip (its trigger
    // there draws a rifle magazine).
    auto* underbarrel=Underbarrel() ? dynamic_cast<CWeaponMagazinedWGrenade*>(&m_weapon) : nullptr;
    const bool grip_press=h.grip[0] && !m_grip[0];
    const bool press=underbarrel ? grip_press : (h.mag_trigger && !m_mag_trigger) || grip_press;
    const bool room=underbarrel ? underbarrel->VrGrenadeCount()<1 : int(m_weapon.m_magazine.size())<m_weapon.iMagazineSize;
    const bool hand_free=!underbarrel || (m_mechanism.held<0 && !m_launcher_held && !m_racking);
    if (!m_shell_held && hand_free && h.support_valid && press && Near(h.support_hand.c,VrPouchPoint(actor),vr_pouch_reach) &&
        !VrHandsHoldItem(actor,HandOf(Role::Support)))
    {
        const bool has=underbarrel ? underbarrel->VrHasGrenade() : m_weapon.VrHasShell();
        if (has && room)
        {
            m_shell_held=true;
            m_supporting=m_support_cup=false;
            vr::HandHaptic(HandOf(Role::Support),0.12f);
        }
        else vr::HandHaptic(HandOf(Role::Support),0.04f);
        if (vr::ContactDebug()>0)
            Note("launcher: pouch press: rounds in inventory %d, room %d (%u/%d)%s",int(has),int(room),
                unsigned(m_weapon.m_magazine.size()),m_weapon.iMagazineSize,has && room ? "; round taken" : "");
    }
    // Let go: it goes back into the pouch (nothing was taken from the
    // inventory yet), unless it rode the bore past the mouth: then it slides
    // on home. An M203's barrel slid open first: its breech is closed
    // otherwise.
    const bool open=room && LauncherLoadOpen();
    if (m_shell_held && (!h.support_valid || !h.mag_hold) && !(open && m_round_slide.GoesHome(m_round_line.out)))
        m_shell_held=false;
    if (!m_shell_held || !open) { m_round_slide=vr::RoundSlide(); return; }
    Fmatrix pose;
    const Fvector held=ShellHandPose(pose) ? Point(pose,RoundCentre()) : h.support_hand.c;
    // Nose first into the mouth, then along the bore with the hand to the
    // seat (vr::StepRoundSlide).
    Fvector mouth;
    LauncherMouth(mouth,m_round_line.seat);
    m_round_line.launcher=true;
    m_round_line.axis=m_profile.launcher_axis;
    m_round_line.out=0.05f;
    m_round_line.length=m_profile.launcher_entry+m_round_line.out;
    if (vr::ContactDebug()>0 && Device.dwTimeGlobal-m_debug_time>500 &&
        held.distance_to(Point(h.world,m_round_line.seat))<0.25f)
    {
        m_debug_time=Device.dwTimeGlobal;
        Note("launcher: round %.0f mm from the seat, %.0f mm from the mouth",
            held.distance_to(Point(h.world,m_round_line.seat))*1000.f,held.distance_to(Point(h.world,mouth))*1000.f);
    }
    if (SlideRound(h.world,h.support_valid && h.mag_hold,held,0.04f,0.07f)!=vr::RoundSlideSeated) return;
    m_round_slide=vr::RoundSlide();
    if (!(underbarrel ? underbarrel->VrLoadGrenade() : m_weapon.VrLoadShell())) return;
    PlayHandling(SoundShellIn,held);
    m_shell_held=false;
    vr::HandHaptic(HandOf(Role::Support),0.25f);
    Note("launcher loaded by hand (%d/%d)",underbarrel ? underbarrel->VrGrenadeCount() : int(m_weapon.m_magazine.size()),
        underbarrel ? 1 : m_weapon.iMagazineSize);
}

struct CVrWeaponInteraction::Measured
{
    Profile profile;
    bool basic_magazine=false;
    ModelMeasurements model;
};

xr_map<xr_string,std::shared_ptr<const CVrWeaponInteraction::Measured>>& CVrWeaponInteraction::MeasuredCache()
{
    static xr_map<xr_string,std::shared_ptr<const Measured>> cache;
    return cache;
}

namespace
{
// Whether a HUD model and every motion file it names exist, found as the
// model pool and CKinematicsAnimated::Load find them ($level$, then
// $game_meshes$). Both treat a missing one as fatal; a weapon section the
// game never spawns (GAMMA keeps some, e.g. wpn_ak74u_ps01) may name one.
// missing: the first file not found.
bool HudModelLoadable(LPCSTR visual, xr_string& missing)
{
    string_path name, fn;
    if (!strext(visual)) strconcat(sizeof(name),name,visual,".ogf");
    else xr_strcpy(name,visual);
    IReader* file=FS.exist(visual) ? FS.r_open(visual) :
        FS.exist(fn,"$level$",name) || FS.exist(fn,"$game_meshes$",name) ? FS.r_open(fn) : nullptr;
    if (!file) { missing=xr_string(name)+" is missing"; return false; }
    // Its bone names, lower case as CKinematics loads them.
    xr_set<xr_string> bones;
    if (file->find_chunk(OGF_S_BONE_NAMES))
    {
        string256 bone, parent;
        for (u32 k=0,count=file->r_u32();k<count && file->elapsed()>int(sizeof(Fobb));++k)
        {
            file->r_stringZ(bone,sizeof(bone));
            file->r_stringZ(parent,sizeof(parent));
            file->advance(sizeof(Fobb));
            bones.insert(xr_string(_strlwr(bone)));
        }
    }
    // A motion file naming a bone the model lacks is dropped by
    // CKinematicsAnimated::Load, and a model left with none asserts there
    // (GAMMA's wpn_svt40_sk1_hud). A wildcard set (anims\*.omf) loads
    // whatever exists, as fitting.
    bool found=true;
    unsigned refs=0, fitting=0;
    xr_string misfit;
    const auto check=[&](LPCSTR ref)
    {
        if (!found || !*ref) return;
        ++refs;
        if (strstr(ref,"\\*.omf")) { ++fitting; return; }
        string_path omf, path;
        strconcat(sizeof(omf),omf,ref,".omf");
        if (!FS.exist(path,"$level$",omf) && !FS.exist(path,"$game_meshes$",omf))
        { found=false; missing=xr_string(omf)+" is missing"; return; }
        IReader* motions=FS.r_open(path);
        bool fits=motions!=nullptr;
        if (motions && motions->find_chunk(OGF_S_SMPARAMS) && motions->elapsed()>=4)
        {
            motions->r_u16();
            string256 bone;
            for (u16 part=0,parts=motions->r_u16();fits && part<parts && motions->elapsed()>2;++part)
            {
                motions->r_stringZ(bone,sizeof(bone));
                for (u16 b=0,count=motions->r_u16();fits && b<count && motions->elapsed()>4;++b)
                {
                    motions->r_stringZ(bone,sizeof(bone));
                    motions->r_u32();
                    if (!bones.count(bone)) { fits=false; misfit=xr_string(omf)+" names bone "+bone; }
                }
            }
        }
        if (motions) FS.r_close(motions);
        if (fits) ++fitting;
    };
    string_path ref;
    if (file->find_chunk(OGF_S_MOTION_REFS))
    {
        string_path items;
        file->r_stringZ(items,sizeof(items));
        for (int k=0,count=_GetItemCount(items);k<count;++k) check(_GetItem(items,k,ref));
    }
    // Bounded by its chunk: a corrupt count reads no further than that.
    else if (const u32 size=file->find_chunk(OGF_S_MOTION_REFS2); size>=4)
    {
        const int end=file->tell()+int(size);
        for (u32 k=0,count=file->r_u32();k<count && file->tell()<end;++k) { file->r_stringZ(ref,sizeof(ref)); check(ref); }
    }
    FS.r_close(file);
    if (found && refs && !fitting)
    {
        found=false;
        missing="no motion file fits its bones ("+misfit+")";
    }
    return found;
}
// Whether every sound entry the weapon's loading reads has a value, read as
// that loading reads it (line_exist, r_string: the first item of a key): a
// snd_* line of its section, and of a layered sound section one names, its
// snd_N_layer, snd_N_layer1, ... lines in turn until one is missing
// (HUD_SOUND_COLLECTION_LAYERED, HUD_SOUND_ITEM). HUD_SOUND loading asserts
// on an empty one. Walking a section's raw items instead also met keys a
// patch left twice, an empty copy the game never reads, and skipped the
// UMP-45's sights, Vz. 61, VSK-94 and more GAMMA really spawns.
// bad: the first empty entry, as section.key.
bool SoundEntriesFilled(LPCSTR section, xr_string& bad)
{
    const auto filled=[](LPCSTR in, LPCSTR key)
    {
        LPCSTR value=pSettings->r_string(in,key);
        return value && _GetItemCount(value)>0;
    };
    xr_set<xr_string> keys;
    for (const CInifile::Item& item:pSettings->r_section(section).Data)
        if (!strncmp(item.first.c_str(),"snd_",4)) keys.insert(item.first.c_str());
    for (const xr_string& key:keys)
    {
        if (!pSettings->line_exist(section,key.c_str())) continue;
        if (!filled(section,key.c_str())) { bad=xr_string(section)+"."+key; return false; }
        string256 named;
        _GetItem(pSettings->r_string(section,key.c_str()),0,named);
        if (!pSettings->section_exist(named)) continue;
        string64 layer, line;
        for (int k=1;;++k)
        {
            xr_sprintf(layer,"snd_%d_layer",k);
            if (!pSettings->line_exist(named,layer)) break;
            xr_strcpy(line,layer);
            for (int n=1;pSettings->line_exist(named,line);++n)
            {
                if (!filled(named,line)) { bad=xr_string(named)+"."+line; return false; }
                xr_sprintf(line,"%s%d",layer,n);
            }
        }
    }
    return true;
}
}
bool VrHudModelLoadable(LPCSTR visual)
{
    xr_string missing;
    return visual && *visual && HudModelLoadable(visual,missing);
}
void CVrWeaponInteraction::LogProfileSummary() const
{
    const auto v=[](const Fvector& p) { string64 s; xr_sprintf(s,"(%.4f %.4f %.4f)",p.x,p.y,p.z); return xr_string(s); };
    const Profile& p=m_profile;
    Note("profile: %s, two_handed %d, detachable_magazine %d, chamber %d, slide_stop %d; grip_offset %s, "
        "support_offset %s, muzzle_offset %s, shell_offset %s; mag_bone %s, rounds_bone %s, mag_grip %s, "
        "mag_base %s, mag_box_center %s, mag_box_half %s, extraction %.3f, guide_radius %.3f; cycle_bone %s, "
        "cycle_grab %s, cycle_travel %.3f, grab_radius %.3f",p.derived ? "derived" : "not measured",
        p.two_handed,p.detachable,p.chamber,p.slide_stop,v(p.grip_offset).c_str(),v(p.support_offset).c_str(),
        v(p.muzzle).c_str(),v(p.shell_point).c_str(),p.mag_bone.c_str(),p.rounds_bone.c_str(),v(p.mag_grip).c_str(),
        v(p.mag_base).c_str(),v(p.mag_box_center).c_str(),v(p.mag_box_half).c_str(),p.extraction,p.guide_radius,
        p.cycle_bone.c_str(),v(p.cycle_grab).c_str(),p.cycle_travel,p.grab_radius);
}
void CVrWeaponInteraction::LogAlignment()
{
    // Where the first-person animation's hands hold the weapon, against its
    // mesh, for tools\vr_align_report.py to compare across weapons: the hold
    // VR draws (AuthoredHand, GripLocal) is this one. Weapon space, metres;
    // side is across from the bore's centre plane.
    if (m_model_data.cloud.empty()) return;
    SampleAuthoredHands();
    if (m_profile.derived) SaveHandsToDisk();
    const float centre=BoreX();
    const auto nearest=[&](const Fvector& at) { return _sqrt(CloudDistanceSq(at)); };
    string2048 line;
    xr_sprintf(line,"class=%s",Handgun() ? "handgun" : "long");
    const auto add=[&](LPCSTR format, auto... values)
    {
        string256 item;
        xr_sprintf(item,format,values...);
        xr_strcat(line," ");
        xr_strcat(line,item);
    };
    const Fvector grip=m_profile.hand_grip_center.value_or(m_profile.grip_offset);
    add("grip=%.4f,%.4f,%.4f",grip.x,grip.y,grip.z);
    const AuthoredHandRef& weapon=m_hands.authored[1];
    if (weapon.valid)
    {
        bool mesh=false;
        const bool round=OnWeapon(weapon.palm,&mesh);
        add("palm=%.4f,%.4f,%.4f palm_grip=%.4f palm_side=%.4f palm_round=%d palm_mesh=%.4f trusted=%d",
            weapon.palm.x,weapon.palm.y,weapon.palm.z,weapon.palm.distance_to(grip),weapon.palm.x-centre,
            round,nearest(weapon.palm),m_hands.palm_trusted);
        add("knuckles_dir=%.3f,%.3f,%.3f palm_normal=%.3f,%.3f,%.3f",weapon.basis[0].x,weapon.basis[0].y,
            weapon.basis[0].z,weapon.basis[2].x,weapon.basis[2].y,weapon.basis[2].z);
    }
    else add("palm=none");
    const AuthoredHandRef& support=m_hands.authored[0];
    if (support.valid)
        add("support=%.4f,%.4f,%.4f support_side=%.4f support_closes=%d support_mesh=%.4f rear=%d",
            support.palm.x,support.palm.y,support.palm.z,support.palm.x-centre,FistClosesOn(support.palm),
            nearest(support.palm),RearSupport());
    else add("support=none");
    if (m_profile.forend_point)
        add("forend=%.4f,%.4f,%.4f",m_profile.forend_point->x,m_profile.forend_point->y,m_profile.forend_point->z);
    // Where the hold comes from, as GripLocal and the arms choose it, and
    // what moved it on the way: the frames the weapon is measured, sampled
    // and drawn in should agree (vr_align_report.py flags where they don't).
    {
        const bool animated=vr::AnimatedGrip() && weapon.valid && m_hands.palm_trusted;
        xr_string source=animated ? "anim" : m_profile.grip_from_mesh ? "mesh" :
            m_profile.trigger_point ? "trigger_estimate" : "default";
        if (animated && m_hands.carry==3) source+="_receiver";
        if (animated && m_hands.live) source+="_live";
        add("hold_src=%s grip_from_mesh=%d wrist_lift=%.4f",source.c_str(),m_profile.grip_from_mesh,
            m_profile.grip_wrist_lift);
        add("index_trigger=%.4f trigger_from_hand=%d has_trigger=%d",m_hands.index_trigger,m_hands.hand_trigger.has_value(),
            m_profile.trigger_point.has_value());
        LPCSTR support_source=!support.valid ? (m_profile.forend_point ? "forend" : "line") :
            AnimatedSupportHand() ? "anim" : m_profile.forend_point ? "forend" : "line";
        add("support_src=%s",Handgun() ? "cup" : support_source);
    }
    if (m_profile.detachable)
    {
        const Fvector& axis=m_profile.well_axis;
        add("mag_side=%.4f well_side_deg=%.1f well_fore_deg=%.1f mag_hold=%d",m_profile.mag_box_center.x-centre,
            rad2deg(atan2f(axis.x,axis.y)),rad2deg(atan2f(axis.z,axis.y)),!m_hands.maghand_local.empty());
    }
    Msg("* [VR align] %s: hud=%s %s",m_weapon.cNameSect().c_str(),m_weapon.HudSection().c_str(),line);
    // The sampled hand against the game's own, recorded in play (a vr_live
    // capture), where there is one: they should agree. Weapon space, mm.
    m_live_compare=-1.f;
    SampledHands live=m_hands;
    int format=0;
    if (m_sampled_hand_valid && ReadLiveHands(live,format))
    {
        const Fmatrix& sampled=m_sampled_hand;
        const Fmatrix& recorded=live.hand_in_item[1];
        Fvector off; off.sub(recorded.c,sampled.c);
        const float trace=sampled.i.dotproduct(recorded.i)+sampled.j.dotproduct(recorded.j)+sampled.k.dotproduct(recorded.k);
        const float turn=rad2deg(acosf(clampr((trace-1.f)*0.5f,-1.f,1.f)));
        m_live_compare=off.magnitude();
        Msg("* [VR align-live] %s: hud=%s sampled vs recorded hand %.1f mm %.1f deg, recorded minus sampled "
            "(%.1f %.1f %.1f) mm; index to trigger sampled %.0f recorded %.0f mm; capture format %d",
            m_weapon.cNameSect().c_str(),m_weapon.HudSection().c_str(),m_live_compare*1000.f,turn,
            off.x*1000.f,off.y*1000.f,off.z*1000.f,m_hands.index_trigger*1000.f,live.index_trigger*1000.f,format);
    }
}
// What the dumped weapons leave that nothing holds: their HUD models and
// motions (pooled until cleared) and the skinned vertex copies they shared,
// which Memory.mem_compact cleans only in a debug memory manager build: a
// GAMMA dump grew 1.2 MB a weapon and ran out of memory 2500 weapons in.
// Never the string container: the loaded configs hold strings it does not
// count, and cleaning it emptied sound entries and keys of weapons GAMMA
// spawns (the UMP-45's sights, the AS Val), whose loading then asserted.
static void ReleaseDumpMemory()
{
    ::Render->models_Clear(TRUE);
    g_pMotionsContainer->clean(false);
    g_pSharedMemoryContainer->clean();
}
void CVrWeaponInteraction::DeriveDump(LPCSTR args)
{
    if (!g_pGameLevel || !g_player_hud)
    {
        Msg("! [VR dump] needs a loaded level");
        return;
    }
    // "resume", and the parts of names to dump. key: the words but resume,
    // naming the dump a resume continues. "derived" (once: also derive the
    // weapons with an audited profile) is what every dump does now.
    bool resume=false;
    xr_vector<xr_string> parts;
    xr_string key;
    string512 word;
    for (int i=0,n=args ? _GetItemCount(args,' ') : 0;i<n;++i)
    {
        _GetItem(args,i,word,' ');
        if (!*word) continue;
        if (!xr_strcmp(word,"resume")) { resume=true; continue; }
        if (key.size()) key+=' ';
        key+=word;
        if (xr_strcmp(word,"derived")) parts.push_back(word);
    }
    const auto wanted=[&](LPCSTR name)
    {
        if (parts.empty()) return true;
        for (const xr_string& part:parts) if (strstr(name,part.c_str())) return true;
        return false;
    };
    // In section order, so two dumps line up.
    xr_vector<shared_str> sections;
    for (const CInifile::Sect& sect:pSettings->sections())
    {
        LPCSTR name=sect.Name.c_str();
        if (strncmp(name,"wpn_",4) || strstr(name,"_hud") || !wanted(name)) continue;
        if (!pSettings->line_exist(name,"class") || !pSettings->line_exist(name,"hud")) continue;
        LPCSTR hud=pSettings->r_string(name,"hud");
        if (!pSettings->section_exist(hud) || !pSettings->line_exist(hud,"item_visual")) continue;
        sections.push_back(sect.Name);
    }
    // The section about to be loaded, kept in a file: one whose own loading
    // fails an engine assertion (a GAMMA section with an empty sound entry,
    // never spawned by the game) ends the game, and "resume" goes on after
    // it in a new one.
    string_path progress;
    FS.update_path(progress,"$app_data_root$","vr_derive_dump.txt");
    size_t first=0;
    if (resume)
    {
        // Its two lines, "args=..." and "section=...". IReader::r_string reads
        // an empty line as "\r" (it takes a character before looking for the
        // end): trimmed, and lines are never written empty.
        xr_string last_key, last_section;
        if (IReader* file=FS.exist(progress) ? FS.r_open(progress) : nullptr)
        {
            file->r_string(last_key);
            if (!file->eof()) file->r_string(last_section);
            FS.r_close(file);
        }
        const auto clean=[](xr_string& line, LPCSTR prefix)
        {
            _Trim(line);
            if (!line.compare(0,xr_strlen(prefix),prefix)) line.erase(0,xr_strlen(prefix));
        };
        clean(last_key,"args=");
        clean(last_section,"section=");
        for (size_t n=0;n<sections.size();++n)
            if (last_section==sections[n].c_str()) first=n+1;
        if (last_key!=key || !first)
        {
            Msg("! [VR dump] nothing to resume for \"%s\"",key.c_str());
            return;
        }
        Msg("* [VR dump] start: %u weapon sections (\"%s\"), resumed at %u",unsigned(sections.size()),key.c_str(),
            unsigned(first));
        Msg("* [VR dump] %s",last_section.c_str());
        Msg("! [VR dump] %s: crashed the game when loaded; resumed after it",last_section.c_str());
    }
    else Msg("* [VR dump] start: %u weapon sections (\"%s\")",unsigned(sections.size()),key.c_str());
    // Every one measured afresh, not taken from an earlier copy.
    MeasuredCache().clear();
    // Never drawn: their textures are only registered, not uploaded. Each
    // model's uploaded to the GPU, and a GAMMA dump's video memory ran out
    // ("device removed" loading a texture) a few hundred weapons in.
    Device.m_pRender->DeferredLoad(TRUE);
    unsigned measured=0, unsupported=0, missing_files=0;
    // Sampled holds against recorded ones (LogAlignment's [VR align-live]).
    xr_vector<std::pair<float,shared_str>> compared;
    for (size_t n=first;n<sections.size();++n)
    {
        LPCSTR name=sections[n].c_str();
        Msg("* [VR dump] %s",name);
        if (IWriter* file=FS.w_open(progress))
        {
            file->w_string((xr_string("args=")+key).c_str());
            file->w_string((xr_string("section=")+name).c_str());
            FS.w_close(file);
        }
        // A section the game never spawns may name files that do not exist.
        xr_string missing;
        if (!HudModelLoadable(pSettings->r_string(pSettings->r_string(name,"hud"),"item_visual"),missing))
        {
            Msg("! [VR dump] %s: skipped: %s",name,missing.c_str());
            ++missing_files;
            continue;
        }
        // Nor one whose loading would assert on an empty sound entry.
        if (!SoundEntriesFilled(name,missing))
        {
            Msg("! [VR dump] %s: skipped: sound entry %s is empty",name,missing.c_str());
            ++missing_files;
            continue;
        }
        // As the level makes its objects: loaded, never spawned.
        CObject* object=g_pGamePersistent->ObjectPool.create(name);
        if (auto* weapon=smart_cast<CWeapon*>(object))
        {
            CVrWeaponInteraction probe(weapon);
            probe.m_dump=true;
            if (probe.m_supported && probe.EnsureVisual())
            {
                ++measured;
                probe.LogProfileSummary();
                probe.LogAlignment();
                if (probe.m_live_compare>=0.f) compared.push_back({probe.m_live_compare,name});
            }
            else ++unsupported;
        }
        g_pGamePersistent->ObjectPool.destroy(object);
        // The HUD models and motions nothing holds any more, freed as a
        // level change frees them: models_Clear(FALSE) only pooled them,
        // and a GAMMA dump ran out of memory 1400 weapons in.
        if (n%20==19) ReleaseDumpMemory();
        if (n%100==99)
        {
            // The engine's memory and the renderer's textures: what grows.
            u32 texture_bytes=0, textures=0, lightmap_bytes=0, lightmaps=0;
            Device.m_pRender->ResourcesGetMemoryUsage(texture_bytes,textures,lightmap_bytes,lightmaps);
            Msg("* [VR dump] %u of %u, %u MB in use, %u textures (%u MB)",unsigned(n+1),unsigned(sections.size()),
                unsigned(Memory.mem_usage()>>20),textures,texture_bytes>>20);
        }
    }
    ReleaseDumpMemory();
    // As after a level load: textures created meanwhile and still in use
    // are uploaded now.
    Device.m_pRender->DeferredLoad(FALSE);
    Device.m_pRender->ResourcesDeferredUpload();
    FS.file_delete(progress);
    if (!compared.empty())
    {
        unsigned bands[4]{};
        for (const auto& item:compared)
            ++bands[item.first<0.005f ? 0 : item.first<0.02f ? 1 : item.first<0.05f ? 2 : 3];
        std::sort(compared.begin(),compared.end(),[](const auto& a, const auto& b) { return a.first>b.first; });
        Msg("* [VR dump] sampled vs recorded hold, %u weapons: under 5 mm %u, 5-20 mm %u, 20-50 mm %u, over 50 mm %u",
            unsigned(compared.size()),bands[0],bands[1],bands[2],bands[3]);
        for (size_t n=0;n<compared.size() && n<15 && compared[n].first>=0.005f;++n)
            Msg("* [VR dump]   %.0f mm %s",compared[n].first*1000.f,compared[n].second.c_str());
    }
    Msg("* [VR dump] done: %u measured, %u not supported, %u skipped for missing files or empty entries",measured,
        unsupported,missing_files);
}
void VrDeriveDump(LPCSTR filter)
{
    CVrWeaponInteraction::DeriveDump(filter);
}

xr_string CVrWeaponInteraction::MeasuredKey() const
{
    return VrMeasurementKey<xr_string>(m_weapon.cNameSect().c_str(),m_profile.visual.c_str(),m_weapon.iMagazineSize);
}

namespace
{
// ---- Disk cache of derived measurements (appdata\vr_cache) ----------------
// Bump when the file layout changes. Derivation changes need no bump: the key
// carries this build's link stamp, so a rebuilt xrGame measures again.
constexpr u32 vr_cache_format=25;
constexpr u32 vr_cache_magic=0x43445256; // "VRDC"
enum : u32 { VrCacheMeasured=1, VrCacheHands=2, VrCacheLive=3 };

u64 VrHash(const void* data, size_t size, u64 hash=0xcbf29ce484222325ull)
{
    const u8* bytes=static_cast<const u8*>(data);
    for (size_t n=0;n<size;++n) { hash^=bytes[n]; hash*=0x100000001b3ull; }
    return hash;
}
xr_string VrHex(u64 value)
{
    string32 text; xr_sprintf(text,"%016llx",value);
    return text;
}
// This xrGame build: its link time stamp (with deterministic builds, a hash
// of its code). Every rebuild measures again.
extern "C" IMAGE_DOS_HEADER __ImageBase;
LPCSTR VrBuildStamp()
{
    static string32 stamp="";
    if (!*stamp)
    {
        const auto* nt=reinterpret_cast<const IMAGE_NT_HEADERS*>(
            reinterpret_cast<const u8*>(&__ImageBase)+__ImageBase.e_lfanew);
        xr_sprintf(stamp,"%08x",unsigned(nt->FileHeader.TimeDateStamp));
    }
    return stamp;
}
void VrFileStamp(xr_string& out, const CLocatorAPI::file* file, LPCSTR name)
{
    string128 item;
    if (file) xr_sprintf(item,"%s:%u:%u:%u;",name,file->size_real,file->crc,file->modif);
    else xr_sprintf(item,"%s:-;",name);
    out+=item;
}
// A model file and the motion files it names (sizes, CRCs, dates), once per
// session per model.
const xr_string& VrModelStamp(LPCSTR visual)
{
    static xr_map<xr_string,xr_string> stamps;
    const xr_string id=visual ? visual : "";
    const auto found=stamps.find(id);
    if (found!=stamps.end()) return found->second;
    xr_string& stamp=stamps[id];
    string_path name, fn;
    if (!strext(id.c_str())) strconcat(sizeof(name),name,id.c_str(),".ogf");
    else xr_strcpy(name,id.c_str());
    const CLocatorAPI::file* model=FS.exist(fn,"$level$",name);
    if (!model) model=FS.exist(fn,"$game_meshes$",name);
    VrFileStamp(stamp,model,name);
    IReader* file=model ? FS.r_open(fn) : nullptr;
    if (!file) return stamp;
    // Every file the model's references resolve to, as CKinematicsAnimated
    // loads them (ForEachMotionFile): a wildcard set stamped by its text alone
    // kept measurements across a matching animation added or replaced.
    const auto motion=[&](LPCSTR ref)
    {
        ForEachMotionFile(ref,[&](LPCSTR omf)
        {
            string_path path;
            const CLocatorAPI::file* found_file=FS.exist(path,"$level$",omf);
            if (!found_file) found_file=FS.exist(path,"$game_meshes$",omf);
            VrFileStamp(stamp,found_file,omf);
        });
    };
    string_path ref;
    if (file->find_chunk(OGF_S_MOTION_REFS))
    {
        string_path items;
        file->r_stringZ(items,sizeof(items));
        for (int k=0,count=_GetItemCount(items);k<count;++k) motion(_GetItem(items,k,ref));
    }
    // Bounded by its chunk, as above.
    else if (const u32 size=file->find_chunk(OGF_S_MOTION_REFS2); size>=4)
    {
        const int end=file->tell()+int(size);
        for (u32 k=0,count=file->r_u32();k<count && file->tell()<end;++k) { file->r_stringZ(ref,sizeof(ref)); motion(ref); }
    }
    FS.r_close(file);
    return stamp;
}
// Every line of a config section, hashed (once per session per section).
xr_string VrSectionStamp(const shared_str& section)
{
    static xr_map<xr_string,xr_string> stamps;
    const xr_string id=section.size() ? section.c_str() : "";
    const auto found=stamps.find(id);
    if (found!=stamps.end()) return found->second;
    u64 hash=VrHash(id.data(),id.size());
    if (section.size() && pSettings->section_exist(section))
        for (const auto& item:pSettings->r_section(section).Data)
        {
            if (item.first.size()) hash=VrHash(item.first.c_str(),item.first.size(),hash);
            hash=VrHash("=",1,hash);
            if (item.second.size()) hash=VrHash(item.second.c_str(),item.second.size(),hash);
            hash=VrHash("\n",1,hash);
        }
    return stamps[id]=VrHex(hash);
}
// The override file: its [vr_derivation] name lists steer derivation.
const xr_string& VrConfigStamp()
{
    static xr_string stamp;
    static bool done=false;
    if (!done)
    {
        done=true;
        string_path fn;
        VrFileStamp(stamp,FS.exist(fn,"$game_config$","vr\\vr_weapon_mechanics.ltx"),"vr_weapon_mechanics.ltx");
    }
    return stamp;
}
// The cache folder; files from other builds are deleted on first use.
const xr_string& VrCacheFolder()
{
    static xr_string folder;
    if (folder.size()) return folder;
    string_path path;
    FS.update_path(path,"$app_data_root$","vr_cache\\");
    folder=path;
    CreateDirectoryA(folder.c_str(),nullptr);
    WIN32_FIND_DATAA found;
    const xr_string pattern=folder+"*.bin";
    HANDLE search=FindFirstFileA(pattern.c_str(),&found);
    if (search!=INVALID_HANDLE_VALUE)
    {
        unsigned removed=0;
        do
            // Captures of the game's own hold (live_) do not depend on the build.
            if (strncmp(found.cFileName,VrBuildStamp(),xr_strlen(VrBuildStamp())) &&
                strncmp(found.cFileName,"live_",5))
            {
                DeleteFileA((folder+found.cFileName).c_str());
                ++removed;
            }
        while (FindNextFileA(search,&found));
        FindClose(search);
        if (removed) Msg("* [VR cache] %u entries of other builds removed",removed);
    }
    return folder;
}
xr_string VrCachePath(u32 kind, const xr_string& key)
{
    const xr_string hash=VrHex(VrHash(key.data(),key.size()));
    if (kind==VrCacheLive) return VrCacheFolder()+"live_"+hash+".bin";
    return VrCacheFolder()+VrBuildStamp()+(kind==VrCacheHands ? "_h_" : "_m_")+hash+".bin";
}

// One visitor per struct lists every field once, for both directions.
struct VrDiskWriter
{
    xr_vector<u8> data;
    void bytes(const void* p, size_t n) { const u8* b=static_cast<const u8*>(p); data.insert(data.end(),b,b+n); }
    template<class T> std::enable_if_t<std::is_trivially_copyable<T>::value> operator()(const T& value)
    { bytes(&value,sizeof(T)); }
    void operator()(const shared_str& value)
    {
        const u32 size=u32(value.size());
        bytes(&size,sizeof(size));
        if (size) bytes(value.c_str(),size);
    }
    void operator()(const xr_string& value)
    {
        const u32 size=u32(value.size());
        bytes(&size,sizeof(size));
        if (size) bytes(value.data(),size);
    }
    template<class T, class Alloc> void operator()(const std::vector<T,Alloc>& value)
    {
        const u32 size=u32(value.size());
        bytes(&size,sizeof(size));
        for (const T& item:value) (*this)(item);
    }
    template<class T> void operator()(const std::optional<T>& value)
    {
        const u8 has=value ? 1 : 0;
        bytes(&has,1);
        if (has) (*this)(*value);
    }
    template<class T,size_t N> void operator()(const T (&value)[N]) { for (const T& item:value) (*this)(item); }
    void operator()(const vr::ActionPath& path) { (*this)(path.grab); (*this)(path.rear); (*this)(path.arc); (*this)(path.length); }
};
struct VrDiskReader
{
    const u8* at=nullptr;
    const u8* end=nullptr;
    bool ok=true;
    bool bytes(void* p, size_t n)
    {
        if (!ok || size_t(end-at)<n) { ok=false; return false; }
        memcpy(p,at,n); at+=n;
        return true;
    }
    template<class T> std::enable_if_t<std::is_trivially_copyable<T>::value> operator()(T& value) { bytes(&value,sizeof(T)); }
    void operator()(shared_str& value)
    {
        u32 size=0;
        if (!bytes(&size,sizeof(size)) || size_t(end-at)<size) { ok=false; return; }
        value=size ? shared_str(xr_string(reinterpret_cast<const char*>(at),size).c_str()) : shared_str();
        at+=size;
    }
    void operator()(xr_string& value)
    {
        u32 size=0;
        if (!bytes(&size,sizeof(size)) || size_t(end-at)<size) { ok=false; return; }
        value.assign(reinterpret_cast<const char*>(at),size);
        at+=size;
    }
    template<class T, class Alloc> void operator()(std::vector<T,Alloc>& value)
    {
        u32 size=0;
        // No more items than there are bytes left: a damaged file fails.
        if (!bytes(&size,sizeof(size)) || size>size_t(end-at)) { ok=false; return; }
        value.resize(size);
        for (T& item:value) { (*this)(item); if (!ok) return; }
    }
    template<class T> void operator()(std::optional<T>& value)
    {
        u8 has=0;
        if (!bytes(&has,1)) return;
        if (!has) { value.reset(); return; }
        T item{};
        (*this)(item);
        value=item;
    }
    template<class T,size_t N> void operator()(T (&value)[N]) { for (T& item:value) (*this)(item); }
    void operator()(vr::ActionPath& path) { (*this)(path.grab); (*this)(path.rear); (*this)(path.arc); (*this)(path.length); }
};

// Every field, in declaration order. A field added to these structs must be
// added here: the size checks below fail until it is.
template<class A, class P> void VisitProfile(A& a, P& p)
{
    a(p.section); a(p.visual); a(p.mag_bone); a(p.cycle_bone); a(p.rounds_bone);
    a(p.reload_magazines);
    a(p.round_bones); a(p.chamber_rounds); a(p.loose_rounds);
    a(p.reload_magazine_mask);
    a(p.rest_local); a(p.rest_contents);
    a(p.thrown_mask); a(p.case_bone); a(p.case_center); a(p.case_half);
    a(p.handle_bone); a(p.bolt_travel);
    a(p.cycle_from_reload); a(p.manual_cycle); a(p.open_bolt); a(p.open_bolt_static); a(p.open_back);
    a(p.shot_moves_magazine);
    a(p.internal_rounds);
    a(p.action_path); a(p.path_bones); a(p.path_poses);
    a(p.dust_cover_bone); a(p.dust_cover_open); a(p.dust_cover_grab);
    a(p.release_point);
    a(p.catch_bone); a(p.catch_rest); a(p.catch_held); a(p.catch_pressed);
    a(p.evidence);
    a(p.mag_extra_bones);
    a(p.grip_offset); a(p.support_offset); a(p.mag_grip); a(p.mag_base); a(p.cycle_grab);
    a(p.cycle_grab_mirror); a(p.forend_point);
    a(p.muzzle); a(p.shell_point); a(p.muzzle_silencer); a(p.muzzle2);
    a(p.has_muzzle_silencer); a(p.has_muzzle2);
    a(p.launcher_grab);
    a(p.launcher_load); a(p.launcher_seat); a(p.launcher_axis); a(p.launcher_entry); a(p.launcher_part);
    a(p.launcher_fire_grip); a(p.launcher_round_bone);
    a(p.cylinder); a(p.cylinder_bone); a(p.chamber_bones); a(p.chamber_tips); a(p.chamber_open);
    a(p.cylinder_open_centre); a(p.open_bones); a(p.open_local); a(p.open_rest);
    a(p.launcher_raise_bones); a(p.launcher_raise_rest); a(p.launcher_raise_up);
    a(p.mag_box_half); a(p.mag_box_center);
    a(p.cycle_travel); a(p.extraction); a(p.grab_radius); a(p.guide_radius);
    a(p.travel_limit); a(p.locks_on_empty);
    a(p.hand_grip_angle); a(p.hand_grip_radius); a(p.hand_grip_center); a(p.trigger_point);
    a(p.automatic); a(p.derived); a(p.break_action);
    a(p.hinge_bone); a(p.shell_bones); a(p.shell_twins); a(p.hinge_parts); a(p.loose_round_visual);
    a(p.hinge_angle); a(p.hinge_point); a(p.shell_center); a(p.shell_box_half);
    a(p.tube); a(p.loading_port); a(p.pump_grab); a(p.pump_bone); a(p.pump_travel);
    a(p.hidden_parts);
    a(p.well_axis); a(p.explicit_well_axis);
    a(p.part_count); a(p.parts); a(p.part_names); a(p.part_bones); a(p.part_from_animation);
    a(p.rules); a(p.belt); a(p.belt_free_bone);
    a(p.belt_chain_ids); a(p.belt_link_of);
    a(p.bore_height); a(p.grip_from_mesh); a(p.grip_wrist_lift);
    a(p.two_handed); a(p.detachable); a(p.chamber); a(p.slide_stop);
}
template<class A, class M> void VisitModel(A& a, M& m)
{
    a(m.cloud); a(m.glass); a(m.lens_meshes); a(m.glass_dot); a(m.glass_soft); a(m.glass_kind); a(m.glass_reticle);
    a(m.laser);
    a(m.optic_cloud); a(m.mesh_shaders); a(m.scope_hidden);
    a(m.bind_local); a(m.state_local); a(m.state_part);
    a(m.trigger_bone); a(m.trigger_valid); a(m.trigger_pull);
}
// What a capture of the game's own hold sets (CaptureLiveHands).
template<class A, class H> void VisitLiveHands(A& a, H& h)
{
    a(h.authored); a(h.hand_in_item); a(h.hands_local); a(h.index_trigger); a(h.hand_trigger);
}
template<class A, class H> void VisitHands(A& a, H& h)
{
    a(h.authored); a(h.hands_local); a(h.maghand_local);
    a(h.hand_in_item); a(h.maghand_in_root); a(h.maghand_basis); a(h.maghand_palm);
    a(h.handle_hand); a(h.handle_hand_valid); a(h.palm_trusted); a(h.visual);
    a(h.carry);
    a(h.index_trigger); a(h.hand_trigger); a(h.live);
    a(h.aim_eye); a(h.aim_dir); a(h.aim_valid);
}

bool VrCacheWrite(u32 kind, const xr_string& key, const VrDiskWriter& payload)
{
    VrDiskWriter file;
    file(vr_cache_magic); file(vr_cache_format); file(kind); file(key);
    file.bytes(payload.data.data(),payload.data.size());
    file(vr_cache_magic);
    // Written whole, then moved over the old one: never read half written.
    const xr_string path=VrCachePath(kind,key), temporary=path+".tmp";
    FILE* out=nullptr;
    if (fopen_s(&out,temporary.c_str(),"wb") || !out) return false;
    const bool written=fwrite(file.data.data(),1,file.data.size(),out)==file.data.size();
    fclose(out);
    if (!written || !MoveFileExA(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING))
    {
        DeleteFileA(temporary.c_str());
        return false;
    }
    return true;
}
// The entry for this key, its payload in `reader` (false: none or damaged).
bool VrCacheRead(u32 kind, const xr_string& key, xr_vector<u8>& data, VrDiskReader& reader)
{
    FILE* in=nullptr;
    if (fopen_s(&in,VrCachePath(kind,key).c_str(),"rb") || !in) return false;
    fseek(in,0,SEEK_END);
    const long size=ftell(in);
    fseek(in,0,SEEK_SET);
    data.resize(size>0 ? size_t(size) : 0);
    const bool read=size>0 && fread(data.data(),1,data.size(),in)==data.size();
    fclose(in);
    if (!read) return false;
    reader.at=data.data();
    reader.end=data.data()+data.size();
    u32 magic=0, format=0, stored_kind=0;
    xr_string stored_key;
    reader(magic); reader(format); reader(stored_kind); reader(stored_key);
    // The full key, not only its hash, must match.
    return reader.ok && magic==vr_cache_magic && format==vr_cache_format && stored_kind==kind && stored_key==key;
}
bool VrCacheEnd(VrDiskReader& reader)
{
    u32 magic=0;
    reader(magic);
    return reader.ok && magic==vr_cache_magic && reader.at==reader.end;
}
}

xr_string CVrWeaponInteraction::DiskKey(bool hands) const
{
    xr_string key="vr_cache|";
    key.append(VrBuildStamp()).append("|").append(MeasuredKey());
    key.append("|weapon=").append(VrSectionStamp(m_weapon.cNameSect()));
    key.append("|hud=").append(m_weapon.HudSection().c_str()).append(":").append(VrSectionStamp(m_weapon.HudSection()));
    key.append("|model=").append(VrModelStamp(m_profile.visual.c_str()));
    key.append("|config=").append(VrConfigStamp());
    if (hands && g_player_hud)
    {
        const shared_str& section=g_player_hud->section_name();
        if (LauncherFitted()) key.append("|gl");
        key.append("|hands=").append(section.c_str()).append(":").append(VrSectionStamp(section));
        if (pSettings->line_exist(section,"visual"))
            key.append("|hands_model=").append(VrModelStamp(pSettings->r_string(section,"visual")));
    }
    return key;
}

bool CVrWeaponInteraction::LoadMeasuredFromDisk(const xr_string& memory_key)
{
    CTimer timer; timer.Start();
    const xr_string key=DiskKey(false);
    xr_vector<u8> data;
    VrDiskReader reader;
    if (!VrCacheRead(VrCacheMeasured,key,data,reader)) return false;
    auto measured=std::make_shared<Measured>();
    VisitProfile(reader,measured->profile);
    reader(measured->basic_magazine);
    VisitModel(reader,measured->model);
    // The section and model it was keyed by: a match in all but these is
    // not this weapon's.
    if (!VrCacheEnd(reader) || measured->profile.section!=m_profile.section ||
        measured->profile.visual!=m_profile.visual)
    {
        Warn("disk cache entry for it is damaged; measuring again");
        return false;
    }
    MeasuredCache()[memory_key]=measured;
    Note("measurements read from the disk cache in %.1f ms",timer.GetElapsed_sec()*1000.f);
    return true;
}
void CVrWeaponInteraction::SaveMeasuredToDisk() const
{
#if defined(_WIN64) && _ITERATOR_DEBUG_LEVEL==0
    // A field added to one of these must be added to its visitor
    // (VisitProfile, VisitModel, VisitHands), then the size here updated.
    static_assert(sizeof(Profile)==3504,"Profile changed: update VisitProfile");
    static_assert(sizeof(ModelMeasurements)==464,"ModelMeasurements changed: update VisitModel");
    static_assert(sizeof(SampledHands)==704,"SampledHands changed: update VisitHands");
#endif
    if (!m_profile.section.size() || !m_profile.visual.size()) return;
    CTimer timer; timer.Start();
    VrDiskWriter payload;
    VisitProfile(payload,m_profile);
    payload(m_basic_magazine);
    VisitModel(payload,m_model_data);
    if (VrCacheWrite(VrCacheMeasured,DiskKey(false),payload))
        Note("measurements written to the disk cache (%u KB, %.1f ms)",unsigned(payload.data.size()>>10),
            timer.GetElapsed_sec()*1000.f);
}
bool CVrWeaponInteraction::LoadHandsFromDisk()
{
    if (!g_player_hud) return false;
    xr_vector<u8> data;
    VrDiskReader reader;
    if (!VrCacheRead(VrCacheHands,DiskKey(true),data,reader)) return false;
    SampledHands hands;
    VisitHands(reader,hands);
    if (!VrCacheEnd(reader)) return false;
    m_hands=hands;
    return true;
}
namespace
{
// The lines of a section a hold in the hands depends on, hashed: for a
// weapon's HUD section the idle the hands play (as the game shows it at
// rest, not aimed, moving or sprinting), how the weapon hangs from them
// (item_position/orientation, the attach bone, the left-hand lead); for a
// hands section the anchor bones the weapon hangs from. GAMMA variants that
// differ only in name, sights, sounds or stats share one capture.
xr_string VrHoldStamp(const shared_str& section)
{
    u64 hash=VrHash("hold",4);
    if (section.size() && pSettings->section_exist(section))
        for (const auto& item:pSettings->r_section(section).Data)
        {
            LPCSTR key=item.first.c_str();
            if (!key) continue;
            const bool idle=vrwi::PlainIdleMotion(key);
            const bool hangs=!strncmp(key,"item_position",13) || !strncmp(key,"item_orientation",16) ||
                !xr_strcmp(key,"attach_place_idx") || !xr_strcmp(key,"lh_lead_gun") || !strncmp(key,"ancor_",6);
            if (!idle && !hangs) continue;
            hash=VrHash(key,xr_strlen(key),hash);
            hash=VrHash("=",1,hash);
            if (item.second.size()) hash=VrHash(item.second.c_str(),item.second.size(),hash);
            hash=VrHash("\n",1,hash);
        }
    return VrHex(hash);
}
}
xr_string CVrWeaponInteraction::LiveKey(bool by_section, int format) const
{
    // Format 1: what VisitLiveHands stores, in hands model space mapped onto
    // the weapon's receiver at its bind place. Keyed by what the hold
    // depends on (VrHoldStamp, the model and its motions, the hands model);
    // by_section: the key captures were first written under, by HUD and
    // hands section names and every line of both.
    // Format 4: captures are kept as the game holds them (format 3 could be
    // moved onto a derived trigger point): older captures are taken again.
    // Format 5: taken only in the plain idle (PlainIdleMotion); format 4 could
    // be a pose blending into the aim or moving idle (ApplyLiveHands keeps
    // those whose index finger is on the trigger).
    // Format 6: with the launcher's state (fitted or not), for a weapon
    // that takes one: a hold captured with an AEK-971's GP-25 fitted (its
    // hand on the launcher) was used with it taken off.
    string16 head; xr_sprintf(head,"vr_live|%d",format);
    xr_string key=head;
    if (format>=6 && dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon))
        key.append(LauncherFitted() ? "|gl=1" : "|gl=0");
    if (by_section)
        key.append("|hud=").append(m_weapon.HudSection().c_str()).append(":").append(VrSectionStamp(m_weapon.HudSection()));
    else key.append("|hold=").append(VrHoldStamp(m_weapon.HudSection()));
    key.append("|model=").append(VrModelStamp(m_profile.visual.c_str()));
    if (g_player_hud)
    {
        const shared_str& section=g_player_hud->section_name();
        if (by_section) key.append("|hands=").append(section.c_str()).append(":").append(VrSectionStamp(section));
        else key.append("|hands=").append(VrHoldStamp(section));
        if (pSettings->line_exist(section,"visual"))
            key.append("|hands_model=").append(VrModelStamp(pSettings->r_string(section,"visual")));
    }
    return key;
}
bool CVrWeaponInteraction::ReadLiveHands(SampledHands& hands, int& format) const
{
    if (!g_player_hud || m_profile.visual.size()==0) return false;
    // This format's, then format 4's shared key, then format 4's by section
    // names (captures from before variants shared one).
    // A weapon that takes a launcher: only this format's, which knows whether
    // the launcher was on.
    const xr_string keys[4]{LiveKey(false,6),LiveKey(false,5),LiveKey(false,4),LiveKey(true,4)};
    const int formats[4]{6,5,4,4};
    const int tries=dynamic_cast<const CWeaponMagazinedWGrenade*>(&m_weapon) ? 1 : 4;
    for (int n=0;n<tries;++n)
    {
        xr_vector<u8> data;
        VrDiskReader reader;
        if (!VrCacheRead(VrCacheLive,keys[n],data,reader)) continue;
        SampledHands read=hands;
        VisitLiveHands(reader,read);
        if (!VrCacheEnd(reader)) continue;
        hands=read;
        format=formats[n];
        return true;
    }
    return false;
}
bool CVrWeaponInteraction::ApplyLiveHands()
{
    if (m_hands.live) return false;
    SampledHands hands=m_hands;
    int format=0;
    if (!ReadLiveHands(hands,format)) return false;
    // Format 4 was recorded in any of the game's idles, aimed and walking
    // ones too: one with its index finger off the trigger (a TT-33's 64 mm,
    // its hand 5 cm low) is recorded again; the rest, 230 of 246 GAMMA
    // captures, are kept under this format's key.
    const bool moved=format<6;
    if (format<5 && hands.index_trigger>0.045f)
    {
        Note("an earlier capture of the game's hold had the index finger %.0f mm from the trigger; it is taken again",
            hands.index_trigger*1000.f);
        return false;
    }
    m_hands=hands;
    m_hands.live=true;
    m_hands.palm_trusted=true;
    m_slide_along=-1.f;
    m_support_hold.reset();
    Note("hold as captured from the game's own hands earlier (disk cache)");
    if (moved) SaveLiveHands();
    return true;
}
void CVrWeaponInteraction::SaveLiveHands() const
{
    VrDiskWriter payload;
    VisitLiveHands(payload,m_hands);
    VrCacheWrite(VrCacheLive,LiveKey(),payload);
}

void CVrWeaponInteraction::SaveHandsToDisk() const
{
    if (!g_player_hud || !m_profile.section.size()) return;
    VrDiskWriter payload;
    VisitHands(payload,m_hands);
    VrCacheWrite(VrCacheHands,DiskKey(true),payload);
}

void CVrWeaponInteraction::StoreMeasured(const xr_string& key) const
{
    auto measured=std::make_shared<Measured>();
    measured->profile=m_profile;
    measured->basic_magazine=m_basic_magazine;
    measured->model=m_model_data;
    MeasuredCache()[key]=measured;
}

bool CVrWeaponInteraction::RestoreMeasured(IKinematics& model, const xr_string& key)
{
    auto found=MeasuredCache().find(key);
    // Not measured this session: as an earlier session measured it, if the
    // disk cache has it for this very model, sections, hands and build.
    if (found==MeasuredCache().end() && !m_dump && LoadMeasuredFromDisk(key)) found=MeasuredCache().find(key);
    if (found==MeasuredCache().end()) return false;
    const Measured& measured=*found->second;
    // Measured pristine, before any classification changed it.
    m_profile=measured.profile;
    m_basic_magazine=measured.basic_magazine;
    m_model_data=measured.model;
    // This weapon's own loaded barrels (MeasureParts).
    m_break_state=unsigned(m_weapon.m_magazine.size());
    // The contact geometry has its own cache: this only takes it up.
    BuildContact(model);
    return true;
}

VrClipSampler& CVrWeaponInteraction::Clips(std::unique_ptr<VrClipSampler>& local) const
{
    // EnsureVisual's sampler for its pass; outside one, the caller's own.
    std::unique_ptr<VrClipSampler>& owner=m_clip_scope ? *m_clip_scope : local;
    if (!owner) owner=std::make_unique<VrClipSampler>(m_profile.visual.c_str(),m_weapon.HudSection().c_str());
    return *owner;
}

bool CVrWeaponInteraction::EnsureVisual()
{
    if (m_visual) return true;
    {
        // Prepared ahead (a hand reached for it): its textures may still be
        // loading on the renderer's worker; the copy is made once they are.
        VrPrewarmWait(m_profile.visual.c_str(),m_weapon.cNameSect().c_str());
        CTimer load; load.Start();
        const u32 textures_before=VrTextureBytes();
        m_visual=::Render->model_Create(m_profile.visual.c_str());
        VrNoteWorkLoaded("VR copy of the HUD model: load",m_weapon.cNameSect().c_str(),load.GetElapsed_sec()*1000.f,
            textures_before);
    }
    if (!m_visual) { m_supported=false; return false; }
    if (auto* skeleton=m_visual->dcast_PKinematics())
    {
        CTimer measure; measure.Start();
        // Every motion measured in this pass is played once (VrClipSampler),
        // made only when something is measured.
        std::unique_ptr<VrClipSampler> clips;
        m_clip_scope=&clips;
        struct EndClips { std::unique_ptr<VrClipSampler>*& scope; ~EndClips() { scope=nullptr; } } end_clips{m_clip_scope};
        // A derived profile: as an earlier copy measured it, if one was.
        const bool derived=m_profile.automatic || m_profile.derived;
        const xr_string key=derived ? MeasuredKey() : xr_string();
        if (derived && RestoreMeasured(*skeleton,key))
            Note("measured as an earlier copy in %.1f ms",
                measure.GetElapsed_sec()*1000.f);
        else
        {
            if (m_profile.automatic) AutoProfile(*skeleton);
            else CacheReloadMagazines(*skeleton);
            MeasureLauncher(*skeleton);
            MeasureLauncherLoad(*skeleton);
            if (!ValidateModel(*skeleton))
            {
                ReleaseModels();
                m_supported=false;
                return false;
            }
            MeasureGeometry(*skeleton);
            MeasureParts(*skeleton);
            MeasureCatch(*skeleton);
            MeasurePartMotion(*skeleton);
            Note("measured on first draw in %.1f ms",
                measure.GetElapsed_sec()*1000.f);
            VrNoteWork("measuring the HUD model",m_weapon.cNameSect().c_str(),measure.GetElapsed_sec()*1000.f);
            // Not for DeriveDump: thousands of weapons' point clouds, used
            // by nothing after it, ran the game out of memory.
            if (derived && !m_dump) StoreMeasured(key);
            // On disk, also from DeriveDump: it fills the cache for a pack.
            // Not when it derives audited weapons as if they had no profile.
            if (derived) SaveMeasuredToDisk();
        }
        // What the weapon is mechanically, each time it is measured (the
        // profile it sets is measured again with the model).
        ClassifyMechanics(*skeleton);
        MeasureSmallParts(*skeleton);
        if (!m_strategy_logged)
        {
            // How this weapon reloads in VR, decided once per model.
            m_strategy_logged=true;
            LPCSTR strategy=m_profile.part_count || m_profile.belt.used || !m_profile.rules.Empty() ?
                "interactive procedure" : m_profile.detachable ? "physical magazine" :
                (m_profile.break_action || m_profile.tube) ? "physical shells" : m_profile.cylinder ? "revolver cylinder by hand" :
                "native reload";
            Note("reload strategy: %s (parts %d, belt %d)",
                strategy,m_profile.part_count,m_profile.belt.used);
        }
    }
    else
    {
        Warn("model is not skeletal");
        ReleaseModels(); m_supported=false; return false;
    }
    return true;
}

xr_string CVrWeaponInteraction::MagazineVisualName(unsigned) const
{
    // The weapon's own model, its magazine shown alone (one copy for any
    // round count: the rounds are its bones).
    return m_profile.visual.c_str();
}

bool CVrWeaponInteraction::EnsureMagazineVisual(unsigned rounds)
{
    const unsigned variant=0;
    if (m_mag_visual && m_mag_visual_count==variant) return true;
    ReleaseModel(m_mag_visual);
    m_pose_cache[1].Reset();
    m_mag_visual_count=unsigned(-1);
    const xr_string name=MagazineVisualName(rounds);
    m_mag_visual=::Render->model_Create(name.c_str());
    if (!m_mag_visual || !m_mag_visual->dcast_PKinematics())
    {
        Warn("magazine visual %s unavailable",name.c_str());
        ReleaseModel(m_mag_visual);
        return false;
    }
    m_mag_visual_count=variant;
    Note("magazine mesh %s for %u rounds",name.c_str(),rounds);
    return true;
}

unsigned CVrWeaponInteraction::PreviewRoundCount() const
{
    if (m_weapon.unlimited_ammo()) return unsigned(std::max(0,m_weapon.iMagazineSize));
    if (!m_weapon.m_pInventory) return 0;
    if (m_preview_frame==Device.dwFrame) return m_preview_result;
    m_preview_frame=Device.dwFrame;
    // The pouch's rounds fill it (FillMagazine); any type when there are none.
    unsigned available=0, chosen=0;
    const shared_str pouch=m_weapon.m_ammoTypes.empty() ? shared_str() : m_weapon.m_ammoTypes[PouchAmmo()];
    for (auto* item:m_weapon.m_pInventory->m_all)
        if (auto* box=item->cast_weapon_ammo(); box && box->m_boxCurr &&
            std::find(m_weapon.m_ammoTypes.begin(),m_weapon.m_ammoTypes.end(),
                box->cNameSect())!=m_weapon.m_ammoTypes.end())
        {
            available+=box->m_boxCurr;
            if (box->cNameSect()==pouch) chosen+=box->m_boxCurr;
        }
    return m_preview_result=std::min(chosen ? chosen : available,unsigned(std::max(0,m_weapon.iMagazineSize)));
}

bool CVrWeaponInteraction::Render()
{
    struct Timed
    {
        CTimer timer;
        const CWeapon& weapon;
        explicit Timed(const CWeapon& w) : weapon(w) { timer.Start(); }
        ~Timed() { VrNoteWork("VR draw (posing included)",weapon.cNameSect().c_str(),timer.GetElapsed_sec()*1000.f); }
    } timed(m_weapon);
    if (!Mode())
    {
        // An unprofiled weapon must not fall through to the flat desktop HUD
        // arms. Render its third-person, arm-free model from the tracked grip
        // while preserving normal gameplay and ammunition handling.
        // Not the knife or binoculars: their first-person model is drawn as
        // the idle holds it (CHUDManager, VrKnifePose), the pose the knife's
        // strikes use. Their NPC models here pointed out of the fist the
        // wrong way.
        if (!g_vr_owns_present || !IsGameTypeSingle() || smart_cast<CWeaponKnife*>(&m_weapon) ||
            smart_cast<CWeaponBinoculars*>(&m_weapon) ||
            !vr::GameplayActive() || !m_weapon.Visual()) return false;
        auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
        if (!actor || actor!=Level().CurrentControlEntity() ||
            actor->inventory().ActiveItem()!=&m_weapon ||
            actor->cam_Active()!=actor->cam_FirstEye()) return false;
        if (!m_reported_generic)
        {
            Msg("* [VR weapon] %s: displaying tracked world model (physical VR interaction unavailable)",
                m_weapon.cNameSect().c_str());
            m_reported_generic=true;
        }
        Fmatrix world;
        if (!GenericTransform(world)) return false;
        vr::HideHandForFrame(HandOf(Role::Weapon));
        NoteDrawn(HandOf(Role::Weapon) ? "in the right hand (world model)" : "in the left hand (world model)");
        ::Render->set_Transform(&world);
        ::Render->add_Visual(m_weapon.Visual());
        return true;
    }
    Fmatrix world;
    if (!Transform(world)) return true;
    vr::HideHandForFrame(HandOf(Role::Weapon));
    NoteDrawn(m_carried ? (HandOf(Role::Weapon) ? "carried by the right hand" : "carried by the left hand") :
        HandOf(Role::Weapon) ? "in the right hand" : "in the left hand");
    if (m_mechanism.held>=0 || m_racking || m_supporting || m_shell_held)
        vr::HideHandForFrame(HandOf(Role::Support));
    if (!EnsureVisual()) return false;
    // A weapon measured here first (an audited profile is measured on its
    // first draw): its hands for the arms drawn after it.
    RefreshAuthoredHands();
    auto* model=m_visual->dcast_PKinematics();
    if (!model) return true;
    EnsurePosed(*model);
    ::Render->set_Transform(&world);
    ::Render->add_Visual(m_visual);
    bool round_drawn=false;
    Fmatrix shell_pose;
    if (ShellLoading() && m_shell_held &&
        (m_profile.shell_bones[1].size() || m_profile.loose_round_visual.size()))
    {
        const bool loose=m_profile.loose_round_visual.size()!=0;
        const shared_str visual=loose ? m_profile.loose_round_visual : m_profile.visual;
        if (m_shell_visual_name!=visual)
        {
            ReleaseModel(m_shell_visual);
            m_shell_pose_cache.Reset();
            m_shell_visual_name=visual;
        }
        if (!m_shell_visual) m_shell_visual=::Render->model_Create(
            visual.c_str());
        // A changed profile must not hide every bone of a stale model.
        auto* shell=m_shell_visual ? m_shell_visual->dcast_PKinematics() : nullptr;
        const bool skinned=shell && (loose || shell->LL_BoneID(m_profile.shell_bones[1].c_str())<shell->LL_BoneCount());
        // A dedicated cartridge need not have a skeleton.
        if (skinned || (loose && m_shell_visual))
        {
            // Measured first: the hold puts its middle in the fist.
            MeasureHeldRound(m_shell_visual,visual,loose ? nullptr : m_profile.shell_bones[1].c_str());
            if (GuidedRoundPose(shell_pose) || ShellHandPose(shell_pose))
            {
                if (skinned)
                {
                    shell->Callback(CollapseHiddenBones,nullptr);
                    vr::ApplyWeaponPose(*shell,m_shell_poses,BonePose,bctCustom,nullptr,0.f,nullptr,
                        {m_profile.shell_bones[1].c_str()},!loose,true,true,nullptr,{}, {},nullptr,0.f,{},true,
                        &m_shell_pose_cache,Device.dwFrame);
                    auto& vis=m_shell_visual->getVisData();
                    vis.box.min.sub(RoundCentre(),m_profile.shell_box_half);
                    vis.box.max.add(RoundCentre(),m_profile.shell_box_half);
                    vis.box.getsphere(vis.sphere.P,vis.sphere.R);
                }
                ::Render->set_Transform(&shell_pose);
                ::Render->add_Visual(m_shell_visual);
                round_drawn=true;
            }
        }
    }
    if (!round_drawn && HoldsRound() && HeldRoundFromModel())
    {
        // The launcher's own round from the weapon's model (the RPG-7's
        // rocket, an M203's grenade): as it sits in the launcher, only its
        // subtree shown.
        const shared_str& visual=m_profile.visual;
        if (m_shell_visual_name!=visual)
        {
            ReleaseModel(m_shell_visual);
            m_shell_pose_cache.Reset();
            m_shell_visual_name=visual;
        }
        if (!m_shell_visual) m_shell_visual=::Render->model_Create(visual.c_str());
        auto* shell=m_shell_visual ? m_shell_visual->dcast_PKinematics() : nullptr;
        LPCSTR bone=HeldRoundBone();
        if (shell && shell->LL_BoneID(bone)<shell->LL_BoneCount())
        {
            MeasureHeldRound(m_shell_visual,visual,bone);
            if (GuidedRoundPose(shell_pose) || ShellHandPose(shell_pose))
            {
                shell->Callback(CollapseHiddenBones,nullptr);
                vr::ApplyWeaponPose(*shell,m_shell_poses,BonePose,bctCustom,nullptr,0.f,nullptr,
                    {bone},true,true,true,nullptr,{}, {},nullptr,0.f,{},true,&m_shell_pose_cache,Device.dwFrame);
                auto& vis=m_shell_visual->getVisData();
                vis.box.min.sub(RoundCentre(),m_round ? m_round->half : m_profile.shell_box_half);
                vis.box.max.add(RoundCentre(),m_round ? m_round->half : m_profile.shell_box_half);
                vis.box.getsphere(vis.sphere.P,vis.sphere.R);
                ::Render->set_Transform(&shell_pose);
                ::Render->add_Visual(m_shell_visual);
                round_drawn=true;
            }
        }
    }
    if (!round_drawn && HoldsRound())
    {
        // No round in the weapon's model (a launcher's grenade, a rocket):
        // the ammunition's own model, in the fist as a round is. Its own
        // copy, not the pouch's: the renderer draws a model once a frame,
        // and the pouch drawing the same one first left the hand empty.
        const shared_str ammo=HeldRoundSection();
        const shared_str visual=ammo.size() && pSettings->line_exist(ammo,"visual") ? pSettings->r_string(ammo,"visual") : nullptr;
        if (visual.size() && m_shell_visual_name!=visual)
        {
            ReleaseModel(m_shell_visual);
            m_shell_pose_cache.Reset();
            m_shell_visual_name=visual;
            m_shell_visual=::Render->model_Create(visual.c_str());
        }
        if (visual.size() && m_shell_visual)
        {
            if (IKinematics* skeleton=m_shell_visual->dcast_PKinematics()) skeleton->CalculateBones(TRUE);
            MeasureHeldRound(m_shell_visual,ammo,nullptr);
            if (GuidedRoundPose(shell_pose) || ShellHandPose(shell_pose))
            {
                ::Render->set_Transform(&shell_pose);
                ::Render->add_Visual(m_shell_visual);
            }
        }
    }
    if (m_profile.detachable && m_mechanism.held>=0)
    {
        // Placed on this frame's weapon pose (its pose is kept in weapon
        // space), so it cannot trail a moving gun.
        if (!HeldMagazineKnown()) return true;  // the hand is not tracked: not drawn
        Fmatrix pose=SolvedMagazine(world);
        const unsigned mag_count=m_mechanism.magazines[m_mechanism.held].empty() && m_pouch_preview ?
            PreviewRoundCount() : unsigned(m_mechanism.magazines[m_mechanism.held].size());
        if (!EnsureMagazineVisual(mag_count)) return true;
        auto* magazine=m_mag_visual->dcast_PKinematics();
        if (!magazine) return true;
        // The extracted PM mesh retains the stock skeletal hierarchy. Apply
        // the same audited bind pose as the equipped pistol: using its default
        // animation pose offsets the loose magazine from the well.
        Pose(*magazine,m_poses[1],true,mag_count>0,&m_pose_cache[1],mag_count);
        auto& vis=m_mag_visual->getVisData();
        vis.box.min.set(m_profile.mag_box_center.x-m_profile.mag_box_half.x,
            m_profile.mag_box_center.y-m_profile.mag_box_half.y,
            m_profile.mag_box_center.z-m_profile.mag_box_half.z);
        vis.box.max.set(m_profile.mag_box_center.x+m_profile.mag_box_half.x,
            m_profile.mag_box_center.y+m_profile.mag_box_half.y,
            m_profile.mag_box_center.z+m_profile.mag_box_half.z);
        vis.box.getsphere(vis.sphere.P,vis.sphere.R);
        ::Render->set_Transform(&pose);
        ::Render->add_Visual(m_mag_visual);
    }
    // A released magazine sliding out of the well.
    if (m_ejecting>=0 && m_eject_visual && m_contact && m_contact->path.Valid())
        if (auto* magazine=m_eject_visual->dcast_PKinematics())
        {
            Fmatrix pose=EjectPose(world,m_eject_s);
            const unsigned count=m_eject_fresh ? PreviewRoundCount() :
                unsigned(m_mechanism.magazines[m_ejecting].size());
            Pose(*magazine,m_eject_poses,true,count>0,&m_eject_pose_cache,count);
            auto& vis=m_eject_visual->getVisData();
            vis.box.min.sub(m_profile.mag_box_center,m_profile.mag_box_half);
            vis.box.max.add(m_profile.mag_box_center,m_profile.mag_box_half);
            vis.box.getsphere(vis.sphere.P,vis.sphere.R);
            ::Render->set_Transform(&pose);
            ::Render->add_Visual(m_eject_visual);
        }
    return true;
}

Fmatrix CVrWeaponInteraction::HolsterPose(CActor& actor) const
{
    const Fmatrix body=VrTorsoFrame(actor);
    Fmatrix pose; pose.identity();
    pose.i=body.i; pose.j=body.k; pose.k.set(0,-1,0);
    float range=0.f;
    pose.c.set(0,0,0);
    SlotHolster(actor,pose.c,range);
    Fvector grip=m_profile.grip_offset;
    pose.transform_dir(grip);
    pose.c.sub(grip);
    return pose;
}
void CVrWeaponInteraction::RenderHolster()
{
    if (!g_vr_owns_present || !IsGameTypeSingle()) return;
    auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!actor || actor!=Level().CurrentControlEntity() || actor->inventory().ActiveItem()==&m_weapon) return;
    // Taken by a hand (from the floor or a holster) and not drawn yet: it is
    // already in that hand, never shown on the holster on its way there.
    // Only while its own slot's draw is queued: a weapon in the backpack
    // keeps the slot id it last had (CInventory::Ruck), or none, which
    // matched whenever nothing was drawn, so a stale claim drew it in a hand.
    const bool to_hand=(actor->m_vr_pickup.wield_id==m_weapon.ID() && !actor->m_vr_pickup.wield_stow) ||
        (m_hand_claimed && InQueuedSlot(*actor));
    Fmatrix world;
    if (to_hand)
    {
        // An unprofiled weapon has no hand pose before it is drawn.
        // Measured first: the grip comes from the model.
        if (!Mode() || !EnsureVisual()) return;
        // Not drawn yet, so not yet updated as the weapon in the hand.
        RefreshAuthoredHands();
        if (!HeldPose(world)) return;
        vr::HideHandForFrame(HandOf(Role::Weapon));
        NoteDrawn(HandOf(Role::Weapon) ? "in the right hand, on its way" : "in the left hand, on its way");
    }
    else
    {
        if ((m_weapon.CurrSlot()!=INV_SLOT_2 && m_weapon.CurrSlot()!=INV_SLOT_3) ||
            actor->inventory().ItemFromSlot(m_weapon.CurrSlot())!=&m_weapon)
        {
            NoteDrawn("not drawn (not in a weapon slot)");
            return;
        }
        world=HolsterPose(*actor);
        NoteDrawn(HandOf(Role::Weapon) ? "on the right-hand holster" : "on the left-hand holster");
    }
    // A gun without an audited physical profile still gets a visible world
    // model in its slot; only the advanced magazine/slide posing needs one.
    if (!Mode())
    {
        if (m_weapon.Visual())
        {
            ::Render->set_Transform(&world);
            ::Render->add_Visual(m_weapon.Visual());
        }
        return;
    }
    if (!EnsureVisual()) return;
    auto* model=m_visual->dcast_PKinematics();
    if (!model) return;
    EnsurePosed(*model);
    ::Render->set_Transform(&world);
    ::Render->add_Visual(m_visual);
}
void CVrWeaponInteraction::EnsurePosed(IKinematics& model)
{
    // Both eyes draw the same pose.
    if (m_posed_frame==Device.dwFrame && m_posed_inserted==m_mechanism.inserted) return;
    const unsigned in_magazine=unsigned(m_weapon.m_magazine.size())-std::min(unsigned(m_weapon.m_magazine.size()),
        unsigned(m_mechanism.chamber));
    Pose(model,m_poses[0],false,in_magazine>0,&m_pose_cache[0],in_magazine);
    m_posed_frame=Device.dwFrame; m_posed_inserted=m_mechanism.inserted;
}

void CVrWeaponInteraction::ReleaseModels()
{
    m_authored_sampled=false;
    // Chosen again against the profile measured with the model.
    m_cycle_grab_at.reset();
    // Measured again with the model (MeasureOptics gives its glass).
    m_sight_measured=false;
    m_overlay_order.clear();
    m_model_data.bind_local.clear();
    for (auto& states:m_model_data.state_local) states.clear();
    ReleaseModel(m_visual);
    m_pose_cache[0].Reset();
    m_poses[0].clear();
    ReleaseTransientModels();
}
// The models of what the mechanism holds (magazines, the ejecting one, a
// shell, the pouch's rounds); the weapon's own model and everything measured
// on it stay.
void CVrWeaponInteraction::ReleaseTransientModels()
{
    m_posed_frame=u32(-1);
    ReleaseModel(m_mag_visual);
    ReleaseModel(m_eject_visual);
    ReleaseModel(m_shell_visual);
    m_shell_visual_name=nullptr;
    m_pose_cache[1].Reset(); m_eject_pose_cache.Reset(); m_shell_pose_cache.Reset();
    ReleaseModel(m_pouch_visual);
    m_pouch_section=nullptr;
    m_round.reset(); m_round_key.clear();
    m_shell_poses.clear();
    m_mag_visual_count=unsigned(-1);
    m_poses[1].clear();
}
void CVrWeaponInteraction::RetireProp(DropProp& prop)
{
    if (prop.shell) destroy_physics_shell(prop.shell);
    prop.shell=nullptr;
    ReleaseModel(prop.visual);
}
void CVrWeaponInteraction::ReleaseProps()
{
    for (auto& prop:m_props) RetireProp(prop);
    m_props.clear();
}
void CVrWeaponInteraction::Destroy()
{
    ReleaseProps(); ReleaseModels();
}

bool CVrWeaponInteraction::SlotHolster(CActor& actor, Fvector& point, float& range) const
{
    // Long guns over the shoulder, handguns on the hip, on the side of the
    // hand that holds the weapon: the rig mirrors with the hand, and the
    // ammunition pouch is on the free hand's hip (VrPouchPoint). A long gun
    // put away by hand stays on that shoulder (VrSlotShoulderRight).
    const u16 slot=m_weapon.CurrSlot();
    if (slot!=INV_SLOT_2 && slot!=INV_SLOT_3) return false;
    // In the hand, a long gun goes back over either shoulder: the one the
    // hand is nearer (VrSlotHolsterNear).
    Fmatrix hand;
    int shoulder=-1;
    if (actor.inventory().ActiveItem()==&m_weapon && vr::HandTransform(HandOf(Role::Weapon),false,hand))
        return VrSlotHolsterNear(actor,m_weapon,slot,HandOf(Role::Weapon)==1,hand.c,point,range,shoulder);
    return VrSlotHolster(actor,m_weapon,slot,HandOf(Role::Weapon)==1,point,range);
}
int CVrWeaponInteraction::PutAwayShoulder(CActor& actor) const
{
    const u16 slot=m_weapon.CurrSlot();
    Fmatrix hand;
    Fvector point;
    float range=0.f;
    int shoulder=-1;
    if ((slot!=INV_SLOT_2 && slot!=INV_SLOT_3) || !vr::HandTransform(HandOf(Role::Weapon),false,hand) ||
        !VrSlotHolsterNear(actor,m_weapon,slot,HandOf(Role::Weapon)==1,hand.c,point,range,shoulder))
        return -1;
    return shoulder;
}
bool CVrWeaponInteraction::InQueuedSlot(CActor& actor) const
{
    CInventory& inventory=actor.inventory();
    const u16 slot=m_weapon.CurrSlot();
    return slot!=NO_ACTIVE_SLOT && inventory.ItemFromSlot(slot)==&m_weapon &&
        inventory.GetNextActiveSlot()==slot && inventory.GetActiveSlot()!=slot;
}
void CVrWeaponInteraction::UpdateHandClaim(CActor& actor)
{
    // Not the active item (in the backpack, dropped, given away): its next
    // draw is a draw (ResolveDrawHand). Only slot weapons reach
    // ResolveDrawHand every frame, so one put in the backpack kept m_in_hand
    // from its last draw; drawn again from the inventory, it skipped its
    // hand placement and was held only by VrHandsUpdate's safety net.
    if (m_in_hand && actor.inventory().ActiveItem()!=&m_weapon) m_in_hand=false;
    if (!m_hand_claimed) return;
    const auto& pickup=actor.m_vr_pickup;
    // Not the player's any more (dropped, given away): no claim either.
    const bool active=m_weapon.H_Parent()==&actor && actor.inventory().ActiveItem()==&m_weapon;
    const bool wield=pickup.wield_id==m_weapon.ID() && !pickup.wield_stow;
    const bool owned=m_weapon.H_Parent()==&actor;
    if (vr::ClaimHolds(active,owned && InQueuedSlot(actor),wield)) return;
    m_hand_claimed=false;
    if (vr::ContactDebug()>0)
        Msg("* [VR hands] %s: no longer on its way into the %s hand (%s)",m_weapon.cNameSect().c_str(),
            m_hand==Side::Right ? "right" : "left",m_weapon.CurrSlot()==NO_ACTIVE_SLOT ||
            actor.inventory().ItemFromSlot(m_weapon.CurrSlot())!=&m_weapon ? "not in its slot" :
            "another draw came first");
}
void CVrWeaponInteraction::NoteDrawn(const char* where)
{
    if (where==m_drawn_as) return;
    m_drawn_as=where;
    if (vr::ContactDebug()>0) Msg("* [VR hands] %s: drawn %s",m_weapon.cNameSect().c_str(),where);
}
bool CVrWeaponInteraction::HolsterGrabDistance(CActor& actor, const Fvector& hand,
    float& distance) const
{
    Fvector point;
    float range=0.f;
    if (m_weapon.H_Parent()!=&actor || !SlotHolster(actor,point,range)) return false;
    distance=VrHolsterDistance(actor,point,hand);
    return distance<=range;
}
bool CVrWeaponInteraction::HolsterPointFor(CActor& actor, Fvector& point, float& range) const
{
    // A knife or binoculars held as a weapon goes back to its body slot.
    return VrBodySlotHolster(actor,m_weapon.CurrSlot(),point,range) || SlotHolster(actor,point,range);
}
bool CVrWeaponInteraction::HolsterDistance(CActor& actor, float& distance, float& range) const
{
    Fmatrix hand;
    Fvector point;
    range=0.f;
    if (!vr::HandTransform(HandOf(Role::Weapon),false,hand) || !HolsterPointFor(actor,point,range)) return false;
    distance=VrHolsterDistance(actor,point,hand.c);
    return true;
}
bool CVrWeaponInteraction::WeaponReady() const
{
    const u32 state=m_weapon.GetState();
    // The bore state is the idle's: GAMMA's first-wield inspect (Doom-like
    // weapon inspection) holds it up to 20 s, and the desktop's fire key
    // cuts it short as the trigger does here (FireStart accepts it).
    return (state==CWeapon::eIdle || state==CWeapon::eMisfire || state==CHUDState::eBore) &&
        m_weapon.GetNextState()==state && !m_weapon.IsPending();
}
bool CVrWeaponInteraction::NativeFirePending() const
{
    return vr::NativeFirePending(m_weapon.GetState()==CWeapon::eFire,
        m_weapon.GetNextState()==CWeapon::eFire);
}
bool CVrWeaponInteraction::ReleaseWanted(CActor& actor, bool opened, bool open)
{
    // The rules are vr::ReleaseDecision (VrPickupPolicy.h): armed once clear
    // of the holster or held briefly; then an open hand at the holster puts
    // it back, opened elsewhere it leaves the hand. A weapon drawn without a
    // grip (a key, a loaded save) stays until the grip has held it once.
    // Every weapon is held only while its grip is (hold, never toggle).
    float distance=FLT_MAX, range=0.f;
    if (!HolsterDistance(actor,distance,range)) distance=FLT_MAX;
    if (!m_active_since) m_active_since=Device.dwTimeGlobal|1;
    const int held=int(Device.dwTimeGlobal-m_active_since);
    vr::Release release=vr::ReleaseDecision(m_holster,distance,range,held>0 ? unsigned(held) : 0u,open,opened);
    // Opened out of tracking (behind the back): back in its holster, never
    // let fall; a drop needs the hand's place and motion (ticket 04).
    Fmatrix weapon_hand;
    if (opened && !vr::HandTransform(HandOf(Role::Weapon),false,weapon_hand)) release=vr::Release::Holster;
    if (release==vr::Release::None) return false;
    m_release_holster=release==vr::Release::Holster;
    // The shoulder the hand is at as it lets go (the put-away may wait on
    // the weapon's animation while the hand moves on).
    m_release_shoulder=m_release_holster ? PutAwayShoulder(actor) : -1;
    return true;
}
void CVrWeaponInteraction::ResetHold()
{
    m_fire_mode_feedback.Clear();
    m_zoom_turning=false;
    m_carried=m_carry_pump=m_carry_free=false; m_holster={}; m_active_since=0; m_release_pending=false;
}
bool CVrWeaponInteraction::UpdateRelease(CActor& actor, bool wanted, bool gripped)
{
    // Already on its way out (its hide runs): never let go of it twice.
    if (actor.inventory().GetNextActiveSlot()!=m_weapon.CurrSlot()) { m_release_pending=false; return false; }
    if (wanted && !m_release_pending)
    {
        m_release_since=Device.dwTimeGlobal|1;
        if (vr::ContactDebug()>0)
            Msg("* [VR release] %s: %s (state %u, next %u%s)",m_weapon.cNameSect().c_str(),
                m_release_holster ? "to the holster" : "out of the hand",m_weapon.GetState(),m_weapon.GetNextState(),
                m_weapon.IsPending() ? ", pending" : "");
    }
    if (wanted) m_release_pending=true;
    if (gripped) m_release_pending=false;
    if (!m_release_pending) return false;
    m_weapon.FireEnd();
    // Put away directly at rest, otherwise through the weapon's hide/drop.
    // Native reload, switching and firing (including animation) finish first;
    // a launched rocket must consume its round before normalization/drop.
    // The destination was fixed when the hand opened.
    const u32 state=m_weapon.GetState();
    const bool ready=WeaponReady();
    const bool native_busy=state==CWeapon::eReload || state==CWeapon::eSwitch ||
        m_weapon.GetNextState()==CWeapon::eReload;
    const bool fire_pending=NativeFirePending();
    if (fire_pending) m_weapon.CWeapon::FireEnd();
    if (!vr::ReleaseNow(ready,native_busy,fire_pending)) return false;
    // It stays on the shoulder it was put away on: the one the hand reached
    // (PutAwayShoulder), else its slot's (VrSlotShoulderRight).
    if (m_release_holster)
    {
        const int reached=m_release_shoulder>=0 ? m_release_shoulder : PutAwayShoulder(actor);
        m_holster_shoulder=reached>=0 ? reached :
            VrSlotShoulderRight(actor,m_weapon,m_weapon.CurrSlot()==INV_SLOT_3 ? INV_SLOT_3 : INV_SLOT_2,
                HandOf(Role::Weapon)==1) ? 1 : 0;
    }
    VrReleaseHeldWeapon(actor,m_weapon,m_release_holster ? 1 : 0,ready);
    if (vr::ContactDebug()>0)
        Msg("* [VR release] %s: %s after %d ms (%s)",m_weapon.cNameSect().c_str(),
            m_release_holster ? "holstered" : "let go",_max(0,int(Device.dwTimeGlobal-m_release_since)),
            ready ? "at rest" : "through its hide");
    m_release_pending=false;
    return true;
}
float CVrWeaponInteraction::MagazineGrabDistance(const Fmatrix& world, const Fvector& hand) const
{
    // The magazine's exposed surface, measured from its mesh (a curved or
    // raked magazine is taken where it is), within 6.5 cm of the hand's
    // grip centre: the fingers are round it.
    if (m_contact && !m_contact->grab_samples.empty())
    {
        Fmatrix inverse; inverse.invert(world);
        Fvector local; inverse.transform_tiny(local,hand);
        const vr::V3 at=V(local);
        float nearest=flt_max;
        for (const vr::V3& p:m_contact->grab_samples) nearest=std::min(nearest,vr::Dot(p-at,p-at));
        return nearest<=0.065f*0.065f ? _sqrt(nearest) : flt_max;
    }
    // Around the magazine's body below where it enters the weapon (a
    // pistol's grip hides all but the floorplate, taken 5 cm up it; a
    // rifle's magazine its whole length), from 10 cm under the floorplate:
    // long along the magazine, not wider. Within the controller's
    // grip centre's distance of the body when the fingers are round it. The
    // sphere round the floorplate this replaces sat inside the receiver of
    // many rifles, so a hand had to reach up through the weapon to take
    // their magazine.
    Fmatrix inverse; inverse.invert(world);
    Fvector local; inverse.transform_tiny(local,hand);
    local.sub(m_profile.mag_base);
    const Fvector& axis=m_profile.well_axis;
    const float along=local.dotproduct(axis);
    Fvector across=local; across.mad(axis,-along);
    const float length=2.f*m_profile.mag_box_half.y;
    const float exposed=Handgun() ? 0.05f : std::max(length,0.04f);
    const float body=std::max(m_profile.mag_box_half.x,m_profile.mag_box_half.z);
    const float girth=body+0.055f;
    if (along<-0.10f || along>exposed || across.magnitude()>girth) return flt_max;
    // From the body's side (a hand under the floorplate is on its axis).
    return std::max(0.f,across.magnitude()-body);
}
u8 CVrWeaponInteraction::PouchAmmo() const
{
    const size_t count=m_weapon.m_ammoTypes.size();
    if (!count) return 0;
    if (m_pouch_frame==Device.dwFrame && m_pouch_for==m_pouch_ammo) return m_pouch_result;
    m_pouch_frame=Device.dwFrame;
    m_pouch_for=m_pouch_ammo;
    if (m_pouch_ammo<count && (m_weapon.unlimited_ammo() || !m_weapon.m_pInventory ||
        m_weapon.m_pInventory->GetAny(m_weapon.m_ammoTypes[m_pouch_ammo].c_str())))
        return m_pouch_result=m_pouch_ammo;
    const u8 next=m_weapon.m_set_next_ammoType_on_reload;
    return m_pouch_result=u8(std::min<size_t>(next<count ? next : m_weapon.m_ammoType,count-1));
}
bool CVrWeaponInteraction::SwapPouchAmmo()
{
    // As the desktop's next-ammunition key: the next type carried.
    const auto& types=m_weapon.m_ammoTypes;
    if (types.size()<2 || !m_weapon.m_pInventory) return false;
    const u8 current=PouchAmmo();
    for (size_t step=1;step<types.size();++step)
    {
        const u8 type=u8((current+step)%types.size());
        if (!m_weapon.unlimited_ammo() && !m_weapon.m_pInventory->GetAny(types[type].c_str())) continue;
        m_pouch_ammo=type;
        m_pouch_swap_time=Device.dwTimeGlobal;
        // A loaded spare magazine waiting in the pouch goes back into the
        // boxes: the next one taken is filled with the new rounds.
        for (int index=0;index<2;++index)
            if (index!=m_mechanism.inserted && index!=m_mechanism.held && !m_mechanism.magazines[index].empty())
            {
                ReturnCartridges(m_mechanism.magazines[index]);
                m_mechanism.magazines[index].clear();
            }
        // Shells loaded one by one and native reloads take the type the
        // desktop key would have set.
        if (!Mode() || !m_profile.detachable) m_weapon.m_set_next_ammoType_on_reload=type;
        Msg("* [VR weapon] %s: pouch now gives %s",m_weapon.cNameSect().c_str(),types[type].c_str());
        return true;
    }
    return false;
}
bool CVrWeaponInteraction::PouchAmmoShown(shared_str& section) const
{
    if (m_weapon.m_ammoTypes.empty() || !m_pouch_swap_time || Device.dwTimeGlobal-m_pouch_swap_time>1500) return false;
    section=m_weapon.m_ammoTypes[PouchAmmo()];
    return true;
}
void CVrWeaponInteraction::ShowFireMode()
{
    auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!vr::GameplayActive() || !actor || actor->inventory().ActiveItem()!=&m_weapon || m_holstered || m_carried)
    {
        m_fire_mode_feedback.Clear();
        return;
    }
    if (DualPump()) m_fire_mode_feedback.ShowPump(m_pump_mode,Device.dwTimeGlobal);
    else m_fire_mode_feedback.Show(m_weapon.GetCurrentFireMode(),Device.dwTimeGlobal);
}
bool CVrWeaponInteraction::FireModeShown(LPCSTR& text) const
{
    // A scope's power is shown to a support hand turning its ring with the
    // weapon carried in that hand alone; a fire mode only to a held weapon.
    if (m_holstered || (m_carried && !m_fire_mode_feedback.power) || !m_fire_mode_feedback.Visible(Device.dwTimeGlobal))
        return false;
    text=m_fire_mode_feedback.text;
    return true;
}
bool CVrWeaponInteraction::GripField(int side, vr::HandScene& scene, Fmatrix& world, float& ceiling,
    const void*& object, unsigned& version, vr::GripKind& kind)
{
    scene.Clear();
    version=0;
    if (Transform(world))
    {
        // A support hand holding a round (shell or cartridge) closes on it.
        if (side==HandOf(Role::Support) && HoldsRound())
        {
            Fmatrix pose;
            if (!m_round || m_round->mesh.Empty() || !(GuidedRoundPose(pose) || ShellHandPose(pose))) return false;
            scene.Add(&m_round->mesh,ToFrame(Fmatrix().mul_43(Fmatrix().invert(world),pose)));
            scene.owner=m_round;
            ceiling=flt_max;
            object=&m_weapon;
            kind=vr::GripKind::Magazine;
            return true;
        }
        // A hand holding the weapon by a hold of its own (SolveFreeHold), as
        // the support hand or carrying it alone: its palm and fingers close
        // on the part it holds. The thumb may go over it (a carry handle).
        const bool own_hold=m_support_shape && m_support_shape->count &&
            ((side==HandOf(Role::Support) && m_supporting && m_support_free && !m_support_cup && !m_launcher_held) ||
            (side==HandOf(Role::Weapon) && m_carried && m_carry_free));
        if (own_hold)
        {
            for (int n=0;n<m_support_shape->count;++n) scene.Add(&m_support_shape->prisms[n],vr::Frame());
            scene.owner=m_support_shape;
            ceiling=flt_max;
            object=m_support_shape.get();
            version=m_support_shape->version;
            kind=vr::GripKind::ForeEnd;
            return true;
        }
        if (!m_contact) return false;
        version=m_contact->version;
        // A support hand holding a magazine closes on the magazine.
        if (side==HandOf(Role::Support) && m_mechanism.held>=0)
        {
            if (!HeldMagazineKnown()) return false;
            if (m_contact->magazine_mesh.Empty()) return false;
            scene.Add(&m_contact->magazine_mesh,ToFrame(Fmatrix().mul_43(Fmatrix().invert(world),SolvedMagazine(world))));
            scene.owner=m_contact;
            ceiling=flt_max;
            object=&m_weapon;
            kind=vr::GripKind::Magazine;
            return true;
        }
        // Closed on the seated magazine: on it, where the weapon has it.
        if (side==HandOf(Role::Support) && m_mag_grip.held)
        {
            if (m_contact->magazine_mesh.Empty()) return false;
            scene.Add(&m_contact->magazine_mesh,vr::Frame());
            scene.owner=m_contact;
            ceiling=flt_max;
            object=&m_weapon;
            kind=vr::GripKind::Magazine;
            return true;
        }
        // Otherwise the weapon is held as its first-person animation holds
        // it (the animation's hands and the arm IK); the fitter never wraps
        // the weapon's body.
        return false;
    }
    return false;
}
bool CVrWeaponInteraction::MagazineHandPose(int hand, Fmatrix& root, bool as_drawn) const
{
    // The magazine stands upright in the fist: its well axis follows the
    // controller's up and its front the pointing direction (aim pose), so a
    // hand held like the weapon hand presents it straight to the well, without
    // the forward lean of the controller handle. Its base sits at the handle
    // centre, so the whole magazine is above the fist and reaches the well
    // without lifting the hand into the weapon.
    Fmatrix grip, aim;
    if (!vr::HandTransform(hand,false,grip) || !vr::HandTransform(hand,true,aim)) return false;
    // Taken out of the weapon by hand: exactly where the hand closed on it,
    // held rigidly (a curved or raked magazine does not jump to a hold
    // point 10-20 cm off the fingers).
    if (m_mag_grabbed && !as_drawn && hand==HandOf(Role::Support)) { root.mul_43(grip,m_mag_in_hand); return true; }
    if (vr::AnimatedGrip() && hand==0 && m_hand==Side::Right && !m_hands.maghand_local.empty())
    {
        // The controller is the reload animation's left hand: its knuckles
        // face the controller's front (-Y), its index side up the handle
        // (+Z), its palm on the handle centre; the magazine sits in that hand
        // exactly as animated.
        Fvector frame[3];
        frame[0].invert(grip.j);
        frame[1]=grip.k;
        frame[1].mad(frame[0],-frame[1].dotproduct(frame[0])).normalize_safe();
        frame[2].crossproduct(frame[0],frame[1]);
        Fmatrix held; held.identity();
        Fvector* axes[3]={&held.i,&held.j,&held.k};
        for (int a=0;a<3;++a)
        {
            axes[a]->set(0,0,0);
            for (int b=0;b<3;++b) axes[a]->mad(frame[b],m_hands.maghand_basis[b][a]);
        }
        Fvector palm; held.transform_dir(palm,m_hands.maghand_palm);
        held.c.sub(grip.c,palm);
        Fmatrix to_hand; to_hand.invert(m_hands.maghand_in_root);
        root.mul_43(held,to_hand);
        // The wrist where the arm puts a free hand on this controller
        // (vr_wrist_behind_grip, toward the forearm):
        // placed by its estimated palm, the animation's hand sat 5-8 cm
        // ahead of it and the arm jumped forward as the magazine was taken.
        Fvector wrist_fix;
        {
            Fmatrix hand_now; hand_now.mul_43(root,m_hands.maghand_in_root);
            const float along=Fvector().sub(hand_now.c,grip.c).dotproduct(frame[0]);
            wrist_fix.mul(frame[0],clampr(-vr_wrist_behind_grip-along,-0.1f,0.1f));
        }
        // The animation's hold is only used if the magazine is really in the
        // fist: its nearest surface within 3.5 cm of the hand's grip centre
        // (before the wrist is aligned). Some reloads carry a spare or swap
        // parts (an AKS-74U's), and the sampled hold then left the magazine
        // floating off the hand.
        bool in_fist=!m_contact || m_contact->magazine.samples.empty();
        if (!in_fist)
        {
            for (const vr::V3& sample:m_contact->magazine.samples)
                if (Near(Point(root,F(sample)),grip.c,0.035f)) { in_fist=true; break; }
        }
        if (in_fist) { root.c.add(wrist_fix); return true; }
    }
    const Fvector& axis=m_profile.well_axis;
    Fvector front; front.set(0.f,0.f,1.f);
    front.mad(axis,-front.dotproduct(axis)).normalize_safe();
    Fvector side; side.crossproduct(axis,front);
    Fvector up=aim.j, forward=aim.k;
    Fvector across; across.crossproduct(up,forward);
    root.identity();
    Fvector* rows[3]={&root.i,&root.j,&root.k};
    for (int row=0;row<3;++row)
    {
        rows[row]->set(0,0,0);
        rows[row]->mad(across,side[row]).mad(up,axis[row]).mad(forward,front[row]);
    }
    // Held by its body: the middle of its lowest 40% (a curved AK magazine's
    // base point, carried down its axis, lies off the magazine).
    Fvector body=m_profile.mag_base;
    if (m_contact && m_hold_body_contact==m_contact.get() && m_hold_body_axis.similar(axis))
        body=m_hold_body;
    else if (m_contact && !m_contact->magazine.samples.empty())
    {
        float low=flt_max, high=-flt_max;
        for (const vr::V3& s:m_contact->magazine.samples)
        {
            const float along=F(s).dotproduct(axis);
            low=std::min(low,along); high=std::max(high,along);
        }
        Fvector sum; sum.set(0,0,0); unsigned used=0;
        for (const vr::V3& s:m_contact->magazine.samples)
            if (F(s).dotproduct(axis)<=low+0.4f*(high-low)) { sum.add(F(s)); ++used; }
        if (used) body=sum.div(float(used));
        m_hold_body_contact=m_contact.get();
        m_hold_body_axis=axis;
        m_hold_body=body;
    }
    Fvector hold; root.transform_dir(hold,body);
    root.c.sub(grip.c,hold);
    // Held a little behind the handle centre, where the fingers close on it.
    root.c.mad(forward,-kMagazineHoldBack);
    return true;
}
bool CVrWeaponInteraction::HeldMagazineKnown() const
{
    // MagazineHandPose needs nothing but the tracked hand.
    if (m_guide.active && m_contact) return true;
    const int hand=HandOf(Role::Support);
    Fmatrix pose;
    return vr::HandTransform(hand,false,pose) && vr::HandTransform(hand,true,pose);
}
Fmatrix CVrWeaponInteraction::SolvedMagazine(const Fmatrix& world) const
{
    Fmatrix pose;
    if (m_guide.active && m_contact) pose.mul_43(world,ToMatrix(m_guide.pose));
    else if (!MagazineHandPose(HandOf(Role::Support),pose)) pose=world;
    // Just drawn out of the well: easing from there into the hand's hold.
    else if (m_guide.Drawn())
        pose.mul_43(world,ToMatrix(m_guide.Pose(ToFrame(Fmatrix().mul_43(Fmatrix().invert(world),pose)))));
    return pose;
}
void CVrWeaponInteraction::SeatMagazine(const Fvector& sound_at)
{
    m_guide.active=false;
    m_inserting=false;
    if (m_mechanism.held<0) return;
    // A released magazine still in the well falls clear first: from the end
    // of its way out, not inside the well the new one is entering.
    DropEjecting(1.f);
    // Only a magazine drawn from the pouch is filled from reserve as it
    // seats. One taken out of the weapon (empty or not), caught dropping or
    // picked up holds what it holds: an emptied one taken out and pushed
    // back in was refilled, a free reload with no pouch.
    if (m_guide.armed && FreshFromPouch()) FillMagazine(m_mechanism.held);
    m_mag_from_world=false;
    m_mag_from_pouch=false;
    if (!m_mechanism.magazines[m_mechanism.held].empty())
        m_weapon.m_ammoType=m_mechanism.magazines[m_mechanism.held].back().m_LocalAmmoType;
    if (m_mechanism.Insert(m_weapon.m_magazine))
    {
        m_pouch_preview=false;
        PlayHandling(SoundMagIn,sound_at);
        vr::HandHaptic(HandOf(Role::Support),0.25f);
        vr::HandHaptic(HandOf(Role::Weapon),0.15f);
    }
}
void VrContactTiming(int what, float microseconds, bool cached)
{
    struct Totals { double sum=0.0; float max=0.f; unsigned count=0, cached=0; };
    static Totals totals[2];
    static u32 since=0;
    Totals& t=totals[what ? 1 : 0];
    t.sum+=microseconds; t.max=std::max(t.max,microseconds); ++t.count; t.cached+=cached;
    if (!since) since=Device.dwFrame;
    if (Device.dwFrame-since<120) return;
    Msg("* [VR contact] over %u frames: magazine %u solves avg %.1f max %.1f us; fingers %u solves "
        "avg %.1f max %.1f us, %u%% cached",Device.dwFrame-since,
        totals[0].count,totals[0].count ? float(totals[0].sum/totals[0].count) : 0.f,totals[0].max,
        totals[1].count,totals[1].count ? float(totals[1].sum/totals[1].count) : 0.f,totals[1].max,
        totals[1].count ? totals[1].cached*100/totals[1].count : 0u);
    totals[0]=totals[1]=Totals();
    since=Device.dwFrame;
}
// A drawn hand on its way from one hold to another since `start` (ms): a
// tenth of a second.
static Fmatrix EaseHold(const Fmatrix& from, const Fmatrix& to, u32 start)
{
    const float t=clampr(float(Device.dwTimeGlobal-start)/100.f,0.f,1.f);
    if (t>=1.f) return to;
    return BlendPose(from,to,vr::SmoothStep(t));
}
Fmatrix CVrWeaponInteraction::SupportHoldLocal() const
{
    return EaseHold(m_support_closed,m_support_hand,m_support_grab_time);
}
void CVrWeaponInteraction::GripSeatedMagazine(const Fmatrix& world, const Fmatrix& hand)
{
    m_supporting=m_support_cup=false;
    m_mag_grip_closed.mul_43(Fmatrix().invert(world),hand);
    m_mag_grip_hand=m_mag_grip_closed;
    m_mag_grip_time=Device.dwTimeGlobal;
    // The fist comes onto the magazine (taken from up to 6.5 cm off): its
    // centre to within 5 mm of the nearest surface, the wrist as it was. The
    // palm is then kept out of the mesh and the fingers close on it.
    if (!m_contact || m_contact->grab_samples.empty()) return;
    const vr::V3 at=V(m_mag_grip_closed.c);
    vr::V3 nearest=m_contact->grab_samples.front();
    for (const vr::V3& p:m_contact->grab_samples)
        if (vr::Dot(p-at,p-at)<vr::Dot(nearest-at,nearest-at)) nearest=p;
    Fvector to; to.set(nearest.x,nearest.y,nearest.z); to.sub(m_mag_grip_closed.c);
    const float distance=to.magnitude();
    if (distance>0.005f) m_mag_grip_hand.c.mad(to,(distance-0.005f)/distance);
}
bool CVrWeaponInteraction::SupportHandOverride(Fmatrix& grip) const
{
    Fmatrix world, pose;
    if (m_zoom_turning && m_sight.type==SightScope && Transform(world) && vr::HandTransform(HandOf(Role::Support),false,grip))
    {
        // On the scope's power ring while it turns: where it took the ring,
        // carried round the scope as far as the ring has turned (clockwise
        // seen from behind, as vr::TurnAbout counts it), so it stops with
        // the ring at either end. The wrist keeps the tracked hand's turn.
        const float turn=(m_zoom_t-m_zoom_hand_t)*vr::zoom_ring_travel;
        Fvector to; to.sub(m_zoom_hand_local,m_sight.window);
        const float along=to.dotproduct(m_sight.dir);
        Fvector across; across.mad(to,m_sight.dir,-along);
        Fvector beside; beside.crossproduct(m_sight.dir,across);
        Fvector turned; turned.mad(m_sight.window,m_sight.dir,along);
        turned.mad(across,_cos(turn)).mad(beside,-_sin(turn));
        grip.c=Point(world,turned);
        return true;
    }
    for (int i=0;i<m_profile.part_count;++i)
        if (m_parts[i].hand==HandOf(Role::Support) && Transform(world) && vr::HandTransform(HandOf(Role::Support),false,grip))
        {
            // The hand stays on the handle, which moves on its own path; the
            // wrist keeps the tracked hand's turn, so taking it never snaps.
            const vr::V3 a=vr::PartHeldPoint(m_profile.parts[i],m_parts[i]);
            grip.c=Point(world,Fvector().set(a.x,a.y,a.z));
            return true;
        }
    if (m_racking && Transform(world) && vr::HandTransform(HandOf(Role::Support),false,grip))
    {
        // The hand stays on the slide or charging handle, moving with it; on
        // a bolt-action's knob, along its path (up through the turn, back).
        grip.c=Point(world,CycleGrabLocal());
        grip.c.mad(world.k,-CycleGrabTravel());
        return true;
    }
    // On the seated magazine: it stays there while the trigger holds it.
    if (m_mag_grip.held && Transform(world))
    {
        grip.mul_43(world,EaseHold(m_mag_grip_closed,m_mag_grip_hand,m_mag_grip_time));
        return true;
    }
    // On the launcher: where it closed on it, the wrist as it was then.
    if (m_launcher_held && Transform(world))
    {
        grip.mul_43(world,m_launcher_hand);
        return true;
    }
    // On the fore-end where it closed, the animation's hand being too far off:
    // from the controller's place to its hold round the fore-end in a tenth
    // of a second, never a jump.
    if (m_supporting && m_support_free && !m_support_cup && Transform(world))
    {
        grip.mul_43(world,SupportHoldLocal());
        return true;
    }
    if (m_supporting && AimTransform(world))
    {
        // The support hand stays on the weapon: around the grip below the
        // weapon hand (cup), or under the bore at the nearest point of the
        // barrel line (fore-end). Frames are controller-equivalent: +K up
        // the handle, -J toward the knuckles.
        Fmatrix hand;
        if (!vr::HandTransform(HandOf(Role::Weapon),false,hand)) return false;
        Fvector muzzle=Point(world,MuzzleLocal());
        Fvector axis; axis.sub(muzzle,hand.c);
        float length=axis.magnitude();
        if (length<0.15f) { axis=world.k; length=0.6f; }
        else axis.div(length);
        grip.identity();
        if (m_support_cup)
        {
            grip.k=world.j;
            grip.j.invert(world.k);
            grip.c=hand.c;
            grip.c.mad(world.j,-0.03f);
        }
        else
        {
            Fmatrix support;
            if (!vr::HandTransform(HandOf(Role::Support),false,support)) return false;
            // Where the hand closed on the barrel line; it stays there, the
            // palm cannot slide along the weapon while held.
            float along=RearSupport() ? clampr(m_support_along,-0.5f,-0.08f) :
                clampr(m_support_along,Handgun() ? 0.12f : 0.04f,length);
            // Riding the fore-end while it is pumped.
            if (m_pumping) along-=m_pump;
            grip.k=axis;
            grip.j.invert(world.j);
            grip.c=hand.c;
            grip.c.mad(axis,along).mad(world.j,-0.035f);
            // Round the mesh's fore-end where the hand closed on it.
            if (const auto forend=ForendPoint())
            {
                Fvector local=Local(world,Fvector().mad(hand.c,axis,along));
                local.x=forend->x; local.y=forend->y;
                grip.c=Point(world,local);
            }
        }
        grip.i.crossproduct(grip.j,grip.k);
        if (m_support_barrels && !m_support_cup && BarrelsOpen())
        {
            // The fore-end hand rides the hinged barrels.
            Fmatrix moved, barrels;
            HingeWorld(world,moved);
            barrels.mul_43(moved,grip);
            grip=barrels;
        }
        return true;
    }
    // A hand holding a round is the controller itself, reported so its
    // fingers close on the round (GripField) rather than into an empty fist.
    if (HoldsRound())
    {
        if (!vr::HandTransform(HandOf(Role::Support),false,grip)) return false;
        // Riding the bore: the hand goes where the round is.
        Fmatrix guided;
        if (GuidedRoundPose(guided)) grip.c=Point(guided,RoundCentre());
        return true;
    }
    // A hand holding a magazine is the controller itself (the magazine
    // follows it exactly), reported so its fingers close on the magazine;
    // while the well has the magazine the hand rides it on the well's line.
    if (!m_profile.detachable || m_mechanism.held<0 || !vr::HandTransform(HandOf(Role::Support),false,grip)) return false;
    Fmatrix target;
    if (m_guide.Drawn() && Transform(world) && MagazineHandPose(HandOf(Role::Support),target))
    {
        Fmatrix correction, controller=grip;
        correction.mul_43(SolvedMagazine(world),Fmatrix().invert(target));
        grip.mul_43(correction,controller);
    }
    // Just drawn out of its grip: from there, never a jump.
    if (m_mag_drawn_time && Device.dwTimeGlobal-m_mag_drawn_time<100 && Transform(world))
        grip=EaseHold(Fmatrix().mul_43(world,m_mag_grip_hand),Fmatrix(grip),m_mag_drawn_time);
    return true;
}

CPhysicsShell* CVrWeaponInteraction::CreateShell(int index, const Fmatrix& pose, Role source)
{
    if (index<0 || index>1) return nullptr;
    const int source_hand=vr::Index(source);
    return CreateBoxShell(m_profile.mag_box_center,m_profile.mag_box_half,
        0.08f+0.01f*float(m_mechanism.magazines[index].size()),pose,m_hand_velocity[source_hand],m_hand_angular[source_hand]);
}
void CVrWeaponInteraction::DropInserted(const Fmatrix& world)
{
    // The catch releases: the magazine leaves the weapon at once, then
    // slides out along its way into the well (StepEject) and falls when
    // clear. Its rounds leave the inventory; the chamber round stays.
    // A second release before the first cleared: that one falls now, from
    // where it is.
    DropEjecting(m_eject_s);
    const int index=m_mechanism.EjectInserted(m_weapon.m_magazine);
    if (index<0) return;
    m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
    PlayHandling(SoundMagOut,Point(world,m_profile.mag_base));
    vr::HandHaptic(HandOf(Role::Weapon),0.2f);
    if (m_contact && m_contact->path.Valid())
    {
        StartEject(index,world,0.f,vr::kMagazineEjectShare,vr::Frame(),0.4f,false);
        return;
    }
    // No measured way out: it falls from its seat.
    Fvector out; out.invert(m_profile.well_axis);
    world.transform_dir(out);
    DropFromWell(index,world,Fvector().mad(m_hand_velocity[1],out.normalize_safe(),1.5f),false);
}

void CVrWeaponInteraction::StartEject(int index, const Fmatrix& world, float s, float end, const vr::Frame& lean,
    float speed, bool fresh)
{
    m_ejecting=index;
    m_eject_s=s; m_eject_end=end;
    m_eject_lean=lean;
    m_eject_speed=speed;
    m_eject_fresh=fresh;
    m_eject_world=world;
    ReleaseModel(m_eject_visual);
    m_eject_pose_cache.Reset();
    m_eject_visual=::Render->model_Create(MagazineVisualName(
        fresh ? PreviewRoundCount() : unsigned(m_mechanism.magazines[index].size())).c_str());
}
bool CVrWeaponInteraction::SlideOut(const Fmatrix& world)
{
    // Let go part-way in: nothing holds it, so it slides back out of the
    // well as it sat there and falls. At the mouth it simply drops.
    const int index=m_mechanism.held;
    if (index<0 || !m_guide.active || !m_contact || !m_contact->path.Valid()) return false;
    const vr::InsertPath& path=m_contact->path;
    if (m_guide.s>=path.mouth) return false;
    DropEjecting(1.f);
    StartEject(index,world,m_guide.s,path.mouth,m_guide.pose.Then(path.At(m_guide.s).Inverse()),0.1f,
        m_pouch_preview && m_mechanism.magazines[index].empty());
    m_mechanism.held=-1;
    m_mechanism.next_pouch=index;
    m_guide=vr::MagazineGuide();
    m_inserting=false; m_pouch_preview=false;
    m_mag_grabbed=m_mag_from_world=m_mag_from_pouch=false;
    if (vr::ContactDebug()>0) Note("magazine let go %.0f mm short of its seat: it slides out",m_eject_s*path.length*1000.f);
    return true;
}
Fmatrix CVrWeaponInteraction::EjectPose(const Fmatrix& world, float along) const
{
    return Fmatrix().mul_43(world,ToMatrix(m_eject_lean.Then(m_contact->path.At(along))));
}
void CVrWeaponInteraction::DropEjecting(float along)
{
    if (m_ejecting<0) return;
    const int earlier=m_ejecting;
    m_ejecting=-1;
    Fmatrix sliding=m_eject_world;
    if (m_contact && m_contact->path.Valid()) sliding=EjectPose(m_eject_world,along);
    DropFromWell(earlier,sliding,m_hand_velocity[1],m_eject_fresh);
}
void CVrWeaponInteraction::StepEject()
{
    if (m_ejecting<0) return;
    const int index=m_ejecting;
    Fmatrix world;
    if (!m_contact || !m_contact->path.Valid() || !Transform(world))
    {
        // Put away or switched mid-slide: it falls where it was.
        m_ejecting=-1;
        Fmatrix pose=m_eject_world;
        if (m_contact && m_contact->path.Valid()) pose=EjectPose(m_eject_world,m_eject_s);
        DropFromWell(index,pose,Fvector().set(0.f,0.f,0.f),m_eject_fresh);
        return;
    }
    m_eject_world=world;
    // Its spring pushes it out and gravity pulls it along the well; it
    // never stalls in it.
    const vr::InsertPath& path=m_contact->path;
    // Straight out of the well: the reload's path can curve away further on.
    Fvector out=F(path.Tangent(0.f));
    world.transform_dir(out);
    out.normalize_safe();
    const float dt=clampr(Device.fTimeDelta,0.f,0.05f);
    m_eject_speed=std::max(m_eject_end>vr::kMagazineEjectShare ? 0.15f : 0.4f,m_eject_speed+(2.f-out.y*9.81f)*dt);
    m_eject_s+=m_eject_speed*dt/path.length;
    if (m_eject_s<m_eject_end) return;
    m_ejecting=-1;
    const Fmatrix pose=EjectPose(world,m_eject_end);
    DropFromWell(index,pose,Fvector().mad(m_hand_velocity[1],out,m_eject_speed),m_eject_fresh);
}

void CVrWeaponInteraction::DropFromWell(int index, const Fmatrix& pose, const Fvector& velocity, bool fresh)
{
    ReleaseModel(m_eject_visual);
    m_eject_pose_cache.Reset();
    if (index<0 || index>1) return;
    // Out of the player's hands it is a magazine of its own (DropMagazine).
    if (fresh) FillMagazine(index);
    // The weapon hand's side read as a role, as before 0.26.1: the shell's
    // starting velocities are overwritten just below, so it is not wrong.
    CPhysicsShell* shell=CreateShell(index,pose,vr::RoleFromIndex(HandOf(Role::Weapon)));
    if (shell)
    {
        shell->set_LinearVel(velocity);
        shell->set_AngularVel(Fvector().set(0.f,0.f,0.f));
        LeaveOnFloor(index,shell);
    }
    else ReturnCartridges(m_mechanism.magazines[index]);
    m_mechanism.magazines[index].clear();
    // The emptied magazine is the next one refilled from the pouch.
    m_mechanism.next_pouch=index;
}

VrFloorMagazine* CVrWeaponInteraction::FinishDrop(int index, CPhysicsShell* shell)
{
    if (index<0 || index>1 || !shell)
    {
        if (shell) destroy_physics_shell(shell);
        m_mechanism.Stow();
        return nullptr;
    }
    VrFloorMagazine* left=nullptr;
    if (m_basic_magazine)
    {
        // An unprofiled pistol's: empty (its rounds stayed in the
        // inventory), shown as a box for a while.
        DropProp prop;
        prop.shell=shell;
        prop.proxy=true;
        PushProp(prop);
    }
    else left=LeaveOnFloor(index,shell);
    m_mechanism.DiscardHeld();
    m_inserting=false; m_pouch_preview=false; m_guide=vr::MagazineGuide();
    return left;
}
VrFloorMagazine* CVrWeaponInteraction::LeaveOnFloor(int index, CPhysicsShell* shell)
{
    xr_vector<CCartridge>& rounds=m_mechanism.magazines[index];
    const unsigned count=unsigned(rounds.size());
    IRenderVisual* visual=::Render->model_Create(MagazineVisualName(count).c_str());
    if (!visual || !visual->dcast_PKinematics())
    {
        // Nothing to see or take back: its rounds stay the player's.
        Warn("magazine visual %s unavailable; %u rounds back to reserve",MagazineVisualName(count).c_str(),count);
        ReleaseModel(visual);
        destroy_physics_shell(shell);
        ReturnCartridges(rounds);
        rounds.clear();
        return nullptr;
    }
    // The pool full, its oldest magazine no hand holds goes.
    VrFloorMagazine& magazine=vr::AddToPool(g_floor_magazines,floor_magazine_limit,
        [](const VrFloorMagazine& old) { return old.hand>=0; },
        [](VrFloorMagazine& old)
        {
            Msg("* [VR weapon] floor magazine with %u rounds removed (more than %u)",
                unsigned(old.cartridges.size()),unsigned(floor_magazine_limit));
            RetireFloorMagazine(old);
        });
    magazine.shell=shell;
    magazine.visual=visual;
    magazine.cartridges.swap(rounds);
    rounds.clear();
    magazine.kind=MagazineKind();
    magazine.box_center=m_profile.mag_box_center;
    magazine.box_half=m_profile.mag_box_half;
    {
        Fmatrix grip, root;
        if (vr::HandTransform(HandOf(Role::Support),false,grip) && MagazineHandPose(HandOf(Role::Support),root,true))
        {
            magazine.hold_hand=HandOf(Role::Support);
            magazine.hold.mul_43(Fmatrix().invert(grip),root);
        }
    }
    magazine.expires=Device.dwTimeGlobal+floor_magazine_life;
    // Posed once, here: its bones read magazine.poses, which stays put in
    // the list. The weapon is not needed again.
    Pose(*visual->dcast_PKinematics(),magazine.poses,true,count>0,nullptr,count);
    auto& vis=visual->getVisData();
    vis.box.min.sub(magazine.box_center,magazine.box_half);
    vis.box.max.add(magazine.box_center,magazine.box_half);
    vis.box.getsphere(vis.sphere.P,vis.sphere.R);
    Note("magazine left in the world with %u rounds (session only, %u s)",count,floor_magazine_life/1000);
    return &magazine;
}
shared_str CVrWeaponInteraction::MagazineKind() const
{
    if (!m_profile.detachable || m_basic_magazine) return nullptr;
    string_path kind;
    xr_sprintf(kind,"%s|%s",m_profile.visual.c_str(),m_profile.mag_bone.c_str());
    return kind;
}
bool CVrWeaponInteraction::TakeFloorMagazine(const shared_str& kind, xr_vector<CCartridge>& rounds)
{
    // The kind (a formatted, interned name) last: this is asked every frame.
    if (!Mode() || !m_mechanism.initialized || !kind.size() || m_holstered ||
        m_mechanism.held>=0 || m_ejecting>=0 || m_racking || m_shell_held || kind!=MagazineKind()) return false;
    for (const CCartridge& round:rounds)
        if (std::find(m_weapon.m_ammoTypes.begin(),m_weapon.m_ammoTypes.end(),round.m_ammoSect)==m_weapon.m_ammoTypes.end())
            return false;
    Fmatrix grip;
    if (!vr::HandTransform(HandOf(Role::Support),false,grip)) return false;
    // Each round's ammunition index (m_LocalAmmoType) is the weapon's it came
    // from; this one may list the same rounds in another order, or fewer.
    // Kept, a seated magazine set (and saved) the wrong ammunition type.
    for (CCartridge& round:rounds)
        round.m_LocalAmmoType=u8(std::find(m_weapon.m_ammoTypes.begin(),m_weapon.m_ammoTypes.end(),round.m_ammoSect)-
            m_weapon.m_ammoTypes.begin());
    xr_vector<CCartridge> displaced;
    if (!m_mechanism.TakeFromWorld(rounds,displaced)) return false;
    // The pouch magazine it takes the place of goes into the backpack.
    ReturnCartridges(displaced);
    // Held as one drawn from the pouch (it floated where the hand had closed
    // near it, up to 12 cm off, or 9 cm ahead when pulled).
    m_mag_grabbed=false;
    m_mag_from_world=true;
    m_supporting=m_support_cup=false;
    m_pouch_preview=false;
    m_guide=vr::MagazineGuide(); m_inserting=false;
    Note("magazine taken from the world (%u rounds)",
        unsigned(m_mechanism.magazines[m_mechanism.held].size()));
    return true;
}
VrFloorMagazine* CVrWeaponInteraction::DropMagazine(Role source)
{
    // m_hand_velocity is kept per role.
    const int index=m_mechanism.held, source_hand=vr::Index(source);
    if (index<0 || index>1) return nullptr;
    Fmatrix root, world;
    if (!HeldMagazineKnown()) { m_mechanism.Stow(); return nullptr; }
    if (Transform(world)) root=SolvedMagazine(world);
    else if (!MagazineHandPose(HandOf(source),root)) { m_mechanism.Stow(); return nullptr; }
    // One from the pouch only showed its rounds, which it is given as it
    // seats: let go before that, it lay in the world empty. It takes them
    // from the reserve now, and is a magazine of its own from here on. (An
    // unprofiled pistol's stays a cosmetic box, see FinishDrop.)
    if (FreshFromPouch() && !m_basic_magazine) FillMagazine(index);
    CPhysicsShell* shell=CreateShell(index,root,source);
    if (!shell) { m_mechanism.Stow(); return nullptr; }
    shell->SetTransform(root,mh_not_clear);
    shell->set_LinearVel(m_hand_velocity[source_hand]);
    shell->set_AngularVel(m_hand_angular[source_hand]);
    return FinishDrop(index,shell);
}
void CVrWeaponInteraction::KeepHeldMagazine()
{
    // Normalizing put its rounds back into the weapon and the hand was left
    // empty; given the other hand, the weapon showed it seated again.
    if (!Mode() || !m_profile.detachable || m_basic_magazine || m_mechanism.held<0 || m_guide.active) return;
    const int hand=HandOf(Role::Support);
    Fmatrix grip;
    if (!vr::HandTransform(hand,false,grip) || VrFloorMagazineHand(hand)) return;
    // Closed as the frame reads it: a relaxed squeeze still holds.
    if (!vr::TriggerPulled(vr::HandTrigger(hand)) && vr::HandSqueeze(hand)<0.5f &&
        !(g_actor && g_actor->m_vr_pickup.grip_held[hand])) return;
    // The magazine it became, by itself: with the pool full one is replaced
    // and the count stays (taken for a failure, the hand's was left lying).
    VrFloorMagazine* const dropped=DropMagazine(Role::Support);
    if (!dropped || !dropped->shell) return;
    VrFloorMagazine& magazine=*dropped;
    Fmatrix world; magazine.shell->GetGlobalTransformDynamic(&world);
    if (g_actor)
    {
        VrHands(*g_actor).LetGoOf(vr::Holding::Weapon,m_weapon.ID());
        if (!VrHandsClaim(*g_actor,hand,vr::Holding::FloorMagazine)) return;
    }
    magazine.hand=hand;
    if (magazine.hold_hand==hand) magazine.in_hand=magazine.hold;
    else magazine.in_hand.mul_43(Fmatrix().invert(grip),world);
    magazine.shell->DisableCollision();
    magazine.shell->set_LinearVel(Fvector().set(0.f,0.f,0.f));
    magazine.shell->set_AngularVel(Fvector().set(0.f,0.f,0.f));
    Note("the weapon left the hands; the support hand keeps its magazine (%u rounds)",
        unsigned(magazine.cartridges.size()));
}
void CVrWeaponInteraction::RenderLooseMagazines()
{
    if (!g_vr_owns_present) return;
    for (auto& prop:m_props)
    {
        // Proxies are rendered by the VR eye overlay.
        if (!prop.shell || prop.proxy || !prop.part.size()) continue;
        if (!prop.visual) prop.visual=::Render->model_Create(m_profile.visual.c_str());
        if (!prop.visual) continue;
        auto* model=prop.visual->dcast_PKinematics();
        if (!model) continue;
        // A loose shell: the weapon's own HUD mesh showing only that part.
        model->Callback(CollapseHiddenBones,nullptr);
        vr::ApplyWeaponPose(*model,prop.poses,BonePose,bctCustom,nullptr,0.f,nullptr,
            {prop.part.c_str()},true,true,true,prop.hide.size() ? prop.hide.c_str() : nullptr,{}, {},nullptr,0.f,{},true,
            &prop.pose_cache,Device.dwFrame);
        const int chamber=prop.part==m_profile.shell_bones[0] ? 0 : 1;
        const Fvector centre=prop.own_box ? prop.box_center : m_profile.shell_center[chamber];
        const Fvector half=prop.own_box ? prop.box_half : m_profile.shell_box_half;
        auto& vis=prop.visual->getVisData();
        vis.box.min.sub(centre,half);
        vis.box.max.add(centre,half);
        vis.box.getsphere(vis.sphere.P,vis.sphere.R);
        Fmatrix world; prop.shell->InterpolateGlobalTransform(&world);
        ::Render->set_Transform(&world);
        ::Render->add_Visual(prop.visual);
    }
}
void CVrWeaponInteraction::RenderBasicMagazines()
{
    if (!g_vr_owns_present) return;
    Fmatrix world;
    // Only the weapon in the hand: the others in the inventory have a pose
    // from the hand too, and their debug drew where nothing was held.
    const CActor* owner=smart_cast<const CActor*>(m_weapon.H_Parent());
    const bool in_hand=owner && owner->inventory().ActiveItem()==&m_weapon && !m_carried;
    if (vr::ContactDebug()>=2 && in_hand && Mode() && Transform(world))
    {
        // Where the hand takes the bolt or handle (white star), and the
        // magazine's surface it takes the seated magazine by (cyan dots).
        Fvector grab=Point(world,CycleGrabLocal());
        grab.mad(world.k,-CycleGrabTravel());
        const Fvector axes[3]={world.i,world.j,world.k};
        for (const Fvector& a:axes)
            vr::OverlayDraw().DrawLine(Fvector().mad(grab,a,-0.015f),Fvector().mad(grab,a,0.015f),0xffffffff);
        if (m_contact && m_mechanism.inserted>=0)
            for (const vr::V3& p:m_contact->grab_samples)
            {
                const Fvector at=Point(world,F(p));
                vr::OverlayDraw().DrawLine(at,Fvector().mad(at,world.j,0.002f),0xff40ffff);
            }
        // The other derived holds, to compare with the model: the trigger
        // (red), the weapon hand's grip centre (yellow), the support hand's
        // place (green) and the magazine's base (magenta).
        if (m_profile.trigger_point)
            vr::OverlayDraw().DrawCross(Point(world,*m_profile.trigger_point),0.008f,0xffff3030);
        if (m_profile.hand_grip_center)
            vr::OverlayDraw().DrawCross(Point(world,*m_profile.hand_grip_center),0.008f,0xffffff30);
        if (m_profile.two_handed)
            vr::OverlayDraw().DrawCross(Point(world,m_profile.support_offset),0.008f,0xff30ff30);
        if (m_profile.detachable)
            vr::OverlayDraw().DrawCross(Point(world,m_profile.mag_base),0.008f,0xffff40ff);
        // The muzzle the flash comes from (orange), and the silencer's.
        vr::OverlayDraw().DrawCross(Point(world,m_profile.muzzle),0.012f,0xffff9020);
        if (m_profile.has_muzzle_silencer && m_weapon.IsSilencerAttached())
            vr::OverlayDraw().DrawCross(Point(world,m_profile.muzzle_silencer),0.012f,0xffffd040);
        // The middle of a round in the support hand (light blue).
        Fmatrix round_pose;
        if (m_shell_held && ShellHandPose(round_pose))
            vr::OverlayDraw().DrawCross(Point(round_pose,RoundCentre()),0.008f,0xff80c0ff);
    }
    if (vr::ContactDebug()>=2 && in_hand && m_contact && m_contact->path.Valid() && Mode() && Transform(world))
    {
        // The magazine's way in (its feed lips' path) and the insertion
        // zone's ring at the well's mouth: blue, amber while the held
        // magazine is near it, green while it is in and lined up.
        const vr::InsertPath& path=m_contact->path;
        vr::InsertState state=m_guide.active ? vr::InsertTaken : vr::InsertOutside;
        if (m_mechanism.held>=0 && !m_guide.active)
        {
            Fmatrix held=SolvedMagazine(world);
            state=vr::InsertCheck(path,ToFrame(Fmatrix().mul_43(Fmatrix().invert(world),held)),vr::InsertZone());
        }
        const u32 colour=state==vr::InsertTaken ? 0xff40ff40 : state==vr::InsertNear ? 0xffffb000 : 0xff40a0ff;
        // The full insertion guide only while a magazine can go in (held, or
        // the well empty): drawn over a seated or ejecting magazine it was
        // taken for the way out.
        const bool ejecting=m_ejecting>=0;
        if (!ejecting && (m_mechanism.held>=0 || m_guide.active || m_mechanism.inserted<0))
        {
            Fvector previous=Point(world,F(path.poses[0].Apply(path.lead)));
            for (size_t n=1;n<path.poses.size();++n)
            {
                const Fvector next=Point(world,F(path.poses[n].Apply(path.lead)));
                vr::OverlayDraw().DrawLine(previous,next,colour);
                previous=next;
            }
        }
        // Orange: the released magazine's short way out, ending exactly
        // where StepEject hands it to physics; shown with a magazine seated
        // or on its way out.
        if (ejecting || (m_mechanism.inserted>=0 && !m_guide.active))
        {
            Fvector previous=Point(world,F(path.At(0.f).Apply(path.lead)));
            for (int n=1;n<=12;++n)
            {
                const float s=vr::kMagazineEjectShare*float(n)/12.f;
                const Fvector next=Point(world,F(path.At(s).Apply(path.lead)));
                vr::OverlayDraw().DrawLine(previous,next,0xffff8040);
                previous=next;
            }
            vr::OverlayDraw().DrawCross(previous,0.006f,0xffff8040);
        }
        const float at=std::min(1.f,std::max(0.f,path.mouth));
        const vr::V3 tangent=path.Tangent(at);
        vr::V3 across=vr::Normalized(vr::Cross(tangent,std::abs(tangent.y)<0.9f ? vr::V3(0,1,0) : vr::V3(1,0,0)));
        const vr::V3 up=vr::Cross(tangent,across), mouth=path.At(at).Apply(path.lead);
        const float radius=vr::InsertZone().radius;
        for (int n=0;n<24;++n)
        {
            const float a=PI_MUL_2*n/24.f, b=PI_MUL_2*(n+1)/24.f;
            const vr::V3 p=mouth+(across*_cos(a)+up*_sin(a))*radius;
            const vr::V3 q=mouth+(across*_cos(b)+up*_sin(b))*radius;
            vr::OverlayDraw().DrawLine(Point(world,F(p)),Point(world,F(q)),colour);
        }
    }
    for (auto& prop:m_props)
    {
        if (!prop.proxy || !prop.shell) continue;
        Fmatrix world; prop.shell->InterpolateGlobalTransform(&world);
        Fvector corners[8];
        for (unsigned i=0;i<8;++i)
        {
            corners[i].set((i&1 ? 1.f:-1.f)*m_profile.mag_box_half.x,
                (i&2 ? 1.f:-1.f)*m_profile.mag_box_half.y,
                (i&4 ? 1.f:-1.f)*m_profile.mag_box_half.z);
            world.transform_tiny(corners[i]);
        }
        for (unsigned i=0;i<8;++i)
            for (unsigned axis=1;axis<=4;axis<<=1)
                if (!(i&axis)) vr::OverlayDraw().DrawLine(corners[i],corners[i|axis],0xffd0c0a0);
    }
}
void CVrWeaponInteraction::UpdateProps()
{
    StepEject();
    if (m_belt_feed>0.f)
    {
        m_belt_feed=std::max(0.f,m_belt_feed-Device.fTimeDelta/0.07f);
        // Back at rest: the next shot's step, from rest, with no jump.
        if (m_belt_feed<=0.f && m_belt_more) { m_belt_more=false; m_belt_feed=1.f; }
    }
    m_handle_hooked=m_handle_hooked && m_mechanism.locked;
    // A handle pulled on a locked bolt travels with the hand (the carrier
    // stays held open; the slight pull still releases the catch).
    // An open bolt's handle goes with the hand alone: the bolt it pushes
    // back stays on its sear when the handle returns.
    const bool separate=m_profile.handle_bone.size() || m_profile.cycle_from_reload;
    if (!m_profile.open_bolt && ((m_racking && !m_mechanism.locked) || m_handle_hooked)) m_handle_slide=m_mechanism.slide;
    else if (m_racking && separate) m_handle_slide=m_handle_pull;
    else m_handle_slide=std::max(0.f,m_handle_slide-m_profile.cycle_travel*Device.fTimeDelta/0.08f);
    if (m_cycle_visual_slide>0.f && m_profile.cycle_travel>0.f)
        m_cycle_visual_slide=std::max(0.f,m_cycle_visual_slide-
            m_profile.cycle_travel*Device.fTimeDelta/0.11f);
    // A shot's return onto the sear: as quick as a closed bolt's cycle.
    m_open.Update(Device.fTimeDelta,0.08f);
    for (auto it=m_props.begin();it!=m_props.end();)
    {
        if (int(Device.dwTimeGlobal-it->expires)<0) { ++it; continue; }
        RetireProp(*it);
        it=m_props.erase(it);
    }
    if (Mode() && vr::GameplayActive() && m_mechanism.initialized)
        m_mechanism.Advance(Device.fTimeDelta,m_weapon.m_magazine,[&]()
        {
            Fvector velocity; m_weapon.PHGetLinearVell(velocity);
            m_weapon.OnShellDrop(m_weapon.get_LastSP(),velocity);
        });
    if (m_rack_homing && !m_mechanism.cycling)
    {
        // The slide or bolt goes home into the hand holding the weapon.
        m_rack_homing=false;
        if (!m_mechanism.locked) vr::HandHaptic(HandOf(Role::Weapon),0.35f);
    }
    m_catch_at=vr::StepCatchMotion(m_catch_motion,m_mechanism.initialized && m_mechanism.locked,m_catch_pushed,
        Device.fTimeDelta);
    MoveSelector();
    // Each lock and release of the slide, with what was there, in the log.
    if (m_mechanism.initialized && m_mechanism.locked!=m_slide_lock_logged)
    {
        m_slide_lock_logged=m_mechanism.locked;
        Msg("* [VR weapon] %s: slide %s (%u rounds in the gun, magazine %s, stop %d)",
            m_weapon.cNameSect().c_str(),m_mechanism.locked ? "locked open" : "released",
            unsigned(m_weapon.m_magazine.size()),m_mechanism.inserted>=0 ? "in" : "out",
            int(m_profile.slide_stop));
    }
}
bool CVrWeaponInteraction::SupportBusy() const
{
    return m_mechanism.held>=0 || m_racking ||
        m_supporting || m_shell_held || m_pumping;
}
float CVrWeaponInteraction::DetachedRoundWeight() const
{
    float weight=0;
    for (const auto& magazine:m_mechanism.magazines)
        for (const auto& round:magazine) weight+=round.Weight();
    return weight;
}
void CVrWeaponInteraction::ReleaseHands()
{
    // Both hands let go of everything they work on the weapon: the slide,
    // a magazine on its way in, the support grip; the controls' edges start
    // again from released.
    m_input.Reset();
    m_trigger=m_grip[0]=m_grip[1]=m_action_button=m_feed_button=m_support_button=m_mag_trigger=false;
    m_mag_grip=vr::MagazineGrip{};
    m_release_pending=false;
    m_racking=m_racked=m_inserting=m_supporting=false;
    m_launcher_held=false;
    m_have_hand[0]=m_have_hand[1]=false;
    // A trigger held through this fires again only once let go.
    m_fire_trigger.Block();
}
void CVrWeaponInteraction::StowHands()
{
    // As ReleaseHands, with the weapon put away: a pulled slide returns
    // from where it is (a manual action stays where it is, as when let go)
    // and detached cartridges go back to their pouch.
    m_weapon.FireEnd();
    if (m_racking && !m_profile.manual_cycle) m_mechanism.ReleaseManualSlide(m_weapon.m_magazine);
    m_mechanism.Stow(true);
    m_guide.active=false;
    m_hand_epoch=0;
    ReleaseHands();
}
void CVrWeaponInteraction::SuspendHands(CActor& actor)
{
    // No weapon hand to work with: it is out of tracking, or a menu has the
    // controls. A magazine in the other hand stays there; it went into the
    // pouch by itself. Its last grip and trigger stand, so a hand found open
    // again lets go of it (InsertMagazine's release). In a menu the trigger
    // is the pointer's, also until it is next let go: only a magazine held
    // by the grip is kept there.
    const int support=HandOf(Role::Support);
    // The catch was closing on it: it is home.
    if (m_mechanism.held>=0 && m_guide.closing) SeatMagazine(m_weapon.Position());
    const int magazine=actor.g_Alive() && (VrControlsFree(actor) || actor.m_vr_pickup.grip_held[support]) ?
        m_mechanism.held : -1;
    const bool trigger=m_mag_trigger, grip=m_grip[0];
    StowHands();
    if (!m_mechanism.TakeLoose(magazine)) return;
    m_guide=vr::MagazineGuide();
    m_mag_trigger=trigger;
    m_grip[0]=grip;
}
void CVrWeaponInteraction::ReleaseInactiveHeld()
{
    if (!Mode()) return;
    auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
    if (!actor || actor->inventory().ActiveItem()==&m_weapon) return;
    if (m_holstered && m_mechanism.held<0 && !m_racking &&
        !m_inserting && !m_supporting && !m_shell_held && !m_break_open) return;
    // A magazine in the other hand stays in it, a magazine of its own: only
    // a hand puts one in the pouch. (Put away with the weapon, it went there
    // by itself.) The weapon drawn again takes it from the hand.
    KeepHeldMagazine();
    // Switching weapons ends every hand constraint: a pulled slide returns
    // from its current position (a manual action stays where it is, as when
    // let go).
    StowHands();
    m_holstered=true;
    m_pouch_preview=false;
    // A holstered break-action is carried closed; an unloaded shell goes back.
    m_break_open=m_lever_armed=m_shell_held=m_break_hand=false;
    m_break_angle=0.f;
    m_pumping=m_pump_back=false;
    m_pump=0.f;
}

bool CVrWeaponInteraction::Cycling() const
{
    return Mode() && m_profile.chamber && m_mechanism.cycling;
}
bool CVrWeaponInteraction::PumpSelfLoading() const
{
    return m_profile.tube && PumpGun() &&
        vr::HasAutomaticFireMode(m_weapon.GetCurrentFireMode());
}
bool CVrWeaponInteraction::CanFire() const
{
    // vr_contact_debug: a manual action allowed to fire, and why.
    if (vr::ContactDebug()>0 && Mode() && m_profile.manual_cycle)
        Note("fire asked: chamber gate %d (profile %d, initialized %d, chamber %d, cycling %d, slide %.3f), action %.2f",
            !m_profile.chamber || m_mechanism.CanFire(),m_profile.chamber,m_mechanism.initialized,m_mechanism.chamber,
            m_mechanism.cycling,m_mechanism.slide,m_action_u);
    return !Mode() || (m_input.Armed() && !m_holstered && !m_racking &&
        vr::GameplayActive() && (!m_profile.chamber || m_mechanism.CanFire()) &&
        // An open bolt fires from its sear only: home after the last round,
        // a fresh magazine waits for it to be racked.
        (!m_profile.open_bolt || m_open.CanFire()) &&
        (!m_profile.break_action || (!m_break_open && m_break_angle<0.01f)) &&
        // Pumped (a pump gun, or a dual gun set to pump): a stroke chambers
        // each shot. A dual gun's bolt alone passed this for both modes.
        (!PumpGun() || (PumpSelfLoading() && m_pump<0.01f) || (m_pump_ready && m_pump<0.01f)) &&
        // A manual action fires only closed and turned down.
        (!m_profile.manual_cycle || !m_profile.action_path.Valid() || m_action_u<0.02f) &&
        // A revolver: shut, a live round under the hammer.
        (!m_profile.cylinder || m_cylinder.Ready()) &&
        vr::GatesPass(m_profile.rules.fire,Facts()));
}
bool CVrWeaponInteraction::BlockReload() const
{
    // Loaded by hand: the launcher's grenades too (its shot's end reloaded it).
    // Shells loaded by hand (a lever gun's or a shotgun's tube, barrels): the
    // game's reload (anm_open, anm_add_cartridge, anm_close) never plays, not
    // even its automatic one after the last shot.
    return Mode() && ((m_profile.detachable && m_mechanism.initialized && !m_filling) || LauncherLoading() ||
        ShellLoading() || m_profile.cylinder);
}
void CVrWeaponInteraction::PoseBeltFeed(IKinematics& model, xr_vector<Fmatrix>& poses) const
{
    // Each shot pulls the belt one link toward the tray: every link moves
    // to the next one's place, the end one a link further, and the belt
    // settles back as the fired round leaves it. Always VR's own, also where
    // the weapon's shot animation moves the belt (the stock M249's slides it
    // 2 cm): copied from the game's model it was not seen moving in VR, so
    // while firing the links are not copied (BeltFeeding).
    if (m_belt_feed<=0.f || !BeltFeeds()) return;
    const u16 count=model.LL_BoneCount();
    const xr_vector<u16>& ids=m_profile.belt_chain_ids;
    const size_t links=ids.size();
    // Resolved on the weapon's own skeleton when the belt was found.
    if (links<2 || poses.size()<count || m_profile.belt_link_of.size()!=count) return;
    // A full link per shot, eased: each link slides onto the next one's
    // place, where it looks as the belt at rest does, so the return as the
    // step ends is not seen. A half-link push and back read as a jiggle.
    const float t=1.f-m_belt_feed;
    const float u=vr::SmoothStep(t);
    xr_vector<Fmatrix> delta(links);
    for (size_t n=0;n<links;++n)
    {
        const Fvector& from=poses[ids[n]].c;
        Fvector step=n+1<links ? Fvector().sub(poses[ids[n+1]].c,from) : Fvector().sub(from,poses[ids[n-1]].c);
        // A link far from the next (the belt's turn into the box) does not jump.
        if (step.magnitude()>0.03f) step.set(0.f,0.f,0.f);
        delta[n].identity();
        delta[n].c.mul(step,u);
    }
    // Each bone moves with the nearest link above it (belt_link_of).
    for (u16 id=0;id<count;++id)
        if (const s16 link=m_profile.belt_link_of[id]; link>=0)
        {
            Fmatrix moved; moved.mul_43(delta[size_t(link)],poses[id]);
            poses[id]=moved;
        }
}
void CVrWeaponInteraction::CartridgeFired()
{
    // A revolver: the case stays in its chamber until the ejector is pushed.
    if (m_profile.cylinder) { m_cylinder.Fired(); return; }
    if (m_profile.belt_chain_ids.size()>=2) { if (m_belt_feed>0.f) m_belt_more=true; else m_belt_feed=1.f; }
    // Break-actions do not cycle; fired cases stay until the gun is opened.
    if (m_profile.break_action)
    {
        m_break_state=unsigned(m_weapon.m_magazine.size());
        m_break_state_set=true;
        return;
    }
    // A pump gun needs a manual stroke to eject the case and chamber again.
    if (m_profile.tube && PumpGun())
    {
        // Set to its self-loading mode, the gun throws the case and
        // chambers the next shell by itself.
        Fmatrix world;
        if (PumpSelfLoading() && Transform(world))
        {
            Fvector velocity=m_hand_velocity[1];
            velocity.mad(world.i,0.8f);
            DropCase(world,velocity);
            m_pump_spent=false;
            m_pump_ready=!m_weapon.m_magazine.empty();
            m_shell_rounds=unsigned(m_weapon.m_magazine.size());
            return;
        }
        m_pump_ready=false;
        m_pump_spent=true;
        m_shell_rounds=unsigned(m_weapon.m_magazine.size());
        return;
    }
    // The first movement of the bolt swings a dust cover open.
    m_dust_open=true;
    // An open bolt fired home and runs back onto its sear, or stays home on
    // an empty chamber after the last round (its round already spent).
    if (m_profile.open_bolt)
    {
        m_open.Fired(!m_weapon.m_magazine.empty());
        if (vr::ContactDebug()>0 && (!m_open.cocked || Device.dwTimeGlobal-m_shot_noted>=1000))
        {
            m_shot_noted=Device.dwTimeGlobal;
            Note("shot: open bolt %s",m_open.cocked ? "back onto its sear" : "home on an empty chamber: rack it");
        }
        return;
    }
    // A bolt-action keeps its fired case until the hand works the bolt.
    if (m_profile.manual_cycle && m_mechanism.initialized)
    {
        m_mechanism.AfterShotManual();
        if (vr::ContactDebug()>0) Note("manual action fired: the case stays in the chamber until the bolt is worked");
        return;
    }
    if (m_profile.manual_cycle && vr::ContactDebug()>0)
        Warn("manual action fired with its mechanism not set up (chamber gate inactive)");
    if (DeferShellDrop() && m_mechanism.initialized)
    {
        m_mechanism.AfterShot(m_weapon.m_magazine);
        // Keep the shot's rearward slide travel visible for several headset
        // frames even when a long simulation step completes the native cycle.
        m_cycle_visual_slide=m_profile.bolt_travel>0.f ? m_profile.bolt_travel : m_profile.cycle_travel;
    }
    // vr_contact_debug: what the shot moved, once a second while firing.
    if (vr::ContactDebug()>0 && Device.dwTimeGlobal-m_shot_noted>=1000)
    {
        m_shot_noted=Device.dwTimeGlobal;
        if (!m_profile.cycle_bone.size()) Note("shot: no cycling part to move");
        else if (!DeferShellDrop() || !m_mechanism.initialized)
            Note("shot: %s not cycled (mechanism %s)",m_profile.cycle_bone.c_str(),
                m_mechanism.initialized ? "not deferring the case" : "not set up");
        else
            Note("shot: %s back %.0f mm%s",m_profile.cycle_from_reload ? m_profile.handle_bone.size() ?
                m_profile.handle_bone.c_str() : m_profile.cycle_bone.c_str() : m_profile.cycle_bone.c_str(),
                m_profile.cycle_from_reload ? 0.f : m_cycle_visual_slide*1000.f,
                m_profile.cycle_from_reload ? " (a handle the shots leave still: only a hand moves it)" : "");
    }
}
bool CVrWeaponInteraction::ReserveAvailable() const
{
    if (m_weapon.unlimited_ammo()) return true;
    if (!m_weapon.m_pInventory) return false;
    if (m_reserve_frame==Device.dwFrame) return m_reserve_result;
    m_reserve_frame=Device.dwFrame;
    m_reserve_result=false;
    for (auto* item:m_weapon.m_pInventory->m_all)
        if (auto* box=item->cast_weapon_ammo(); box && box->m_boxCurr)
            if (std::find(m_weapon.m_ammoTypes.begin(),m_weapon.m_ammoTypes.end(),box->cNameSect())!=m_weapon.m_ammoTypes.end())
                return m_reserve_result=true;
    return false;
}
void CVrWeaponInteraction::FillMagazine(int index)
{
    if (index<0 || index>1 || !m_mechanism.magazines[index].empty()) return;
    auto* weapon=m_weapon.cast_weapon_magazined();
    if (!weapon) return;
    xr_vector<CCartridge> live;
    live.swap(m_weapon.m_magazine);
    m_weapon.iAmmoElapsed=0;
    const u8 ammo_type=m_weapon.m_ammoType, next_type=m_weapon.m_set_next_ammoType_on_reload;
    const bool misfire=m_weapon.bMisfire, clear_jam=m_weapon.bClearJamOnly;
    const bool need_reload=weapon->m_needReload;
    m_weapon.m_set_next_ammoType_on_reload=CWeapon::undefined_ammo_type;
    // Filled with the rounds the pouch gives (SwapPouchAmmo); native loading
    // falls back on any other type carried when there are none of them.
    m_weapon.m_ammoType=PouchAmmo();
    // Borrow native cartridge loading without treating this magazine fill as
    // the player's jam-clearing reload. Cycling the action clears that state.
    m_weapon.bMisfire=m_weapon.bClearJamOnly=false;
    // A weapon being dropped has already left the inventory, but not its
    // owner: the magazine the hand keeps is still filled from it.
    CInventory* const inventory=m_weapon.m_pInventory;
    if (!inventory)
        if (auto* owner=smart_cast<CInventoryOwner*>(m_weapon.H_Parent())) m_weapon.m_pInventory=&owner->inventory();
    m_filling=true;
    weapon->ReloadMagazine();
    m_filling=false;
    m_weapon.m_pInventory=inventory;
    m_mechanism.magazines[index].swap(m_weapon.m_magazine);
    live.swap(m_weapon.m_magazine);
    m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
    m_weapon.m_ammoType=ammo_type;
    m_weapon.m_set_next_ammoType_on_reload=next_type;
    m_weapon.bMisfire=misfire;
    m_weapon.bClearJamOnly=clear_jam;
    weapon->m_needReload=need_reload;
}

void CVrWeaponInteraction::ReturnCartridges(const xr_vector<CCartridge>& rounds)
{
    // The owner's inventory: a weapon being dropped has already left it.
    auto* owner=smart_cast<CInventoryOwner*>(m_weapon.H_Parent());
    xr_vector<std::pair<shared_str,u32>> left;
    TopUpBoxes(owner,rounds,left);
    // One spawn per ammunition type: it splits by box size. With no owner
    // they land where the weapon is.
    const Fvector position=m_weapon.Position();
    for (const auto& entry:left)
        if (owner) m_weapon.SpawnAmmo(entry.second,entry.first.c_str());
        else m_weapon.SpawnAmmo(entry.second,entry.first.c_str(),0xffff,&position);
}
void CVrWeaponInteraction::ApplyMechanismLimits()
{
    m_mechanism.travel_limit=m_profile.travel_limit;
    m_mechanism.locks_on_empty=m_profile.locks_on_empty;
    m_mechanism.pull_frees_empty=PistolHandgun();
}
void CVrWeaponInteraction::Normalize(bool keep_measured)
{
    if (!m_mechanism.initialized) return;
    m_restore_empty_chamber=false;
    // Save and desktop weapon formats contain ordinary cartridges and ammo
    // boxes only. Prefer filling the weapon; return any excess to ammo boxes.
    // Spare magazines fill the weapon; one ammo type; and no more than the
    // desktop magazine holds (a chambered round on a full magazine is one
    // over): everything else goes back to ammo boxes (VrSaveLedger.h).
    // Shotguns (the BM-16 included) save each shell's type: a mixed tube
    // stays as loaded.
    // Nothing in the well: the weapon holds its chambered round at most.
    const bool well_empty=(m_profile.detachable || m_basic_magazine) && !m_profile.belt.used &&
        m_mechanism.inserted<0;
    const size_t chambered=m_mechanism.chamber && !m_weapon.m_magazine.empty() ? 1 : 0;
    const bool locked=m_mechanism.locked;
    xr_vector<CCartridge> back;
    const bool one_type=!smart_cast<CWeaponShotgun*>(&m_weapon);
    const unsigned returned=vr::NormalizeRounds(m_weapon.m_magazine,m_mechanism.magazines,2,
        m_weapon.iMagazineSize>0 ? size_t(m_weapon.iMagazineSize) : size_t(-1),
        [](const CCartridge& a, const CCartridge& b) { return a.m_ammoSect==b.m_ammoSect; },
        [&](const CCartridge& c) { back.push_back(c); },one_type);
    ReturnCartridges(back);
    if (!m_weapon.m_magazine.empty()) m_weapon.m_ammoType=m_weapon.m_magazine.back().m_LocalAmmoType;
    m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
    // Set up again (taken back into a hand, after a save), it started with a
    // magazine seated: one taken out appeared back in the well.
    m_restore_empty_well=well_empty && m_weapon.m_magazine.size()<=chambered;
    m_restore_locked=m_restore_empty_well && locked;
    m_parts_ready=false;
    if (returned) Note("%u spare rounds normalized",returned);
    // A save snapshot keeps the weapon's model and measurements: nothing they
    // come from changes, and releasing them re-measured every slot weapon on
    // the next frame (a hitch after each quick or auto save).
    ReleaseProps();
    if (keep_measured) ReleaseTransientModels();
    else ReleaseModels();
    m_mechanism={};
    m_open={};
    ApplyMechanismLimits();
    m_mag_grabbed=m_mag_from_world=false;
    m_action_u=0.f;
    m_handle_hooked=false;
    // A magazine sliding out of the well went back with the rounds above;
    // left set, the next update dropped an empty copy of it.
    m_ejecting=-1;
    m_eject_s=0.f;
    m_cycle_visual_slide=0.f;
    ReleaseHands();
    m_holstered=false;
}
void CVrWeaponInteraction::NoteReset(LPCSTR why) const
{
    // A reset while the weapon is in the hand chambers a round from the
    // magazine on the next frame (Initialize): logged, it names what did it.
    if (vr::ContactDebug()>0 && Mode() && m_mechanism.initialized)
        Note("mechanism reset in the hand (%s): chamber %d, rounds %u",why,m_mechanism.chamber,
            unsigned(m_weapon.m_magazine.size()));
}
void CVrWeaponInteraction::ResetMechanism()
{
    NoteReset("a native reload, upgrade or mode switch");
    Normalize(false);
    m_restore_empty_chamber=false;
}
void CVrWeaponInteraction::LeaveInventory()
{
    NoteReset("the weapon left the hand");
    // Leaving the player (a drop, from the hand or the inventory): no hand is
    // drawing it, and it hangs on no shoulder; picked up again, its side
    // comes from the hand that takes it. (m_in_hand stays: a gun let go is
    // still drawn in that hand until the drop lands.)
    m_hand_claimed=false; m_holster_shoulder=-1;
    // The support hand keeps a magazine it grips (in the world, in that hand).
    KeepHeldMagazine();
    Normalize(true);
    m_restore_empty_chamber=false;
}
void CVrWeaponInteraction::PrepareSnapshot()
{
    if (!m_mechanism.initialized) return;
    const bool empty_chamber=!m_mechanism.chamber;
    Normalize(true);
    // The save contains only ordinary ammo state. A snapshot must not chamber
    // a round in the continuing VR session when the player had not racked it.
    m_restore_empty_chamber=empty_chamber && Mode();
}

// How far (of their travel) break-action barrels open before fired cases are
// thrown and a chamber takes a fresh shell: one threshold for both.
constexpr float kBreakLoadOpen=0.75f;
// A round for a loading port (a tube, an open action) is drawn into it from
// 7 cm on and loads 3 cm from it, 4.5 cm for an open action, taken anywhere
// along its opening. Let go nearer than 7 cm it goes in as well.
constexpr float kPortReach=0.07f, kPortLoads=0.03f, kOpeningLoads=0.045f;
void CVrWeaponInteraction::InteractShells(CActor& actor, const Fmatrix& world,
    bool support_valid, const Fmatrix& support_hand, bool mag_hold, bool support_grip, bool support_trigger, bool feed_button)
{
    if (m_profile.break_action)
    {
        SyncChambers();
        // A releases the top lever; a downward wrist flick within 0.6 s
        // breaks the barrels open. An upward flick snaps them shut.
        if (feed_button && !m_feed_button && !m_break_open)
        {
            m_lever_armed=true;
            m_lever_time=Device.dwTimeGlobal;
            vr::HandHaptic(HandOf(Role::Weapon),0.08f);
        }
        if (m_lever_armed && Device.dwTimeGlobal-m_lever_time>600) m_lever_armed=false;
        // A support hand holding the barrels carries them once the lever is
        // released or they are open: pulling it down breaks them open,
        // lifting it closes them. Where it holds is judged when it closes
        // (the palm cannot slide), so it keeps them until it lets go.
        const bool forend=m_supporting && !m_support_cup && m_support_barrels && support_valid && support_grip;
        if (forend && !m_break_hand && (m_lever_armed || m_break_open))
        {
            Fmatrix aim;
            if (vr::HandTransform(HandOf(Role::Weapon),true,aim))
            {
                aim.c.set(0,0,0);
                Fmatrix receiver=world; receiver.c.set(0,0,0);
                Fmatrix inverse; inverse.invert(aim);
                m_break_receiver.mul_43(inverse,receiver);
                m_break_hand=true;
                m_break_hand_ref=HingeAngle(world,support_hand.c)-m_break_angle;
            }
        }
        if (m_break_hand && !forend) m_break_hand=false;
        const bool settled=Device.dwTimeGlobal-m_break_time>500;
        if (m_break_hand)
        {
            float angle=clampr(HingeAngle(world,support_hand.c)-m_break_hand_ref,0.f,m_profile.hinge_angle);
            if (!m_break_open && angle<0.03f) angle=0.f;
            // The lever stays released while the hand is pulling the barrels.
            if (angle>0.f) m_lever_time=Device.dwTimeGlobal;
            m_break_angle=angle;
            if (!m_break_open && angle>m_profile.hinge_angle*0.15f)
            {
                SetBreakOpen(true,world,Role::Support);
            }
            else if (m_break_open && angle<0.03f && settled)
            {
                // Lifted shut: the lever catches.
                m_break_angle=0.f;
                m_break_hand=false;
                SetBreakOpen(false,world,Role::Support);
                vr::HandHaptic(HandOf(Role::Weapon),0.2f);
            }
            else if (!m_break_open && !m_lever_armed) m_break_hand=false;
        }
        // The wrist's rebound after a flick turns the other way; the barrels
        // ignore flicks for 0.5 s after moving, and close only once fully open.
        // Flicks only work while no hand carries the barrels.
        const float pitch=m_hand_angular[1].dotproduct(world.i);
        if (m_break_hand) {}
        else if (!m_break_open && m_lever_armed && settled && pitch>5.f)
        {
            SetBreakOpen(true,world,Role::Weapon);
        }
        else if (m_break_open && settled && pitch< -6.f && m_break_angle>=m_profile.hinge_angle*0.95f)
        {
            SetBreakOpen(false,world,Role::Weapon);
        }
        if (!m_break_hand)
        {
            const float target=m_break_open ? m_profile.hinge_angle : 0.f;
            const float step=Device.fTimeDelta*(m_break_open ? 7.f : 12.f);
            m_break_angle+=clampr(target-m_break_angle,-step,step);
        }
        // Open far enough to load (kBreakLoadOpen): the ejectors throw fired
        // cases clear; live shells stay. Thrown only at 90% while loading
        // took 80%, barrels opened by hand in between showed the spent cases
        // and refused a fresh shell into their chambers.
        if (m_break_open && m_break_angle>=m_profile.hinge_angle*kBreakLoadOpen)
            for (int c=0;c<2;++c)
                if (m_chambers[c]==2) { EjectShell(c,world); m_chambers[c]=0; }
    }
    else if (PumpGun() && !m_carried)
    {
        // A native reload refilled the tube and cycled the action.
        if (m_weapon.m_magazine.size()>m_shell_rounds) m_pump_ready=true;
        if (m_weapon.m_magazine.empty()) m_pump_ready=false;
        // Pump: the left hand closes on the fore-end, pulls it back the full
        // stroke (ejecting a fired case) and pushes it home (chambering).
        Fmatrix inverse; inverse.invert(world);
        Fvector local; inverse.transform_tiny(local,support_hand.c);
        if (support_valid && support_grip && (!m_grip[0] || m_supporting) && !m_pumping && !PumpSelfLoading() &&
            Near(support_hand.c,Point(world,m_profile.pump_grab),0.12f))
        {
            if (!m_supporting) m_support_hold.reset();
            m_pumping=m_supporting=true;
            m_support_cup=false;
            m_pump_start=local.z+m_pump;
            Fmatrix weapon_hand;
            if (vr::HandTransform(HandOf(Role::Weapon),false,weapon_hand))
                m_support_along=SupportAlong(weapon_hand.c,Point(world,m_profile.muzzle),support_hand.c)+m_pump;
        }
        if (m_pumping && support_valid && support_grip)
        {
            m_pump=clampr(m_pump_start-local.z,0.f,m_profile.pump_travel);
            if (vr::ContactDebug()>0 && Device.dwTimeGlobal-m_debug_time>250)
            {
                m_debug_time=Device.dwTimeGlobal;
                Msg("* [VR pump] %s: pump %.0f mm, hand on the barrel line at %.0f mm, supporting %d cup %d",
                    m_weapon.cNameSect().c_str(),m_pump*1000.f,m_support_along*1000.f,int(m_supporting),int(m_support_cup));
            }
            if (!m_pump_back && m_pump>=m_profile.pump_travel*0.85f)
            {
                m_pump_back=true;
                PlayHandling(SoundPumpBack,Point(world,m_profile.pump_grab));
                // A full stroke clears a jam, as a rack does (VR-24): with a
                // full tube no shell could be added to clear it.
                m_weapon.bMisfire=m_weapon.bClearJamOnly=false;
                if (m_pump_spent)
                {
                    Fvector velocity=m_hand_velocity[1];
                    velocity.mad(world.i,0.8f);
                    DropCase(world,velocity);
                    m_pump_spent=false;
                }
                // A live shell in the chamber (the stroke before was
                // completed, nothing fired since) is extracted and thrown
                // out of the port as a round, as racking a loaded slide or
                // bolt does; the stroke forward chambers the next from the
                // tube. It is the weapon's last round (back(): the one that
                // fires next). Kept, every stroke left the round in.
                else if (m_pump_ready && ThrowRound(world))
                    m_shell_rounds=unsigned(m_weapon.m_magazine.size());
                m_pump_ready=false;
                vr::HandHaptic(HandOf(Role::Support),0.15f);
            }
            if (m_pump_back && m_pump<=0.008f)
            {
                m_pump_back=false;
                PlayHandling(SoundPumpForward,Point(world,m_profile.pump_grab));
                m_pump_ready=!m_weapon.m_magazine.empty();
                vr::HandHaptic(HandOf(Role::Support),0.2f);
            }
        }
        else if (m_pumping)
        {
            // Let go mid-stroke: the fore-end returns, completing a stroke
            // that already reached the back.
            m_pumping=false;
            if (m_pump_back) m_pump_ready=!m_weapon.m_magazine.empty();
            m_pump_back=false;
            m_pump=0.f;
        }
    }
    // A dual gun pumped: its bolt's chamber is the pump's, so the bolt's
    // chamber gate agrees and the switch back to self-loading carries it.
    if (DualPump() && m_pump_mode && m_mechanism.initialized)
        m_mechanism.chamber=m_pump_ready && !m_weapon.m_magazine.empty();
    // One shell at a time from the pouch, with either support-hand control,
    // and only while the weapon has room for it.
    // A press of either control in the pouch (the other may still be held:
    // a hand that was squeezing the weapon's grip).
    const bool press=(support_trigger && !m_mag_trigger) || (support_grip && !m_grip[0]);
    if (!m_shell_held && !m_pumping && support_valid && press &&
        Near(support_hand.c,VrPouchPoint(actor),vr_pouch_reach) && !VrHandsHoldItem(actor,HandOf(Role::Support)))
    {
        const bool has=m_weapon.VrHasShell(), room=int(m_weapon.m_magazine.size())<m_weapon.iMagazineSize;
        if (has && room) { m_shell_held=true; vr::HandHaptic(HandOf(Role::Support),0.12f); }
        else vr::HandHaptic(HandOf(Role::Support),0.04f);
        if (vr::ContactDebug()>0)
            Msg("* [VR shells] %s: pouch press: rounds in inventory %d, room %d (%u/%d)%s",m_weapon.cNameSect().c_str(),
                int(has),int(room),unsigned(m_weapon.m_magazine.size()),m_weapon.iMagazineSize,
                has && room ? "; round taken" : "");
    }
    // Where a round goes in other than a break action's chambers: the port,
    // or the open action beside the round.
    const auto round_port=[&](const Fvector& round)
    {
        if (!m_profile.internal_rounds) return m_profile.loading_port;
        Fvector port=m_profile.loading_front;
        port.z=vr::NearestIn({m_profile.loading_rear.z,port.z},Local(world,round).z);
        return port;
    };
    // Through the open action: a bolt-action's bolt drawn fully back, a
    // self-loader's held open by the follower (or by the hand).
    const bool port_open=!m_profile.break_action && int(m_weapon.m_magazine.size())<m_weapon.iMagazineSize &&
        (!m_profile.internal_rounds || (m_profile.manual_cycle ? m_action_u>=0.75f :
            (m_mechanism.locked || m_mechanism.slide>=0.9f*m_profile.cycle_travel)));
    // Let go: back into the pouch (nothing was taken from the inventory
    // yet), unless its nose is in a chamber or it is at an open port: then
    // it goes on in.
    const bool breech_open=m_profile.break_action && m_break_open && m_break_angle>=m_profile.hinge_angle*kBreakLoadOpen;
    if (m_shell_held && (!support_valid || !mag_hold) && !(breech_open && m_round_slide.GoesHome(m_round_line.out)))
    {
        Fmatrix pose;
        const Fvector at=ShellHandPose(pose) ? Point(pose,RoundCentre()) : support_hand.c;
        if (!support_valid || !port_open ||
            !vr::RoundGoesIn(at.distance_to(Point(world,round_port(at))),0.f,kPortReach,false))
            m_shell_held=false;
    }
    if (!m_shell_held)
    {
        m_round_slide=vr::RoundSlide();
        m_shell_rounds=unsigned(m_weapon.m_magazine.size());
        return;
    }
    Fmatrix shell_pose;
    const bool posed=(m_profile.shell_bones[1].size() || m_profile.loose_round_visual.size()) && ShellHandPose(shell_pose);
    // The round's middle as drawn (in the fist).
    const Fvector held=posed ? Point(shell_pose,RoundCentre()) : support_hand.c;
    if (m_profile.break_action)
    {
        // Into the empty chamber whose bore it is on, along it with the
        // hand, the barrels open.
        const float length=RoundLength()+0.004f;
        Fmatrix hinge; HingePose(hinge);
        Fvector axis; hinge.transform_dir(axis,Fvector().set(0.f,0.f,1.f));
        const Fvector local=Local(world,held);
        if (!m_round_slide.guided)
        {
            float nearest=0.03f;
            m_round_line.chamber=-1;
            for (int c=0;c<2 && breech_open;++c)
            {
                if (m_chambers[c]) continue;
                Fvector seat; hinge.transform_tiny(seat,m_profile.shell_center[c]);
                Fvector off; off.sub(local,seat);
                off.mad(axis,-off.dotproduct(axis));
                if (off.magnitude()<nearest) { nearest=off.magnitude(); m_round_line.chamber=c; }
            }
        }
        const int c=m_round_line.chamber;
        if (!breech_open || c<0) m_round_slide.LetGo(clampr(Device.fTimeDelta,0.f,0.05f));
        else
        {
            // The barrels may still be moving: where the chamber is now.
            m_round_line.launcher=false;
            hinge.transform_tiny(m_round_line.seat,m_profile.shell_center[c]);
            m_round_line.axis=axis;
            m_round_line.length=length;
            m_round_line.out=0.5f*length;
            const vr::RoundSlideEvent slid=SlideRound(world,support_valid && mag_hold,held,0.03f,0.06f);
            if (slid==vr::RoundSlideDropped) m_shell_held=false;
            if (slid==vr::RoundSlideSeated && !m_chambers[c])
            {
                m_round_slide=vr::RoundSlide();
                m_chambers[c]=1;
                if (m_weapon.VrLoadShell())
                {
                    if (!m_weapon.VrPlayShellSound()) PlayHandling(SoundShellIn,held);
                    m_shell_held=false;
                    vr::HandHaptic(HandOf(Role::Support),0.25f);
                }
                else m_chambers[c]=0;
            }
        }
    }
    else if (vr::ContactDebug()>0 && Device.dwTimeGlobal-m_debug_time>500 &&
        held.distance_to(Point(world,round_port(held)))<0.15f && [&]()
        {
            m_debug_time=Device.dwTimeGlobal;
            const Fvector at=Local(world,held), port=round_port(held);
            Msg("* [VR shells] %s: round %.0f mm from the port (%.0f aside, %.0f above, %.0f ahead); open %d (bolt u %.2f, locked %d, slide %.0f mm)",
                m_weapon.cNameSect().c_str(),at.distance_to(port)*1000.f,
                (at.x-port.x)*1000.f,(at.y-port.y)*1000.f,(at.z-port.z)*1000.f,
                int(port_open),m_action_u,int(m_mechanism.locked),m_mechanism.slide*1000.f);
            return false;
        }()) {}
    const size_t before_load=m_weapon.m_magazine.size();
    const bool chamber_before_load=m_profile.tube && (PumpGun() ? m_pump_ready : (!m_profile.chamber || m_mechanism.chamber));
    const float port_loads=m_profile.internal_rounds ? kOpeningLoads : kPortLoads;
    const Fvector port=round_port(held);
    const float port_gap=held.distance_to(Point(world,port));
    if (!m_profile.break_action)
    {
        // Near the port the round goes in with the hand: turned into line and
        // onto the port by how near it is, wholly in it as it loads.
        m_round_line.launcher=false;
        m_round_line.seat=port;
        m_round_line.axis.set(0.f,0.f,1.f);
        m_round_line.length=m_round_line.out=0.01f;
        m_round_slide.guided=false;
        m_round_slide.along=m_round_line.out;
        const float near_port=port_open ? clampr((kPortReach-port_gap)/(kPortReach-port_loads),0.f,1.f) : 0.f;
        m_round_slide.in=vr::SmoothStep(near_port);
    }
    // Still kept with the hand open: it was let go at the port.
    const bool holding=support_valid && mag_hold;
    if (port_open && vr::RoundGoesIn(port_gap,port_loads,kPortReach,holding) && m_weapon.VrLoadShell())
    {
        vr::PreserveChamberAfterAppend(m_weapon.m_magazine,before_load,chamber_before_load);
        if (!m_weapon.VrPlayShellSound()) PlayHandling(SoundShellIn,held);
        // Pressed into the loading port: one round from inventory joins the
        // tube. An empty chamber still needs a pump stroke.
        m_shell_held=false;
        vr::HandHaptic(HandOf(Role::Support),0.2f);
    }
    else if (!holding && !m_profile.break_action) m_shell_held=false;
    m_shell_rounds=unsigned(m_weapon.m_magazine.size());
}

void VrHandMotion(const Fmatrix& previous, const Fmatrix& current, const Fmatrix& body,
    const Fvector& carried, float dt, Fvector& linear, Fvector& angular)
{
    linear.sub(current.c,previous.c).div(dt);
    body.transform_dir(linear);
    linear.add(carried);
    Fvector axis;
    angular.crossproduct(previous.i,current.i);
    axis.crossproduct(previous.j,current.j); angular.add(axis);
    axis.crossproduct(previous.k,current.k); angular.add(axis);
    angular.mul(0.5f/dt);
    body.transform_dir(angular);
}

Fvector VrCarriedVelocity(CActor& actor)
{
    Fvector velocity; velocity.set(0,0,0);
    if (CCharacterPhysicsSupport* physics=actor.character_physics_support())
        if (physics->movement()) physics->movement()->GetCharacterVelocity(velocity);
    return velocity;
}

void CVrWeaponInteraction::TakeMagazineIntoHand(const Fmatrix& world, const Fmatrix& hand,
    const Fmatrix& magazine, float along, Fmatrix& held_root)
{
    // The support hand holds the magazine where it closed on it, and is no
    // longer on the weapon.
    m_supporting=m_support_cup=false;
    m_mag_grabbed=true;
    m_mag_in_hand.mul_43(Fmatrix().invert(hand),magazine);
    // It slides out along the well with the hand, from where it is (along
    // the insert path); it seats itself again only once drawn half out and
    // pushed back. The pose is taken again: the hand now holds it where it
    // closed on it.
    if (m_contact && m_contact->path.Valid() && MagazineHandPose(HandOf(Role::Support),held_root))
    {
        m_guide.TakeFromSeat(ToFrame(Fmatrix().mul_43(Fmatrix().invert(world),held_root)),m_contact->path,along);
        m_inserting=true;
        m_slide_tick=0.f;
    }
}
bool VrControlsFree(CActor& actor)
{
    return vr::GameplayActive() && actor.g_Alive() && !actor.Holder() && !actor.Remote() &&
        !actor.IsTalking() && actor.cam_Active()==actor.cam_FirstEye() &&
        !(CurrentGameUI() && CurrentGameUI()->TopInputReceiver());
}
int CVrWeaponInteraction::DetectSupport(const Fvector& weapon_hand, const Fvector& muzzle,
    const Fvector& axis, const Fvector& support)
{
    int kind=SupportNear(weapon_hand,muzzle,axis,support);
    m_supporting=kind!=0;
    m_support_hold.reset();
    m_support_cup=kind==2;
    m_support_along=SupportAlong(weapon_hand,muzzle,support);
    // With a launcher attached whose animated hold is on the launcher, a hand
    // closing 2.5 cm or more above it holds the fore-end over it.
    m_support_raised=false;
    Fmatrix weapon_world;
    if (kind==1 && m_hands.authored[0].valid && !m_hands.hands_local.empty() && Transform(weapon_world))
    {
        const Fvector real=Local(weapon_world,support);
        // Only an animated hand on the launcher itself (within 6 cm of its
        // round): an AK's on the handguard above a GP-25 stays as animated.
        const bool on_launcher=AnimatedHoldOnLauncher();
        // Over it: the launcher not fitted (its fist would close on
        // nothing), or the hand closed 2.5 cm or more above it. Lifted to the
        // handguard's middle there (else to where the hand closed).
        const float palm_y=m_hands.authored[0].palm.y;
        if (on_launcher && dynamic_cast<CWeaponMagazinedWGrenade*>(&m_weapon) &&
            (!m_weapon.IsGrenadeLauncherAttached() || real.y-palm_y>=0.025f))
        {
            m_support_raised=true;
            m_support_raised_y=std::max(0.f,ForendMiddleAt(m_hands.authored[0].palm.z,real.y)-palm_y);
        }
    }
    // The animation's hand where it would be drawn (slid along the bore,
    // lifted over a launcher): taken when on the mesh within 7 cm of where
    // the hand closed (the user prefers it to a derived hold). Otherwise the hand
    // holds the part under its palm by a hold of its own (SolveFreeHold);
    // with nothing to hold there it stays free. A pump's fore-end and
    // break-action barrels keep the animation's hand, which rides them.
    m_support_free=false;
    Fmatrix free_world, controller;
    if (kind==1 && !m_profile.pump_bone.size() && !m_profile.break_action && Transform(free_world) &&
        vr::HandTransform(HandOf(Role::Support),false,controller))
    {
        Fmatrix closed; closed.mul_43(Fmatrix().invert(free_world),controller);
        bool animated=false;
        if (vr::AnimatedGrip() && m_hands.authored[0].valid && m_hands.palm_trusted && !m_hands.hands_local.empty())
        {
            Fvector fist=m_hand==Side::Right ? m_hands.authored[0].palm : AcrossBore(m_hands.authored[0].palm);
            fist.add(SupportSlide());
            if (m_support_raised) fist.y+=m_support_raised_y;
            const float apart=fist.distance_to(Local(free_world,support));
            // The animation first: its hand is taken wherever it can be drawn
            // on the weapon (its fist within 3 cm of the mesh) no more than
            // 7 cm from where the hand closed, however the hand is turned.
            // Only a spot it cannot reach (a carry handle, a barrel past the
            // handguard, a hand far off its slide) takes a hold of its own.
            const float mesh=_sqrt(CloudDistanceSq(fist));
            animated=apart<=0.07f && mesh<=0.03f;
            if (vr::ContactDebug()>0)
                Note("support hand: the animation's %.0f mm from where it closed, %.0f mm off the mesh: %s",
                    apart*1000.f,mesh*1000.f,animated ? "the animation's hold" : "a hold of its own");
        }
        if (!animated)
        {
            m_support_free=true;
            if (!SolveFreeHold(closed))
            {
                kind=0;
                m_supporting=m_support_cup=m_support_free=m_support_raised=false;
            }
        }
    }
    if (m_supporting) vr::HandHaptic(HandOf(Role::Support),0.12f);
    if (vr::ContactDebug()>0)
    {
        Msg("* [VR support] %s: %s, %.0f mm along the bore from the weapon hand, %.0f mm from it",
            m_weapon.cNameSect().c_str(),kind==2 ? "cups the grip" : kind==1 ? "holds the fore-end" : "not on the weapon",
            m_support_along*1000.f,support.distance_to(weapon_hand)*1000.f);
        if (kind==1) LogSupportHold(support);
    }
    return kind;
}
void CVrWeaponInteraction::LogSupportHold(const Fvector& support) const
{
    // Where the drawn fore-end hand is against where the real one closed, in
    // weapon space (x right, y up, z to the muzzle), and how it is drawn:
    // the animation's bones (right-handed), its hand mirrored (left-handed),
    // or the arm IK (no trusted animated hand).
    Fmatrix world;
    if (!Transform(world)) return;
    const Fvector real=Local(world,support);
    const bool animated=AnimatedSupportHand();
    LPCSTR path=!animated ? "arm IK" : m_hand==Side::Right ? "animation bones" : "animation hand mirrored";
    Fvector fist=real;
    if (animated)
    {
        fist=m_hand==Side::Right ? m_hands.authored[0].palm : AcrossBore(m_hands.authored[0].palm);
        fist.add(SupportSlide());
        if (m_support_raised) fist.y+=m_support_raised_y;
    }
    const float nearest=CloudDistanceSq(fist);
    Note("support hand: %s; real (%.3f %.3f %.3f), fist centre (%.3f %.3f %.3f), %.0f mm apart, mesh %.0f mm "
        "from the fist; bore x %.3f, slide %.0f mm, holds it %s",path,real.x,real.y,real.z,fist.x,fist.y,fist.z,
        real.distance_to(fist)*1000.f,nearest<flt_max ? _sqrt(nearest)*1000.f : -1.f,BoreX(),SupportSlide().z*1000.f,
        FistClosesOn(fist) ? "round" : "not round");
}
CVrWeaponInteraction::HandOverResult CVrWeaponInteraction::HandOverOnRelease(CActor& actor, Edges& next)
{
    // A supporting hold, including a pump fore-end, wins over the holster.
    if (!m_grip[1] || next.grip[1] || !next.grip[0] || !m_supporting ||
        m_racking || m_mechanism.held>=0 || m_shell_held || VrHandsHoldItem(actor,HandOf(Role::Support)))
    {
        m_release_waiting=false;
        return HandOverResult::None;
    }
    // Stop continued firing without cancelling a committed native shot.
    // An RPG launches before its later native shot consumes ammunition.
    m_weapon.CWeapon::FireEnd();
    m_fire_queued=0;
    if (auto* weapon=m_weapon.cast_weapon_magazined())
    {
        weapon->m_pendingShot=false; // a reload's deferred fire has not started
    }
    if (NativeFirePending())
    {
        if (!m_release_waiting && vr::ContactDebug()>0)
            Note("weapon hand opened during a native shot (state %u, next %u): the support hand takes it after",
                m_weapon.GetState(),m_weapon.GetNextState());
        m_release_waiting=true;
        next.trigger=false;
        next.grip[1]=true; // retry this release, or drop if support lets go
        return HandOverResult::Wait;
    }
    m_release_waiting=false;
    if (!HandOver(next)) return HandOverResult::None;
    m_release_pending=false;
    return HandOverResult::Done;
}
bool CVrWeaponInteraction::StepRelease(CActor& actor, bool grip)
{
    const bool wanted=ReleaseWanted(actor,m_grip[1] && !grip,!grip);
    return UpdateRelease(actor,wanted,grip);
}
CVrWeaponInteraction::CommitEdges::~CommitEdges()
{
    self.m_trigger=next.trigger; self.m_grip[0]=next.grip[0]; self.m_grip[1]=next.grip[1];
    self.m_action_button=next.action_button; self.m_feed_button=next.feed_button; self.m_mag_trigger=next.mag_trigger;
    self.m_support_button=next.support_button;
}
void CVrWeaponInteraction::InteractGeneric(CActor& actor)
{
    // Generic slot weapons may have no audited physical VR profile. They
    // can still be drawn and stowed with a right-hand hip grip, retaining
    // their normal weapon behavior rather than fabricating magazine data.
    Fmatrix weapon_hand;
    const bool mine=g_vr_owns_present && IsGameTypeSingle() &&
        m_weapon.H_Parent()==&actor && VrControlsFree(actor) &&
        (m_weapon.CurrSlot()==INV_SLOT_2 || m_weapon.CurrSlot()==INV_SLOT_3);
    const bool tracked=mine && vr::HandTransform(HandOf(Role::Weapon),false,weapon_hand);
    // Share the frame's physical-hand grips with pickup and profiled weapons.
    // m_grip still records the previous role-relative state for release edges.
    // Held while the hand stays closed, tracked or not (ticket 04).
    const auto& pickup=actor.m_vr_pickup;
    const bool grip=mine && pickup.grip_held[HandOf(Role::Weapon)];
    const bool support_grip=tracked && pickup.grip_held[HandOf(Role::Support)] &&
        !VrHandsHoldItem(actor,HandOf(Role::Support));
    const bool active=actor.inventory().ActiveItem()==&m_weapon;
    // As on the physical path (Interact's input gate): after tracking, a
    // menu or the headset's focus was lost (the input epoch changes), a
    // trigger still held is no new pull; it works again once released.
    // Without this, coming back with the trigger held fired the weapon (or
    // its launcher).
    const bool controls_held=vr::TriggerPulled(vr::HandTrigger(HandOf(Role::Weapon))) ||
        vr::TriggerPulled(vr::HandTrigger(HandOf(Role::Support)));
    const bool live=m_input.Step(vr::GameplayInputEpoch(),tracked,controls_held);
    if (!live) m_fire_trigger.Block();
    // The support trigger on the barrel line goes back to the rifle (or
    // to the launcher on a weapon without physical handling). At the
    // pouch, in launcher mode, it loads a grenade by the game's reload,
    // which keeps the launcher's rocket and ammunition in step.
    const bool support_trigger=live && tracked && active && grip && !m_carried &&
        m_weapon.IsGrenadeLauncherAttached() && vr::TriggerPulled(vr::HandTrigger(HandOf(Role::Support)));
    // The face buttons are not used here: they keep their last state.
    Edges next{m_trigger,{support_grip,grip},m_action_button,m_feed_button,support_trigger,m_support_button};
    CommitEdges commit{*this,next};
    Fmatrix support_hand, weapon_pose;
    if (support_trigger && !m_mag_trigger && !VrHandsHoldItem(actor,HandOf(Role::Support)) &&
        vr::HandTransform(HandOf(Role::Support),false,support_hand))
    {
        if (Near(support_hand.c,VrPouchPoint(actor),vr_pouch_reach))
        {
            if (!m_weapon.VrPhysicalMechanismAvailable() && !m_weapon.IsPending())
            {
                actor.IR_OnKeyboardPress(kWPN_RELOAD);
                actor.IR_OnKeyboardRelease(kWPN_RELOAD);
                vr::HandHaptic(HandOf(Role::Support),0.15f);
            }
        }
        else if (GenericTransform(weapon_pose))
        {
            // On the barrel line 10 cm or more ahead of the grip: a hold at
            // the magazine well (SupportNear's two-handed hold) is no toggle.
            const Fvector muzzle=Point(weapon_pose,MuzzleLocal());
            if (SupportNear(weapon_hand.c,muzzle,weapon_pose.k,support_hand.c)==1 &&
                SupportAlong(weapon_hand.c,muzzle,support_hand.c)>=0.1f && support_hand.c.distance_to(weapon_hand.c)>=0.12f)
                m_launcher_toggle=true;
        }
    }
    // Squeezing the support hand on the barrel line of a two-handed
    // weapon steadies it; releasing that grip returns to a one-handed hold.
    Fmatrix support_pose, held;
    if (!support_grip || !active) m_supporting=false;
    else if (m_carried && !m_grip[0] && vr::HandTransform(HandOf(Role::Support),false,support_pose) &&
        GenericTransform(held) && Near(support_pose.c,held.c,0.12f))
    {
        TakeBack(next);
        return;
    }
    else if (!m_carried && !m_grip[0] && vr::HandTransform(HandOf(Role::Support),false,support_pose) && GenericTransform(held))
        DetectSupport(weapon_hand.c,Point(held,MuzzleLocal()),held.k,support_pose.c);
    if (!active) ResetHold();
    // Taken by a hand: as in the profiled path.
    else if (m_hand_claimed) { m_holster.gripped=true; m_hand_claimed=false; }
    if (tracked && active && HandOverOnRelease(actor,next)!=HandOverResult::None)
    {
        if (m_trigger) actor.IR_OnKeyboardRelease(kWPN_FIRE);
        return;
    }
    if (mine && active && StepRelease(actor,grip))
    {
        next.trigger=false;
        return;
    }
    if (!mine) m_release_pending=false;
    // Each tap a pull (vr::FireTrigger), as on the profiled path.
    const bool firing=m_fire_trigger.Step(live && tracked && active && grip && !m_carried ?
        vr::HandTrigger(HandOf(Role::Weapon)) : 0.f);
    // Shotguns retain their native Action(kWPN_FIRE) state machine,
    // including the double-barrel and interrupted-reload behaviours.
    if (firing && !m_trigger) actor.IR_OnKeyboardPress(kWPN_FIRE);
    else if (!firing && m_trigger) actor.IR_OnKeyboardRelease(kWPN_FIRE);
    next.trigger=firing;
}
// What a pull of the support trigger works (vr::ChooseSupportAction):
// the part the hand is nearest, of those it can work now and
// within reach of. Only that one is worked, each at its own place
// below; a part's rule refusing it does not hand the pull to
// another. A part or the belt the hand took (on_part) has it first.
vr::SupportAction CVrWeaponInteraction::ChooseSupport(CActor& actor, const Handling& h)
{
    if (!h.support_valid || !h.mag_trigger || m_mag_trigger || m_racking || h.on_part || m_launcher_held || m_shell_held)
        return vr::SupportAction::None;
    vr::SupportCandidate candidates[10];
    int offered=0;
    const auto offer=[&](vr::SupportAction action, float distance, float reach)
    { candidates[offered++]={action,distance,reach}; };
    // A slide or charging handle; the grip stays for holding the weapon.
    // An open bolt's too: home after its last round, it is racked onto the
    // sear again. Launcher mode: the rifle's magazine and action wait for
    // the switch back.
    const bool launcher=LauncherMode();
    if (!launcher && m_mechanism.held<0 && m_profile.cycle_travel>0)
        offer(vr::SupportAction::Rack,h.support_hand.c.distance_to(h.cycle_point),m_profile.grab_radius);
    // A seated magazine: from a free hand, or one opened on it; a
    // hand still squeezing to steady the weapon pulls its trigger
    // while shooting and must not rip it out.
    if (!launcher && m_profile.detachable && m_mechanism.inserted>=0 && m_mechanism.held<0 && (!m_supporting || !h.grip[0]))
        offer(vr::SupportAction::TakeMagazine,MagazineGrabDistance(h.world,h.support_hand.c),1.f);
    // The bolt catch or slide stop of a locked action.
    if (!launcher && h.has_release && m_mechanism.locked && m_mechanism.held<0)
        offer(vr::SupportAction::ReleaseAction,h.support_hand.c.distance_to(Point(h.world,m_profile.release_point)),0.04f);
    if (!launcher && m_dust_open && m_profile.dust_cover_bone.size())
        offer(vr::SupportAction::CloseDustCover,h.support_hand.c.distance_to(Point(h.world,m_profile.dust_cover_grab)),0.035f);
    if (m_weapon.IsGrenadeLauncherAttached() && m_profile.launcher_grab && !m_profile.launcher_load && !m_inserting &&
        m_mechanism.held<0 && !m_shell_held && !VrHandsHoldItem(actor,HandOf(Role::Support)))
        offer(vr::SupportAction::SelectLauncher,h.support_hand.c.distance_to(Point(h.world,*m_profile.launcher_grab)),0.07f);
    // An integrated laser or light, at its unit: as holding the torch key
    // on the desktop.
    Fvector laser;
    if (LaserPoint(laser))
        offer(vr::SupportAction::ToggleLaser,h.support_hand.c.distance_to(Point(h.world,laser)),0.05f);
    // A magnifier with its dot: flipped aside or back.
    Fvector sight;
    float sight_reach=0.06f;
    if (SightSwitchPoint(sight,&sight_reach))
        offer(vr::SupportAction::SwitchSight,h.support_hand.c.distance_to(Point(h.world,sight)),sight_reach);
    // A variable scope's power ring: the hand on the scope just ahead of its
    // eyepiece. Its distance is to the scope's surface, so a hand on it is
    // nearer than the charging handle under it.
    if (m_mechanism.held<0)
        offer(vr::SupportAction::ZoomScope,ZoomRingDistance(h.local),0.04f);
    return vr::ChooseSupportAction(candidates,offered);
}

bool CVrWeaponInteraction::LaserPoint(Fvector& local) const
{
    if (m_model_data.laser.empty() ||
        !READ_IF_EXISTS(pSettings,r_bool,m_weapon.cNameSect(),"laser_status",false)) return false;
    ::luabind::functor<void> toggle;
    if (!ai().script_engine().functor("zzz_bas_laser_control.toggle_laser",toggle)) return false;
    // The rear of all its beam meshes, at their middle across.
    Fbox beam; beam.invalidate();
    for (const Fbox& box:m_model_data.laser) beam.merge(box);
    beam.getcenter(local);
    local.z=beam.min.z;
    return true;
}

void CVrWeaponInteraction::ToggleLaser()
{
    ::luabind::functor<void> toggle;
    if (!ai().script_engine().functor("zzz_bas_laser_control.toggle_laser",toggle)) return;
    toggle(int(m_weapon.ID()));
    vr::HandHaptic(HandOf(Role::Support),0.1f);
    if (vr::ContactDebug()>0)
        Msg("* [VR weapon] %s: laser switched by the support trigger",m_weapon.cNameSect().c_str());
}

void CVrWeaponInteraction::StartRack(const Handling& h)
{
    // The support hand's trigger on the slide or charging handle pulls it.
    if (h.support_action==vr::SupportAction::Rack && RuleAllows(m_profile.rules.chamber,"charging the weapon"))
    {
        // An open bolt is taken where it is: home, or back on its sear.
        m_rack_start=h.local.z+(m_profile.open_bolt ? OpenBoltSlide() : m_mechanism.slide);
        m_rack_lift_start=h.local.y;
        m_rack_hand_z=h.local.z;
        m_handle_pull=0.f;
        // Along a path the hand keeps its offset from the knob.
        const vr::V3 knob=m_profile.action_path.GrabAt(m_action_u);
        m_action_offset.set(h.local.x-knob.x,h.local.y-knob.y,h.local.z-knob.z);
        m_rack_at_stop=m_rack_homing=false;
        m_dust_open=true;
        m_racking=true; m_racked=false;
        // A bolt left open is taken where it is: back already.
        m_slide_back_sounded=m_profile.manual_cycle && m_mechanism.slide>=m_profile.cycle_travel*0.8f;
        m_rack_noted=0;
        if (vr::ContactDebug()>0)
            Note("rack: the %s taken (%s, %.0f mm stroke%s)",m_profile.handle_bone.size() ? m_profile.handle_bone.c_str() :
                m_profile.cycle_bone.c_str(),m_profile.handle_bone.size() ? "its charging handle" : "the cycling part",
                m_profile.cycle_travel*1000.f,m_profile.open_bolt ? m_open.cocked ? ", open bolt on its sear" :
                ", open bolt home" : "");
    }
}

void CVrWeaponInteraction::UpdateSupport(CActor& actor, const Handling& h)
{
    // The support hand takes the weapon when its grip closes at the
    // fore-end or round the weapon hand: a hand already closed and carried
    // onto the weapon does not snap to it.
    if (h.support_valid && h.grip[0] && !m_grip[0] && !m_supporting && !m_mag_grip.held && !h.on_part && !VrHandsHoldItem(actor,HandOf(Role::Support)))
    {
        if (m_mechanism.held<0 && !m_shell_held && !m_racking)
        {
            const Fvector muzzle=Point(h.world,m_profile.muzzle);
            // Open barrels are taken where they hang: test the hand
            // where it would be with them closed.
            Fvector support=h.support_hand.c;
            if (m_profile.break_action && m_break_angle>0.f)
            {
                Fmatrix moved, inverse;
                HingeWorld(h.world,moved);
                inverse.invert(moved);
                inverse.transform_tiny(support,h.support_hand.c);
            }
            // On the weapon itself: the barrel line alone (12 cm round it)
            // took a hand beside a thin barrel or ahead of a front grip, in
            // the air. The controller's centre sits inside the fist, a few cm
            // off what it holds.
            const int kind=HandOnMesh(h.world,support,0.06f) ? DetectSupport(h.weapon_hand.c,muzzle,h.world.k,support) : 0;
            m_support_barrels=false;
            if (m_profile.break_action && kind==1)
            {
                Fmatrix inverse; inverse.invert(h.world);
                Fvector barrels; inverse.transform_tiny(barrels,support);
                m_support_barrels=barrels.z>m_profile.hinge_point.z+0.03f;
            }
        }
    }
    // A hand holding a magazine is not on the weapon.
    if (m_supporting && (!h.grip[0] || m_mechanism.held>=0)) m_supporting=false;
}

void CVrWeaponInteraction::WorkLeverByHand(const Handling& h)
{
    // Only a lever on its path, the support hand not already working it.
    if (m_mechanics.action!=vr::ActionKind::Lever || !m_profile.manual_cycle || !m_profile.action_path.Valid() ||
        m_racking)
    {
        m_lever_target=-1.f;
        return;
    }
    // With the grip and A held, the gun swung down at
    // 1 m/s or more throws the lever open (the case out), swung up shuts it
    // (the next round in). Its own world velocity, the body's walking
    // taken off.
    if (h.grip[1] && h.feed_button)
    {
        auto* actor=smart_cast<CActor*>(m_weapon.H_Parent());
        const float rise=m_hand_velocity[1].y-(actor ? VrCarriedVelocity(*actor).y : 0.f);
        // A stroke counts once the hand has come to rest after the last one:
        // the stop at the end of a swing down moves it up, and that shut the
        // lever it had just opened.
        if (m_lever_target<0.f && _abs(rise)<0.3f) m_lever_settled=true;
        if (m_lever_settled && rise<=-1.f && m_action_u<0.95f) { m_lever_target=1.f; m_lever_settled=false; }
        else if (m_lever_settled && rise>=1.f && m_action_u>0.05f) { m_lever_target=0.f; m_lever_settled=false; }
    }
    else if (m_lever_target<0.f) m_lever_settled=true;
    if (m_lever_target<0.f) return;
    // A full stroke in about a tenth of a second, along the lever's own path.
    const float dt=clampr(Device.fTimeDelta,0.f,0.1f);
    const float before=m_action_u;
    m_action_u=m_lever_target>m_action_u ? std::min(m_lever_target,m_action_u+dt/0.1f) :
        std::max(m_lever_target,m_action_u-dt/0.1f);
    StrokeAction(h.world,m_profile.action_path.RearAt(m_action_u));
    if (before<0.8f && m_action_u>=0.8f) { PlayHandling(SoundSlideBack,h.cycle_point); vr::HandHaptic(HandOf(Role::Weapon),0.25f); }
    if (before>0.05f && m_action_u<=0.05f)
    {
        PlayHandling(SoundSlideForward,h.cycle_point);
        vr::HandHaptic(HandOf(Role::Weapon),0.3f);
        m_weapon.bMisfire=false; m_weapon.bClearJamOnly=false;
    }
    if (m_action_u==m_lever_target) m_lever_target=-1.f;
}
void CVrWeaponInteraction::StrokeAction(const Fmatrix& world, float position)
{
    m_mechanism.MoveManualSlide(position,m_weapon.m_magazine,[&]() { ThrowRound(world); },[&]()
    {
        Fvector velocity; m_weapon.PHGetLinearVell(velocity);
        DropCase(world,velocity);
    });
}
void CVrWeaponInteraction::MoveRack(const Handling& h)
{
    if (m_racking)
    {
        if (h.support_valid && h.mag_trigger)
        {
            // A manual action follows its animated path (a bolt lifts
            // through its turn, then slides); a slide or handle goes
            // straight back.
            float position=m_rack_start-h.local.z;
            m_handle_pull=clampr(m_rack_hand_z-h.local.z,0.f,std::max(m_profile.cycle_travel,0.f));
            if (m_profile.manual_cycle && m_profile.action_path.Valid())
            {
                m_action_u=m_profile.action_path.Project(vr::V3(h.local.x-m_action_offset.x,
                    h.local.y-m_action_offset.y,h.local.z-m_action_offset.z),m_action_u);
                position=m_profile.action_path.RearAt(m_action_u);
            }
            // The back stop is felt as the part reaches it, once a stroke.
            const auto back_stop=[&](float part)
            {
                if (part<0.9f) m_rack_at_stop=false;
                else if (part>=0.98f && !m_rack_at_stop)
                {
                    m_rack_at_stop=true;
                    vr::HandHaptic(HandOf(Role::Support),0.4f);
                }
            };
            // vr_contact_debug: how far the hand and the part have gone.
            if (vr::ContactDebug()>0 && Device.dwTimeGlobal-m_rack_noted>=250)
            {
                m_rack_noted=Device.dwTimeGlobal;
                Note("rack: hand %.0f mm back, the part %.0f mm (handle %.0f mm) of %.0f mm%s",
                    (m_rack_hand_z-h.local.z)*1000.f,
                    (m_profile.open_bolt ? OpenBoltSlide()-OpenBoltHome() : m_mechanism.slide)*1000.f,
                    m_handle_pull*1000.f,m_profile.cycle_travel*1000.f,
                    m_profile.open_bolt ? m_open.cocked ? ", on its sear" : ", short of its sear" : "");
            }
            // An open bolt: drawn back (by itself, or pushed by its handle)
            // onto the sear. Nothing is chambered or thrown out.
            if (m_profile.open_bolt)
            {
                const float home=OpenBoltHome(), stroke=OpenBoltSear()-home;
                const float drawn=m_profile.handle_bone.size() ? m_handle_pull : position-home;
                const bool cocked=m_open.cocked;
                m_open.Pull(stroke>EPS_L ? drawn/stroke : 0.f);
                back_stop(m_open.pull);
                m_racked=m_racked || m_open.cocked;
                if (!m_slide_back_sounded && m_open.pull>=0.8f)
                { m_slide_back_sounded=true; PlayHandling(SoundSlideBack,h.cycle_point); }
                if (!cocked && m_open.cocked && vr::ContactDebug()>0) Note("rack: open bolt caught on its sear");
                return;
            }
            StrokeAction(h.world,position);
            back_stop(m_profile.cycle_travel>EPS_L ? m_mechanism.slide/m_profile.cycle_travel : 0.f);
            // A checked pistol's slide stop pushed up by hand (slide_lock):
            // with B held, the slide catches on it at the back of its
            // stroke and stays back when the hand lets go; held, B keeps it
            // there however far the hand pulls on. The next B press, the
            // support trigger on the stop or a short rack releases it. An
            // SKS's bolt, to top up its magazine, only by the short rack:
            // it has no release.
            if (m_interaction.action==vr::InteractionProfile::SlideLock)
            {
                if (!m_mechanism.locked && vr::SlideLockEngages(true,h.action_button,m_mechanism.cycling,
                    m_mechanism.slide,m_mechanism.travel_limit) && m_mechanism.LockOpen())
                {
                    vr::HandHaptic(HandOf(Role::Weapon),0.2f);
                    WorkCatch(h.world,false);
                    if (vr::ContactDebug()>0) Note("rack: locked back by hand (B)");
                }
                if (m_mechanism.locked && h.action_button) m_mechanism.manual_unlock_ready=false;
            }
            // Pulled off its stop, a slide comes forward in the hand. A bolt
            // behind a handle of its own runs home when that is let go.
            if (!m_profile.handle_bone.size() && !m_profile.cycle_from_reload &&
                m_mechanism.FollowOffStop(position,m_weapon.m_magazine))
            {
                vr::HandHaptic(HandOf(Role::Support),0.2f);
                if (vr::ContactDebug()>0) Note("rack: slide pulled off its stop");
            }
            m_racked=m_racked || m_mechanism.slide>=m_profile.cycle_travel*0.8f ||
                m_mechanism.manual_unlock_ready;
            // Every full stroke clicks, back and forward, not only the first.
            if (!m_slide_back_sounded && m_mechanism.slide>=m_profile.cycle_travel*0.8f)
            { m_slide_back_sounded=true; PlayHandling(SoundSlideBack,h.cycle_point); }
            else if (m_slide_back_sounded && m_mechanism.slide<=m_profile.cycle_travel*0.2f)
            { m_slide_back_sounded=false; PlayHandling(SoundSlideForward,h.cycle_point); }
        }
        else
        {
            // An HK's handle lifted 2 cm into its notch at full travel
            // stays back; a slide springs home; a bolt stays where it
            // is let go.
            const bool notched=m_mechanics.handle_notch && h.support_valid && h.local.y-m_rack_lift_start>=0.02f &&
                m_mechanism.LockOpen();
            if (notched)
            {
                m_handle_hooked=true;
                if (vr::ContactDebug()>0) Msg("* [VR weapon] %s: charging handle hooked into its notch",
                    m_weapon.cNameSect().c_str());
            }
            else if (m_profile.open_bolt) m_open.Release();
            else if (!m_profile.manual_cycle)
            {
                m_mechanism.ReleaseManualSlide(m_weapon.m_magazine);
                m_rack_homing=m_mechanism.cycling;
            }
            if (m_racked) { m_weapon.bMisfire=false; m_weapon.bClearJamOnly=false; }
            // An open bolt caught on its sear does not run home.
            if (m_slide_back_sounded && !m_profile.manual_cycle && !notched && !m_mechanism.locked && !(m_profile.open_bolt && m_open.cocked))
                PlayHandling(SoundSlideForward,h.cycle_point);
            if (vr::ContactDebug()>0)
                Note("rack: let go%s",m_profile.open_bolt ? m_open.cocked ? ", the open bolt held on its sear" :
                    ", the open bolt home" : "");
            m_slide_back_sounded=false;
            m_racking=m_racked=false;
            vr::HandHaptic(HandOf(Role::Support),0.15f);
        }
    }
}

void CVrWeaponInteraction::WorkMagazine(Handling& h)
{
    // A (the weapon hand's lower button) releases the magazine, except on
    // a weapon whose release the support hand works (support_mag_release):
    // there only that hand's grip and lower button, then drawing it out,
    // take it out. On an AR-15 (weapon_mag_release) A drops it free, or
    // held in lets a support hand on it draw it out.
    const bool a_drops=vr::AButtonDropsMagazine(m_interaction);
    const bool grips=m_interaction.mag!=vr::InteractionProfile::None;
    const bool by_weapon_hand=m_interaction.mag==vr::InteractionProfile::WeaponMagRelease;
    if (a_drops && m_basic_magazine && h.feed_button && !m_feed_button &&
        m_mechanism.inserted>=0 && m_mechanism.held<0 &&
        m_mechanism.Detach(m_weapon.m_magazine))
    {
        const int index=m_mechanism.held;
        // Unprofiled pistols replace native reload: like it, keep the
        // released magazine's rounds in inventory. The prop is empty.
        ReturnCartridges(m_mechanism.magazines[index]);
        m_mechanism.magazines[index].clear();
        Fmatrix pose=h.world;
        pose.c=Point(h.world,m_profile.mag_base);
        CPhysicsShell* shell=CreateShell(index,pose,Role::Weapon);
        if (shell) FinishDrop(index,shell);
        else m_mechanism.Stow();
        m_basic_reload_rounds=unsigned(m_weapon.m_magazine.size());
        m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
        PlayHandling(SoundMagOut,h.mag_base);
        vr::HandHaptic(HandOf(Role::Weapon),0.2f);
    }
    // With a fresh magazine already in the support hand, the release
    // drops the one in the well (tactical reload). Where the support hand
    // works the release, its lower button does, with the fresh magazine
    // at the seated one (pushing the paddle with it).
    const bool fresh_at_seated=!a_drops && m_profile.detachable && h.support_valid && m_mechanism.inserted>=0 &&
        m_mechanism.held>=0 && !m_inserting && MagazineGrabDistance(h.world,h.support_hand.c)<flt_max;
    if (m_profile.detachable && m_mechanism.inserted>=0 && m_mechanism.held>=0 && !m_inserting &&
        (a_drops ? h.feed_button && !m_feed_button : fresh_at_seated && h.support_button && !m_support_button) &&
        RuleAllows(m_profile.rules.magazine,"releasing the magazine"))
        DropInserted(h.world);
    // The support hand takes the magazine straight out into the hand
    // by pulling its trigger on it, thumbing the release as the hand
    // closes: round its body or under its floorplate
    // (MagazineGrabDistance), nearer it than any other part. The
    // release (A) drops it, as in H3VR. Where the support hand works the
    // release (an AK's paddle), the pull only grips the magazine
    // (vr::StepMagazineGrip): the hand is on it, its lower button presses
    // the release, and it leaves the well as the hand then pulls. On an
    // AR-15 it is gripped the same and A, held, is its release.
    const bool take=h.support_action==vr::SupportAction::TakeMagazine &&
        RuleAllows(m_profile.rules.magazine,"taking out the magazine");
    vr::MagazineGripInput hold;
    hold.take=take && grips;
    if (hold.take) GripSeatedMagazine(h.world,h.support_hand);
    hold.seated=m_mechanism.inserted>=0 && m_mechanism.held<0;
    hold.tracked=h.support_valid;
    hold.trigger=h.mag_trigger;
    hold.button=by_weapon_hand ? h.feed_button : h.support_button;
    hold.pressed=by_weapon_hand ? h.feed_button && !m_feed_button : h.support_button && !m_support_button;
    hold.momentary=by_weapon_hand;
    if (h.support_valid)
    {
        const Fvector at=Local(h.world,h.support_hand.c);
        const Fvector moved=Fvector().sub(at,m_mag_press);
        hold.drift=at.distance_to(m_mag_grip_closed.c);
        hold.out=-moved.dotproduct(m_profile.well_axis);
        hold.moved=moved.magnitude();
        hold.strain=-Fvector().sub(at,m_mag_grip_closed.c).dotproduct(m_profile.well_axis);
    }
    const vr::MagazineGripEvent gripped=vr::StepMagazineGrip(m_mag_grip,hold);
    if (gripped==vr::MagazineGripEvent::Gripped)
    {
        vr::HandHaptic(HandOf(Role::Support),0.1f);
        if (vr::ContactDebug()>0) Note(by_weapon_hand ? "magazine gripped: the weapon hand's lower button, held, releases it" :
            "magazine gripped: the support hand's lower button releases it");
    }
    else if (gripped==vr::MagazineGripEvent::Released)
    {
        m_mag_press=Local(h.world,h.support_hand.c);
        vr::HandHaptic(HandOf(by_weapon_hand ? Role::Weapon : Role::Support),0.2f);
        if (vr::ContactDebug()>0) Note("magazine release pressed: it comes out with the hand");
    }
    const bool drawn=gripped==vr::MagazineGripEvent::Drawn;
    if (((take && !grips) || drawn) && m_mechanism.Detach(m_weapon.m_magazine))
    {
        m_mag_drawn_time=drawn ? Device.dwTimeGlobal : 0;
        // Seated, its pose is the weapon's own.
        TakeMagazineIntoHand(h.world,h.support_hand,h.world,0.f,h.held_root);
        PlayHandling(SoundMagOut,h.mag_base);
        vr::HandHaptic(HandOf(Role::Support),0.2f);
        vr::HandHaptic(HandOf(Role::Weapon),0.12f);
    }
    // Not from a hand closed on it; that hand opening while the button is
    // held in lets it fall.
    const bool let_fall=by_weapon_hand && gripped==vr::MagazineGripEvent::LetGo && h.feed_button;
    if (a_drops && m_profile.detachable && ((h.feed_button && !m_feed_button) || let_fall) &&
        m_mechanism.inserted>=0 && m_mechanism.held<0 && !m_mag_grip.held &&
        RuleAllows(m_profile.rules.magazine,"releasing the magazine"))
    {
        // The catch releases: the magazine slides out and falls
        // (DropInserted sounds it). Taken with the trigger, it came
        // out into the hand above.
        DropInserted(h.world);
    }
    // A released magazine still sliding out is caught by the support
    // hand closing (trigger or grip) on it, and drawn out by hand from
    // there. A support hand holding the weapon never takes it: it stays on
    // the fore-end (a hand beside the magazine snapped onto it).
    if (m_ejecting>=0 && m_mechanism.held<0 && h.support_valid && !h.on_part && !m_supporting && m_contact &&
        m_contact->path.Valid() && ((h.mag_trigger && !m_mag_trigger) || (h.grip[0] && !m_grip[0])))
    {
        const Fmatrix sliding=EjectPose(h.world,m_eject_s);
        if (h.support_hand.c.distance_to(Point(sliding,m_profile.mag_box_center))<0.08f && m_mechanism.TakeLoose(m_ejecting))
        {
            TakeMagazineIntoHand(h.world,h.support_hand,sliding,m_eject_s,h.held_root);
            // One from the pouch that slipped back out is still that one.
            m_mag_from_pouch=m_pouch_preview=m_eject_fresh;
            m_ejecting=-1;
            ReleaseModel(m_eject_visual);
            m_eject_pose_cache.Reset();
            vr::HandHaptic(HandOf(Role::Support),0.15f);
        }
    }
    // While the support hand's lower button is that release, it does not
    // open the inventory: gripping the magazine, holding a fresh one at it,
    // or an empty hand in reach of it (X a moment before the trigger opened
    // the inventory).
    const bool at_seated=!a_drops && m_profile.detachable && h.support_valid && !h.on_part && !m_supporting &&
        m_mechanism.inserted>=0 && m_mechanism.held<0 && MagazineGrabDistance(h.world,h.support_hand.c)<flt_max;
    if (m_mag_grip.held || fresh_at_seated || at_seated) vr::ClaimInventoryButton();
}

void CVrWeaponInteraction::WorkActionControls(CActor& actor, const Handling& h)
{
    // The support trigger on the bolt catch or slide stop releases a
    // locked action, on weapons that have one.
    if (h.support_action==vr::SupportAction::ReleaseAction && m_mechanism.locked)
    {
        m_mechanism.ReleaseSlide(m_weapon.m_magazine);
        WorkCatch(h.world,true);
        PlayHandling(SoundSlideForward,h.cycle_point);
        vr::HandHaptic(HandOf(Role::Support),0.15f);
    }
    // An HK's handle in its notch: a slap down (1.2 m/s or more)
    // past it releases the bolt. Down the weapon, relative to it: the
    // real hands' motion (VrHandMotion), so a turn, a crouch or a fall
    // carrying both hands is no slap.
    if (m_mechanics.handle_notch && m_mechanism.locked && h.support_valid && m_have_hand[0] && m_have_hand[1] &&
        !m_racking)
    {
        const float down=-Fvector().sub(m_hand_velocity[0],m_hand_velocity[1]).dotproduct(h.world.j);
        const Fvector handle=h.cycle_point;
        if (down>=1.2f && Near(h.support_hand.c,handle,0.07f))
        {
            m_mechanism.ReleaseSlide(m_weapon.m_magazine);
            PlayHandling(SoundSlideForward,handle);
            vr::HandHaptic(HandOf(Role::Support),0.3f);
            if (vr::ContactDebug()>0) Msg("* [VR weapon] %s: slapped the handle out of its notch (%.1f m/s)",
                m_weapon.cNameSect().c_str(),down);
        }
    }
    // A checked AR-15's bolt catch (bolt_catch_slap), on the receiver's
    // left side over the rear of the well: the free support hand slapping
    // it at 0.5 m/s or more, or pushing it 12 mm into the receiver however
    // slowly, sends a held-open bolt home. The palm or the grip centre
    // touches it, followed from the last frame to this one. No button; the trigger
    // and B there still release it too. The bolt is drawn from the
    // mechanism, so it moves the frame its state does; the catch goes in
    // with the hand (PoseCatch).
    m_catch_pushed=0.f;
    if (m_interaction.action==vr::InteractionProfile::BoltCatchSlap)
    {
        vr::CatchSlapInput slap;
        slap.locked=m_mechanism.locked;
        slap.racking=m_racking;
        slap.hand_tracked=h.support_valid && m_have_hand[0] && m_have_hand[1];
        slap.hand_free=!m_supporting && !h.on_part && !m_mag_grip.held && m_mechanism.held<0 && !m_launcher_held && !m_shell_held &&
            !VrHandsHoldItem(actor,HandOf(Role::Support));
        // Into the receiver: across the bore from the catch's side.
        const float inward=m_profile.release_point.x>BoreX() ? -1.f : 1.f;
        slap.inward_speed=Fvector().sub(m_hand_velocity[0],m_hand_velocity[1]).dotproduct(h.world.i)*inward;
        Fvector palm,normal,hand[2];
        VrPalmFrame(HandOf(Role::Support),h.support_hand,palm,normal);
        hand[0].sub(Local(h.world,h.support_hand.c),m_profile.release_point);
        hand[1].sub(Local(h.world,palm),m_profile.release_point);
        for (int n=0;n<2;++n)
        {
            const Fvector& from=m_catch_hand_known ? m_catch_hand[n] : hand[n];
            slap.distance=std::min(slap.distance,vr::SweptDistance({from.x,from.y,from.z},{hand[n].x,hand[n].y,hand[n].z}));
        }
        slap.depth=hand[1].x*inward;
        // At a low frame rate the hand may already have stopped against the
        // gun: how far it came since the last frame counts as well.
        if (m_catch_hand_known && Device.fTimeDelta>0.005f)
            slap.inward_speed=std::max(slap.inward_speed,(slap.depth-m_catch_hand[1].x*inward)/Device.fTimeDelta);
        m_catch_hand[0]=hand[0]; m_catch_hand[1]=hand[1];
        m_catch_hand_known=slap.hand_tracked;
        const bool slapped=vr::StepCatchSlap(m_catch_contact,slap);
        m_catch_pushed=vr::CatchPushed(m_catch_contact,slap);
        if (slapped && m_mechanism.ReleaseSlide(m_weapon.m_magazine))
        {
            WorkCatch(h.world,true);
            PlayHandling(SoundSlideForward,h.cycle_point);
            vr::HandHaptic(HandOf(Role::Support),0.3f);
            if (vr::ContactDebug()>0) Msg("* [VR weapon] %s: bolt catch slapped (%.1f m/s), the bolt home",
                m_weapon.cNameSect().c_str(),slap.inward_speed);
        }
    }
    // The dust cover is pushed shut with the support trigger.
    if (h.support_action==vr::SupportAction::CloseDustCover)
    {
        m_dust_open=false;
        vr::HandHaptic(HandOf(Role::Support),0.08f);
    }
    // The support trigger on the underbarrel launcher selects it.
    if (h.support_action==vr::SupportAction::SelectLauncher) m_launcher_toggle=true;
    // On an integrated laser or light it switches it.
    if (h.support_action==vr::SupportAction::ToggleLaser) ToggleLaser();
    // At a magnifier with its dot it flips the magnifier aside or back.
    if (h.support_action==vr::SupportAction::SwitchSight) SwitchSightMode();
    // At a variable scope's ring it takes the ring, turned while held.
    if (h.support_action==vr::SupportAction::ZoomScope) StartZoomRing(h);
    // B releases a locked action on a weapon with a release (as a
    // backup to pressing it); otherwise it cycles firing modes. Held while
    // racking it is a slide lock (MoveRack), never a mode change.
    if (h.action_button && !m_action_button && !m_racking)
    {
        if (h.has_release && m_mechanism.locked)
        {
            m_mechanism.ReleaseSlide(m_weapon.m_magazine);
            WorkCatch(h.world,true);
            PlayHandling(SoundSlideForward,h.cycle_point);
        }
        else if (DualPump())
        {
            // Either way what is chambered stays chambered: a case fired
            // and not pumped out leaves the chamber empty for the bolt, a
            // bolt cycled empty leaves nothing for the pump.
            m_pump_mode=!m_pump_mode;
            ShowFireMode();
            const bool chambered=!m_weapon.m_magazine.empty() && (!m_mechanism.initialized ||
                (m_pump_mode ? m_mechanism.chamber : m_pump_ready));
            if (m_pump_mode) { m_pump_ready=chambered; m_pump_spent=false; m_pump=0.f; }
            else if (m_mechanism.initialized) m_mechanism.chamber=chambered;
            PlayHandling(SoundFireMode,Point(h.world,m_profile.trigger_point ? *m_profile.trigger_point : GripLocal()));
            Note("set to %s",m_pump_mode ? "pump action" : "self-loading");
        }
        else
        {
            // The game plays the weapon's own snd_switch_mode; one without
            // it switched in silence: the selector clicks. Only when there is
            // another mode to switch to, as the game's own switch decides
            // (CWeaponMagazined::PlayAnimFireModeSwitch): a single-mode
            // weapon ("fire_modes = 1"), or a launcher selected, has none.
            auto* magazined=m_weapon.cast_weapon_magazined();
            const bool switches=magazined && magazined->HasFireModes() && magazined->m_aFireModes.size()>1 &&
                !LauncherMode() && m_weapon.GetState()==CWeapon::eIdle && !m_weapon.IsPending();
            actor.IR_OnKeyboardPress(kWPN_FIREMODE_NEXT);
            actor.IR_OnKeyboardRelease(kWPN_FIREMODE_NEXT);
            if (switches && !m_weapon.m_sounds.FindSoundItem("sndSwitchMode",false))
                PlayHandling(SoundFireMode,Point(h.world,m_profile.trigger_point ? *m_profile.trigger_point : GripLocal()));
            if (switches) vr::HandHaptic(HandOf(Role::Weapon),0.10f);
            return;
        }
        vr::HandHaptic(HandOf(Role::Weapon),0.10f);
    }
}

void CVrWeaponInteraction::InsertMagazine(CActor& actor, Handling& h)
{
    if (m_profile.detachable && m_mechanism.held>=0 && m_mechanism.inserted<0 && m_contact &&
        (h.held_valid || m_guide.closing))
    {
        // The hand puts the magazine in (VrMagazineContact.h): its feed
        // lips at the well's mouth, lined up within about 28 degrees, it
        // goes into the well with the hand, only as askew as the well
        // leaves room for, until the catch closes on it. Drawn back out of
        // the mouth, it is the hand's again.
        const vr::InsertPath& path=m_contact->path;
        const vr::InsertZone zone;
        const vr::Frame held=ToFrame(Fmatrix().mul_43(Fmatrix().invert(h.world),h.held_root));
        if (!m_guide.active && vr::InsertCheck(path,held,zone)==vr::InsertTaken &&
            RuleAllows(m_profile.rules.magazine,"inserting the magazine"))
        {
            float lateral=0.f;
            const float at=path.Project(held.Apply(path.lead),lateral);
            m_guide.Take(held,path,zone,at);
            m_inserting=true;
            m_slide_tick=0.f;
            vr::HandHaptic(HandOf(Role::Support),0.08f);
        }
        if (m_guide.Drawn())
        {
            const vr::GuideEvent event=vr::StepGuide(m_guide,path,zone,held,Device.fTimeDelta);
            // Friction as it slides: a faint tick every 12 mm.
            const float depth=m_guide.In(path)*path.mouth*path.length;
            if (m_guide.active && _abs(depth-m_slide_tick)>=0.012f)
            { m_slide_tick=depth; vr::HandHaptic(HandOf(Role::Support),0.04f); }
            if (event==vr::GuideSeated) SeatMagazine(h.mag_base);
            else if (event==vr::GuideLeft) { m_inserting=false; vr::HandHaptic(HandOf(Role::Support),0.06f); }
        }
    }
    if (m_mechanism.held>=0 && h.support_valid && !h.mag_hold && (m_mag_trigger || m_grip[0]))
    {
        // Let go nearly home, the catch closes on the magazine; short of
        // that it slides back out of the well and falls (or is stowed at
        // the hip).
        if (m_guide.closing) {}
        else if (m_contact && vr::OnRelease(m_guide,m_contact->path)==vr::ReleaseSeats)
            m_guide.closing=true;
        else if (SlideOut(h.world)) {}
        else
        {
            // At the pouch (lit whether or not it has ammunition left) or
            // over the shoulder, its rounds go back into the inventory's
            // boxes and the pouch fills another next time. Kept as the
            // weapon's spare, they left with the weapon when it was dropped.
            // Elsewhere it falls, as the ring tells (VrHandStoreRing).
            if (VrStoreTarget(actor,h.support_hand.c,true)!=VrStoreNone)
            {
                const int index=m_mechanism.held;
                ReturnCartridges(m_mechanism.magazines[index]);
                Note("magazine put away (%u rounds back in the inventory)",unsigned(m_mechanism.magazines[index].size()));
                m_mechanism.magazines[index].clear();
                m_mechanism.DiscardHeld();
                m_pouch_preview=false;
                vr::HandHaptic(HandOf(Role::Support),0.22f);
            }
            // Still guided here, so it falls from where it was drawn.
            else DropMagazine(Role::Support);
            m_guide=vr::MagazineGuide(); m_inserting=false;
        }
    }
}
void CVrWeaponInteraction::ResolveDrawHand(CActor& actor)
{
    // A draw: the active item now, not at the last update. Noted before any
    // early return (a menu, the input gate, the generic path), which skipped
    // the hand's choice: a weapon drawn without a hand kept the hand that
    // last held it.
    const bool in_hand=actor.inventory().ActiveItem()==&m_weapon;
    if (in_hand && !m_in_hand)
    {
        // Its holster follows the hand that holds it now; put away, it
        // stays where it was put (m_holster_shoulder, set again then).
        m_holster_shoulder=-1;
        // Drawn by a key, the wheel, the inventory or a script, not taken
        // by a hand: the dominant hand.
        // Not into a hand holding something else (a detector, a pocket
        // item) while the other is free: the detector moved to the other
        // hand, and its controls stayed with the weapon hand.
        if (!m_hand_claimed)
        {
            // The dominant hand if free, else the other; with both busy, one
            // holding something with a place puts it back; else the
            // dominant hand's item falls.
            const Side dominant=vr::SideFromIndex(vr::DominantHand());
            vr::HandOccupancy::Placement place;
            if (VrHands(actor).PlaceDrawn(dominant,true,place))
            {
                VrHandsClearForDraw(actor,place);
                m_hand=place.side;
            }
            else m_hand=dominant;
            m_carried=false;
            if (!IsSlotItem()) VrHandsClaim(actor,vr::Index(m_hand),vr::Holding::Weapon,m_weapon.ID());
        }
        if (vr::ContactDebug()>0)
            Msg("* [VR hands] %s: drawn %s, into the %s hand",m_weapon.cNameSect().c_str(),
                m_hand_claimed ? "by the hand that took it" : "without a hand",m_hand==Side::Right ? "right" : "left");
    }
    m_in_hand=in_hand;
    if (!in_hand) m_holstered=true;
}
void CVrWeaponInteraction::Interact(CActor& actor)
{
    ResolveDrawHand(actor);
    PollContact();
    // Between frames of handling: the switch normalizes the mechanism and
    // swaps the weapon's magazine with the launcher's.
    if (m_launcher_toggle)
    {
        m_launcher_toggle=false;
        if (m_weapon.IsGrenadeLauncherAttached() && m_weapon.GetState()==CWeapon::eIdle && !m_weapon.IsPending())
        {
            if (actor.is_safemode()) actor.set_safemode(false);
            m_weapon.ToggleGrenadeLauncher();
            vr::HandHaptic(HandOf(Role::Support),0.2f);
        }
    }
    // A derived profile decides the mechanism (break-action or tube loading)
    // that VrPhysicalMechanismAvailable reports: measure the model as soon as
    // the weapon is the player's.
    if (m_supported && m_profile.automatic && g_vr_owns_present && m_weapon.H_Parent()==&actor)
        EnsureVisual();
    if (!m_supported || !m_weapon.VrPhysicalMechanismAvailable())
    {
        InteractGeneric(actor);
        return;
    }
    if (!Mode()) { Normalize(); m_restore_empty_chamber=false; return; }
    // Derived profiles need the HUD model's measurements before handling.
    if (m_profile.automatic && !EnsureVisual()) return;
    // The weapon in the hand; holstered ones are sampled ahead, one a
    // second (Prepare, UpdateVrWeapons).
    if (actor.inventory().ActiveItem()==&m_weapon)
    {
        RefreshAuthoredHands();
        // Then, once it is idle in the hand, the game's own hold replaces it.
        CaptureLiveHands();
        ChooseSight();
        RequestScopeView();
    }
    ApplyMechanismLimits();
    // The launcher selected: the weapon's rounds are its grenades. The
    // rifle's mechanism was normalized at the switch and is set up again on
    // the way back; meanwhile it is drawn as it was left (its magazine in
    // or out, its action open or shut). A grenade in the hand at a switch
    // goes back to the pouch.
    // The launcher worked by its own grip: the rifle stays selected. One
    // selected before (a save, the desktop) is put back once at rest.
    if (LauncherMode() && m_profile.launcher_load && m_weapon.IsGrenadeLauncherAttached() && WeaponReady())
    {
        m_weapon.ToggleGrenadeLauncher();
        Note("launcher deselected: it is worked by its own grip");
    }
    const bool launcher=LauncherMode();
    if (launcher!=m_launcher_was)
    {
        m_launcher_was=launcher;
        m_shell_held=false;
    }
    if (launcher)
    {
        m_mechanism.inserted=m_restore_empty_well ? -1 : 0;
        m_mechanism.slide=m_restore_locked ? m_mechanism.travel_limit : 0.f;
    }
    const bool fresh=!launcher && !m_mechanism.initialized;
    if (!launcher) m_mechanism.Initialize(m_weapon.m_magazine);
    // Taken up loaded, an open bolt is on its sear (as a closed one has a
    // round chambered).
    if (!launcher && m_profile.open_bolt) m_open.Initialize(!m_weapon.m_magazine.empty());
    if (fresh)
    {
        // Its magazine was out when it was last normalized (a drop, a hand
        // change, a save): still out, unless a native reload is filling it.
        const bool reloading=m_weapon.GetState()==CWeapon::eReload || m_weapon.GetNextState()==CWeapon::eReload;
        if (m_restore_empty_well && !reloading && m_weapon.m_magazine.size()<=1)
        {
            m_mechanism.inserted=-1;
            m_mechanism.locked=m_restore_locked && m_weapon.m_magazine.empty();
            m_mechanism.slide=m_mechanism.locked ? m_mechanism.travel_limit : 0.f;
            m_basic_reload_rounds=unsigned(m_weapon.m_magazine.size());
        }
        m_restore_empty_well=m_restore_locked=false;
    }
    if (!m_parts_ready) ResetParts();
    // A box taken out or a new one put in leaves no belt on the tray.
    if (m_profile.belt.used && m_mechanism.inserted!=m_parts_inserted)
    {
        m_parts_inserted=m_mechanism.inserted;
        m_belt.seated=false;
        m_belt.hand=-1;
    }
    // A full bolt or slide cycle fits inside the weapon's shortest shot
    // interval: a burst's or cycle-down's rpm_mode_2 too (an AN-94's pair
    // at 1800 rpm waited on a 70 ms cycle, half its rate).
    float interval=m_weapon.fOneShotTime;
    if (auto* magazined=m_weapon.cast_weapon_magazined(); magazined && m_weapon.fModeShotTime>0.f)
    {
        bool burst=m_weapon.bCycleDown;
        for (s8 mode:magazined->m_aFireModes) burst=burst || mode>=2;
        if (burst) interval=std::min(interval,m_weapon.fModeShotTime);
    }
    m_mechanism.cycle_time=clampr(interval*0.7f,0.02f,0.09f);
    // Firing the chambered round after a proxy drop lowers the baseline, so
    // any later native reload is recognised as a new inserted magazine.
    m_basic_reload_rounds=std::min(m_basic_reload_rounds,unsigned(m_weapon.m_magazine.size()));
    if (m_basic_magazine && m_mechanism.inserted<0 &&
        m_weapon.m_magazine.size()>m_basic_reload_rounds)
    {
        // Native reload replenished ammunition after a proxy magazine drop.
        // Treat this as a new inserted magazine for the next B release.
        m_mechanism.inserted=0;
    }
    if (m_restore_empty_chamber)
    {
        m_mechanism.chamber=false;
        m_restore_empty_chamber=false;
    }
    if (m_weapon.m_magazine.empty()) m_mechanism.chamber=false;
    else if (m_basic_magazine && m_mechanism.inserted>=0 && m_profile.cycle_travel<=0)
        m_mechanism.chamber=true;
    Fmatrix weapon_hand,support_hand,world;
    weapon_hand.identity(); support_hand.identity();
    const bool valid=VrControlsFree(actor) && vr::HandTransform(HandOf(Role::Weapon),false,weapon_hand);
    if (!valid)
    {
        SuspendHands(actor);
        m_fire_queued=0;
        return;
    }
    // A support hand carrying a magazine from the world (one this weapon
    // does not take) is not on the weapon.
    const bool support_valid=vr::HandTransform(HandOf(Role::Support),false,support_hand) && !VrFloorMagazineHand(HandOf(Role::Support));
    const bool hand_valid[2]={support_valid,true};
    const Fmatrix hand_pose[2]={support_hand,weapon_hand};
    const unsigned epoch=vr::GameplayInputEpoch();
    // Velocities from the hands' poses in the body's frame: a snap turn or
    // walking moves the hands in the world, not the player's real hands.
    Fmatrix body;
    const bool body_valid=vr::BodyTransform(body);
    const Fvector carried=VrCarriedVelocity(actor);
    for (int hand=0;hand<2;++hand)
    {
        m_hand_velocity[hand].set(0,0,0);
        m_hand_angular[hand].set(0,0,0);
        Fmatrix local;
        const bool local_valid=hand_valid[hand] && body_valid && vr::HandInBody(HandOf(vr::RoleFromIndex(hand)),false,local);
        if (local_valid && m_have_hand[hand] && m_hand_epoch==epoch && Device.fTimeDelta>0.001f)
        {
            VrHandMotion(m_previous_hand[hand],local,body,carried,Device.fTimeDelta,
                m_hand_velocity[hand],m_hand_angular[hand]);
            // A jump (tracking regained) is no motion.
            if (Fvector().sub(local.c,m_previous_hand[hand].c).square_magnitude()>=0.25f*0.25f)
                m_hand_velocity[hand]=carried;
            if (m_hand_angular[hand].square_magnitude()>400.f) m_hand_angular[hand].set(0,0,0);
        }
        if (local_valid) m_previous_hand[hand]=local;
        m_have_hand[hand]=local_valid;
    }
    m_hand_epoch=epoch;
    // The grips as UpdateVrWeapons read them this frame, by physical hand:
    // one hysteresis for the whole frame, so a squeeze the holsters and
    // pickup saw is the squeeze the weapon sees.
    const auto& pickup=actor.m_vr_pickup;
    const bool support_holds=VrHandsHoldItem(actor,HandOf(Role::Support));
    NoteSupportRefused(actor,support_holds && (pickup.grip_held[HandOf(Role::Support)] ||
        vr::TriggerPulled(vr::HandTrigger(HandOf(Role::Support)))));
    const bool grip[2]={support_valid && pickup.grip_held[HandOf(Role::Support)] && !support_holds,
        pickup.grip_held[HandOf(Role::Weapon)]};
    const bool active=actor.inventory().ActiveItem()==&m_weapon;
    const bool held=grip[1] && !m_carried;
    // Released as the finger lets the trigger forward, not only at rest:
    // quick taps on an automatic are separate pulls (vr::FireTrigger).
    const bool trigger=m_fire_trigger.Step(held ? vr::HandTrigger(HandOf(Role::Weapon)) : 0.f);
    m_trigger_value=held ? clampr(vr::HandTrigger(HandOf(Role::Weapon))/vr::pull_threshold,0.f,1.f) : 0.f;
    // The support trigger works the weapon (slide, magazine, parts, shells)
    // only from a hand holding nothing else: a flashlight's trigger switched
    // its light and worked a part with one pull, and a hand carrying an
    // object lost it when the weapon took the hand. Its edge is still kept
    // (support_pull), so letting the item go with the trigger held starts
    // nothing.
    // Pose loss or a floor-magazine hold must not turn a held trigger into
    // a new pull when that hand becomes available again.
    const bool support_pull=vr::TriggerPulled(vr::HandTrigger(HandOf(Role::Support)));
    const bool mag_trigger=support_valid && support_pull && !support_holds;
    const bool mag_hold=mag_trigger || grip[0];
    // B (the weapon hand's upper button) releases a locked action, changes
    // the fire mode and holds a slide back by hand. A (its lower button; X
    // on a left-held weapon) drops the magazine, releases a break-action's
    // lever and opens a cylinder. The support hand's lower button works a
    // release that hand reaches (support_mag_release), and otherwise opens
    // the inventory (vr::InventoryHand).
    const bool feed_button=vr::HandButton(HandOf(Role::Weapon));
    const bool action_button=vr::HandSecondaryButton(HandOf(Role::Weapon));
    const int support_index=HandOf(Role::Support);
    const bool support_button=support_valid && vr::HandButton(support_index) && !VrHeadGesture(support_index);
    // This frame's controls, kept for the next frame's edges (m_trigger,
    // m_grip, ...): written once, when the update leaves by any path. A path
    // that passes the weapon between hands changes `next` before it leaves.
    Edges next{trigger,{grip[0],grip[1]},action_button,feed_button,support_pull,support_button};
    // The support hand out of tracking with a magazine in it: its last grip
    // and trigger stand, so a hand found open again lets go of the magazine
    // (InsertMagazine's release). Read as released meanwhile, the release
    // edge was lost and the magazine stayed in the open hand.
    if (!support_valid && (m_mechanism.held>=0 || m_mag_grip.held)) { next.grip[0]=m_grip[0]; next.mag_trigger=m_mag_trigger; }
    CommitEdges commit{*this,next};
    if (!active) ResetHold();
    // Taken by a hand (a holster, the floor, its trigger included): it can
    // go back to the holster or be let go without a grip first, from this
    // frame's release check on.
    else if (m_hand_claimed) m_holster.gripped=true;
    const auto handover=active ? HandOverOnRelease(actor,next) : HandOverResult::None;
    if (handover==HandOverResult::Done) m_weapon.FireEnd();
    if (handover!=HandOverResult::None) return;
    if (active && (StepRelease(actor,grip[1]) || m_release_pending)) return;
    if (!m_input.Step(epoch,true,trigger || action_button || feed_button))
    {
        m_weapon.FireEnd();
        return;
    }
    if (!active)
    {
        m_weapon.FireEnd(); m_holstered=true;
        // Drawing is arbitrated once per actor in UpdateVrWeapons. A held
        // grip passing another holster must never switch slot weapons.
        // Activate() only queues the slot: the claim lasts while it is queued.
        if (actor.inventory().GetNextActiveSlot()!=m_weapon.CurrSlot()) m_hand_claimed=false;
    }
    else
    {
        // (Drawn without a hand: the dominant hand, chosen at the top.)
        m_holstered=false;
        m_hand_claimed=false;
        const bool ready=WeaponReady();
        // Take a spare only on a fresh pull at the pouch. Moving into reach
        // with the trigger held (including focus recovery) takes nothing.
        if (!launcher && !m_shell_held && m_profile.detachable && m_mechanism.held<0 && m_ejecting<0 && support_valid &&
            vr::PouchGrabPressed(mag_trigger,m_mag_trigger) && PouchHasAmmo() &&
            Near(support_hand.c,VrPouchPoint(actor),vr_pouch_reach) && !VrHandsHoldItem(actor,HandOf(Role::Support)))
        {
            int index=m_mechanism.next_pouch;
            if (index==m_mechanism.inserted) index=1-index;
            if (index!=m_mechanism.inserted)
            {
                m_mechanism.next_pouch=index;
                // A fresh magazine is held as drawn, not where an earlier one
                // was taken out of the weapon (stowed by a menu, for one).
                if (m_mechanism.Draw())
                {
                    m_pouch_preview=true; m_mag_grabbed=false; m_mag_from_pouch=true;
                    vr::HandHaptic(HandOf(Role::Support),0.15f);
                }
            }
        }
        // Hands work the weapon whatever it is doing (a shot or its
        // animation included); only drawing, holstering and the native
        // reload or switch keep them off. A press then is never lost.
        const u32 state=m_weapon.GetState();
        const bool handling=state!=CHUDState::eShowing && state!=CHUDState::eHiding &&
            state!=CHUDState::eHidden && state!=CWeapon::eReload && state!=CWeapon::eSwitch;
        if (handling && Transform(world))
        {
            Handling h;
            h.world=world; h.support_hand=support_hand; h.weapon_hand=weapon_hand; h.support_valid=support_valid;
            h.grip[0]=grip[0]; h.grip[1]=grip[1];
            h.mag_trigger=mag_trigger; h.mag_hold=mag_hold;
            h.action_button=action_button; h.feed_button=feed_button; h.support_button=support_button;
            Fmatrix inverse; inverse.invert(world);
            h.local.set(0,0,0);
            if (support_valid) inverse.transform_tiny(h.local,support_hand.c);
            // A magazine back in the weapon or the pouch is no longer held
            // where the hand closed on it.
            if (m_mechanism.held<0) m_mag_grabbed=m_mag_from_world=m_mag_from_pouch=false;
            if (m_mechanism.held<0) { m_guide=vr::MagazineGuide(); m_inserting=false; }
            h.held_root=support_hand;
            h.held_valid=support_valid && MagazineHandPose(HandOf(Role::Support),h.held_root);
            if (support_valid && !m_racking) m_cycle_grab_at=NearestCycleGrab(h.local);
            h.cycle_point=Point(world,CycleGrabLocal());
            h.cycle_point.mad(world.k,-CycleGrabTravel());
            h.mag_base=Point(world,m_profile.mag_base);
            // A support hand on a part (the cover) or the belt does nothing else.
            // Parts are taken with the trigger, as every other handling is.
            // The slide or charging handle, when a pull there would rack it
            // (as ChooseSupport offers it): nearer than a part, it wins.
            const bool rackable=!launcher && support_valid && m_mechanism.held<0 && m_profile.cycle_travel>0 && !m_racking;
            const float rack_distance=rackable && support_hand.c.distance_to(h.cycle_point)<=m_profile.grab_radius ?
                support_hand.c.distance_to(h.cycle_point) : FLT_MAX;
            // A hand holding the launcher works it alone: its trigger is the launcher's.
            h.on_part=UpdateParts(world,support_valid,support_hand,mag_trigger && !m_launcher_held,
                mag_trigger && !m_mag_trigger && !m_launcher_held,rack_distance);
            if (support_valid && grip[0] && !m_grip[0] && m_carried &&
                Near(support_hand.c,Point(world,GripLocal()),0.12f))
            {
                TakeBack(next);
                return;
            }
            h.has_release=m_mechanics.has_bolt_catch || m_mechanics.has_slide_stop ||
                m_mechanics.has_bolt_release || m_mechanics.has_slide_release;
            // What a pull of the support trigger works (vr::ChooseSupportAction):
            // the part the hand is nearest, of those it can work now and
            // within reach of. Only that one is worked, each at its own place
            // below; a part's rule refusing it does not hand the pull to
            // another. A part or the belt the hand took (on_part) has it first.
            UpdateLauncherGrip(actor,h);
            h.support_action=ChooseSupport(actor,h);
            if (launcher)
            {
                // Launcher mode: the support hand steadies the weapon, opens
                // the launcher's barrel (UpdateParts above) and loads it; the
                // rifle's magazine and action wait for the switch back.
                UpdateSupport(actor,h);
                if (h.support_action==vr::SupportAction::SelectLauncher) m_launcher_toggle=true;
                else if (h.support_action==vr::SupportAction::ToggleLaser) ToggleLaser();
                else if (h.support_action==vr::SupportAction::SwitchSight) SwitchSightMode();
                else if (h.support_action==vr::SupportAction::ZoomScope) StartZoomRing(h);
                InteractLauncher(actor,h);
                TurnZoomRing(h);
                if (trigger && !m_trigger && (ready || state==CWeapon::eFire)) PullTrigger();
            }
            else
            {
            // Then each step in turn, in this order: a rack started this
            // frame keeps the support grip from closing, a magazine taken
            // out is inserted from where the hand holds it.
            StartRack(h);
            UpdateSupport(actor,h);
            FireLauncher(h,trigger);
            MoveRack(h);
            WorkLeverByHand(h);
            WorkMagazine(h);
            if (ShellLoading())
                InteractShells(actor,world,support_valid,support_hand,mag_hold,grip[0],mag_trigger,feed_button);
            // A single-shot rocket launcher (an RPG-7): a rocket into its mouth.
            else if (LauncherLoading() || Underbarrel()) InteractLauncher(actor,h);
            // A revolver's cylinder: the latch, opening, rounds, ejector.
            if (m_profile.cylinder) InteractCylinder(actor,h);
            WorkActionControls(actor,h);
            TurnZoomRing(h);
            InsertMagazine(actor,h);
            if (!m_racking && trigger && !m_trigger && (ready || state==CWeapon::eFire)) PullTrigger();
            }
        }
        // A pull while the last shot is still in its fire state (a full shot
        // animation, the end of a burst) fires as on the desktop; the
        // readiness gate above would otherwise swallow quick taps.
        else if (!m_racking && trigger && !m_trigger && m_weapon.GetState()==CWeapon::eFire)
            PullTrigger();
        // A pull that arrived while the bolt was still cycling: fire now that
        // it is in battery, a single shot if the trigger is already released.
        if (m_fire_queued && !m_mechanism.cycling)
        {
            if (Device.dwTimeGlobal-m_fire_queued<=250 && !m_racking)
            {
                m_weapon.FireStart();
                if (!trigger) m_weapon.FireEnd();
            }
            m_fire_queued=0;
        }
        // Released every frame, not only when idle: an automatic weapon is in
        // its fire state while shooting, which the readiness gate excludes.
        if (!trigger && m_trigger) m_weapon.FireEnd();
    }
    m_weapon.iAmmoElapsed=int(m_weapon.m_magazine.size());
}

void CVrWeaponInteraction::RenderPouch(CActor& actor)
{
    if (!g_vr_owns_present || !vr::GameplayActive() || m_weapon.m_ammoTypes.empty() || !PouchHasAmmo()) return;
    // The pouch shows the ammunition the support hand will draw for this
    // weapon (SwapPouchAmmo changes it).
    const shared_str& ammo=m_weapon.m_ammoTypes[PouchAmmo()];
    if (m_pouch_section!=ammo)
    {
        ReleaseModel(m_pouch_visual);
        m_pouch_section=ammo;
        if (pSettings->line_exist(ammo,"visual"))
            m_pouch_visual=::Render->model_Create(pSettings->r_string(ammo,"visual"));
    }
    if (!m_pouch_visual) return;
    Fmatrix pose=VrTorsoFrame(actor);
    Fmatrix pelvis;
    if (vr::BodyVisible() && actor.m_legs_controller.vr_body_anchor(pelvis))
    {
        pose.k=pelvis.k; pose.k.y=0.f; pose.k.normalize_safe();
        pose.j.set(0.f,1.f,0.f);
        pose.i.crossproduct(pose.j,pose.k).normalize_safe();
    }
    pose.c=VrPouchPoint(actor);
    // Ammo models have authored origins and sizes, not a common pouch
    // centre. Keep their box centred on the actual grab point and bounded
    // to a belt-sized proxy instead of hiding under the quick-use pockets.
    if (IKinematics* skeleton=m_pouch_visual->dcast_PKinematics()) skeleton->CalculateBones(FALSE);
    Fvector size; m_pouch_visual->getVisData().box.getsize(size);
    const float longest=_max(size.x,_max(size.y,size.z));
    const float scale=longest>0.12f ? 0.12f/longest : 1.f;
    pose.i.mul(scale); pose.j.mul(scale); pose.k.mul(scale);
    Fvector centre; m_pouch_visual->getVisData().box.getcenter(centre);
    const Fvector target=pose.c;
    vr::CenterBodyModel(pose,centre,target);
    ::Render->set_Transform(&pose);
    ::Render->add_Visual(m_pouch_visual);
}

namespace vrwi
{
// A free entry, otherwise the one that has waited longest.
CActor::VrPickupState::VrThrown& VrThrownEntry(CActor::VrPickupState& pickup)
{
    auto* oldest=&pickup.thrown[0];
    for (auto& entry:pickup.thrown)
    {
        if (entry.id==u16(-1)) return entry;
        if (int(entry.expires-oldest->expires)<0) oldest=&entry;
    }
    return *oldest;
}
}

void VrReleaseHeldWeapon(CActor& actor, CWeapon& weapon, int holster_choice, bool settled)
{
    const int side=weapon.VrWeaponHand();
    Fmatrix hand;
    Fvector holster;
    float range=0.f;
    const bool at_holster=holster_choice>=0 ? holster_choice==1 :
        vr::HandTransform(side,false,hand) && weapon.VrHolsterPoint(actor,holster,range) &&
        VrHolsterDistance(actor,holster,hand.c)<=range;
    // A knife taken from the belt goes back there when let go. Binoculars
    // are dropped away from the chest, as a gun is (VrHandItemsUpdate).
    const bool belt=weapon.CurrSlot()==KNIFE_SLOT;
    if (at_holster || belt || weapon.IsQuestItem())
    {
        // At rest it is put away at once; mid-animation through its own hide,
        // which leaves no shot or pump state behind (its hide is not waited
        // on in VR: UpdateVrWeapons).
        actor.inventory().Activate(NO_ACTIVE_SLOT,settled);
        vr::HandHaptic(side,0.15f);
        return;
    }
    // Opened away from the holster: the weapon leaves the hand as a world
    // object from its tracked pose and keeps the hand's motion. Detached
    // magazines are normalised first, as for any drop; its measured model
    // stays (it is drawn in the hand until the drop lands, and picked up again).
    weapon.VrLeaveInventory();
    auto& pickup=actor.m_vr_pickup;
    auto& thrown=VrThrownEntry(pickup);
    thrown.id=weapon.ID();
    thrown.velocity=pickup.hand_velocity[side];
    thrown.angular=pickup.hand_angular[side];
    thrown.expires=Device.dwTimeGlobal+1500;
    // Binoculars (no VR profile) are drawn at the hand, not at their own
    // transform: they leave from where they were seen.
    thrown.place=!weapon.VrSupported() && VrKnifePose(actor,thrown.matrix);
    actor.g_PerformDrop();
    vr::HandHaptic(side,0.2f);
}

void VrThrowHandBolt(CActor& actor, CInventoryItem& slot_bolt, const Fmatrix& hand, const Fvector& velocity, int side)
{
    auto& pickup=actor.m_vr_pickup;
    // GAMMA's limited bolts (CBolt__State) are used up: one from the
    // backpack flies and the slot keeps its own. Unlimited: the slot's flies
    // and a new one is made for the backpack, to go in the slot.
    ::luabind::functor<bool> state;
    const bool limited=ai().script_engine().functor("_G.CBolt__State",state) && state(actor.ID());
    PIItem thrown=limited ? actor.inventory().Same(&slot_bolt,true) : nullptr;
    if (!thrown) thrown=&slot_bolt;
    if (!limited)
        Level().spawn_item(slot_bolt.object().cNameSect().c_str(),actor.Position(),
            actor.ai_location().level_vertex_id(),actor.ID());
    if (thrown==&slot_bolt) pickup.bolt_refill_until=Device.dwTimeGlobal+3000;
    NET_Packet P;
    actor.u_EventGen(P,GE_OWNERSHIP_REJECT,actor.ID());
    P.w_u16(thrown->object().ID());
    actor.u_EventSend(P);
    auto& entry=VrThrownEntry(pickup);
    entry.id=thrown->object().ID();
    entry.velocity=velocity;
    entry.angular=pickup.hand_angular[side];
    entry.expires=Device.dwTimeGlobal+1500;
    entry.place=true;
    entry.matrix=hand;
    if (vr::PhysicalHands()) VrNearSide(entry.matrix.c,0.05f);
    entry.limited=limited;
    vr::HandHaptic(side,0.25f);
}

void RenderVrPouch(CActor& actor)
{
    if (&actor!=Level().CurrentControlEntity() || !g_vr_owns_present) return;
    // Only while a weapon is in the hand.
    if (auto* weapon=smart_cast<CWeapon*>(actor.inventory().ActiveItem())) weapon->VrRenderPouch(actor);
}

void PrepareVrWeaponSave(CActor& actor)
{
    if (!IsGameTypeSingle()) return;
    for (auto* item: actor.inventory().m_all)
        if (auto* weapon=smart_cast<CWeapon*>(item)) weapon->VrPrepareSnapshot();
}

// The active item is on its way out (being put away, or another item is
// coming in): no hand holds it any more.

bool CVrWeaponInteraction::IsSlotItem() const
{
    // A knife or binoculars without a VR profile is held by the grip as a
    // slot item (VrHandItemsUpdate), not as the weapon.
    auto& weapon=const_cast<CWeapon&>(m_weapon);
    return !Supported() && (smart_cast<CWeaponKnife*>(&weapon) || smart_cast<CWeaponBinoculars*>(&weapon));
}
void CVrWeaponInteraction::SetWeaponHand(int hand, bool claim)
{
    m_hand=vr::SideFromIndex(hand);
    m_carried=false;
    m_hand_claimed=claim;
    // Taken by a hand (holster, body slot, pickup): held from now on (spec
    // decision 3), before its draw ends.
    if (claim && g_actor && g_vr_owns_present && !IsSlotItem())
        VrHandsClaim(*g_actor,hand,vr::Holding::Weapon,m_weapon.ID());
}
void CVrWeaponInteraction::NoteSupportRefused(CActor& actor, bool refused)
{
    // Logged once per hold (spec decision 7).
    if (refused && !m_support_refused && vr::ContactDebug()>0)
        Msg("* [VR hands] %s: support work refused, the support hand holds %s",m_weapon.cNameSect().c_str(),
            vr::HoldingName(VrHands(actor).Kind(vr::SideFromIndex(HandOf(Role::Support)))));
    m_support_refused=refused;
}
