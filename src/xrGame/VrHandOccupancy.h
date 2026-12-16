#pragma once
// One owner for what each VR hand holds (CONTEXT.md: holding, claim, let go,
// free hand, support busy; docs/adr/0001-hand-occupancy-owner.md). Every
// holder claims a side when its hand takes something and lets go when the
// hand does; every question about what a hand may do next is asked here.
// Header-only and without engine types, so tests/vr can use it.
#include <cstdint>
#include "VrHand.h"

namespace vr
{
// What one hand has in it.
enum class Holding : std::uint8_t
{
    None,
    Weapon,         // the held weapon (also carried by its fore-end after a hand over)
    Item,           // a world item grabbed by the hand (two hands may hold the same one)
    FloorMagazine,  // a magazine taken back from the floor
    Pocket,         // a quick-slot item (detail: the pocket)
    Bolt,           // the bolt taken from its pouch (the active item unchanged)
    SlotItem,       // a knife or binoculars without a VR profile, held by the grip
    Device,         // the detector or flashlight (taken by the hand or opened by a key)
    Grenade,        // the active missile in the hand (not waiting on the belt)
    Rung,           // a ladder rung
};

inline const char* HoldingName(Holding kind)
{
    switch (kind)
    {
    case Holding::None: return "nothing";
    case Holding::Weapon: return "the weapon";
    case Holding::Item: return "an item";
    case Holding::FloorMagazine: return "a floor magazine";
    case Holding::Pocket: return "a pocket item";
    case Holding::Bolt: return "the bolt";
    case Holding::SlotItem: return "a slot item";
    case Holding::Device: return "the device";
    case Holding::Grenade: return "a grenade";
    case Holding::Rung: return "a ladder rung";
    }
    return "?";
}

// A holding that goes back to its own place when the hand is cleared for an
// item drawn without a hand: the bolt to its pouch, a pocket item to its
// pocket, a slot item to its slot, the device away, a grenade to the belt.
// A world item and a floor magazine have none: they fall. (The held weapon
// is replaced by a weapon draw, and never cleared for anything else.)
constexpr bool HasPlace(Holding kind)
{
    return kind==Holding::Pocket || kind==Holding::Bolt || kind==Holding::SlotItem ||
        kind==Holding::Device || kind==Holding::Grenade;
}

struct HandHolding
{
    static constexpr std::uint16_t kNoId=0xffff;
    Holding kind=Holding::None;
    std::uint16_t id=kNoId;  // the item's object id, where it has one
    int detail=-1;           // Pocket: which pocket
    bool operator==(const HandHolding& o) const { return kind==o.kind && id==o.id && detail==o.detail; }
    bool operator!=(const HandHolding& o) const { return !(*this==o); }
};

class HandOccupancy
{
    static constexpr Side kBoth[2]={Side::Left,Side::Right};
    static constexpr Side kRightFirst[2]={Side::Right,Side::Left};
public:
    // Where an item drawn without a hand goes (spec decision 6).
    struct Placement
    {
        enum class Clear : std::uint8_t { None, PutBack, Drop };
        Side side=Side::Right;
        Clear clear=Clear::None;  // what happens to that side's holding first
        HandHolding cleared;
    };

    const HandHolding& At(Side side) const { return m_hands[Index(side)]; }
    Holding Kind(Side side) const { return At(side).kind; }
    bool Holds(Side side, Holding kind) const { return Kind(side)==kind; }
    // The side holding `kind`; false when neither does (the right is tried first).
    bool Find(Holding kind, Side& side) const
    {
        for (Side s:kRightFirst)
            if (Kind(s)==kind) { side=s; return true; }
        return false;
    }

    // The weapon hand's side, when a weapon is held.
    bool WeaponSide(Side& side) const { return Find(Holding::Weapon,side); }
    bool SideOf(Role role, Side& side) const
    {
        Side weapon;
        if (!WeaponSide(weapon)) return false;
        side=vr::SideOf(role,weapon);
        return true;
    }

    // The support hand works the held weapon. Reported by the weapon, and
    // only while it is in VR mode (spec decision 4).
    void SetSupportBusy(bool busy) { Side weapon; m_support_busy=busy && WeaponSide(weapon); }
    bool SupportBusy() const { return m_support_busy; }
    // The side holds the weapon, or works it as the busy support hand.
    bool WorksWeapon(Side side) const { return Kind(side)==Holding::Weapon || BusySupport(side); }
    // A side with no holding that is not the busy support side.
    bool Free(Side side) const { return Kind(side)==Holding::None && !BusySupport(side); }
    // Support work may start: a weapon is held and its support side holds
    // nothing (decision 7; a floor magazine passes into the weapon by its own
    // path). Already working the weapon, it may go on.
    bool SupportMayWork() const
    {
        Side support;
        return SideOf(Role::Support,support) && Kind(support)==Holding::None;
    }

