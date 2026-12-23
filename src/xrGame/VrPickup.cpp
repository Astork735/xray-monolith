// What a free VR hand takes on a squeeze: weapons, items and the pointer (UpdateVrPickup).
#include "stdafx.h"
#include "VrWeaponInteractionInternal.h"
#include "HudItem.h"
#include "WeaponAmmo.h"
#include "Bolt.h"
#include "Weapon.h"
#include "Actor.h"
#include "inventory.h"
#include "PhysicsShellHolder.h"
#include "VrHeldItemPose.h"
#include "VrBodySlots.h"
#include "Level.h"
#include "game_cl_base.h"
#include "../xrEngine/CameraBase.h"
#include "../xrEngine/Vr/vr_gameplay.h"
#include "../Include/xrRender/RenderVisual.h"
#include "../xrPhysics/PhysicsShell.h"
#include "../xrphysics/Extendedgeom.h"
#include "../xrPhysics/PHCollideValidator.h"
#include "Entity_alive.h"
#include "InventoryBox.h"
#include "holder_custom.h"
using namespace vrwi;

bool VrActiveItemLeaving(CActor& actor)
{
    PIItem active=actor.inventory().ActiveItem();
    if (!active) return false;
    if (actor.inventory().GetNextActiveSlot()!=actor.inventory().GetActiveSlot()) return true;
    const CHudItem* hud=active->cast_hud_item();
    return hud && (hud->IsHidden() || hud->GetState()==CHUDState::eHiding || hud->GetNextState()==CHUDState::eHiding);
}

bool VrWeaponComing(CActor& actor, const CObject* except)
{
    CInventory& inventory=actor.inventory();
    const u16 next=inventory.GetNextActiveSlot();
    if (next!=NO_ACTIVE_SLOT && next!=inventory.GetActiveSlot())
        if (PIItem item=inventory.ItemFromSlot(next); item && &item->object()!=except && item->cast_weapon() &&
            !VrHandsOnlyItem(item))
            return true;
    const auto& pickup=actor.m_vr_pickup;
    return pickup.wield_id!=u16(-1) && !pickup.wield_stow && (!except || pickup.wield_id!=except->ID());
}

vr::ActiveItem VrActiveItemState(CActor& actor, const CObject* self)
{
    // An animation-only item (VrHandsOnlyItem) is nothing in a hand.
    if (PIItem active=actor.inventory().ActiveItem(); active && !VrHandsOnlyItem(active))
        return &active->object()==self ? vr::ActiveItem::ThisWeapon :
            VrActiveItemLeaving(actor) ? vr::ActiveItem::OtherLeaving : vr::ActiveItem::OtherHeld;
    // Nothing out: one weapon is on its way to a hand at a time. A draw by
    // one hand while the other's was still queued replaced it, and the first
    // weapon kept that hand's claim.
    return VrWeaponComing(actor,self) ? vr::ActiveItem::OtherComing : vr::ActiveItem::None;
}

// Nothing of the static world between two points. Items, characters and the
// player's own weapon are no walls.
static bool VrClearLine(CActor& actor, const Fvector& from, const Fvector& to)
{
    Fvector dir; dir.sub(to,from);
    const float range=dir.magnitude();
    if (range<EPS_S) return true;
    dir.div(range);
    collide::rq_result hit;
    return !Level().ObjectSpace.RayPick(from,dir,range,collide::rqtStatic,hit,&actor);
}

// A hand within use range of the eyes (2 m: one reaching to the floor is
// about 1.7 m from them), not pushed through a wall from the head. Only the
// static world is a wall (an item or a character between is not).
bool VrHandReachable(CActor& actor, const Fvector& hand)
{
    // Asked twice a frame for the pointing hand (its pointer pick, then the
    // item it names): one ray per hand position per frame.
    static u32 frame=u32(-1);
    static Fvector at[2];
    static bool result[2];
    static int known=0;
    if (frame!=Device.dwFrame) { frame=Device.dwFrame; known=0; }
    for (int n=0;n<known;++n)
        if (at[n].x==hand.x && at[n].y==hand.y && at[n].z==hand.z) return result[n];
    const Fvector& eye=actor.cam_FirstEye()->vPosition;
    const bool reachable=eye.distance_to(hand)<=2.f && VrClearLine(actor,eye,hand);
    if (known<2) { at[known]=hand; result[known++]=reachable; }
    return reachable;
}

// A loose world item the given hand may take. Asked every frame for every
// candidate: CInventory::CanTakeItem adds nothing for the actor (it always
// may carry more) to CanTake and getDestroy, and scans the whole inventory.
bool VrTakeable(CPhysicsShellHolder* object)
{
    auto* item=object ? object->cast_inventory_item() : nullptr;
    return item && item->CanTake() && object->PPhysicsShell() && object->PPhysicsShell()->isActive() &&
        !object->H_Parent() && object->getVisible() && !object->getDestroy() && object->Visual();
}

