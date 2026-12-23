#pragma once
#include <cmath>

namespace vr
{
// A revolver's cylinder worked by hand (engine-free; tests/vr/cylinder_tests.cpp).
// Chambers hold nothing, a live round or a fired case. The weapon's own live
// rounds (its cartridge list) always number the live chambers.
enum ChamberState : unsigned char { ChamberEmpty = 0, ChamberLive = 1, ChamberSpent = 2 };
constexpr int max_chambers = 12;

// A muzzle raised this much (its bore's upward component, 30 degrees above
// level) makes a shake of the open cylinder empty it, and a turn of the
// wrist no flick to shut it.
constexpr float shake_muzzle_up = 0.5f;

struct Cylinder
{
    int count = 0;
    // The chamber under the hammer, fired by the last pull.
    int index = 0;
    ChamberState chambers[max_chambers]{};
    // Which cartridge each live chamber holds (the caller's ammo type), -1
    // unknown. The weapon's cartridge list keeps no chamber order: a shot or
    // a round taken out is matched to its chamber by this (PickRound), or a
    // revolver loaded with two types fired or gave back the other one.
    int rounds[max_chambers]{};
    bool open = false;
    float since_open = 0.f;
    // The wrist has come to rest since it opened (below a third of a flick):
    // the swing's own rebound shut it again at once.
    bool settled = false;

