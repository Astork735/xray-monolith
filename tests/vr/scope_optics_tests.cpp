// The scope optics rules (vr_scope_optics.h): which 3DSS layer a key comes
// from, the sight section 3DSS reads, image types, the 3D reticle's crop and
// lens colours.
#include "../../src/xrEngine/Vr/vr_scope_optics.h"
#include <cstring>
#include <map>
#include <set>
#include <string>
#include "check.h"
using namespace vr;

int main()
{
    // Image types: 3DSS's s3ds_image_type; anything else is a normal image.
    CHECK(ScopeImageFromType(0) == ScopeImage::Normal && ScopeImageFromType(1) == ScopeImage::NightVision);
    CHECK(ScopeImageFromType(2) == ScopeImage::Thermal && ScopeImageFromType(3) == ScopeImage::ThermalColor);
    CHECK(ScopeImageFromType(4) == ScopeImage::Normal && ScopeImageFromType(-1) == ScopeImage::Normal);
    CHECK(!std::strcmp(ScopeImageName(ScopeImage::ThermalColor), "thermal (colour)"));
    CHECK(!std::strcmp(ReticleSourceName(ReticleSource::Mesh), "3D scope eyepiece"));
    CHECK(!std::strcmp(ReticleSourceName(ReticleSource::Reflex), "red dot through the magnifier"));
    // 3DSS's magnifier eyepiece texture, not a reticle; a real one is.
    CHECK(BlankReticle("wpn\\scope_reticles\\blank"));
    CHECK(BlankReticle(""));
    CHECK(BlankReticle(nullptr));
    CHECK(!BlankReticle("wpn\\scope_reticles\\leupold_devo"));
    CHECK(!BlankReticle("wpn\\scope_reticles\\notblank"));
    // An EOTech ring (160 mrad across) through a 3x magnifier in a field of
    // tan 0.136: the texture's half (80 mrad) is 0.24 apparent, so the field
    // shows 0.57 of it; at no power, more of it than the field.
    CHECK(std::fabs(MagnifiedReflexCrop(0.136f, 3.f, 0.16f) - 0.136f / (std::tan(0.08f) * 3.f)) < 1e-5f);
    CHECK(MagnifiedReflexCrop(0.136f, 3.f, 0.16f) < MagnifiedReflexCrop(0.136f, 1.f, 0.16f));
    CHECK(MagnifiedReflexCrop(0.1f, 3.f, 0.f) == 1.f);

    // The 3DSS crop: a size 4 reticle shows its middle quarter across the
    // eyepiece; size 1 the whole texture; a bad size counts as 1.
    CHECK(Near(ReticleCropUv(0.f, 4.f), 0.375f) && Near(ReticleCropUv(1.f, 4.f), 0.625f));
    CHECK(Near(ReticleCropUv(0.5f, 4.f), 0.5f) && Near(ReticleCropUv(0.5f, 3.6f), 0.5f));
    CHECK(Near(ReticleCropUv(0.f, 1.f), 0.f) && Near(ReticleCropUv(1.f, 1.f), 1.f));
    CHECK(Near(ReticleCropUv(0.25f, 0.f), 0.25f));

    // The sight section: the part after "<parent>_", or the section itself
    // without a parent (or with itself as parent).
    char sight[64];
    CHECK(S3dsSightSection("wpn_ak74m_ps01", "wpn_ak74m", sight, sizeof(sight)) && !std::strcmp(sight, "ps01"));
    CHECK(S3dsSightSection("wpn_9a91_pso1", "wpn_9a91", sight, sizeof(sight)) && !std::strcmp(sight, "pso1"));
    CHECK(S3dsSightSection("wpn_svd", nullptr, sight, sizeof(sight)) && !std::strcmp(sight, "wpn_svd"));
    CHECK(S3dsSightSection("wpn_svd", "wpn_svd", sight, sizeof(sight)) && !std::strcmp(sight, "wpn_svd"));
    CHECK(!S3dsSightSection("wpn_svd", "wpn_svd_long", sight, sizeof(sight)) && !*sight);
    char tiny[4];
    CHECK(S3dsSightSection("wpn_ak74m_ps01", "wpn_ak74m", tiny, sizeof(tiny)) && !std::strcmp(tiny, "ps0"));

    // Layers: the last upgrade, the weapon, the sight, the defaults, in that
    // order; empty or missing layers skipped.
    std::map<std::string, std::set<std::string>> ini = {
        {"up_scope_thermal", {"s3ds_image_type"}},
        {"wpn_ak74m_ps01", {"s3ds_reticle_size"}},
        {"ps01", {"s3ds_reticle_size", "s3ds_reticle_type", "s3ds_image_type"}},
        {"s3ds_defaults", {"s3ds_reticle_size", "s3ds_reticle_type", "s3ds_image_type", "s3ds_lens_color"}}};
    const auto has = [&](const char* section, const char* key)
    {
        const auto found = ini.find(section);
        return found != ini.end() && found->second.count(key) > 0;
    };
    const char* layers[4] = {"up_scope_thermal", "wpn_ak74m_ps01", "ps01", "s3ds_defaults"};
    CHECK(S3dsLayer("s3ds_image_type", layers, 4, has) == 0);
    CHECK(S3dsLayer("s3ds_reticle_size", layers, 4, has) == 1);
    CHECK(S3dsLayer("s3ds_reticle_type", layers, 4, has) == 2);
    CHECK(S3dsLayer("s3ds_lens_color", layers, 4, has) == 3);
    CHECK(S3dsLayer("s3ds_ffp", layers, 4, has) == -1);
    // No upgrade, and modular attachments (no weapon layer).
    const char* modular[4] = {"", nullptr, "ps01", "s3ds_defaults"};
    CHECK(S3dsLayer("s3ds_image_type", modular, 4, has) == 2);
    CHECK(S3dsLayer("s3ds_reticle_size", modular, 4, has) == 2);
    CHECK(S3dsLayer("s3ds_lens_color", modular, 4, has) == 3);

    // Lens colours as s3ds_colors writes them.
    float rgb[3] = {0.f, 0.f, 0.f};
    CHECK(ParseColor3("1, 0.95, 0.9", rgb) && Near(rgb[0], 1.f) && Near(rgb[1], 0.95f) && Near(rgb[2], 0.9f));
    CHECK(ParseColor3(" 0.8 ,0.9,1", rgb) && Near(rgb[0], 0.8f) && Near(rgb[2], 1.f));
    CHECK(!ParseColor3("1, 0.9", rgb) && !ParseColor3("lens_clear", rgb) && !ParseColor3(nullptr, rgb));

    // The reticle at its own angle: a lens showing 2.4 degrees of a reticle
    // drawn for a 4.8 degree flat-screen field shows half its height.
    CHECK(Near(ReticleCrop(2.4f, 4.8f), 0.5f) && Near(ReticleCrop(6.f, 4.f), 1.5f));
    CHECK(Near(ReticleCrop(0.f, 4.f), 1.f) && Near(ReticleCrop(2.f, 0.f), 1.f));

    // Lens shapes: a round eyepiece; a digital sight's screen (rectangle).
    float shape[2];
    bool rect = true;
    LensShape(0.017f, 0.017f, shape, rect);
    CHECK(!rect && Near(shape[0], 1.f) && Near(shape[1], 1.f));
    LensShape(0.03f, 0.018f, shape, rect);
    CHECK(rect && Near(shape[0], 1.f) && Near(shape[1], 0.6f));
    LensShape(0.02f, 0.022f, shape, rect);
    CHECK(!rect && Near(shape[1], 1.f) && Near(shape[0], 0.02f / 0.022f));
    LensShape(0.f, 0.f, shape, rect);
    CHECK(!rect && Near(shape[0], 1.f));

    // Reflex reticles: 3DSS's parallax reflex shaders, SCALE / PARALLAX.
    CHECK(Near(ReflexSpan("models\\reflex_reticle_3db"), 0.16f));
    CHECK(Near(ReflexSpan("models\\reflex_reticle_simple_3db"), 0.16f));
    CHECK(Near(ReflexSpan("models\\reflex_reticle"), 0.2f) && Near(ReflexSpan("models\\reflex_reticle_simple"), 0.2f));
    CHECK(ReflexSpan("models\\reflex_lens") == 0.f && ReflexSpan("models\\lfo_light_dot_weapons") == 0.f);
    CHECK(ReflexSpan(nullptr) == 0.f);

    // Atlases of marks: the non-_simple reflex shaders.
    CHECK(ReflexAtlas("models\\reflex_reticle_3db") && ReflexAtlas("models\\reflex_reticle"));
    CHECK(!ReflexAtlas("models\\reflex_reticle_simple_3db") && !ReflexAtlas("models\\reflex_lens"));
    // 3DSS mark_adjust: 6 marks in a 3x3 grid, mark 4 at column 1, row 1.
    CHECK(MarkSides(1) == 1 && MarkSides(2) == 2 && MarkSides(4) == 2 && MarkSides(6) == 3 && MarkSides(10) == 4);
    float mu = 0.f, mv = 0.f;
    MarkCellUv(0.5f, 0.5f, 6, 4, mu, mv);
    CHECK(Near(mu, 0.5f) && Near(mv, 0.5f));
    MarkCellUv(0.f, 1.f, 6, 2, mu, mv);
    CHECK(Near(mu, 2.f / 3.f) && Near(mv, 1.f / 3.f));
    MarkCellUv(1.5f, -0.5f, 4, 1, mu, mv);   // clamped to its own cell
    CHECK(Near(mu, 1.f) && Near(mv, 0.f));

    // A 3DSS reticle's span as the eye sees it: size / (10 x attach_scale)
    // radians; a PSO-1 (4.4) 25.2 degrees, half that at attach_scale 2.
    CHECK(Near(S3dsReticleSpan(4.4f, 1.f), 25.21f, 0.01f) && Near(S3dsReticleSpan(4.4f, 2.f), 12.605f, 0.01f));
    CHECK(Near(S3dsReticleSpan(0.f, 0.f), 5.73f, 0.01f) && Near(S3dsReticleSpan(1.f, 1.f, 2.f), 11.46f, 0.01f));
    CHECK(Near(S3dsFfpGrowth(6.f, 3.f), 2.2f) && Near(S3dsFfpGrowth(3.f, 3.f), 1.f) && Near(S3dsFfpGrowth(2.f, 3.f), 1.f));
    // The field: a round scope's narrower side at 7 cm eye relief, a screen's
    // longer side; a PSO's 2.7 cm eyepiece 21.8 degrees, which shows 86% of
    // its reticle texture (the reticle, 80% of it, fits).
    CHECK(Near(ScopeFieldTan(0.0135f, 0.0135f, false), 0.19286f) && ScopeFieldTan(0.f, 0.01f, false) == 0.f);
    CHECK(Near(ScopeFieldTan(0.02f, 0.012f, false), 0.012f / 0.07f) && Near(ScopeFieldTan(0.02f, 0.012f, true), 0.02f / 0.07f));
    const float pso_field = 2.f * std::atan(ScopeFieldTan(0.0135f, 0.0135f, false)) * 57.29578f;
    CHECK(Near(pso_field, 21.83f, 0.02f) && Near(ReticleCrop(pso_field, S3dsReticleSpan(4.4f, 1.f)), 0.866f, 0.002f));
    // Its view at 4x: a quarter of the field's tangent.
    CHECK(Near(ScopeViewFov(0.2f, 4.f), 2.f * std::atan(0.05f) * 57.29578f) && Near(ScopeViewFov(0.2f, 0.5f), 22.62f, 0.01f));
    // Exit pupil: 21 mm / power, 1-3.5 mm; full 3 mm past it, dark 13 mm.
    float pupil[2];
    ExitPupil(4.f, pupil);
    CHECK(Near(pupil[0], 0.0035f + 0.003f) && Near(pupil[1], 0.0035f + 0.013f));
    ExitPupil(10.f, pupil);
    CHECK(Near(pupil[0], 0.0021f + 0.003f));
    // The ray to the eye at the exit pupil: an eye on it sees every point
    // through it; 5 cm too far back, the edge of a 2.7 cm lens misses by
    // 5.6 mm (a tunnel); 1 cm aside, every ray misses by 1 cm.
    const float at_pupil[3] = {0.f, 0.f, -0.07f}, far_back[3] = {0.f, 0.f, -0.12f}, aside[3] = {0.01f, 0.f, -0.07f};
    CHECK(Near(PupilMiss(at_pupil, 0.0135f, 0.f, 0.07f), 0.f) && Near(PupilMiss(at_pupil, 0.f, 0.01f, 0.07f), 0.f));
    CHECK(Near(PupilMiss(far_back, 0.0135f, 0.f, 0.07f), 0.0135f * 0.05f / 0.12f) && Near(PupilMiss(far_back, 0.f, 0.f, 0.07f), 0.f));
    CHECK(Near(PupilMiss(aside, 0.f, 0.f, 0.07f), 0.01f) && Near(PupilMiss(aside, 0.0135f, 0.f, 0.07f), 0.01f));
    const float in_front[3] = {0.f, 0.f, 0.01f};
    CHECK(PupilMiss(in_front, 0.f, 0.f, 0.07f) > 100.f);
    // Outlines: a disc's points (none past the diagonal) and a rectangle's.
    float disc[16][2], box[4][2] = {{-1.f, -1.f}, {1.f, -1.f}, {1.f, 1.f}, {-1.f, 1.f}};
    for (int k = 0; k < 16; ++k) { disc[k][0] = std::cos(k * 0.3927f); disc[k][1] = std::sin(k * 0.3927f); }
    CHECK(!OutlineRectangular(disc, 16) && OutlineRectangular(box, 4) && !OutlineRectangular(box, 0));

    // A variable scope's power ring: ends, equal ratios, back again.
    CHECK(Near(ZoomPower(0.f, 3.f, 12.f), 3.f) && Near(ZoomPower(1.f, 3.f, 12.f), 12.f));
    CHECK(Near(ZoomPower(0.5f, 3.f, 12.f), 6.f) && Near(ZoomPower(2.f, 3.f, 12.f), 12.f));
    CHECK(Near(ZoomPower(0.5f, 4.f, 4.f), 4.f) && Near(ZoomPower(0.5f, 0.f, 4.f), 4.f));
    CHECK(Near(ZoomFraction(6.f, 3.f, 12.f), 0.5f) && Near(ZoomFraction(1.f, 3.f, 12.f), 0.f));
    CHECK(Near(ZoomFraction(20.f, 3.f, 12.f), 1.f) && Near(ZoomFraction(5.f, 5.f, 5.f), 1.f));
    CHECK(Near(ZoomFraction(ZoomPower(0.3f, 1.5f, 6.f), 1.5f, 6.f), 0.3f));
    // Turning about the bore (+z), seen from behind: up to right is
    // clockwise (+90 degrees), back is -90; along the axis turns nothing.
    const float bore[3] = {0.f, 0.f, 1.f}, up[3] = {0.f, 1.f, 0.f}, right[3] = {1.f, 0.f, 0.f};
    const float tilted[3] = {1.f, 0.f, 0.5f}, along[3] = {0.f, 0.f, 1.f};
    CHECK(Near(TurnAbout(bore, up, right), 1.5707964f) && Near(TurnAbout(bore, right, up), -1.5707964f));
    CHECK(Near(TurnAbout(bore, up, tilted), 1.5707964f) && Near(TurnAbout(bore, up, along), 0.f));
    const float down[3] = {0.f, -2.f, 0.f}, slanted[3] = {0.f, 0.f, 3.f};
    CHECK(Near(std::fabs(TurnAbout(bore, up, down)), 3.1415927f) && Near(TurnAbout(slanted, up, right), 1.5707964f));
    // Detents: 4 steps, nearest; one step has none between its ends.
    CHECK(ZoomDetent(0.f, 4) == 0 && ZoomDetent(0.3f, 4) == 1 && ZoomDetent(0.4f, 4) == 2 && ZoomDetent(1.f, 4) == 4);
    CHECK(ZoomDetent(0.6f, 1) == 0 && ZoomDetent(0.6f, 0) == 0 && ZoomDetent(1.5f, 3) == 3);

    // A default ScopeOptics is the plain duplex over a normal image.
    const ScopeOptics plain;
    CHECK(!plain.reticle && plain.source == ReticleSource::None && plain.image == ScopeImage::Normal);
    CHECK(Near(plain.reticle_size, 1.f) && Near(plain.lens_color[1], 1.f));
    std::printf("PASS: VR scope optics\n");
    return 0;
}