namespace
{
// A carried item never pushes the player: its contacts with characters
// (the player's body and controller) are dropped while a hand holds it.
// Pushed by an item held against the chest, the body moved and the view
// shook with it.
void VrHeldItemContact(bool& do_colide, bool bo1, dContact& c, SGameMtl*, SGameMtl*)
{
    const dGeomID other=bo1 ? c.geom.g2 : c.geom.g1;
    dxGeomUserData* data=retrieveGeomUserData(other);
    IPhysicsShellHolder* owner=data ? data->ph_ref_object : nullptr;
    if (owner && (owner->IsActor() || owner->IsStalker())) do_colide=false;
}
// Also kept off the characters before any contact is made (the
// collision class bit the engine gives dead bodies): the filter above runs
// on a contact once made, and a material marked an actor obstacle turns that
// contact back on afterwards (CPHActorCharacter::InitContact). Only a bit
// set here is cleared again.
xr_vector<CPhysicsShell*> g_held_off_characters;
void HoldOffCharacters(CPhysicsShell* shell)
{
    shell->add_ObjectContactCallback(VrHeldItemContact);
    auto& bits=shell->collide_class_bits();
    if (bits.test(CPHCollideValidator::cbNCClassCharacter)) return;
    bits.set(CPHCollideValidator::cbNCClassCharacter,TRUE);
    g_held_off_characters.push_back(shell);
}
void LetCharactersCollide(CPhysicsShell* shell)
{
    shell->remove_ObjectContactCallback(VrHeldItemContact);
    const auto it=std::find(g_held_off_characters.begin(),g_held_off_characters.end(),shell);
    if (it==g_held_off_characters.end()) return;
    shell->collide_class_bits().set(CPHCollideValidator::cbNCClassCharacter,FALSE);
    g_held_off_characters.erase(it);
}
using HeldCollision=vr::HeldCollisionRegistry<CObject,CPhysicsShell>;
HeldCollision::Record ResolveHeldShell(u16 id)
{
    auto* object=id!=u16(-1) ? smart_cast<CPhysicsShellHolder*>(Level().Objects.net_Find(id)) : nullptr;
    return {id,object,object ? object->PPhysicsShell() : nullptr};
}

CPhysicsShellHolder* CarriedWorldItem(u16 id)
{
    auto* item=id!=u16(-1) ? smart_cast<CPhysicsShellHolder*>(Level().Objects.net_Find(id)) : nullptr;
    if (!item || item->getDestroy() || item->H_Parent()) return nullptr;
    CPhysicsShell* shell=item->PPhysicsShell();
    return shell && shell->isActive() ? item : nullptr;
}

Fvector CarryVelocity(const CActor::VrPickupState& state, int side)
{
    Fvector velocity=state.hand_velocity[side];
    if (velocity.square_magnitude()>16.f) velocity.normalize_safe().mul(4.f);
    return velocity;
}
// Let go in the air: the item leaves with the hand's spin, and with the
// speed its own centre had, which a turning wrist gives as much as the arm
// (a knife or a bottle flicked over). Woken, since a body moved by hand may
// have gone to sleep.
void LetFly(const CActor::VrPickupState& state, int side, CPhysicsShellHolder& item)
{
    CPhysicsShell* shell=item.PPhysicsShell();
    Fvector velocity=CarryVelocity(state,side), spin=state.hand_angular[side];
    if (spin.square_magnitude()>400.f) spin.normalize_safe().mul(20.f);
    Fmatrix hand;
    if (vr::HandTransform(side,false,hand))
    {
        Fvector centre,arm,turned; item.Center(centre);
        arm.sub(centre,hand.c);
        velocity.add(turned.crossproduct(spin,arm));
        if (velocity.square_magnitude()>36.f) velocity.normalize_safe().mul(6.f);
    }
    shell->Enable();
    shell->set_LinearVel(velocity);
    shell->set_AngularVel(spin);
}
// Puts the filter on what the hands hold now. An item let go keeps it for
// 1.5 s, so one released at the body falls through the player's collision
// cylinder instead of resting on it in mid-air.
void SyncHeldCollision(CActor& actor)
{
    auto& state=actor.m_vr_pickup;
    state.held_collisions.Update(Device.dwTimeGlobal,state.grabbed_id,ResolveHeldShell,
        [](CPhysicsShell* shell) { HoldOffCharacters(shell); },
        [](CPhysicsShell* shell) { LetCharactersCollide(shell); });
}
// The second of two hands on one item: the hand that took it later.
bool Secondary(const CActor::VrPickupState& state, int side)
{
    const int other=1-side;
    return state.grabbed_id[side]!=u16(-1) && state.grabbed_id[side]==state.grabbed_id[other] &&
        vr::SecondaryItemHand(state.grab_time[side],state.grab_time[other],side);
}

// One of two hands let go: the other keeps its own grip on the item (where
// it was drawn holding it), and hand and item ease together onto its
// controller over the settle time, instead of the hand jumping to the
// controller and closing on the item somewhere else.
struct Regrip
{
    u16 id=u16(-1);
    u32 start=0;
    Fmatrix from=Fidentity, grip=Fidentity;  // item in the controller's frame: at the release, and its grip
};
Regrip g_regrip[2];
float RegripSeconds() { return _max(vr::PlacementDefaults().settle_seconds,0.15f); }
bool Regripping(const CActor::VrPickupState& state, int side)
{
    const Regrip& r=g_regrip[side];
    return r.id!=u16(-1) && r.id==state.grabbed_id[side] && state.grabbed_id[1-side]!=r.id &&
        float(Device.dwTimeGlobal-r.start)<RegripSeconds()*1000.f;
}
// The item's offset from the controller part way through the ease.
void StepRegrip(CActor::VrPickupState& state, int side)
{
    const Regrip& r=g_regrip[side];
    const float t=clampr(float(Device.dwTimeGlobal-r.start)/(RegripSeconds()*1000.f),0.f,1.f);
    state.grab_offset[side]=BlendPose(r.from,r.grip,vr::SmoothStep(t));
}

bool HeldPose(CActor& actor, int side, Fmatrix& target)
{
    const auto& state=actor.m_vr_pickup;
    Fmatrix hand,other;
    if (!vr::HandTransform(side,false,hand)) return false;
    vr::Frame other_frame,other_offset;
    const bool shared=state.grabbed_id[side]==state.grabbed_id[1-side] && vr::HandTransform(1-side,false,other);
    if (shared) { other_frame=ToFrame(other); other_offset=ToFrame(state.grab_offset[1-side]); }
    target=ToMatrix(vr::HeldItemPose(ToFrame(hand),ToFrame(state.grab_offset[side]),
        shared ? &other_frame : nullptr,shared ? &other_offset : nullptr));
    if (vr::PhysicalHands()) VrNearSide(target.c,0.05f);
    return true;
}
}

