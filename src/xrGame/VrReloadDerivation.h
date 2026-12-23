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

// The same for any loose round pushed in by hand: a launcher's grenade, a
// shell into a barrel, a cartridge into a revolver's chamber. Taken at the
// mouth, it comes out of the hand onto the line as its nose goes in and rides
// the bore; let go past the mouth it slides on home, short of it the hand's
// round is let go as anywhere else. The weapon takes it from the inventory
// only when it is seated.
struct RoundSlide
{
    bool guided = false;
    float along = 0.f; // from `out` beyond the mouth (0) to the seat
    float in = 0.f;    // eased: 1 on the line's account, 0 the hand's
    bool GoesHome(float out) const { return LauncherSlideSeatsOnRelease(guided, along, out); }
    void LetGo(float dt) { guided = false; in = in - dt/0.1f > 0.f ? in - dt/0.1f : 0.f; }
    // How far onto the line it is drawn (0 as the hand holds it, 1 on it).
    float OnLine(float out) const
    {
        float t = out > 1e-5f ? along/out : 1.f;
        t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
        return in*t*t*(3.f-2.f*t);
    }
};
enum RoundSlideEvent { RoundSlideNone, RoundSlideTaken, RoundSlideLeft, RoundSlideSeated, RoundSlideDropped };
inline RoundSlideEvent StepRoundSlide(RoundSlide& r, const float held[3], const float seat[3], const float axis[3],
    float entry, float out, float radius, float leave, bool holding, float dt)
{
    if (!holding)
    {
        if (!r.GoesHome(out)) { r.LetGo(dt); return RoundSlideDropped; }
        r.along += 0.6f*dt;
        if (r.along < entry + out - 0.002f) return RoundSlideNone;
        r.guided = false;
        return RoundSlideSeated;
    }
    switch (StepLauncherSlide(r.guided, r.along, held, seat, axis, entry, out, radius, leave))
    {
    case LauncherSlideTaken: r.in = r.in + dt/0.08f < 1.f ? r.in + dt/0.08f : 1.f; return RoundSlideTaken;
    case LauncherSlideLeft: r.LetGo(dt); return RoundSlideLeft;
    case LauncherSlideSeated: return RoundSlideSeated;
    default: break;
    }
    if (r.guided) r.in = r.in + dt/0.08f < 1.f ? r.in + dt/0.08f : 1.f;
    else r.LetGo(dt);
    return RoundSlideNone;
}

// The open action of a gun loaded a round at a time from above (a
// bolt-action's internal magazine, an SKS): along the bore from the closed
// bolt's face (`face`, z) back by its travel. A point of the model's outside
// it stretches it (a chambered round, an ejection port); a bolt mesh ending
// far from that point (a carrier with its piston) does not place the face.
struct LoadOpening { float rear = 0.f, front = 0.f; };
inline LoadOpening OpenAction(float port, float face, float travel)
{
    if (!(travel > 0.f)) travel = 0.f;
    if (travel > 0.2f) travel = 0.2f;
    if (!std::isfinite(face) || std::fabs(face - port) > 0.15f) face = port;
    LoadOpening o;
    o.rear = face - travel < port ? face - travel : port;
    o.front = face > port ? face : port;
    return o;
}
inline float NearestIn(const LoadOpening& o, float z)
{
    return z < o.rear ? o.rear : z > o.front ? o.front : z;
}
// A held round goes in: at `loads` from the port while held, or let go
// within reach of it, where it is already drawn onto the port.
inline bool RoundGoesIn(float gap, float loads, float reach, bool held)
{
    return gap <= (held ? loads : reach);
}
// A part this size (m) is one cartridge or shell, not a group of them (a
// clip and the chambered round on one parent) or a scrap of one.
inline bool OneRound(float x, float y, float z)
{
    const float a = x < 0.f ? 0.f : x, b = y < 0.f ? 0.f : y, c = z < 0.f ? 0.f : z;
    const float longest = a > b ? (a > c ? a : c) : (b > c ? b : c);
    const float shortest = a < b ? (a < c ? a : c) : (b < c ? b : c);
    const float middle = a + b + c - longest - shortest;
    return longest >= 0.025f && longest <= 0.12f && middle <= 0.03f && longest > 1.5f*middle;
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
