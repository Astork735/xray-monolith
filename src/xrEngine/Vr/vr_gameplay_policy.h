#pragma once
#include <cmath>
#include <cstdint>
#include <algorithm>

namespace vr
{
inline void FilterStick(float& x, float& y, float deadzone)
{
    if (!std::isfinite(x) || !std::isfinite(y)) { x = y = 0; return; }
    const float length = std::sqrt(x*x + y*y);
    if (length <= deadzone) { x = y = 0; return; }
    const float amount = (std::min(length, 1.f) - deadzone) / (1.f - deadzone);
    x *= amount / length; y *= amount / length;
}
struct StanceState
{
    bool armed=false, timing=false;
    uint32_t since=0;
    void Reset() { armed=timing=false; }
    int Step(bool active, float x, float y, uint32_t now)
    {
        if (!active || !std::isfinite(x) || !std::isfinite(y)) { Reset(); return 0; }
        if (std::abs(y)<0.35f)
        {
            if (!timing) { since=now; timing=true; }
            if (uint32_t(now-since)>=150) armed=true;
            return 0;
        }
        timing=false;
        if (!armed || std::abs(y)<0.75f || std::abs(y)<1.5f*std::abs(x)) return 0;
        armed=false;
        return y>0 ? 1 : -1;
    }
};
struct TurnState
{
    bool armed = false;
    void Reset() { armed = false; }
    float Step(float axis, float dt, bool snap, bool smooth, float angle, float speed)
    {
        if (!std::isfinite(axis)) { Reset(); return 0; }
        if (std::abs(axis) < 0.3f) armed = true;
        if (smooth)
        {
            float y = 0; FilterStick(axis, y, 0.25f);
            return axis * speed * std::max(0.f, std::min(dt, 0.1f));
        }
        if (snap && armed && std::abs(axis) >= 0.7f)
        {
            armed = false;
            return axis > 0 ? angle : -angle;
        }
        return 0;
    }
};

// A view's extent as angles (radians) from its forward axis: left and down
// negative, right and up positive, as OpenXR gives each eye's field of view.
struct FovAngles
{
    float left = 0, right = 0, up = 0, down = 0;
    bool empty = true;
    // Widens the extent to take in a direction given in the same frame
    // (x right, y up, z forward). Directions behind the frame are ignored.
    void Include(float x, float y, float z)
    {
        if (!(z > 1e-4f) || !std::isfinite(x) || !std::isfinite(y)) return;
        const float h = std::atan2(x, z), v = std::atan2(y, z);
        if (empty) { left = right = h; up = down = v; empty = false; return; }
        left = std::min(left, h); right = std::max(right, h);
        down = std::min(down, v); up = std::max(up, v);
    }
};

// The square size, in pixels, the magnified scope's view is rendered at: the
// lens' footprint on the eye image (the tangent of its apparent half angle
// over that of the eye's vertical half field of view, as the eye's
// projection maps them) times `quality`, rounded up to a size bucket so a
// small head movement does not recreate render targets. `current` (0 when
// none) is kept while the need fits it and is not 15% below the bucket under
// it. Quality 0, or a need beyond the largest bucket, renders at eye size
// (the largest bucket bounds the smaller targets' memory).
inline unsigned ScopeResolution(float apparent_deg, float eye_vfov_deg, unsigned eye_px, float quality,
    unsigned current)
{
    if (!(quality > 0.f) || !(apparent_deg > 0.f) || !(eye_vfov_deg > 0.f) || !(eye_vfov_deg < 180.f) || !eye_px)
        return eye_px;
    const float half = 3.14159265f / 360.f;
    const float need = float(eye_px) * std::tan(std::min(apparent_deg, 179.f) * half) /
        std::tan(eye_vfov_deg * half) * quality;
    static const unsigned buckets[] = {256, 384, 512, 768};
    const int count = int(sizeof(buckets) / sizeof(buckets[0]));
    for (int i = 0; i < count; ++i)
        if (buckets[i] == current && current < eye_px && need <= float(current) &&
            (i == 0 || need > 0.85f * float(buckets[i - 1])))
            return current;
    for (int i = 0; i < count; ++i)
        if (need <= float(buckets[i])) return std::min(buckets[i], eye_px);
    return eye_px;
}

// The head's heading (radians about +Y, 0 along +Z) from its forward and up
// axes in any yaw-only frame. Looking down, the forward axis points at the
// floor and the up axis forward, so the up axis takes over as the head
// pitches; looking up, the up axis points back and is subtracted. False only
// for a degenerate frame.
inline bool HeadHeading(float fx, float fy, float fz, float ux, float uz, float& yaw)
{
    const float hx = fx - ux * fy, hz = fz - uz * fy;
    if (!(hx * hx + hz * hz > 1e-8f) || !std::isfinite(hx) || !std::isfinite(hz)) return false;
    yaw = std::atan2(hx, hz);
    return true;
}

// The torso's yaw follows the head's: it stays put while the head turns less
// than `deadband` (radians) from it, and is dragged along to stay within it
// beyond that. A glance to the side leaves belt and holsters where they are;
// turning round in the room brings them round. Result in (-pi, pi].
inline float TorsoYaw(float torso, float head, float deadband)
{
    const float pi = 3.14159265f;
    float diff = std::remainder(head - torso, 2.f * pi);
    if (diff > deadband) torso += diff - deadband;
    else if (diff < -deadband) torso += diff + deadband;
    torso = std::remainder(torso, 2.f * pi);
    return torso <= -pi ? torso + 2.f * pi : torso;
}

// The torso then turns on toward the head, as a body comes round to face
// where it looks: a time constant of 1.5 s, so a glance aside barely moves
// it. Inside the deadband alone it stayed wherever the head had pushed it
// (head 90 degrees left and back: belt and holsters 40 degrees left). Not
// while looking down (`head_down`): that is reaching for the belt.
inline float TorsoSettle(float torso, float head, float dt, bool head_down)
{
    const float pi = 3.14159265f;
    if (head_down || !(dt > 0.f)) return torso;
    const float diff = std::remainder(head - torso, 2.f * pi);
    torso += diff * (1.f - std::exp(-std::min(dt, 0.1f) / 1.5f));
    torso = std::remainder(torso, 2.f * pi);
    return torso <= -pi ? torso + 2.f * pi : torso;
}

// Roomscale: how hard the body walks (0..1) toward a head that has walked
// `distance` metres away from it. Nothing inside `deadzone` (leaning and
// small steps stay leans); full walking speed 30 cm beyond it.
inline float RoomscaleRequest(float distance, float deadzone)
{
    if (!(distance > deadzone) || !std::isfinite(distance)) return 0.f;
    return std::min(1.f, 0.2f + (distance - deadzone) / 0.3f);
}

// How far off the gaze a character may be and still be the one looked at
// (radians, `distance` m away): about its half-width plus 2 degrees for the
// head's own drift, and half as much again for the one already named, so the
// name neither drops when the head wanders nor flicks between two people
// standing together.
inline float GazeTargetAngle(float distance, bool current)
{
    const float d = std::isfinite(distance) ? std::max(distance, 0.5f) : 0.5f;
    const float angle = std::atan(0.35f / d) + 0.035f;
    return current ? angle * 1.5f : angle;
}

// Where roomscale following starts and stops (m): it starts beyond 15 cm and,
// once following, goes on until the head is within 5 cm, so it does not
// stop and start at one edge. Ducking (`head_drop` m below the calibrated
// eye) bends forward too: the start moves out by half the drop, up to 45 cm.
inline float RoomscaleDeadzone(bool following, float head_drop)
{
    if (following) return 0.05f;
    const float drop = std::isfinite(head_drop) ? std::max(0.f, head_drop) : 0.f;
    return std::min(0.45f, 0.15f + 0.5f * drop);
}

// How much of the body's move this frame followed the head: its part along
// the way to the head, never backwards and never past it. The tracking
// origin moves back by this so the head itself stays where it is.
inline float RoomscaleFollowed(float moved_along, float distance)
{
    if (!std::isfinite(moved_along) || !(distance > 0.f)) return 0.f;
    return std::max(0.f, std::min(moved_along, distance));
}

// Darkness (0..1) over the eyes when the head is held `blocked` metres short
// of where it is (inside a wall): none for a graze, black by 12 cm. Seeing
// the camera stop while the head moves on is worse than a fade.
inline float HeadBlockedFade(float blocked)
{
    if (!std::isfinite(blocked)) return 1.f;
    return std::max(0.f, std::min(1.f, (blocked - 0.02f) / 0.10f));
}

// The eye near plane (engine units): `minimum` while a tracked hand is
// within 45 cm (plus the plane) of the head, pushed out to 10 cm as the
// nearest hand moves away. `closest_hand` in metres (huge: none tracked).
inline float AdaptiveNearPlane(float closest_hand, float minimum, float world_scale)
{
    const float farthest = std::max(minimum, 0.10f * world_scale);
    if (!std::isfinite(closest_hand)) return farthest;
    return std::max(minimum, std::min(farthest, (closest_hand - 0.45f) * world_scale));
}

// Standing up after a seated calibration: the head held more than 20 cm above
// the calibrated eye for 2 s is not a stretch or a jump, so the eye height is
// taken again there. Ducking (below) never re-calibrates: that is a crouch.
// For the few seconds after a calibration or recenter (Aligned), any rise is
// taken at once: a head lowered while recentering (looking down at the
// button) had made that the standing eye, and straightening up less than
// 20 cm left the in-game head that much too high for good. Step's true asks
// for the eye height to be taken where the head is now.
constexpr float height_settle_seconds = 3.f;
struct HeightRecalibration
{
    float above = 0.f;
    float settle = 0.f; // seconds of settling left
    void Reset() { above = 0.f; settle = 0.f; }
    void Aligned() { above = 0.f; settle = height_settle_seconds; }
    bool Settling() const { return settle > 0.f; }
    bool Step(bool valid, float head_above_m, float dt)
    {
        const float step = std::max(0.f, std::min(dt, 0.1f));
        if (settle > 0.f)
        {
            settle = std::max(0.f, settle - step);
            // 1 cm: not every tracking tremor.
            if (valid && std::isfinite(head_above_m) && head_above_m > 0.01f) { above = 0.f; return true; }
        }
        if (!valid || !std::isfinite(head_above_m) || head_above_m <= 0.20f) { above = 0.f; return false; }
        above += step;
        if (above < 2.f) return false;
        above = 0.f;
        return true;
    }
};

// Sweep a head volume at bounded intervals, then refine the first collision.
// The callback tests the entire head volume, not just its centre ray.
template<class Blocked> float HeadSweepFraction(float distance, Blocked blocked)
{
    if (blocked(0.f)) return 0.f;
    const int steps = std::max(1, int(std::ceil(distance / 0.025f)));
    float safe = 0;
    for (int step = 1; step <= steps; ++step)
    {
        float next = float(step) / steps;
        if (blocked(next))
        {
            for (int refine = 0; refine < 8; ++refine)
            {
                const float middle = (safe + next) * 0.5f;
                if (blocked(middle)) next = middle; else safe = middle;
            }
            return safe;
        }
        safe = next;
    }
    return 1.f;
}
}