void ReleaseVrPickup(CActor& actor)
{
    auto& state=actor.m_vr_pickup;
    // Transforming a stationary held body does not wake it. A fallback
    // release must let it fall, just as opening the grip does.
    for (int side=0;side<2;++side)
    {
        if (state.grabbed_id[side]==u16(-1) || Secondary(state,side)) continue;
        auto* object=CarriedWorldItem(state.grabbed_id[side]);
        if (!object) continue;
        LetFly(state,side,*object);
    }
    state.held_collisions.Clear(ResolveHeldShell,
        [](CPhysicsShell* shell) { LetCharactersCollide(shell); });
    for (int side=0;side<2;++side)
    {
        state.grabbed_id[side]=u16(-1);
        state.grab_placed[side]=state.grab_pointed[side]=state.pickup_armed[side]=false;
    }
    VrHandsLetGoOf(actor,vr::Holding::Item);
}

void ForgetVrPickupObject(CActor& actor, CObject* object)
{
    if (!object) return;
    auto& state=actor.m_vr_pickup;
    auto* holder=smart_cast<CPhysicsShellHolder*>(object);
    state.held_collisions.ForgetObject(object,holder ? holder->PPhysicsShell() : nullptr,
        [](CPhysicsShell* shell) { LetCharactersCollide(shell); });
    for (int side=0;side<2;++side)
        if (state.grabbed_id[side]!=u16(-1) && state.grabbed_id[side]==object->ID())
        {
            state.grabbed_id[side]=u16(-1);
            state.grab_placed[side]=state.pickup_armed[side]=false;
            VrHandsLetGo(actor,side,vr::Holding::Item);
        }
}

void VrDropGrabbed(CActor& actor, int side)
{
    if (side<0 || side>1) return;
    auto& state=actor.m_vr_pickup;
    auto* grabbed=CarriedWorldItem(state.grabbed_id[side]);
    // Unless the other hand holds it too, woken it falls with the hand's motion.
    if (grabbed && state.grabbed_id[1-side]!=state.grabbed_id[side]) LetFly(state,side,*grabbed);
    state.grabbed_id[side]=u16(-1);
    state.pickup_armed[side]=false;
    VrHandsLetGo(actor,side,vr::Holding::Item);
}

void ReleaseVrPickupShell(CPhysicsShellHolder& object)
{
    // Also runs for script-driven shell recreation without object removal.
    // No Actor() assertion: loading, teardown and multiplayer may have none.
    if (g_actor) ForgetVrPickupObject(*g_actor,&object);
}

void VrSnapHeldItems(CActor& actor)
{
    if (!g_vr_owns_present) return;
    auto& state=actor.m_vr_pickup;
    for (int side=0;side<2;++side)
    {
        if (state.grabbed_id[side]==u16(-1) || Secondary(state,side)) continue;
        auto* held=CarriedWorldItem(state.grabbed_id[side]);
        Fmatrix target;
        if (!held || !HeldPose(actor,side,target)) continue;
        held->PPhysicsShell()->SetGlTransformDynamic(target);
        held->XFORM()=target;
        held->spatial_move();
    }
    SyncHeldCollision(actor);
}

bool VrTwoHandedHold(CActor& actor, int side, Fmatrix& hand)
{
    // Both hands on one item are drawn where they hold it, and so is the
    // one left holding it while it eases onto its controller (Regrip).
    const auto& state=actor.m_vr_pickup;
    if (side<0 || side>1 || state.grabbed_id[side]==u16(-1)) return false;
    const bool regripping=Regripping(state,side);
    if (state.grabbed_id[side]!=state.grabbed_id[1-side] && !regripping) return false;
    auto* item=smart_cast<CPhysicsShellHolder*>(Level().Objects.net_Find(state.grabbed_id[side]));
    if (!item) return false;
    hand.mul_43(item->XFORM(),Fmatrix().invert(regripping ? g_regrip[side].grip : state.grab_offset[side]));
    return true;
}

// How far a point (in the box's frame) is outside the box; 0 inside.
float BoxDistance(const Fvector& local, const Fbox& box)
{
    Fvector inside; inside.set(clampr(local.x,box.min.x,box.max.x),
        clampr(local.y,box.min.y,box.max.y),clampr(local.z,box.min.z,box.max.z));
    return inside.distance_to(local);
}

