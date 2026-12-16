#pragma once
#include <cstddef>
#include <algorithm>

namespace vr
{
// A depleted native box can still be in m_all after being queued for drop.
// Never return rounds to an owner the inventory is about to reject.
template <class Box> bool TopUpAmmoBox(Box* box)
{
    if (!box || box->IsInvalid() || !box->m_boxCurr || box->m_boxCurr >= box->m_boxSize) return false;
    ++box->m_boxCurr;
    return true;
}

// Native shell loaders append. Keep an occupied chamber at back() while
// inserting newly loaded tube rounds below it; counts/types remain untouched.
template<class Rounds> void PreserveChamberAfterAppend(Rounds& live, size_t before, bool chambered)
{
    if (chambered && before && live.size()>before)
        std::rotate(live.begin()+before-1,live.begin()+before,live.end());
}

// The save format and the desktop game hold a weapon as an ordinary
// magazine: at most its capacity, one ammo type. VR also has a chambered
// round on top of a full magazine, magazines out of the gun and mixed types.
// Before a save these are folded into the weapon up to its capacity and the
// rest go back to the inventory, so no round is created or lost and a save
// loads the same way in VR and on the desktop. Engine-free (see
// tests/vr/save_tests.cpp); Rounds is a vector of cartridges whose live
// order is bottom first, the chambered round last.
//
// same(a, b) tells whether two cartridges are the same ammo type;
// give_back(c) returns one to the inventory. one_type false keeps mixed
// types: shotguns save each shell's type (CSE_ALifeItemWeaponShotGun
// m_AmmoIDs), so a slug over buckshot loads back in the same order.
template <typename Rounds, typename Same, typename GiveBack>
unsigned NormalizeRounds(Rounds& live, Rounds* spare, size_t spare_count, size_t capacity,
    Same same, GiveBack give_back, bool one_type=true)
{
    unsigned returned=0;
    // Spare magazines fill the weapon from below while it has room and
    // the type matches what is on top.
    for (size_t m=0;m<spare_count;++m)
    {
        for (const auto& round:spare[m])
        {
            if (live.size()<capacity && (live.empty() || !one_type || same(live.back(),round)))
            {
                live.insert(live.begin(),round);
                continue;
            }
            give_back(round);
            ++returned;
        }
        spare[m].clear();
    }
    // One ammo type: the top (chambered) round's.
    if (one_type && !live.empty())
    {
        const auto keep=live.back();
        for (auto it=live.begin();it!=live.end();)
        {
            if (same(*it,keep)) { ++it; continue; }
            give_back(*it);
            ++returned;
            it=live.erase(it);
        }
    }
    // A chambered round on a full magazine is one more than the desktop
    // holds: the bottom rounds go back, the chambered one stays on top.
    while (live.size()>capacity)
    {
        give_back(live.front());
        live.erase(live.begin());
        ++returned;
    }
    return returned;
}
}
