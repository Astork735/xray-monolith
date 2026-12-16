#pragma once
// Night-vision goggles in a VR eye. GAMMA's NVG is Beef's (nightvision_gen_1..3.ps,
// night_vision.h, z_beefs_nvgs.script). It works in stages: while the scene is
// lit (combine_1, sky2, pp_blur, combine_2_naa) every pixel inside its tube
// circle is written as night-vision data (brightness in red, lightmap in
// green, albedo in blue), and only nightvision_gen_N turns that green. The
// circle is in screen units: half the image's height across, centred
// horizontally. On a monitor that is a circle in the middle; in an eye of
// about 100 degrees it is nearly all of it, and a cut made only after the
// last stage left the raw red data around the tube (0.8.1).
//
// So each eye's whole render gets its own values (NightVisionPlan): Beef's
// circle just contains the tube. A tube lies on the eye's own axis, 40
// degrees across like a real PVS-14 / PVS-7 / GPNVG tube. Beef's circle is
// always centred horizontally on the image, which in a headset is not the
// eye's axis (the image reaches further to the outer side), so after Beef's
// pass VR keeps only the tubes (vr_night_vision_tubes): an eye looking
// through the goggles sees nothing beside them, all black, whatever Beef's
// surround setting (the user's choice, 0.8.4). An eye with no tube before it
// (a monocular on the other side) sees the plain scene. Two tubes keep
// Beef's side-by-side Gen 2 look in each eye (0.8.6, at the user's request). No engine types, so
// the VR tests compile it.
#include <cmath>