    // A hand takes something. Refused (false) unless the side is free; taking
    // again what it already holds succeeds and changes nothing.
    bool Claim(Side side, Holding kind, std::uint16_t id=HandHolding::kNoId, int detail=-1)
    {
        HandHolding wanted;
        wanted.kind=kind; wanted.id=id; wanted.detail=detail;
        if (kind==Holding::None) return false;
        if (At(side)==wanted) return true;
        if (!Free(side)) return false;
        // The weapon is in one hand only.
        Side held;
        if (kind==Holding::Weapon && WeaponSide(held)) return false;
        m_hands[Index(side)]=wanted;
        return true;
    }
    // The hand lets go; letting go of nothing does nothing.
    void LetGo(Side side)
    {
        const bool weapon=Kind(side)==Holding::Weapon;
        m_hands[Index(side)]=HandHolding{};
        if (weapon) m_support_busy=false;
    }
    // Lets go of `kind` (and, when given, only that item) on whichever side
    // holds it; how many sides let go.
    int LetGoOf(Holding kind, std::uint16_t id=HandHolding::kNoId)
    {
        int count=0;
        for (Side s:kBoth)
            if (Kind(s)==kind && (id==HandHolding::kNoId || At(s).id==id)) { LetGo(s); ++count; }
        return count;
    }

    // A floor magazine in the support hand becomes the weapon's magazine: the
    // holding ends and support work begins in one step, so the hand is never
    // free in between (spec decision 7). False when the support side holds
    // no floor magazine.
    bool PassIntoWeapon()
    {
        Side support;
        if (!SideOf(Role::Support,support) || Kind(support)!=Holding::FloorMagazine) return false;
        m_hands[Index(support)]=HandHolding{};
        m_support_busy=true;
        return true;
    }

    // A hand over (and a take back): the weapon passes to the other side, the
    // support work ends, and the hand that held it is free. Refused while the
    // other side holds something.
    bool HandOver()
    {
        Side weapon;
        if (!WeaponSide(weapon)) return false;
        const Side other=Other(weapon);
        if (Kind(other)!=Holding::None) return false;
        m_hands[Index(other)]=At(weapon);
        m_hands[Index(weapon)]=HandHolding{};
        m_support_busy=false;
        return true;
    }

    // Where an item drawn without a hand goes, preferring `preferred` (spec
    // decision 6): a free side, else a side whose holding has a place (put
    // back first), else the preferred side's holding falls.
    //
    // replaces_weapon: the draw makes it the active item (a weapon or the
    // knife by a key), so the held weapon goes to its holster and its support
    // work ends: both its hands are candidates. Otherwise (a device opened by
    // a key) neither the weapon hand nor a busy support hand is one, and with
    // no candidate it waits (false) until a hand is free.
    bool PlaceDrawn(Side preferred, bool replaces_weapon, Placement& place) const
    {
        HandOccupancy after=*this;
        if (replaces_weapon) after.LetGoOf(Holding::Weapon);
        const Side order[2]={preferred,Other(preferred)};
        bool candidate[2]={};
        for (Side s:order)
            candidate[Index(s)]=after.Kind(s)!=Holding::Weapon && !after.BusySupport(s);
        place=Placement{};
        for (Side s:order)
            if (candidate[Index(s)] && after.Kind(s)==Holding::None) { place.side=s; return true; }
        for (Side s:order)
            if (candidate[Index(s)] && HasPlace(after.Kind(s)))
            {
                place.side=s; place.clear=Placement::Clear::PutBack; place.cleared=after.At(s);
                return true;
            }
        for (Side s:order)
            if (candidate[Index(s)])
            {
                place.side=s; place.clear=Placement::Clear::Drop; place.cleared=after.At(s);
                return true;
            }
        return false;
    }

    // Lets go of every holding `keep` rejects (its item gone, or no longer
    // the actor's; spec decision 10). How many were let go.
    template<class Keep> int Reconcile(Keep keep)
    {
        int count=0;
        for (Side s:kBoth)
            if (Kind(s)!=Holding::None && !keep(s,At(s))) { LetGo(s); ++count; }
        return count;
    }
    void Clear() { m_hands[0]=m_hands[1]=HandHolding{}; m_support_busy=false; }

    // What each action may do with a side (spec decision 11). Callers keep
    // only the conditions that are not about holdings.
    //
    // Start or keep a grab of a world item or a floor magazine.
    bool MayGrab(Side side) const
    {
        if (!Unclaimed(side)) return false;
        const Holding kind=Kind(side);
        return kind==Holding::None || kind==Holding::Item || kind==Holding::FloorMagazine;
    }
    // Take a rung, or keep the one it has.
    bool MayClimb(Side side) const
    {
        return Unclaimed(side) && (Kind(side)==Holding::None || Kind(side)==Holding::Rung);
    }
    // Take something from a body slot; the device's own slot also takes the
    // device back from the hand holding it.
    bool MayTakeFromBody(Side side, bool device_slot) const
    {
        if (!Unclaimed(side)) return false;
        return Kind(side)==Holding::None || (device_slot && Kind(side)==Holding::Device);
    }
    // The hand holds an item (anything but the weapon or a rung): it takes
    // nothing else, and works no part of the weapon.
    bool HoldsItem(Side side) const
    {
        const Holding kind=Kind(side);
        return kind!=Holding::None && kind!=Holding::Weapon && kind!=Holding::Rung;
    }
    // The hand's pointer is shown: nothing in the hand (a rung aside).
    bool MayPoint(Side side) const { return Kind(side)==Holding::None || Kind(side)==Holding::Rung; }
    // The hand's face buttons are its own (not the device's).
    bool ButtonsFree(Side side) const { return Kind(side)!=Holding::Device; }

private:
    // Neither the weapon's side nor its busy support side.
    bool Unclaimed(Side side) const { return Kind(side)!=Holding::Weapon && !BusySupport(side); }
    bool BusySupport(Side side) const
    {
        Side support;
        return m_support_busy && SideOf(Role::Support,support) && support==side;
    }
    HandHolding m_hands[2];
    bool m_support_busy=false;
};
}
