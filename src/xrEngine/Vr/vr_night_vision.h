#pragma once
// Night-vision goggles in a VR eye. GAMMA's NVG look is Beef's shader
// (nightvision_gen_1..3.ps, z_beefs_nvgs.script). It masks the image to its
// tubes in screen units: a circle of half the screen's height, which on a
// monitor is the vertical field, but in a VR eye (about 100 degrees) nearly
// all of it. In an eye the shader processes the whole image and VR masks it
// by angle instead (vr_night_vision_tubes): each tube is a real one's field
// on the eye's own axis. No engine types, so the VR tests compile it.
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

// shader_param_7: x = flip (1..100).0, y = 0.radius tenths.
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

// What the shader is given in an eye so that it processes all of it: one
// centred tube of 0.9 (beyond the corners of an eye image up to 1.4:1) flipped down, a rim of 0.01
// (none would divide by zero in its smoothstep). Generation, gain, glitch and
// mode are kept.
inline void NightVisionWholeImage(float p7[4], float p8[4])
{
    p7[0] = 100.f + NightVisionFrac(p7[0]);
    p7[1] = std::floor(p7[1]) + 0.9f;
    p8[0] = std::floor(p8[0]) + 0.1f;
    p8[2] = 1.f + NightVisionFrac(p8[2]);
}

// A tube's field: 40 degrees across (PVS-14, PVS-7, each GPNVG-18 tube) at
// Beef's usual radius of half a screen height, so tan 20 degrees per 0.5.
constexpr float night_vision_tan_per_height = 2.f * 0.36397023f;

struct NightVisionTube
{
    float x = 0.f, y = 0.f; // centre, tangent right and up of the eye's axis
};

struct NightVisionEye
{
    NightVisionTube tube[2];
    int count = 0;
    float radius = 0.f;   // tangent
    float vignette = 0.f; // tangent
};

// The tubes one eye (0 left, 1 right) looks through. A binocular or the
// centred tube lies on each eye's axis, so both fuse it into one circle; a
// tube offset to one side is before that eye only; four are two per eye, the
// outer one turned outwards as far as Beef's screen spacing (0.25 heights).
// top is the tangent of the eye's upper edge: flipped up, a tube rises until
// it is out of view, as on the desktop.
inline NightVisionEye NightVisionTubes(const NightVisionParams& p, int eye, float top)
{
    NightVisionEye e;
    e.radius = p.radius * night_vision_tan_per_height;
    e.vignette = p.vignette * night_vision_tan_per_height;
    const float up = (1.f - p.flip) * (top + e.radius);
    const bool left = eye == 0;
    switch (p.tubes)
    {
    case 11: e.count = left ? 1 : 0; break;
    case 12: e.count = left ? 0 : 1; break;
    case 40:
        e.count = 2;
        e.tube[1].x = (left ? -0.25f : 0.25f) * night_vision_tan_per_height;
        break;
    default: e.count = 1; break; // 10, 20 and anything newer
    }
    for (int i = 0; i < e.count; ++i) e.tube[i].y = up;
    return e;
}
} // namespace vr