bool VrUsableTarget(CObject* object)
{
    if (!object || smart_cast<CInventoryItem*>(object)) return false;
    auto* game_object=smart_cast<CGameObject*>(object);
    return smart_cast<CEntityAlive*>(object) || smart_cast<CInventoryBox*>(object) ||
        smart_cast<CHolderCustom*>(object) || (game_object && game_object->tip_text());
}

float VrItemReach()
{
    const float names=vr::LabelRange();
    return names>0.f ? names : vr::pointer_range;
}
bool VrItemInReach(CActor& actor, const Fvector& position)
{
    Fvector head;
    if (!vr::HeadPosition(head)) head=actor.cam_FirstEye()->vPosition;
    return vr::ItemInReach(Pick(head),Pick(position),VrItemReach());
}

// What a free hand takes on a squeeze, and what its pointer names:
// - the item the hand is on: within 12 cm of its box (the controller sits a
//   hand's width from what the fingers close on), seen from the eyes or the
//   hand, so a hand dipped into the ground still takes what lies on it;
// - else, unless `near_only`, what its pointer rests on (VrPointerPick, the
//   desktop pick through foliage and grates);
// - else the item nearest its pointer ray within 2 m and 4 degrees (wider by
//   the item's size), in clear line from the hand.
// `touching` tells the first case. `why` is a reason when nothing is found.
// `pointer_missed`: the caller's own VrPointerPick this frame found nothing
// takeable, so the second case is not tried again.
namespace
{
CPhysicsShellHolder* ResolveGrabTarget(CActor& actor, int side, bool near_only, bool& touching, const char*& why,
    bool pointer_missed, const Fmatrix* hand_pose, const Fmatrix* aim_pose, float* range, bool& posed);
// Each hand's grab target this frame, resolved once (touch, then the
// pointer's ray, then its cone) and given to both the item's name and the
// squeeze. Resolved apart, the name followed the ray while the squeeze took
// an item the hand touched beside it.
struct ResolvedGrab
{
    u32 frame=u32(-1);
    bool near_only=false, touching=false;
    u16 id=u16(-1);
    float range=0.f;
    const char* why="";
};
ResolvedGrab g_resolved_grab[2];
}

CPhysicsShellHolder* VrGrabTarget(CActor& actor, int side, bool near_only, bool& touching, const char*& why,
    bool pointer_missed, const Fmatrix* hand_pose, const Fmatrix* aim_pose, float* range)
{
    // The fallback search (pointer_missed) is a different question: never
    // cached, never answered from the cache.
    ResolvedGrab* cache=!pointer_missed && side>=0 && side<2 ? &g_resolved_grab[side] : nullptr;
    if (cache && cache->frame==Device.dwFrame && cache->near_only==near_only)
    {
        CObject* object=cache->id!=u16(-1) ? Level().Objects.net_Find(cache->id) : nullptr;
        auto* item=smart_cast<CPhysicsShellHolder*>(object);
        if (cache->id==u16(-1) || VrTakeable(item))
        {
            touching=item && cache->touching; why=cache->why;
            if (range) *range=item ? cache->range : 0.f;
            return item;
        }
    }
    bool posed=false;
    float found_range=0.f;
    CPhysicsShellHolder* item=ResolveGrabTarget(actor,side,near_only,touching,why,pointer_missed,hand_pose,aim_pose,
        &found_range,posed);
    if (range) *range=found_range;
    // Only an answer from tracked poses is kept: one refused for a missing
    // pose would refuse the squeeze that has its own.
    if (cache && posed)
    {
        cache->frame=Device.dwFrame; cache->near_only=near_only;
        cache->id=item ? item->ID() : u16(-1);
        cache->touching=touching; cache->range=found_range; cache->why=why;
    }
    return item;
}

