// Night-vision tubes in a VR eye (vr_night_vision.h): Beef's packed console
// values, what the shader is given, and each eye's tubes.
#include "../../src/xrEngine/Vr/vr_night_vision.h"
#include <cmath>
#include "check.h"
using namespace vr;


int main()
{
    // Gen 1, one centred tube, gain 1.5, vignette 0.1, glitch 0, mode 1
    // (black outside); flipped down, radius 0.5.
    const float p7[4] = {100.0f, 0.5f, 0.f, 0.f};
    const float p8[4] = {1.10f, 15.5f, 10.0f, 15.1f};
    NightVisionParams p = NightVisionFromShaderParams(p7, p8);
    CHECK(p.tubes == 10);
    CHECK(Near(p.radius, 0.5f));
    CHECK(Near(p.flip, 1.f));
    CHECK(Near(p.vignette, 0.1f));
    CHECK(p.outside == 1);
    // The other layouts and modes as the script writes them.
    const float left[4] = {1.11f, 0.f, 0.f, 10.0f}, right[4] = {1.12f, 0.f, 0.f, 10.2f};
    const float two[4] = {2.20f, 0.f, 0.f, 10.3f}, four[4] = {3.40f, 0.f, 0.f, 10.0f};
    CHECK(NightVisionFromShaderParams(p7, left).tubes == 11 && NightVisionFromShaderParams(p7, left).outside == 0);
    CHECK(NightVisionFromShaderParams(p7, right).tubes == 12 && NightVisionFromShaderParams(p7, right).outside == 2);
    CHECK(NightVisionFromShaderParams(p7, two).tubes == 20 && NightVisionFromShaderParams(p7, two).outside == 3);
    CHECK(NightVisionFromShaderParams(p7, four).tubes == 40);
    // Flipping up: 1 is the script's "all the way up".
    const float up7[4] = {1.0f, 0.5f, 0.f, 0.f};
    CHECK(Near(NightVisionFromShaderParams(up7, p8).flip, 0.01f));

    // The shader in an eye: everything inside one centred tube, its rim
    // nonzero; generation, gain, glitch and mode kept.
    float s7[4] = {37.f, 0.5f, 0.f, 0.f}, s8[4] = {2.20f, 15.5f, 30.3f, 15.1f};
    NightVisionWholeImage(s7, s8);
    NightVisionParams whole = NightVisionFromShaderParams(s7, s8);
    CHECK(whole.tubes == 10 && Near(whole.radius, 0.9f) && Near(whole.flip, 1.f));
    CHECK(Near(whole.vignette, 0.01f) && whole.outside == 1);
    CHECK(Near(std::floor(s8[0]), 2.f) && Near(s8[1], 15.5f) && Near(NightVisionFrac(s8[2]), 0.3f));
    // 0.9 is beyond the corners of an eye image up to 1.4:1 (its aspect-corrected
    // corner is at 0.86 then; per-eye images are about square).
    CHECK(std::sqrt(0.7f * 0.7f + 0.5f * 0.5f) < 0.9f);

    // A centred tube: 40 degrees across on each eye's axis.
    NightVisionEye e0 = NightVisionTubes(p, 0, 1.1f), e1 = NightVisionTubes(p, 1, 1.1f);
    CHECK(e0.count == 1 && e1.count == 1);
    CHECK(Near(std::atan(e0.radius) * 2.f, 40.f * 3.14159265f / 180.f));
    CHECK(Near(e0.tube[0].x, 0.f) && Near(e0.tube[0].y, 0.f) && Near(e1.tube[0].x, 0.f));
    CHECK(Near(e0.vignette, 0.1f * night_vision_tan_per_height));
    // One tube before an eye: that eye only.
    p.tubes = 11;
    CHECK(NightVisionTubes(p, 0, 1.1f).count == 1 && NightVisionTubes(p, 1, 1.1f).count == 0);
    p.tubes = 12;
    CHECK(NightVisionTubes(p, 0, 1.1f).count == 0 && NightVisionTubes(p, 1, 1.1f).count == 1);
    // Binocular: one tube on each eye's axis.
    p.tubes = 20;
    CHECK(NightVisionTubes(p, 0, 1.1f).count == 1 && Near(NightVisionTubes(p, 1, 1.1f).tube[0].x, 0.f));
    // Four: an outer tube turned outwards per eye.
    p.tubes = 40;
    e0 = NightVisionTubes(p, 0, 1.1f); e1 = NightVisionTubes(p, 1, 1.1f);
    CHECK(e0.count == 2 && e0.tube[1].x < 0.f && e1.tube[1].x > 0.f && Near(e0.tube[0].x, 0.f));
    CHECK(Near(e1.tube[1].x, 0.25f * night_vision_tan_per_height));
    // Flipped up: the tube's bottom at the eye's upper edge; half way, half
    // as far.
    p.tubes = 10; p.flip = 0.f;
    e0 = NightVisionTubes(p, 0, 1.1f);
    CHECK(Near(e0.tube[0].y - e0.radius, 1.1f));
    p.flip = 0.5f;
    CHECK(Near(NightVisionTubes(p, 0, 1.1f).tube[0].y, 0.5f * (1.1f + e0.radius)));
    return 0;
}
