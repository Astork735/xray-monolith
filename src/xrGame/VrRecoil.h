#pragma once
// Recoil from the shot's physics: the impulse the bullet and the powder gas
// give the weapon (conservation of momentum) and the lever that turns it
// muzzle up. Engine-free, so the rules are unit tested; the weapon's kick
// is worked out against an AK74's (CVrWeaponInteraction::OnShot).
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <algorithm>
#include <string>
#include <vector>

namespace vr
{
// One calibre's real load: the bullet's (or shot charge's) mass, the
// propellant's, and the muzzle velocity, from the override ltx's
// [vr_ballistics] (grams, grams, m/s); a recoilless launcher throws as much
// gas back as it sends forward.
struct Ballistics
{
    float bullet = 0.f, powder = 0.f, velocity = 0.f;  // kg, kg, m/s
    bool recoilless = false;
};

// The gas leaves the muzzle at about 1.75 times the bullet's speed: the
// usual engineering estimate for its share of the recoil impulse.
constexpr float gas_speed = 1.75f;

// The impulse the shot gives the weapon, in N s.
inline float ShotImpulse(const Ballistics& b)
{
    if (b.recoilless) return 0.f;
    return b.bullet * b.velocity + b.powder * gas_speed * b.velocity;
}

// The reference: 5.45x39 7N6 from an AK74, 3.4 g at 880 m/s on 1.45 g of
// powder (5.2 N s).
inline float ReferenceImpulse()
{
    return ShotImpulse(Ballistics{0.0034f, 0.00145f, 880.f, false});
}

// "3.4, 1.45, 880" (grams, grams, m/s) or "recoilless". False for anything
// else, or a value out of any real range.
inline bool ParseBallistics(const char* value, Ballistics& out)
{
    if (!value) return false;
    while (std::isspace(static_cast<unsigned char>(*value))) ++value;
    std::string text(value);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
    if (text == "recoilless") { out = Ballistics{}; out.recoilless = true; return true; }
    float numbers[3];
    const char* at = text.c_str();
    for (int i = 0; i < 3; ++i)
    {
        char* end = nullptr;
        numbers[i] = std::strtof(at, &end);
        if (end == at) return false;
        at = end;
        while (std::isspace(static_cast<unsigned char>(*at))) ++at;
        if (i < 2) { if (*at != ',') return false; ++at; }
    }
    if (*at) return false;
    // A bullet from 0.5 g to 1 kg (a grenade), powder up to 50 g, 30 to
    // 2000 m/s.
    if (numbers[0] < 0.5f || numbers[0] > 1000.f || numbers[1] < 0.f || numbers[1] > 50.f ||
        numbers[2] < 30.f || numbers[2] > 2000.f) return false;
    out = Ballistics{numbers[0] * 0.001f, numbers[1] * 0.001f, numbers[2], false};
    return true;
}

// The table's entry for an ammo section: the longest key the section's name
// starts with (ammo_12x76_zhekan before ammo_12x76; ammo_9x19 matches
// ammo_9x19_fmj_bad). Null when none does.
struct BallisticsEntry
{
    std::string prefix;
    Ballistics load;
};
inline const BallisticsEntry* FindBallistics(const std::vector<BallisticsEntry>& table, const char* ammo)
{
    const BallisticsEntry* best = nullptr;
    if (!ammo) return best;
    for (const BallisticsEntry& entry : table)
        if (!std::strncmp(ammo, entry.prefix.c_str(), entry.prefix.size()) &&
            (!best || entry.prefix.size() > best->prefix.size()))
            best = &entry;
    return best;
}

// How much further the muzzle climbs than an AK74's for the same impulse.
// The shot pushes along the bore and the shoulder pushes back at the butt:
// the bore's height above the butt is the lever that turns the weapon (a
// bullpup's or straight-line stock's 2 cm, a shotgun's dropped stock 9-12 cm;
// an AK74's 3.7 cm). The shooter's shoulder and body turn too, as about 4 cm
// more lever for every weapon: without it a bullpup would barely climb.
// Within 0.6 to 1.8 times an AK74's.
constexpr float reference_bore_height = 0.037f, body_lever = 0.04f;
inline float RiseFactor(float bore_height)
{
    const float lever = std::max(0.f, bore_height) + body_lever;
    return std::min(1.8f, std::max(0.6f, lever / (reference_bore_height + body_lever)));
}
}