namespace
{
CPhysicsShellHolder* ResolveGrabTarget(CActor& actor, int side, bool near_only, bool& touching, const char*& why,
    bool pointer_missed, const Fmatrix* hand_pose, const Fmatrix* aim_pose, float* range, bool& posed)
{
    touching=false; why=""; posed=false;
    if (range) *range=0.f;
    Fmatrix hand, aim;
    if (hand_pose) hand=*hand_pose;
    else if (!vr::HandTransform(side,false,hand))
    { why=vr::GameplayActive() ? "no grip pose for the hand" : "gameplay input inactive"; return nullptr; }
    if (aim_pose) aim=*aim_pose;
    else if (!vr::HandTransform(side,true,aim))
    { why=vr::GameplayActive() ? "no aim pose for the hand" : "gameplay input inactive"; return nullptr; }
    posed=true;
    const Fvector eye=actor.cam_FirstEye()->vPosition;
    // Kept between calls (game thread only): this runs every frame.
    static xr_vector<ISpatial*> nearby;
    nearby.clear();
    g_SpatialSpace->q_sphere(nearby,0,STYPE_COLLIDEABLE,hand.c,0.5f);
    CPhysicsShellHolder* best_object=nullptr;
    float best=0.12f;
    for (ISpatial* spatial:nearby)
    {
        auto* candidate=smart_cast<CPhysicsShellHolder*>(spatial->dcast_CObject());
        if (!VrTakeable(candidate)) continue;
        Fmatrix to_item; to_item.invert(candidate->XFORM());
        Fvector local; to_item.transform_tiny(local,hand.c);
        const float distance=BoxDistance(local,candidate->Visual()->getVisData().box);
        if (distance>=best) continue;
        Fvector centre; candidate->Center(centre);
        if (!VrClearLine(actor,eye,centre) && !VrClearLine(actor,hand.c,centre)) continue;
        best=distance; best_object=candidate;
    }
    if (best_object) { touching=true; return best_object; }
    if (near_only) { why="no item within 12 cm of the hand"; return nullptr; }
    // Pointing through a wall the hand was pushed into takes nothing.
    if (!VrHandReachable(actor,hand.c)) { why="hand behind a wall from the eyes"; return nullptr; }
    // Pointed at, only an item within the name range (VrItemInReach): it
    // is named exactly when the pointer can take it.
    const float ray=vr::ItemRayRange(VrItemReach());
    collide::rq_result hit;
    if (!pointer_missed && VrPointerPick(actor,side,hit,ray))
    {
        if (auto* pointed=smart_cast<CPhysicsShellHolder*>(hit.O);
            VrTakeable(pointed) && VrItemInReach(actor,pointed->Position()))
        {
            if (range) *range=hit.range;
            return pointed;
        }
        // On a character, a body, a stash or a door within use range, the
        // pointer is for using it: an item lying beside it (a dead
        // stalker's rifle) was taken instead and the body never opened.
        if (hit.range<=vr::pointer_range && VrUsableTarget(hit.O))
        { why="pointing at something to use"; return nullptr; }
    }
    // The pointer's ray missed (a thin or small item, grass in the way): the
    // item nearest it, by angle.
    nearby.clear();
    Fvector middle; middle.mad(aim.c,aim.k,0.5f*ray);
    g_SpatialSpace->q_sphere(nearby,0,STYPE_COLLIDEABLE,middle,0.5f*ray+0.1f);
    float best_angle=FLT_MAX, best_along=0.f;
    for (ISpatial* spatial:nearby)
    {
        auto* candidate=smart_cast<CPhysicsShellHolder*>(spatial->dcast_CObject());
        if (!VrTakeable(candidate)) continue;
        Fvector centre; candidate->Center(centre);
        float along=0.f, angle=0.f;
        if (!vr::PointerCone(Pick(aim.c),Pick(aim.k),Pick(centre),candidate->Visual()->getVisData().sphere.R,along,angle,ray) ||
            !VrItemInReach(actor,candidate->Position()))
            continue;
        if (angle>=best_angle || !VrClearLine(actor,aim.c,centre)) continue;
        best_angle=angle; best_object=candidate; best_along=along;
    }
    if (!best_object) why="nothing takeable under the hand or along its pointer";
    // Its distance along the ray, as the cone measured it: the item's own
    // origin (often a corner of it) put items the pointer takes beyond the
    // range its name is shown in.
    else if (range) *range=best_along;
    return best_object;
}
}