    // `live` rounds in the first chambers, the rest empty, closed; the next
    // pull turns chamber 0 under the hammer.
    // types: the live rounds' identities in the weapon's list order (bottom
    // first, the next to fire last), so chamber 0 takes the last.
    void Reset(int chambers_count, int live, const int* types = nullptr)
    {
        count = chambers_count < 0 ? 0 : chambers_count > max_chambers ? max_chambers : chambers_count;
        for (int c = 0; c < max_chambers; ++c)
        {
            chambers[c] = c < count && c < live ? ChamberLive : ChamberEmpty;
            rounds[c] = chambers[c] == ChamberLive && types ? types[live - 1 - c] : -1;
        }
        index = count ? count - 1 : 0;
        open = settled = false;
        since_open = 0.f;
    }
    // The weapon's live rounds changed outside the cylinder (the game's own
    // changes): the live chambers made to match where they are, open or shut
    // as it is. A Reset there shut an open cylinder and moved every round to
    // the first chambers.
    void Match(int live)
    {
        int have = Live();
        for (int c = count - 1; c >= 0 && have > live; --c)
            if (chambers[c] == ChamberLive) { chambers[c] = ChamberEmpty; rounds[c] = -1; --have; }
        for (int pass = 0; pass < 2 && have < live; ++pass)
            for (int c = 0; c < count && have < live; ++c)
                if (chambers[c] == (pass ? ChamberSpent : ChamberEmpty))
                { chambers[c] = ChamberLive; rounds[c] = -1; ++have; }
    }
    // The live chambers' rounds made to name cartridges the weapon's list
    // (types: its rounds' identities, bottom first) still holds, after the
    // game changed it (a script's set_ammo_elapsed takes rounds off the list's
    // end, while Match empties chambers from the highest): a chamber keeps its
    // type while an unclaimed round of it is left, the rest take the list's
    // unclaimed rounds from its end (the order Reset gives). Then a shot or a
    // round taken out never falls back onto another chamber's cartridge.
    void Reconcile(const int* types, int n)
    {
        constexpr int most = 64;
        if (n < 0) n = 0;
        if (n > most) n = most;
        bool claimed[most]{};
        bool settled[max_chambers]{};
        for (int c = 0; c < count; ++c)
        {
            if (chambers[c] != ChamberLive) { rounds[c] = -1; continue; }
            if (rounds[c] < 0) continue;
            for (int r = n - 1; r >= 0; --r)
                if (!claimed[r] && types[r] == rounds[c]) { claimed[r] = settled[c] = true; break; }
        }
        int next = n - 1;
        for (int c = 0; c < count; ++c)
        {
            if (chambers[c] != ChamberLive || settled[c]) continue;
            while (next >= 0 && claimed[next]) --next;
            if (next < 0) { rounds[c] = -1; continue; }
            rounds[c] = types[next];
            claimed[next] = true;
        }
    }
    int Count(ChamberState state) const
    {
        int n = 0;
        for (int c = 0; c < count; ++c) n += chambers[c] == state;
        return n;
    }
    int Live() const { return Count(ChamberLive); }
    // Double action: a pull turns the next chamber under the hammer and fires
    // it if it holds a live round (a case or nothing: the hammer clicks).
    // Nothing turns while it is open.
    bool Pull()
    {
        if (open || count <= 0) return false;
        index = (index + 1) % count;
        return chambers[index] == ChamberLive;
    }
    bool Ready() const { return !open && count > 0 && chambers[index] == ChamberLive; }
    // The round under the hammer fired: its case stays.
    void Fired()
    {
        if (count > 0 && chambers[index] == ChamberLive) { chambers[index] = ChamberSpent; rounds[index] = -1; }
    }
    // A round (of identity type) pushed into an empty chamber of the open
    // cylinder.
    bool Load(int chamber, int type = -1)
    {
        if (!open || chamber < 0 || chamber >= count || chambers[chamber] != ChamberEmpty) return false;
        chambers[chamber] = ChamberLive;
        rounds[chamber] = type;
        return true;
    }
    // A live round taken out of one chamber by hand.
    void Unload(int chamber)
    {
        if (chamber < 0 || chamber >= count) return;
        chambers[chamber] = ChamberEmpty;
        rounds[chamber] = -1;
    }
    // The identity of the round in a chamber (-1: unknown or none).
    int RoundIn(int chamber) const
    {
        return chamber >= 0 && chamber < count && chambers[chamber] == ChamberLive ? rounds[chamber] : -1;
    }
    // The ejector pushed: everything out, live rounds included.
    void Eject(int& live, int& spent)
    {
        live = spent = 0;
        if (!open) return;
        for (int c = 0; c < count; ++c)
        {
            live += chambers[c] == ChamberLive;
            spent += chambers[c] == ChamberSpent;
            chambers[c] = ChamberEmpty;
            rounds[c] = -1;
        }
    }
    // A: swung open at once. False when it already is (or has no chambers).
    bool Open()
    {
        if (open || count <= 0) return false;
        open = true;
        settled = false;
        since_open = 0.f;
        return true;
    }
    // Per frame while open: the wrist's turning speed (rad/s) and the
    // muzzle's upward component. Open for `settle` seconds or more and the
    // wrist come to rest since, a flick of `flick` or more shuts it (the next
    // loaded chamber turns under the hammer). Never with the muzzle up: a
    // turn then is part of a shake to empty it. Returns -1 when it shut.
    int Step(float dt, float wrist_speed, float muzzle_up, float flick = 6.f, float settle = 0.4f)
    {
        if (!open) return 0;
        if (!(dt >= 0.f)) dt = 0.f;
        since_open += dt;
        if (muzzle_up >= shake_muzzle_up) return 0;
        if (wrist_speed < flick / 3.f) settled = true;
        if (settled && since_open >= settle && wrist_speed >= flick) { Close(); return -1; }
        return 0;
    }
    // Shut by hand (pushed home): as a flick does.
    void Close()
    {
        if (!open) return;
        open = false;
        since_open = 0.f;
        // Shut with a loaded chamber next under the hammer (the first in the
        // loading order), as a shooter turns it before closing.
        for (int c = 0; c < count; ++c)
            if (chambers[c] == ChamberLive) { index = (c + count - 1) % count; break; }
    }
};

// Where in the weapon's cartridge list (bottom first, the next shot last)
// the round of identity `type` is: the last one of that type, so the list's
// own order holds among equal rounds; the last of all when the type is
// unknown or none of it is there. -1 for an empty list. type_of(round) gives
// a round's identity.
template <typename Rounds, typename TypeOf>
int PickRound(const Rounds& rounds, int type, TypeOf type_of)
{
    const int size = int(rounds.size());
    if (type >= 0)
        for (int r = size - 1; r >= 0; --r)
            if (type_of(rounds[r]) == type) return r;
    return size - 1;
}
// That round moved to the end of the list, the place the weapon fires from;
// the others keep their order. False for an empty list.
template <typename Rounds, typename TypeOf>
bool BringRoundToBack(Rounds& rounds, int type, TypeOf type_of)
{
    const int at = PickRound(rounds, type, type_of);
    if (at < 0) return false;
    for (int r = at; r + 1 < int(rounds.size()); ++r)
    {
        auto round = rounds[r];
        rounds[r] = rounds[r + 1];
        rounds[r + 1] = round;
    }
    return true;
}

// With the muzzle up (shake_muzzle_up), a shake of the gun empties the open
// cylinder: its hand moving at `speed` 1.2 m/s or more, or turning at `spin`
// 8 rad/s or more.
inline bool ShakeEmpties(float muzzle_up, float speed, float spin)
{
    return muzzle_up >= shake_muzzle_up && (speed >= 1.2f || spin >= 8.f);
}

// A muzzle raised this much (50 degrees above level): the support trigger on
// a chamber takes its round out only below it.
constexpr float eject_muzzle_up = 0.766f;

// The chambers' common axis (the ring's normal, unit, either way) and their
// least spacing. False for fewer than three, or a ring with no area.
inline bool RingAxis(const float (*mouths)[3], int count, float normal[3], float& spacing)
{
    if (count < 3) return false;
    float mid[3] = {0.f, 0.f, 0.f};
    for (int c = 0; c < count; ++c)
        for (int a = 0; a < 3; ++a) mid[a] += mouths[c][a] / float(count);
    // The ring's normal: the widest cross product of two chambers' offsets.
    float best = 0.f;
    spacing = 1e9f;
    for (int a = 0; a < 3; ++a) normal[a] = 0.f;
    for (int i = 0; i < count; ++i)
        for (int j = i + 1; j < count; ++j)
        {
            float u[3], v[3], d = 0.f;
            for (int a = 0; a < 3; ++a)
            {
                u[a] = mouths[i][a] - mid[a];
                v[a] = mouths[j][a] - mid[a];
                d += (mouths[i][a] - mouths[j][a]) * (mouths[i][a] - mouths[j][a]);
            }
            spacing = std::fmin(spacing, std::sqrt(d));
            const float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
            const float m = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
            if (m > best) { best = m; for (int a = 0; a < 3; ++a) normal[a] = n[a]; }
        }
    if (best <= 0.f || !(spacing > 0.f)) return false;
    const float length = std::sqrt(best);
    for (int a = 0; a < 3; ++a) normal[a] /= length;
    return true;
}

// The chamber a round is in: `round` (its middle) and each chamber's round
// middle (`mouths`) in one frame. The chambers' axes run along the ring's
// normal; the round is in the hole whose axis it is nearest across, if that
// is within 0.6 of the chambers' spacing across and `reach` along it. -1 when
// it is in none. The caller loads it only if that chamber is empty, never into
// a neighbour.
inline int ChamberAt(const float (*mouths)[3], int count, const float* round, float reach = 0.02f)
{
    float normal[3], spacing;
    if (!RingAxis(mouths, count, normal, spacing)) return -1;
    int nearest = -1;
    float nearest_across = 0.6f * spacing;
    for (int c = 0; c < count; ++c)
    {
        float d[3];
        for (int a = 0; a < 3; ++a) d[a] = round[a] - mouths[c][a];
        const float along = d[0] * normal[0] + d[1] * normal[1] + d[2] * normal[2];
        if (std::fabs(along) > reach) continue;
        float across = 0.f;
        for (int a = 0; a < 3; ++a) { const float x = d[a] - along * normal[a]; across += x * x; }
        across = std::sqrt(across);
        if (across < nearest_across) { nearest_across = across; nearest = c; }
    }
    return nearest;
}
}