namespace vr
{
// Beef's settings as z_beefs_nvgs.script packs them into the console's
// shader_param_7 and shader_param_8.
struct NightVisionParams
{
    // Tube layout: 10 one centred, 11 one before the left eye, 12 before the
    // right, 20 two, 40 four (panoramic).
    int tubes = 10;
    // The tube's radius in screen heights (0.5 normally).
    float radius = 0.5f;
    // Flipped down: 0 up out of view .. 1 down before the eyes.
    float flip = 1.f;
    // The darkening at the tube's rim, in screen heights.
    float vignette = 0.f;
    // Beyond the tubes: 0 blurred, 1 black, 2 and 3 the plain image.
    int outside = 0;
};

inline float NightVisionFrac(float v) { return v - std::floor(v); }

// shader_param_7: x = flip (1..100).0, y = 0.radius.
// shader_param_8: x = generation.tubes*10, z = vignette*100.glitch, w = gain.mode.
inline NightVisionParams NightVisionFromShaderParams(const float p7[4], const float p8[4])
{
    NightVisionParams p;
    p.tubes = int(std::floor(NightVisionFrac(p8[0]) * 100.f + 0.5f));
    p.radius = NightVisionFrac(p7[1]);
    float flip = std::floor(p7[0]) / 100.f;
    p.flip = flip < 0.f ? 0.f : flip > 1.f ? 1.f : flip;
    p.vignette = std::floor(p8[2]) / 100.f;
    p.outside = int(std::floor(NightVisionFrac(p8[3]) * 10.f + 0.5f));
    return p;
}

// The goggles are on: the script writes generation 1..3, and zero when off.
inline bool NightVisionOn(const float p8[4]) { return std::floor(p8[0]) >= 1.f; }

// The scope's view is seen through the tube: Beef processes all of it. One
// centred tube of 0.9 (beyond the corners of an image up to 1.4:1) flipped
// down, a rim of 0.01 (none would divide by zero in its smoothstep).
// Generation, gain, glitch and mode are kept.
inline void NightVisionWholeImage(float p7[4], float p8[4])
{
    p7[0] = 100.f + NightVisionFrac(p7[0]);
    p7[1] = std::floor(p7[1]) + 0.9f;
    p8[0] = std::floor(p8[0]) + 0.1f;
    p8[2] = 1.f + NightVisionFrac(p8[2]);
}

// A tube's field: 40 degrees across at Beef's usual radius of half a screen
// height, so tan 20 degrees per 0.5.
constexpr float night_vision_tan_per_height = 2.f * 0.36397023f;
// GPNVG-18: 97 degrees across, so the outer tubes' axes are 28.5 degrees out.
constexpr float night_vision_outer_yaw = 0.49741884f;
// Two tubes as Beef draws them (its Gen 2 look): side by side a quarter of
// a screen height either way of the middle, half a height in radius, so
// overlapping in the middle; on the eye's scale about 10.3 degrees either
// way, 60 degrees across and 40 high. Both eyes see the same pair, so it
// fuses into the same figure-eight.
constexpr float night_vision_pair_tan = 0.25f * night_vision_tan_per_height;
// Beef's circle beyond the tube: its own rim darkening (0.01, and 0.03 where
// the scene is written) and a pixel.
constexpr float night_vision_circle_margin = 0.035f;

// An eye's projection (D3D, row vectors): ndc = tangent * m11 + m31, and
// likewise up with m22, m32.
struct NightVisionProjection
{
    float m11 = 1.f, m22 = 1.f, m31 = 0.f, m32 = 0.f;
};

// Beef's coordinates of a direction given as tangents right and up of the
// eye's axis: x in image heights (0.5 the image's middle), y the image's v
// (0 top, 1 bottom).
inline void NightVisionToScreen(const NightVisionProjection& p, float tx, float ty, float& x, float& y)
{
    x = 0.5f + 0.5f * (tx * p.m22 + p.m31 * p.m22 / p.m11);
    y = 0.5f - 0.5f * (ty * p.m22 + p.m32);
}
inline void NightVisionDirection(float tx, float ty, float d[3])
{
    const float l = std::sqrt(tx * tx + ty * ty + 1.f);
    d[0] = tx / l; d[1] = ty / l; d[2] = 1.f / l;
}

// A point on the rim of a tube's field (axis given by its tangents, radius
// an angle) at the angle phi about it; false behind the eye.
inline bool NightVisionRim(float tx, float ty, float radius, float phi, float& rx, float& ry)
{
    float a[3]; NightVisionDirection(tx, ty, a);
    const float ul = std::sqrt(a[2] * a[2] + a[0] * a[0]);
    const float u[3] = {a[2] / ul, 0.f, -a[0] / ul};
    const float v[3] = {a[1] * u[2] - a[2] * u[1], a[2] * u[0] - a[0] * u[2], a[0] * u[1] - a[1] * u[0]};
    const float c = std::cos(radius), s = std::sin(radius), cp = std::cos(phi), sp = std::sin(phi);
    float d[3];
    for (int i = 0; i < 3; ++i) d[i] = a[i] * c + (u[i] * cp + v[i] * sp) * s;
    if (d[2] < 0.05f) return false;
    rx = d[0] / d[2]; ry = d[1] / d[2];
    return true;
}

struct NightVisionTube
{
    float x = 0.f, y = 0.f; // axis, tangents right and up of the eye's axis
};

// What one render (an eye, or the scope's view) does with the goggles on.
struct NightVisionEyePlan
{
    // p7 and p8 stand in for the console's values during the render.
    bool replace = false;
    float p7[4] = {0.f, 0.f, 0.f, 0.f}, p8[4] = {0.f, 0.f, 0.f, 0.f};
    // vr_night_vision_tubes runs after Beef's pass.
    bool pass = false;
    NightVisionTube tube[2];
    int count = 0;
    float radius = 0.f, vignette = 0.f; // angles
    // Beef's circle (for the log and the tests): its centre (v) and radius
    // (heights) about x 0.5, and the image's width over height.
    float centre = 0.5f, circle = 0.f, aspect = 1.f;
};

// eye: 0 left, 1 right, -1 the scope's view.
inline NightVisionEyePlan NightVisionPlan(const float p7[4], const float p8[4], int eye, const NightVisionProjection& projection)
{
    NightVisionEyePlan plan;
    if (!NightVisionOn(p8) || projection.m11 == 0.f || projection.m22 == 0.f) return plan;
    plan.replace = true;
    for (int i = 0; i < 4; ++i) { plan.p7[i] = p7[i]; plan.p8[i] = p8[i]; }
    if (eye < 0)
    {
        NightVisionWholeImage(plan.p7, plan.p8);
        return plan;
    }
    const NightVisionParams p = NightVisionFromShaderParams(p7, p8);
    const bool left = eye == 0;
    int count = 1;
    if ((p.tubes == 11 && !left) || (p.tubes == 12 && left)) count = 0;
    else if (p.tubes == 20 || p.tubes == 40) count = 2;
    if (!count)
    {
        // A monocular before the other eye: this one sees the plain scene
        // (no tube written anywhere, Beef's "no changes" beyond it).
        plan.p8[0] = 0.f;
        plan.p8[3] = std::floor(p8[3]) + 0.3f;
        return plan;
    }
    const float beef_radius = p.radius > 0.05f ? p.radius : 0.05f;
    plan.count = count;
    plan.radius = std::atan(beef_radius * night_vision_tan_per_height);
    plan.vignette = plan.radius * p.vignette / beef_radius;
    if (p.tubes == 20)
    {
        plan.tube[0].x = -night_vision_pair_tan;
        plan.tube[1].x = night_vision_pair_tan;
    }
    else if (count == 2)
    {
        const float yaw = left ? -night_vision_outer_yaw : night_vision_outer_yaw;
        plan.tube[1].x = std::tan(yaw);
    }

    // Beef's circle about x 0.5 holding the tubes' visible part.
    const float aspect = projection.m22 / projection.m11;
    plan.aspect = aspect;
    const int samples = 64;
    float xs[2 * samples], ys[2 * samples];
    int n = 0;
    float y_min = 2.f, y_max = -2.f;
    for (int t = 0; t < count; ++t)
        for (int i = 0; i < samples; ++i)
        {
            float tx, ty;
            if (!NightVisionRim(plan.tube[t].x, plan.tube[t].y, plan.radius, 6.2831853f * float(i) / float(samples), tx, ty))
                continue;
            float x, y;
            NightVisionToScreen(projection, tx, ty, x, y);
            const float x_min = 0.5f - 0.5f * aspect, x_max = 0.5f + 0.5f * aspect;
            x = x < x_min ? x_min : x > x_max ? x_max : x;
            y = y < 0.f ? 0.f : y > 1.f ? 1.f : y;
            xs[n] = x; ys[n] = y; ++n;
            if (y < y_min) y_min = y;
            if (y > y_max) y_max = y;
        }
    if (!n) { plan.count = 0; return plan; }
    // Its centre's height is the flip value in hundredths; from 80 on
    // Beef keeps the circle round.
    float flip_full = std::floor(100.f * (0.5f * (y_min + y_max) + 0.5f) + 0.5f);
    if (flip_full < 80.f) flip_full = 80.f;
    const float centre = flip_full / 100.f - 0.5f;
    float reach = 0.f;
    for (int i = 0; i < n; ++i)
    {
        const float d = std::sqrt((xs[i] - 0.5f) * (xs[i] - 0.5f) + (ys[i] - centre) * (ys[i] - centre));
        if (d > reach) reach = d;
    }
    float circle = reach + night_vision_circle_margin;
    if (circle > 0.99f) circle = 0.99f;
    plan.circle = circle;
    plan.centre = centre;
    plan.p7[1] = circle;
    plan.p8[0] = std::floor(p8[0]) + 0.1f; // one centred circle
    plan.p8[2] = 1.f + NightVisionFrac(p8[2]); // rim 0.01, glitch kept
    plan.p8[3] = std::floor(p8[3]) + 0.1f; // black beyond it, gain kept

    // Flipping, Beef animates its circle (rising and narrowing) and it is the
    // tube; flipped down, VR cuts the tubes on the eyes' axes from it.
    const float flip_script = std::floor(p7[0]);
    if (p.flip < 0.999f)
    {
        float flip = flip_script + flip_full - 100.f;
        plan.p7[0] = flip < 1.f ? 1.f : flip;
        return plan;
    }
    plan.p7[0] = flip_full;
    plan.pass = true;
    return plan;
}
} // namespace vr
