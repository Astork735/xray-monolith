#pragma once
#include "VrVec.h"
#include <cmath>
#include <cfloat>
#include <cstdint>

namespace vr
{
// Body equipment positions: x right, y up, z forward, in metres.
// The visible-body and fallback layouts share the same angles and heights.
// Quick slots stay left-to-right; the PDA and ammo supply keep their belt
// positions for either hand. The remaining role equipment mirrors.
enum BodySlotKind
{
    BodyKnife, BodyGrenade, BodyBolt, BodyBinoculars, BodyDetector, BodyInventory, BodyPda,
    BodyPocket1, BodyPocket2, BodyPocket3, BodyPocket4,
    BodySlotCount
};
inline bool IsPocket(int kind) { return kind >= BodyPocket1 && kind <= BodyPocket4; }

// Belt draws already claim a hand. A knife drawn by inventory, key or save
// gains the same hold only once its tracked holding hand grips it. Keep a
// queued draw's claim until activation lands, and never adopt a knife that
// is already being put away or replaced. Returns true when that hand opens.
// `grip` is the hand closed whether it is tracked or not: losing tracking
// never lets go, only opening the hand does (ticket 04).
inline bool UpdateBeltGrip(int& hand, uint16_t& item, uint16_t active, uint16_t queued,
    uint16_t knife, int knife_hand, const bool* tracked, const bool* grip)
{
    constexpr uint16_t none=uint16_t(-1);
    if (hand>=0 && item!=active && item!=queued) hand=-1;
    if (hand<0 && knife!=none && knife==active && active==queued &&
        knife_hand>=0 && knife_hand<2 && tracked[knife_hand] && grip[knife_hand])
    {
        hand=knife_hand;
        item=knife;
    }
    return hand>=0 && !grip[hand];
}

// Place a model with an arbitrary authored origin at its actual box centre.
// The basis may already include scale and a mirrored body's yaw.
template<class Matrix, class Vector>
inline void CenterBodyModel(Matrix& pose, const Vector& centre, const Vector& target)
{
    const V3 world{pose.i.x*centre.x+pose.j.x*centre.y+pose.k.x*centre.z,
        pose.i.y*centre.x+pose.j.y*centre.y+pose.k.y*centre.z,
        pose.i.z*centre.x+pose.j.z*centre.y+pose.k.z*centre.z};
    pose.c.x=target.x-world.x; pose.c.y=target.y-world.y; pose.c.z=target.z-world.z;
}

// Head position plus a local offset in the yaw frame whose forward is the
// horizontal direction (fx, fz). X-Ray is left-handed: right = up x forward.
inline V3 BodyToWorld(const V3& head, float fx, float fz, const V3& local)
{
    float length = std::sqrt(fx*fx + fz*fz);
    if (!(length > 1e-4f)) { fx = 0.f; fz = 1.f; length = 1.f; }
    fx /= length; fz /= length;
    const float rx = fz, rz = -fx;
    return {head.x + rx*local.x + fx*local.z, head.y + local.y, head.z + rz*local.x + fz*local.z};
}

// Heights above the pelvis and angles around it: zero is forward, positive
// is right. Models rest against the measured outfit; no added forward offset.
struct BodyPlace { float angle, height; };
constexpr float body_slot_margin = 0.07f;
constexpr int BodyPouch = BodySlotCount;
// How far in from its place a slot sits: the PDA lies on the belt, the bolt
// pouch 2 cm closer to the body (its grab point and its pouch).
inline float BodySlotInset(int kind) { return kind==BodyPda ? 0.03f : kind==BodyBolt ? 0.02f : 0.f; }
inline bool BodySlotOnBody(int kind, bool mirrored, BodyPlace& place)
{
    constexpr float deg = 3.14159265f/180.f;
    const float hand = mirrored ? -1.f : 1.f;
    switch (kind)
    {
    case BodyGrenade:    place = {-35.f*deg*hand, 0.20f}; return true;
    case BodyBolt:       place = {35.f*deg*hand, 0.20f}; return true;
    case BodyDetector:   place = {-90.f*deg*hand, 0.24f}; return true;
    case BodyKnife:      place = {90.f*deg*hand, 0.24f}; return true;
    case BodyPda:        place = {0.f, 0.10f}; return true;
    case BodyBinoculars: place = {45.f*deg*hand, 0.48f}; return true;
    // Quick slot numbering stays left-to-right, regardless of weapon hand.
    case BodyPocket1:    place = {-68.f*deg, 0.32f}; return true;
    case BodyPocket2:    place = {-30.f*deg, 0.34f}; return true;
    case BodyPocket3:    place = {30.f*deg, 0.34f}; return true;
    case BodyPocket4:    place = {68.f*deg, 0.32f}; return true;
    // Above the support hand's thigh (the left for a right weapon hand),
    // beside the central belt PDA: it moves across with the weapon hand.
    case BodyPouch:      place = {-55.f*deg*hand, 0.02f}; return true;
    default:             return false;
    }
}

// Without a body mesh, approximate its cross-section around an axis 20 cm
// behind the eyes. Chest width stays fixed; belt width follows hip_width.
// BodySlotAnchor applies shoulder-width scaling to chest and pocket places.
inline V3 BodySlotLocal(int kind, float hip_height, float hip_width = 0.22f, bool mirrored = false)
{
    const float hand=mirrored ? -1.f : 1.f;
    if (kind==BodyInventory) return {-0.18f*hand,-0.10f,-0.17f};
    BodyPlace place;
    if (!BodySlotOnBody(kind,mirrored,place)) return {0.f,0.f,0.f};
    const bool chest=kind==BodyBinoculars;
    const float width=chest ? 0.22f : hip_width;
    const float inset=BodySlotInset(kind);
    return {std::sin(place.angle)*(width-inset),place.height-hip_height,
        std::cos(place.angle)*(0.18f-inset)-0.20f};
}

// Where a held item meets the mouth: the hand's grip centre a little in
// front of and below the eyes, in the head's yaw frame. An item held there
// for mouth_dwell_ms is eaten, drunk or applied.
constexpr float mouth_reach = 0.12f;
constexpr unsigned mouth_dwell_ms = 300;
// Zero means outside the mouth zone. Encode the start as (now + 1),
// decoding before subtraction so an even clock tick cannot underflow.
inline bool MouthDwell(unsigned now, bool inside, unsigned& since)
{
    if (!inside) { since = 0; return false; }
    if (!since) { since = now + 1u; return false; }
    return now - (since - 1u) >= mouth_dwell_ms;
}
inline V3 MouthPoint(const V3& head, float fx, float fz)
{
    return BodyToWorld(head, fx, fz, {0.f, -0.08f, 0.08f});
}

inline float BodyDistance(const V3& a, const V3& b)
{
    return Length(a - b);
}

// How far from a place a hand reaches it: the pockets sit close together
// above the belt, so they take a smaller reach than the belt.
inline float BodySlotReach(int kind, float radius) { return IsPocket(kind) ? radius*0.65f : radius; }

// The nearest available place within reach, or -1 (points indexed by kind).
inline int NearestBodySlot(const V3* points, const bool* available, int count, const V3& hand,
    float radius, float& distance)
{
    int best = -1;
    distance = FLT_MAX;
    for (int i = 0; i < count; ++i)
    {
        if (!available[i]) continue;
        const float d = BodyDistance(points[i], hand);
        if (d <= BodySlotReach(i, radius) && d < distance) { best = i; distance = d; }
    }
    return best;
}
// Which end of a binoculars model is its eyepiece end, from how the game
// shows them in first person (eyepieces toward the camera): view_z is the
// model's +Z along the first-person view. +Z looking away puts the
// eyepieces at -Z (-1), toward the camera at +Z (+1). Held reversed, the
// objectives at the eyes, the binoculars then look at the head and are not
// raised. A first-person pose across the view (or none) gives 0: the end
// nearer the head is taken then, and a reversed hold is not told apart.
inline int BinocularEyepieceEnd(float view_z)
{
    if (view_z>0.3f) return -1;
    if (view_z<-0.3f) return 1;
    return 0;
}
// Binoculars at the eyes: the eyepiece end within reach of the eyes and the
// binoculars looking where the head does. A headset's shell keeps the
// eyepieces 8-12 cm ahead of the eyes. Let go only well beyond that, so the
// view does not flicker at the edge.
constexpr float binocular_raise_reach = 0.17f, binocular_keep_reach = 0.23f;
constexpr float binocular_raise_aligned = 0.80f, binocular_keep_aligned = 0.65f;
inline bool BinocularsAtEyesPolicy(float eyepiece_distance, float alignment, bool raised)
{
    return eyepiece_distance < (raised ? binocular_keep_reach : binocular_raise_reach) &&
        alignment > (raised ? binocular_keep_aligned : binocular_raise_aligned);
}
// The shoulder a long gun hangs on (true: the right). put_side: the shoulder
// it was put on by hand while holstered (0 left, 1 right, -1 none; reset
// when it is drawn, so a gun in the hand follows that hand). Else slot 3's
// gun, with a long gun in the other slot (second), hangs over the off-hand
// shoulder of the handedness setting; any other over the shoulder of the
// hand that holds it (or last held it).
inline bool LongGunShoulderRight(int put_side, bool slot3, bool second, bool hand_right, bool dominant_right)
{
    if (put_side >= 0) return put_side == 1;
    return slot3 && second ? !dominant_right : hand_right;
}
}
