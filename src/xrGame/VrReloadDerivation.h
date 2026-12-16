#pragma once
#include <cmath>

namespace vr
{
// Full animation excursion includes the hand carrying a removed magazine.
// Keep the remote/unnamed-part limit, but do not reject a named magazine
// whose seated mesh was independently found beside the trigger. Such a
// magazine may also first slide straight back (a drum unhooking) when it
// then travels further than any bolt stroke (20 cm; VR caps those at 15).
// top_magazine: a magazine-named part 12 cm or longer lying on the receiver
// (a P90's): it leaves upward and back from above, as a clip or a bolt
// would, and is still the magazine.
inline bool ReloadMagazineMotion(float travel, float first_y, float first_z,
    bool rests_above, bool named_near_seat, bool top_magazine = false)
{
    const bool unhooks=named_near_seat && travel>0.2f;
    return std::isfinite(travel) && travel>=0.04f && (travel<=0.6f || named_near_seat) &&
        (first_z>=-0.8f || unhooks || top_magazine) && !(first_y>0.5f && rests_above && !top_magazine);
}
// A magazine lying on top of the receiver: named a magazine, at the seat
// (30 cm or less from the trigger), resting above it, and long (12 cm or
// more: a stripper clip is about 6).
inline bool TopMagazine(bool named_near_seat, bool rests_above, float length)
{
    return named_near_seat && rests_above && length>=0.12f;
}
// A launcher takes a held round (its middle at `held`) pushed nose first
// into its mouth: the seated round's middle at `seat`, going in along the
// unit `axis`, its middle `entry` short of the seat as its nose meets the
// mouth. Taken anywhere within `radius` of the bore line from `out` beyond
// the mouth to the seat.
inline bool LauncherTakesRound(const float held[3], const float seat[3], const float axis[3], float entry,
    float out = 0.05f, float radius = 0.04f)
{
    const float length = entry + out;
    if (!(length > 0.f)) return false;
    float from[3], offset[3];
    for (int i = 0; i < 3; ++i) { from[i] = seat[i] - axis[i]*length; offset[i] = held[i] - from[i]; }
    float along = offset[0]*axis[0] + offset[1]*axis[1] + offset[2]*axis[2];
    along = along < 0.f ? 0.f : along > length ? length : along;
    float gap = 0.f;
    for (int i = 0; i < 3; ++i) { const float d = offset[i] - axis[i]*along; gap += d*d; }
    return gap <= radius*radius;
}
// A round going into a launcher rides its bore with the hand: taken onto
// the line with its middle at the mouth (within `radius` of the line, from
// 2 cm short of `out` beyond the mouth to 3 cm in), it then slides along it
// with the hand, `along` measured from `out` beyond the mouth (0) to the seat
// (entry + out). Seated at the end; let go of past the mouth (`along` >= out)
// it goes home. Pulled `leave` off the line or back out, the hand has it again.
enum LauncherSlideEvent { LauncherSlideNone, LauncherSlideTaken, LauncherSlideLeft, LauncherSlideSeated };
inline LauncherSlideEvent StepLauncherSlide(bool& guided, float& along, const float held[3], const float seat[3],
    const float axis[3], float entry, float out = 0.05f, float radius = 0.04f, float leave = 0.07f)
{
    const float length = entry + out;
    if (!(length > 0.f)) { guided = false; return LauncherSlideNone; }
    float offset[3];
    for (int i = 0; i < 3; ++i) offset[i] = held[i] - (seat[i] - axis[i]*length);
    const float at = offset[0]*axis[0] + offset[1]*axis[1] + offset[2]*axis[2];
    float gap = 0.f;
    for (int i = 0; i < 3; ++i) { const float d = offset[i] - axis[i]*at; gap += d*d; }
    gap = std::sqrt(gap);
    if (!guided)
    {
        if (gap > radius || at < -0.02f || at > out + 0.03f) return LauncherSlideNone;
        guided = true;
        along = at < 0.f ? 0.f : at;
        return LauncherSlideTaken;
    }
    if (gap > leave || at < -0.04f) { guided = false; return LauncherSlideLeft; }
    along = at < 0.f ? 0.f : at > length ? length : at;
    if (along >= length - 0.005f) { guided = false; return LauncherSlideSeated; }
    return LauncherSlideNone;
}
// Let go while it rides the bore: past the mouth it goes home.
inline bool LauncherSlideSeatsOnRelease(bool guided, float along, float out = 0.05f)
{
    return guided && along >= out;
}

// Belt links and rounds carried by an accepted detachable magazine cannot
// also establish an internal, top-loaded magazine.
inline bool ReloadClipMotion(float travel, float first_y, bool rests_above, bool in_magazine)
{
    return !in_magazine && travel>=0.04f && travel<=0.6f && first_y>0.5f && rests_above;
}

// A magazine-sized, magazine-named part outside the canonical magazine is a
// reload-only copy (VR hides it) when the weapon's idle hides it (scaled),
// parks it off the gun (30 cm or more from the seated magazine) or stacks it
// on the seated one (half or more of it inside). One the idle shows
// elsewhere on the gun (a taped pair, a drum housing) stays visible. Without
// an idle sample nothing tells them apart, and it is hidden.
inline bool ReloadOnlyMagazine(bool idle_sampled, bool scaled, float distance, float overlap)
{
    return !idle_sampled || scaled || !std::isfinite(distance) || distance>=0.3f || overlap>=0.5f;
}
}
