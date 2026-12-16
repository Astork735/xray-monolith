// Magazines left in the world, and a VR hand carrying them.
#include "stdafx.h"
#include "VrWeaponInteractionInternal.h"
#include "Weapon.h"
#include "Actor.h"
#include "Level.h"
#include "VrBodySlots.h"
#include "../xrEngine/Vr/vr_gameplay.h"
#include "../Include/xrRender/RenderVisual.h"
#include "../xrPhysics/PhysicsShell.h"
using namespace vrwi;

bool VrFloorMagazineHand(int hand)
{
    return FloorMagazineIn(hand)!=nullptr;
}
void RenderVrFloorMagazines()
{
    if (!g_vr_owns_present) return;
    for (auto& magazine:g_floor_magazines)
    {
        if (!magazine.visual || !magazine.shell) continue;
        // Carried, it is drawn where the hand is now, not where physics
        // last put it.
        Fmatrix world, grip;
        if (magazine.hand>=0 && vr::HandTransform(magazine.hand,false,grip)) world.mul_43(grip,magazine.in_hand);
        else magazine.shell->InterpolateGlobalTransform(&world);
        ::Render->set_Transform(&world);
        ::Render->add_Visual(magazine.visual);
    }
}
void ReleaseVrFloorMagazines()
{
    if (g_actor) VrHandsLetGoOf(*g_actor,vr::Holding::FloorMagazine);
    for (auto& magazine:g_floor_magazines) RetireFloorMagazine(magazine);
    g_floor_magazines.clear();
}
static void LetGoFloorMagazine(VrFloorMagazine& magazine, const Fvector& velocity, const Fvector& angular)
{
    if (g_actor && magazine.hand>=0) VrHandsLetGo(*g_actor,magazine.hand,vr::Holding::FloorMagazine);
    magazine.hand=-1;
    magazine.expires=Device.dwTimeGlobal+floor_magazine_life;
    magazine.shell->EnableCollision();
    magazine.shell->set_LinearVel(velocity);
    magazine.shell->set_AngularVel(angular);
}
// The floor magazine a hand's pointer ray rests on within use range (2 m),
// not behind static geometry, the hand not reaching through a wall from the
// head (as VrPointerPick). Its box is widened by 3 cm: a magazine is small.
static bool FloorMagazinePointed(CActor& actor, int side, VrFloorMagazine*& taken, Fmatrix& taken_world)
{
    Fmatrix hand, aim;
    if (!vr::HandTransform(side,false,hand) || !vr::HandTransform(side,true,aim)) return false;
    if (!VrHandReachable(actor,hand.c)) return false;
    // As far as the pointer takes items (VrItemInReach), as items are.
    float best=vr::ItemRayRange(VrItemReach());
    for (auto& magazine:g_floor_magazines)
    {
        if (magazine.hand>=0 || !magazine.shell) continue;
        Fmatrix world; magazine.shell->GetGlobalTransformDynamic(&world);
        if (!VrItemInReach(actor,world.c)) continue;
        Fmatrix inverse; inverse.invert(world);
        Fvector start, dir;
        inverse.transform_tiny(start,aim.c);
        inverse.transform_dir(dir,aim.k);
        // The widened box in the magazine's frame, nearer than the best so far.
        Fvector lo, hi;
        lo.sub(magazine.box_center,magazine.box_half).sub(0.03f);
        hi.add(magazine.box_center,magazine.box_half).add(0.03f);
        float enter=0.f;
        if (!vr::RayBoxEnter(Pick(start),Pick(dir),Pick(lo),Pick(hi),best,enter)) continue;
        collide::rq_result wall;
        if (enter>EPS_S && Level().ObjectSpace.RayPick(aim.c,aim.k,enter,collide::rqtStatic,wall,&actor)) continue;
        best=enter; taken=&magazine; taken_world=world;
    }
    return taken!=nullptr;
}

