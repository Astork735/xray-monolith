#pragma once
#include <algorithm>

namespace vr
{
// An open-bolt gun's action (Uzi, MAC-10, PPSh, Thompson). It fires from the
// rear: cocked, the sear holds the bolt back, and the trigger lets it run
// forward to strip a round from the magazine, chamber and fire it; the recoil
// drives it back onto the sear. The last round fired, it runs home on an
// empty chamber and stays there, so a fresh magazine fires only once the
// bolt is drawn back onto the sear again. A bolt held on the sear has nothing
// in its chamber: no round is ever taken out by working it.
//
// Positions are fractions of the stroke from home (0, forward, on the
// chamber) to the sear (1, back).
struct OpenBolt
{
    bool initialized = false, cocked = false;
    // How far the hand has drawn the bolt back (0..1).
    float pull = 0.f;
    // A shot's return onto the sear: 1 as it fires (home), down to 0 (back).
    float shot = 0.f;
    // Drawn this far back, the sear catches it.
    static constexpr float sear = 0.9f;

    // Taken into the hand with rounds in it, it is cocked, as a closed bolt
    // starts with a round chambered.
    void Initialize(bool loaded)
    {
        if (initialized) return;
        initialized = true; cocked = loaded; pull = shot = 0.f;
    }
    // Only from the sear, and not while a hand holds the bolt back.
    bool CanFire() const { return cocked && pull < 0.05f; }
    // The shot is fired (its round already spent): back onto the sear while
    // rounds remain in the magazine, home on an empty chamber after the last.
    void Fired(bool rounds_left)
    {
        shot = 1.f;
        if (!rounds_left) cocked = false;
    }
    // The hand draws it back (directly, or by a handle pushing it).
    void Pull(float u)
    {
        pull = std::clamp(u, 0.f, 1.f);
        if (pull >= sear) cocked = true;
    }
    // Let go: on the sear if it got there, otherwise it runs home.
    void Release() { pull = 0.f; }
    // The trigger pulled with nothing to fire (no magazine, or an empty
    // one): the sear lets the bolt go and it runs home on an empty chamber.
    void LetOff() { Fired(false); }
    // A shot's return to the sear takes `period` seconds.
    void Update(float dt, float period)
    {
        if (shot > 0.f) shot = period > 0.f ? std::max(0.f, shot - dt / period) : 0.f;
    }
    // Where the bolt is now: home 0 .. on the sear 1.
    float Position() const
    {
        const float rest = cocked ? 1.f - shot : 0.f;
        return std::max(pull, rest);
    }
};
}