namespace
{
// Begin a loose-world hold without transferring inventory ownership.
// False when the hand may not take it (it holds or works something else).
bool BeginCarry(CActor& actor, int side, CPhysicsShellHolder& item, const Fmatrix& hand, bool pointed)
{
    if (!VrHandsClaim(actor,side,vr::Holding::Item,item.ID())) return false;
    auto& state=actor.m_vr_pickup;
    Fmatrix& offset=state.grab_offset[side];
    offset.mul_43(Fmatrix().invert(hand),item.XFORM());
    if (pointed)
    {
        Fvector palm,normal,centre;
        VrPalmFrame(side,Fidentity,palm,normal);
        offset.transform_dir(centre,item.Visual()->getVisData().sphere.P);
        offset.c.sub(palm,centre);
    }
    state.grab_target[side]=offset;
    state.grab_from[side]=offset.c;
    state.grab_settle_start[side]=Device.dwTimeGlobal;
    state.grab_placed[side]=false;
    state.grab_pointed[side]=pointed;
    state.grab_time[side]=Device.dwTimeGlobal;
    state.grabbed_id[side]=item.ID();
    // Off the player from the grab on: placed into the palm through the
    // body (a long gun pulled to the hand), the physics step before the
    // frame's end (VrSnapHeldItems) shoved the player away.
    SyncHeldCollision(actor);
    g_regrip[side].id=u16(-1);
    PlaceCarriedItem(actor,side,item);
    return true;
}

void SettleCarry(CActor& actor, int side, CPhysicsShellHolder& item)
{
    auto& state=actor.m_vr_pickup;
    PlaceCarriedItem(actor,side,item);
    const float seconds=vr::PlacementDefaults().settle_seconds;
    const float t=clampr(float(Device.dwTimeGlobal-state.grab_settle_start[side])/(seconds*1000.f),0.f,1.f);
    state.grab_offset[side].c.lerp(state.grab_from[side],state.grab_target[side].c,vr::SmoothStep(t));
}

// A hand at the handle of a weapon that is not in the inventory (lying or
// carried): the handle is where a character's hand holds it (the weapon's
// own offset from that hand, its section's position and orientation), its
// forward the model's +z (the way it fires outside first person). The same
// reach as a wielded weapon's handle (vr::HandAtWeaponGrip).
bool AtLooseWeaponGrip(CWeapon& weapon, const Fvector& hand)
{
    Fvector grip;
    weapon.XFORM().transform_tiny(grip,Fmatrix().invert(weapon.get_mOffset()).c);
    return vr::HandAtWeaponGrip(Pick(hand),Pick(grip),Pick(weapon.XFORM().k));
}

// Storage always uses the native pickup event and its script callbacks.
// Where a carried item would go when let go now (VrStoreTarget), or none.
VrStore CarriedStore(CPhysicsShellHolder& object, CActor& actor, const Fvector& hand, Fvector* centre=nullptr)
{
    if (!object.cast_inventory_item()) return VrStoreNone;
    // A bolt picked up off the ground goes back in the bolt pouch, as one
    // from the pouch is let go there (its ring the pouch's colour).
    Fvector pouch;
    if (smart_cast<CBolt*>(&object) && vr::BodySlots() && VrBodySlotPoint(actor,vr::BodyBolt,pouch) &&
        pouch.distance_to(hand)<=vr::BodySlotRadius())
    {
        if (centre) *centre=pouch;
        return VrStorePouch;
    }
    return VrStoreTarget(actor,hand,smart_cast<CWeaponAmmo*>(&object)!=nullptr,centre);
}
bool StoreCarriedItem(CActor& actor, int side, CPhysicsShellHolder& object, const Fvector& hand)
{
    if (CarriedStore(object,actor,hand)==VrStoreNone || !actor.inventory().CanTakeItem(object.cast_inventory_item()))
        return false;
    auto& state=actor.m_vr_pickup;
    state.grabbed_id[side]=u16(-1);
    state.pickup_armed[side]=false;
    VrHandsLetGo(actor,side,vr::Holding::Item);
    Game().SendPickUpEvent(actor.ID(),object.ID());
    vr::HandHaptic(side,0.22f);
    return true;
}

// The free holster a carried slot weapon would go into when let go now.
// A long gun goes over either shoulder, the one the hand is nearer
// (shoulder: 1 right, 0 left, -1 the hip).
bool CarriedHolster(CActor& actor, int side, CWeapon& weapon, const Fvector& hand, u16& slot, Fvector& holster,
    int* shoulder=nullptr)
{
    slot=VrFreeWeaponSlot(actor,weapon);
    float range=0.f;
    int near_shoulder=-1;
    const bool in=slot!=NO_ACTIVE_SLOT && VrSlotHolsterNear(actor,weapon,slot,side==1,hand,holster,range,near_shoulder) &&
        VrHolsterDistance(actor,holster,hand)<=range;
    if (shoulder) *shoulder=near_shoulder;
    return in;
}
bool HolsterCarriedWeapon(CActor& actor, int side, CPhysicsShellHolder& item, const Fvector& hand)
{
    auto* weapon=smart_cast<CWeapon*>(&item);
    if (!weapon) return false;
    u16 slot=NO_ACTIVE_SLOT;
    Fvector holster;
    int shoulder=-1;
    if (!CarriedHolster(actor,side,*weapon,hand,slot,holster,&shoulder) || !actor.inventory().CanTakeItem(weapon))
        return false;

    auto& state=actor.m_vr_pickup;
    state.grabbed_id[side]=u16(-1);
    state.pickup_armed[side]=false;
    VrHandsLetGo(actor,side,vr::Holding::Item);
    state.wield_id=weapon->ID();
    state.wield_hand=side;
    state.wield_stow=true;
    state.wield_expires=Device.dwTimeGlobal+3000;
    if (CVrWeaponInteraction* interaction=weapon->VrInteraction())
        interaction->SetHolsterShoulder(shoulder>=0 ? shoulder : VrSlotShoulderRight(actor,*weapon,slot,side==1) ? 1 : 0);
    Game().SendPickUpEvent(actor.ID(),weapon->ID());
    vr::HandHaptic(side,0.22f);
    if (vr::ContactDebug()>0) Msg("* [VR pickup] hand %d: %s into its holster",side,weapon->cName().c_str());
    return true;
}
}

bool VrHandStoreRing(CActor& actor, int side, Fvector& centre, float& radius, VrStore* kind)
{
    if (kind) *kind=VrStoreNone;
    if (side<0 || side>1) return false;
    Fmatrix hand;
    if (!vr::HandTransform(side,false,hand)) return false;
    const auto& state=actor.m_vr_pickup;
    VrStore store=VrStoreNone;
    // A loose item: the hand that would store it is the one holding it
    // alone (of two, the one letting go only lets go).
    if (state.grabbed_id[side]!=u16(-1))
    {
        if (state.grabbed_id[side]==state.grabbed_id[1-side]) return false;
        auto* item=CarriedWorldItem(state.grabbed_id[side]);
        if (!item) return false;
        if (auto* weapon=smart_cast<CWeapon*>(item))
        {
            u16 slot=NO_ACTIVE_SLOT;
            if (CarriedHolster(actor,side,*weapon,hand.c,slot,centre))
            {
                radius=0.1f;
                if (kind) *kind=VrStoreHolster;
                return true;
            }
        }
        store=CarriedStore(*item,actor,hand.c,&centre);
    }
    // A floor magazine, or the weapon's own magazine in the support hand.
    else if (VrFloorMagazineHand(side)) store=VrStoreTarget(actor,hand.c,true,&centre);
    else if (auto* weapon=smart_cast<CWeapon*>(actor.inventory().ActiveItem()))
    {
        const CVrWeaponInteraction* interaction=weapon->VrInteraction();
        if (side==1-weapon->VrWeaponHand() && interaction && interaction->HoldsMagazine())
            store=VrStoreTarget(actor,hand.c,true,&centre);
    }
    if (store==VrStoreNone) return false;
    radius=store==VrStorePouch ? vr_pouch_store_reach : 0.1f;
    if (kind) *kind=store;
    return true;
}