// Floor magazines each frame: they expire, and free hands take them. A
// fresh grip or trigger on one carries it, held as its weapon holds one from
// the pouch (where the hand closed on it if that is unknown). In the support hand of a weapon that takes it, it is that weapon's
// magazine from then on (TakeFloorMagazine). Let go at the shoulder or the
// pouch its rounds go into the backpack; anywhere else it falls.
void UpdateVrFloorMagazines(CActor& actor, bool controls_valid, const bool tracked[2],
    const Fmatrix hands[2], const bool down[2], const bool may_grab[2], CWeapon* held_weapon)
{
    static bool armed[2]{};
    // Where each hand last held its magazine, to keep it there out of
    // tracking.
    static Fmatrix held_at[2];
    static bool held_at_valid[2]{};
    const auto& pickup=actor.m_vr_pickup;
    for (auto it=g_floor_magazines.begin();it!=g_floor_magazines.end();)
    {
        if (it->hand>=0 || int(Device.dwTimeGlobal-it->expires)<0) { ++it; continue; }
        Msg("* [VR weapon] floor magazine expired with %u rounds",unsigned(it->cartridges.size()));
        RetireFloorMagazine(*it);
        it=g_floor_magazines.erase(it);
    }
    const int support=held_weapon ? 1-held_weapon->VrWeaponHand() : -1;
    for (int h=0;h<2;++h)
    {
        const bool valid=controls_valid && tracked[h];
        auto carried=std::find_if(g_floor_magazines.begin(),g_floor_magazines.end(),
            [h](const VrFloorMagazine& magazine) { return magazine.hand==h; });
        if (carried!=g_floor_magazines.end())
        {
            VrFloorMagazine& magazine=*carried;
            armed[h]=false;
            if (!valid)
            {
                // Out of tracking (behind the back) or in a menu: still where
                // it was while the hand stays closed; opened, back in the
                // pouch, as at its ring: never dropped (ticket 04).
                if (pickup.grip_held[h] || vr::TriggerPulled(vr::HandTrigger(h)))
                {
                    if (held_at_valid[h])
                    {
                        magazine.shell->SetGlTransformDynamic(held_at[h]);
                        magazine.shell->set_LinearVel(Fvector().set(0,0,0));
                    }
                    continue;
                }
                Msg("* [VR weapon] floor magazine put away from a hand out of tracking (%u rounds)",
                    unsigned(magazine.cartridges.size()));
                ReturnRoundsToActor(actor,magazine.cartridges);
                VrHandsLetGo(actor,h,vr::Holding::FloorMagazine);
                RetireFloorMagazine(magazine);
                g_floor_magazines.erase(carried);
                held_at_valid[h]=false;
                continue;
            }
            Fmatrix world; world.mul_43(hands[h],magazine.in_hand);
            held_at[h]=world; held_at_valid[h]=true;
            CVrWeaponInteraction* weapon=h==support ? held_weapon->VrInteraction() : nullptr;
            if (weapon && weapon->TakeFloorMagazine(magazine.kind,magazine.cartridges))
            {
                // Into the weapon: the support hand works it from here, never
                // free in between (spec decision 7).
                if (!VrHands(actor).PassIntoWeapon()) VrHandsLetGo(actor,h,vr::Holding::FloorMagazine);
                RetireFloorMagazine(magazine);
                g_floor_magazines.erase(carried);
                vr::HandHaptic(h,0.15f);
                continue;
            }
            if (down[h])
            {
                magazine.shell->SetGlTransformDynamic(world);
                magazine.shell->set_LinearVel(pickup.hand_velocity[h]);
                continue;
            }
            // Where its ring is lit (VrHandStoreRing): the pouch or the backpack.
            if (VrStoreTarget(actor,hands[h].c,true)!=VrStoreNone)
            {
                Msg("* [VR weapon] floor magazine put away (%u rounds)",unsigned(magazine.cartridges.size()));
                ReturnRoundsToActor(actor,magazine.cartridges);
                VrHandsLetGo(actor,h,vr::Holding::FloorMagazine);
                RetireFloorMagazine(magazine);
                g_floor_magazines.erase(carried);
                vr::HandHaptic(h,0.22f);
            }
            else LetGoFloorMagazine(magazine,pickup.hand_velocity[h],pickup.hand_angular[h]);
            continue;
        }
        held_at_valid[h]=false;
        // Only a squeeze that starts here takes one.
        if (!valid) { armed[h]=false; continue; }
        if (!down[h]) { armed[h]=true; continue; }
        if (!armed[h]) continue;
        armed[h]=false;
        if (!may_grab[h] || pickup.grabbed_id[h]!=u16(-1)) continue;
        if (!VrHandReachable(actor,hands[h].c)) continue;
        // The one the hand is on: within 12 cm of its box, as for items.
        VrFloorMagazine* taken=nullptr;
        Fmatrix taken_world;
        float best=0.12f;
        for (auto& magazine:g_floor_magazines)
        {
            if (magazine.hand>=0 || !magazine.shell) continue;
            Fmatrix world; magazine.shell->GetGlobalTransformDynamic(&world);
            const Fvector local=Local(world,hands[h].c);
            Fbox box; box.min.sub(magazine.box_center,magazine.box_half); box.max.add(magazine.box_center,magazine.box_half);
            const float distance=BoxDistance(local,box);
            if (distance>=best) continue;
            Fvector nearest=local;
            for (int axis=0; axis<3; ++axis)
                clamp(nearest[axis],box.min[axis],box.max[axis]);
            world.transform_tiny(nearest);
            Fvector ray; ray.sub(nearest,hands[h].c);
            const float length=ray.magnitude();
            collide::rq_result wall;
            if (length>EPS_S && Level().ObjectSpace.RayPick(hands[h].c,ray.div(length),length,
                collide::rqtStatic,wall,&actor)) continue;
            best=distance; taken=&magazine; taken_world=world;
        }
        // Otherwise the one this hand points at, as the pointer pulls an item
        // (VrPointerPick cannot see these: they are props, not objects).
        // An item the hand is on comes first (UpdateVrPickup takes it).
        bool on_item=false;
        const char* why="";
        const bool pulled=!taken && !VrGrabTarget(actor,h,true,on_item,why) &&
            FloorMagazinePointed(actor,h,taken,taken_world);
        if (!taken || !VrHandsClaim(actor,h,vr::Holding::FloorMagazine)) continue;
        taken->hand=h;
        if (taken->hold_hand==h) taken->in_hand=taken->hold;
        else
        {
            taken->in_hand.mul_43(Fmatrix().invert(hands[h]),taken_world);
            // Pulled from a distance it comes into the hand, as an item does.
            if (pulled) taken->in_hand.c.set(0.f,0.f,0.09f);
        }
        // The hand's own body would push it about.
        taken->shell->DisableCollision();
        vr::HandHaptic(h,0.12f);
    }
}


void VrDropFloorMagazine(CActor& actor, int hand)
{
    VrFloorMagazine* magazine=FloorMagazineIn(hand);
    if (!magazine || !magazine->shell) { VrHandsLetGo(actor,hand,vr::Holding::FloorMagazine); return; }
    LetGoFloorMagazine(*magazine,actor.m_vr_pickup.hand_velocity[hand],actor.m_vr_pickup.hand_angular[hand]);
}