// World items stay world objects until the player places one over the
// shoulder. The normal pickup event retains inventory and script authority.
// Kept separate so its early returns never swallow the empty-handed use.
// Each free hand grabs, carries and stores its own item.
void UpdateVrPickup(CActor& actor, int side, bool available, bool grip, bool trigger, bool may_grab,
    bool at_weapon)
{
    auto& state=actor.m_vr_pickup;
    u16& grabbed_id=state.grabbed_id[side];
    Fvector& previous_grab_position=state.previous_grab_position[side];
    bool& pickup_armed=state.pickup_armed[side];
    Fmatrix hand,aim;
    // Where each hand last held its item, to keep it there out of tracking.
    static Fmatrix held_at[2];
    static bool held_at_valid[2]{};
    // available already excludes talking (UpdateVrWeapons).
    const bool valid=available && VrControlsFree(actor) &&
        vr::HandTransform(side,false,hand) && vr::HandTransform(side,true,aim);
    auto* grabbed=CarriedWorldItem(grabbed_id);
    if (!grabbed && grabbed_id!=u16(-1)) { grabbed_id=u16(-1); VrHandsLetGo(actor,side,vr::Holding::Item); }
    if (!grabbed) held_at_valid[side]=false;
    if (!valid)
    {
        // Out of tracking (reaching behind the back), a menu or a dialog:
        // still held where it was while the hand stays closed (ticket 04:
        // losing tracking never lets go, only opening the hand does).
        if (grabbed && (state.grip_held[side] || vr::TriggerPulled(vr::HandTrigger(side))))
        {
            if (held_at_valid[side] && !Secondary(state,side))
            {
                grabbed->PPhysicsShell()->SetGlTransformDynamic(held_at[side]);
                grabbed->PPhysicsShell()->set_LinearVel(Fvector().set(0,0,0));
                grabbed->XFORM().set(held_at[side]);
                grabbed->spatial_move();
            }
            return;
        }
        // Opened there: let go where it is, at rest (no motion to throw it
        // with), and woken it falls, as any let-go item does. Moved by hand
        // its body may have slept and hung in the air (unless the other hand
        // holds it).
        if (grabbed && state.grabbed_id[1-side]!=grabbed_id)
        {
            grabbed->PPhysicsShell()->Enable();
            grabbed->PPhysicsShell()->set_LinearVel(Fvector().set(0,0,0));
        }
        held_at_valid[side]=false;
        grabbed_id=u16(-1); pickup_armed=false; VrHandsLetGo(actor,side,vr::Holding::Item); return;
    }
    // The grip with the same hysteresis as everything else the hand holds.
    const bool down=grip || trigger;
    if (!down) pickup_armed=true;
    if (grabbed)
    {
        const int other=1-side;
        const bool shared=state.grabbed_id[other]==grabbed_id;
        const bool secondary=Secondary(state,side);
        if (!down)
        {
            if (shared)
            {
                // One of two hands lets go: the other keeps its grip on the
                // item (where it is drawn holding it), and the two ease from
                // where the item is onto that hand's controller (Regrip).
                // Re-taken at the controller, the hand jumped off the item
                // and its fingers closed on it somewhere else.
                grabbed_id=u16(-1);
                VrHandsLetGo(actor,side,vr::Holding::Item);
                Fmatrix other_hand;
                if (vr::HandTransform(other,false,other_hand))
                {
                    Regrip& regrip=g_regrip[other];
                    regrip.id=grabbed->ID();
                    regrip.start=Device.dwTimeGlobal;
                    regrip.grip=state.grab_offset[other];
                    regrip.from.mul_43(Fmatrix().invert(other_hand),grabbed->XFORM());
                    state.grab_offset[other]=regrip.from;
                    state.grab_target[other]=regrip.grip;
                    state.grab_from[other]=regrip.grip.c;
                    state.grab_placed[other]=true;
                }
                return;
            }
            // Let go where its ring is lit: a carried weapon into its free
            // holster, ammunition into the pouch, anything into the backpack.
            // Anywhere else it falls. Nothing is stored while still held.
            if (!HolsterCarriedWeapon(actor,side,*grabbed,hand.c) && !StoreCarriedItem(actor,side,*grabbed,hand.c))
            {
                grabbed_id=u16(-1);
                VrHandsLetGo(actor,side,vr::Holding::Item);
                // Woken, it falls or flies at once with the hand's motion; a
                // bolt flies as one thrown from the pouch does.
                LetFly(state,side,*grabbed);
                Fvector thrown;
                auto* bolt=smart_cast<CBolt*>(grabbed);
                if (bolt && VrLooseBoltThrow(actor,side,*bolt,thrown))
                {
                    grabbed->PPhysicsShell()->set_LinearVel(thrown);
                    grabbed->PPhysicsShell()->set_AngularVel(state.hand_angular[side]);
                }
            }
            return;
        }
        vr::HideHandForFrame(side);
        // The primary updates both offsets before committing the pose. The
        // secondary never changes an offset after the arms have read it.
        if (secondary) return;
        // Laid onto the palm once its surface is known, eased there over
        // 120 ms; then held rigidly. The second of two hands is moved onto
        // the item instead (VrTwoHandedHold draws it at the item).
        // Left holding it alone by the other hand: eased onto this hand.
        Regrip& regrip=g_regrip[side];
        if (regrip.id!=u16(-1) && (regrip.id!=grabbed_id || shared)) regrip.id=u16(-1);
        if (regrip.id!=u16(-1))
        {
            if (Regripping(state,side)) StepRegrip(state,side);
            else { state.grab_offset[side]=regrip.grip; regrip.id=u16(-1); }
        }
        else SettleCarry(actor,side,*grabbed);
        Fmatrix other_hand;
        if (shared && vr::HandTransform(other,false,other_hand)) SettleCarry(actor,other,*grabbed);
        Fmatrix target;
        if (!HeldPose(actor,side,target)) return;
        // The hand's real velocity (VrHandMotion): a snap turn moves the
        // item with the hand but must not fling it when let go.
        const Fvector velocity=CarryVelocity(state,side);
        previous_grab_position=target.c;
        grabbed->PPhysicsShell()->SetGlTransformDynamic(target);
        grabbed->PPhysicsShell()->set_LinearVel(velocity);
        grabbed->XFORM().set(target);
        grabbed->spatial_move();
        held_at[side]=target; held_at_valid[side]=true;
        // Stored only when let go (above), where VrHandStoreRing lights it:
        // brought there it is still in the hand, to be let go or taken on.
        return;
    }
    // A squeeze that starts where grabbing is not allowed (at the weapon or
    // the equipment) grabs nothing, even once the hand moves away.
    if (down && !may_grab) pickup_armed=false;
    if (!down || !pickup_armed || !may_grab) return;

    pickup_armed=false;
    // At the weapon (on it, along its barrel) only an item the hand is on
    // is taken; a squeeze there otherwise is for the weapon.
    bool touching=false;
    const char* why="";
    // The poses this update already validated: read again, a GAMMA
    // session refused every grab as "no tracked hand".
    CPhysicsShellHolder* item_object=VrGrabTarget(actor,side,at_weapon,touching,why,false,&hand,&aim);
    if (!item_object)
    {
        if (vr::ContactDebug()>0)
            Msg("* [VR pickup] hand %d: %s%s",side,why && *why ? why : "nothing found",at_weapon ? " (at the weapon)" : "");
        return;
    }
    // A hand grab does not transfer inventory ownership. Before-pickup
    // hooks (notably FDDA) can reject it and queue a different pickup;
    // native pickup callbacks run only when wielded or stowed.
    auto* weapon=smart_cast<CWeapon*>(item_object);
    const bool slot_weapon=weapon && (weapon->BaseSlot()==INV_SLOT_2 || weapon->BaseSlot()==INV_SLOT_3);
    const vr::ActiveItem hands=VrActiveItemState(actor,item_object);
    const bool may_wield=slot_weapon && vr::TakeIntoHand(hands,VrFreeWeaponSlot(actor,*weapon)!=NO_ACTIVE_SLOT);
    // Joining the other hand on what it carries holds it with both hands;
    // a slot weapon closed on at its handle with no other weapon out is
    // taken into this hand instead (wielded, the carrying hand let go once
    // it is in the inventory). Taken by the support hand while a weapon
    // was out, it is carried until then.
    if (item_object->ID()==state.grabbed_id[1-side] && !(may_wield && AtLooseWeaponGrip(*weapon,hand.c)))
    {
        if (!BeginCarry(actor,side,*item_object,hand,false)) return;
        vr::HandHaptic(side,0.12f);
        if (vr::ContactDebug()>0) Msg("* [VR pickup] hand %d: %s held with both hands",side,item_object->cName().c_str());
        return;
    }
    if (may_wield)
    {
        // Held from the grab, on its way into the hand (spec decision 3).
        if (!VrHandsClaim(actor,side,vr::Holding::Weapon,weapon->ID())) return;
        state.wield_id=weapon->ID();
        state.wield_hand=side;
        state.wield_stow=false;
        state.wield_expires=Device.dwTimeGlobal+3000;
        Game().SendPickUpEvent(actor.ID(),weapon->ID());
        vr::HandHaptic(side,0.2f);
        if (vr::ContactDebug()>0) Msg("* [VR pickup] hand %d: wielding %s",side,weapon->cName().c_str());
        return;
    }
    if (!BeginCarry(actor,side,*item_object,hand,!touching)) return;
    previous_grab_position=item_object->Position();
    vr::HandHaptic(side,0.12f);
    if (vr::ContactDebug()>0)
    {
        PIItem active=actor.inventory().ActiveItem();
        Msg("* [VR pickup] hand %d: took %s (%s)%s%s",side,item_object->cName().c_str(),
            touching ? "under the hand" : "pointed", weapon ? ", carried: " : "",
            !weapon ? "" : active ? active->object().cName().c_str() : "not a slot weapon");
    }
}
