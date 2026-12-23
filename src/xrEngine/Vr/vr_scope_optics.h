#pragma once
// What a magnified scope shows on its lens in VR, as the game's assets
// define it: its reticle (the flat-screen scope texture from scopes.xml, or
// the texture of a 3D shader scope's eyepiece mesh) and its image (normal,
// night vision, thermal). The game fills it once per sight; the stereo
// renderer applies it to the scope's own view and lens. Engine-free, so the
// rules are unit tested.
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdio>

namespace vr
{
// The scope's image processor. The values are 3DSS's s3ds_image_type.
enum class ScopeImage : int { Normal = 0, NightVision = 1, Thermal = 2, ThermalColor = 3 };
// Where the reticle comes from. Flat: the flat-screen scope window's texture,
// a screen-wide image with the scope circle as tall as it (the lens shows a
// centred square of it). Mesh: a 3D shader scope's eyepiece texture, which
// covers reticle_size times the eyepiece (the lens shows its centre).
// Reflex: a red dot's own reticle seen through a magnifier behind it (an
// EOTech's ring behind its G33): at infinity, its true angle times the power,
// added over the image as the dot adds it over the scene.
enum class ReticleSource : int { None = 0, Flat = 1, Mesh = 2, Reflex = 3 };

struct ScopeOptics
{
    // A game texture file (no extension); null or empty: the plain duplex.
    const char* reticle = nullptr;
    ReticleSource source = ReticleSource::None;
    // Flat only: the reticle's part of the file in texels (x1, y1, x2, y2),
    // when it is a part of a larger sheet.
    bool part = false;
    float rect[4] = {0.f, 0.f, 0.f, 0.f};
    // Flat only: its height for its width (FlatReticleShape), 0 when its
    // texels are square.
    float reticle_shape = 0.f;
    // Mesh only: 3DSS s3ds_reticle_size (logged) and s3ds_reticle_type.
    float reticle_size = 1.f;
    int reticle_type = 0;
    // How much of the reticle texture's height the lens shows
    // (ReticleCrop): its texture spans the sight's flat-screen zoomed field.
    float reticle_crop = 1.f;
    // Reflex only: its texture is an atlas of marks (ReflexAtlas), of which
    // the mark switch shows one.
    bool atlas = false;
    // The lens' shape: its width and height as parts of the larger (the
    // view is rendered for the larger), and whether it is a rectangle (a
    // digital sight's screen) rather than a disc.
    float lens_shape[2] = {1.f, 1.f};
    bool rect_lens = false;
    // The image is multiplied by the lens' colour (3DSS s3ds_lens_color).
    float lens_color[3] = {1.f, 1.f, 1.f};
    ScopeImage image = ScopeImage::Normal;
    // How the lens shows the picture (ScopeFieldTan):
    // - an optical scope's image and reticle are at infinity, seen by the
    //   angle of each ray from the eye, inside a round field stop of
    //   field_tan (the tangent of its half angle), through an exit pupil of
    //   pupil[0] metres (full) to pupil[1] (dark) at eye_relief behind the
    //   eyepiece; field_tan 0: from the lens at eye_relief;
    // - a screen (a digital sight's display, binoculars held to the eyes)
    //   shows them on its surface, edge to edge.
    bool screen = false;
    float field_tan = 0.f;
    float eye_relief = 0.07f;
    float pupil[2] = {0.006f, 0.014f};
    // Which sight asks (the caller's own id: a weapon's object and sight,
    // the binoculars'): the view rendered for one is never shown in another.
    unsigned sight = 0;
};

// What produced the scope view's image: the sight, its image mode and
// whether its own post-process (a flat-screen night-vision effector) ran.
// The lens shows the latest view only while what is asked now is what
// produced it: a sight or mode switch takes the new reticle and optics at
// once, but the view only when it is next rendered, so until then the lens
// is dark glass rather than the new reticle over the previous view.
struct ScopeImageIdentity
{
    unsigned sight = 0;
    ScopeImage image = ScopeImage::Normal;
    bool post = false;
    bool operator==(const ScopeImageIdentity& other) const
    {
        return sight == other.sight && image == other.image && post == other.post;
    }
    bool operator!=(const ScopeImageIdentity& other) const { return !(*this == other); }
};
// The view is live: rendered (ready, within four frames: it is drawn every
// other frame) for the identity asked now, and still asked for (this or the
// last frame). Frames are unsigned and wrap.
inline bool ScopeViewLive(bool rendered, const ScopeImageIdentity& rendered_for, const ScopeImageIdentity& asked,
    unsigned frame, unsigned ready_frame, unsigned request_frame)
{
    return rendered && rendered_for == asked && frame - ready_frame <= 4 && frame - request_frame <= 1;
}

// The part of a reticle texture's height the lens shows: its view_fov of
// the angle the texture spans (ReticleFov). Drawn across the whole lens
// instead, a reticle came out much smaller than on the desktop (the lens
// shows less than the flat-screen scope does).
inline float ReticleCrop(float view_fov, float reticle_fov)
{
    return view_fov > 0.f && reticle_fov > 0.f ? view_fov / reticle_fov : 1.f;
}

// A flat-screen reticle's height for its width as the flat screen shows it:
// a picture width x height units large on the 1024 x 768 the interface
// stretches over a screen of this aspect. A round reticle on a square texture
// is an ellipse there (four to three). 0: not given, its texels are square.
inline float FlatReticleShape(float width, float height, float screen_aspect)
{
    if (width <= 0.f || height <= 0.f || screen_aspect <= 0.f) return 0.f;
    return height / 768.f / (width / 1024.f * screen_aspect);
}

// The lens' shape from its glass (half width, half height): the parts of
// the larger it spans, and a rectangle when one side is 25% longer.
inline void LensShape(float half_width, float half_height, float shape[2], bool& rect)
{
    const float larger = half_width > half_height ? half_width : half_height;
    shape[0] = larger > 0.f ? half_width / larger : 1.f;
    shape[1] = larger > 0.f ? half_height / larger : 1.f;
    const float smaller = half_width < half_height ? half_width : half_height;
    rect = smaller > 0.f && larger > 1.25f * smaller;
}

// A reflex sight's reticle (3DSS parallax reflex shaders): its texture is
// projected at infinity, SCALE / PARALLAX radians across: the shaders
// reflex_reticle_3db and _simple_3db 160 / 1000, reflex_reticle and _simple
// 4 / 20. 0 for any other shader (the plain dot is drawn).
inline float ReflexSpan(const char* shader)
{
    if (!shader || !std::strstr(shader, "reflex_reticle")) return 0.f;
    return std::strstr(shader, "_3db") ? 0.16f : 0.2f;
}
// Whether a reflex reticle texture is an atlas of marks (3DSS mark_adjust:
// the non-_simple shaders), one of which the mark switch shows.
inline bool ReflexAtlas(const char* shader)
{
    return ReflexSpan(shader) > 0.f && !std::strstr(shader, "_simple");
}
// 3DSS mark_adjust: an atlas of count marks in a square grid (the smallest
// side whose square holds them), mark current at column current % side,
// row current / side. Maps a texture coordinate (0..1) into its cell.
inline int MarkSides(int count)
{
    int sides = 1;
    while (sides * sides < count) ++sides;
    return sides;
}
inline void MarkCellUv(float u, float v, int count, int current, float& out_u, float& out_v)
{
    const int sides = MarkSides(count);
    const float x = float(current % sides), y = float(current / sides);
    const auto clamp01 = [](float t) { return t < 0.f ? 0.f : (t > 1.f ? 1.f : t); };
    out_u = (x + clamp01(u)) / float(sides);
    out_v = (y + clamp01(v)) / float(sides);
}
// The angle a 3DSS eyepiece reticle texture spans as the eye sees it, in
// degrees. 3DSS projects it at infinity: its project() moves the texture
// RETICLE_PROJECT (10) times the HUD's attach_scale per radian of view, and
// the texture is s3ds_reticle_size of that, so it spans size / (10 x scale)
// radians whatever the zoom (a PSO-1, 4.4: 25 degrees, the real one's 24
// degree apparent field). A first-focal-plane reticle grows with the power
// (growth: 3DSS's 1 + 0.4 x (power - lowest)). Taken as the eyepiece's
// width instead (1/size of the texture across it), a PSO-1 showed a fifth of
// its reticle.
inline float S3dsReticleSpan(float reticle_size, float attach_scale, float growth = 1.f)
{
    if (!(reticle_size > 0.f)) reticle_size = 1.f;
    if (!(attach_scale > 0.f)) attach_scale = 1.f;
    if (!(growth > 0.f)) growth = 1.f;
    return reticle_size * growth / (10.f * attach_scale) * 57.29578f;
}
// 3DSS's first-focal-plane growth at a power (current_zoom).
inline float S3dsFfpGrowth(float power, float lowest)
{
    return power > lowest ? 1.f + 0.4f * (power - lowest) : 1.f;
}
// A scope's eye relief: where its exit pupil is, behind the eyepiece (a
// PSO-1's 68 mm; most rifle scopes 7-9 cm).
constexpr float scope_eye_relief = 0.07f;
// The field a scope shows, as the tangent of its half angle seen from the
// eye: an optical scope's round field stop fills its eyepiece's narrower
// side at its eye relief (the field is at infinity: it keeps that angle
// wherever the head is, the eyepiece only cutting it off from further
// back); a screen's picture spans its longer side. 0 for no lens.
inline float ScopeFieldTan(float half_width, float half_height, bool screen, float eye_relief = scope_eye_relief)
{
    const float side = screen ? (half_width > half_height ? half_width : half_height) :
        (half_width < half_height ? half_width : half_height);
    return side > 0.f && eye_relief > 0.f ? side / eye_relief : 0.f;
}
// The scope's view, rendered for that field at its power: the field's
// angle over the power (tan(half) / power), in degrees.
inline float ScopeViewFov(float field_tan, float power)
{
    if (!(power > 1.f)) power = 1.f;
    return 2.f * std::atan(field_tan / power) * 57.29578f;
}
// The exit pupil: the objective's light over the power (a 42 mm objective,
// 6 mm across at 7x), 1-3.5 mm as a radius. The eye sees the whole field
// within it and an eye pupil's width (3 mm) more; past that, the side away
// from it shades to dark within a centimetre (the headset's eye is not the
// eye's pupil, so it is not as sharp as a real one).
inline void ExitPupil(float power, float out[2])
{
    if (!(power > 1.f)) power = 1.f;
    float radius = 0.021f / power;
    radius = radius < 0.001f ? 0.001f : (radius > 0.0035f ? 0.0035f : radius);
    out[0] = radius + 0.003f;
    out[1] = radius + 0.013f;
}
// Where the ray from a lens point to the eye crosses the exit pupil's plane,
// in the lens' frame (x right, y up, z along the scope, the eye behind at
// negative z): its distance from the axis. The image is seen along that ray
// only where this is inside the exit pupil (ExitPupil): a head too far back
// loses the field's edge first (a tunnel), one aside gets a crescent of
// shadow, one too close a dark ring.
inline float PupilMiss(const float eye[3], float lens_x, float lens_y, float eye_relief)
{
    const float dx = lens_x - eye[0], dy = lens_y - eye[1], dz = -eye[2];
    if (!(dz > 1e-5f)) return 1e3f;
    const float s = (-eye_relief - eye[2]) / dz;
    const float px = eye[0] + dx * s, py = eye[1] + dy * s;
    return std::sqrt(px * px + py * py);
}
// A glass mesh's outline from its vertices' places across its box (u, v:
// -1..1 at the box's edges): a rectangle has points in its box's corners
// (both near 1), a disc or ellipse none past its diagonal (0.71).
template <class Points>
bool OutlineRectangular(const Points& points, int count)
{
    float corner = 0.f;
    for (int i = 0; i < count; ++i)
    {
        const float u = points[i][0] < 0.f ? -points[i][0] : points[i][0];
        const float v = points[i][1] < 0.f ? -points[i][1] : points[i][1];
        const float m = u < v ? u : v;
        if (m > corner) corner = m;
    }
    return corner > 0.85f;
}

// A variable scope's power ring (the desktop's mouse wheel zoom): its power
// at a fraction 0..1 of the ring's travel, from the lowest to the highest,
// equal turns giving equal ratios (as a real ring's marks are spaced), and
// back. A range of one power (or none) is that power at every fraction.
inline float ZoomPower(float t, float low, float high)
{
    t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
    if (!(low > 0.f) || !(high > low)) return high > 0.f ? high : 1.f;
    return low * std::pow(high / low, t);
}
inline float ZoomFraction(float power, float low, float high)
{
    if (!(low > 0.f) || !(high > low) || !(power > 0.f)) return 1.f;
    const float t = std::log(power / low) / std::log(high / low);
    return t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
}
// The ring's travel over the whole range, in radians: about a third of a
// turn, as far as a wrist turns the ring without letting go.
constexpr float zoom_ring_travel = 2.1f;
// How far a hand turned about an axis between two of its directions, in
// radians: positive clockwise as seen from behind, looking along the axis
// (in the engine's left-handed frame, from up toward right). Only the
// directions' parts square to the axis count; one along the axis turns 0.
inline float TurnAbout(const float axis[3], const float from[3], const float to[3])
{
    const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const float length = std::sqrt(dot(axis, axis));
    if (!(length > 0.f)) return 0.f;
    const float n[3] = {axis[0] / length, axis[1] / length, axis[2] / length};
    const float a_along = dot(from, n), b_along = dot(to, n);
    const float a[3] = {from[0] - n[0] * a_along, from[1] - n[1] * a_along, from[2] - n[2] * a_along};
    const float b[3] = {to[0] - n[0] * b_along, to[1] - n[1] * b_along, to[2] - n[2] * b_along};
    if (dot(a, a) < 1e-8f || dot(b, b) < 1e-8f) return 0.f;
    const float cross[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    return -std::atan2(dot(cross, n), dot(a, b));
}
// The detent a ring of `steps` steps sits nearest at fraction t (0..steps);
// one step or none has no detents between its ends (0).
inline int ZoomDetent(float t, int steps)
{
    if (steps < 2) return 0;
    t = t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
    return int(t * float(steps) + 0.5f);
}

// 3DSS s3ds_reticle_type values the lens draws by their channels; any other
// is drawn as an ordinary reticle (colour and alpha).
enum : int
{
    ReticleLed = 1, ReticleLedMasked = 2, ReticleAcog = 3, ReticleSpecter = 4, ReticleScreen = 6,
    ReticleFlatScreen = 8, ReticleDfp = 9
};

inline ScopeImage ScopeImageFromType(int type)
{
    return type >= 1 && type <= 3 ? ScopeImage(type) : ScopeImage::Normal;
}
inline const char* ScopeImageName(ScopeImage image)
{
    static const char* const names[] = {"normal", "night vision", "thermal", "thermal (colour)"};
    const int index = int(image);
    return index >= 0 && index < 4 ? names[index] : "normal";
}
inline const char* ReticleSourceName(ReticleSource source)
{
    static const char* const names[] = {"none (plain crosshair)", "flat-screen scope texture", "3D scope eyepiece",
        "red dot through the magnifier"};
    const int index = int(source);
    return index >= 0 && index < 4 ? names[index] : names[0];
}

// A 3D scope eyepiece with no reticle of its own: 3DSS gives a magnifier
// (a G33 behind an EOTech) the blank texture, and the dot's reticle is seen
// through it.
inline bool BlankReticle(const char* texture)
{
    if (!texture || !*texture) return true;
    const size_t length = std::strlen(texture);
    return length >= 5 && !std::strcmp(texture + length - 5, "blank") &&
        (length == 5 || texture[length - 6] == '\\' || texture[length - 6] == '/');
}

// The crop (the part of a reticle texture's height across the field) of a
// red dot's reticle seen through a magnifier: the reticle spans span radians
// of the scene (its own true angle, across the texture), the eye sees that
// power times larger, and the field is field_tan (apparent, half angle).
inline float MagnifiedReflexCrop(float field_tan, float power, float span)
{
    const float half = std::tan(0.5f * span) * (power > 1.f ? power : 1.f);
    return half > 1e-4f ? field_tan / half : 1.f;
}

// The texture coordinate a lens coordinate (0..1 across the eyepiece) has on
// a 3DSS reticle texture of the given size (3DSS project(): the eyepiece
// shows the middle 1/size of the texture).
inline float ReticleCropUv(float uv, float size)
{
    if (size <= 0.f) size = 1.f;
    return (uv + (size - 1.f) * 0.5f) / size;
}

// 3DSS's sight section for a weapon section (z_3d_scopes.script
// get_sight_section, without modular attachments): the section itself when
// it has no parent_section, else the part after "<parent>_" (wpn_ak74m_ps01
// with parent wpn_ak74m: ps01). Writes at most size-1 chars; false when none.
inline bool S3dsSightSection(const char* section, const char* parent, char* out, size_t size)
{
    if (!section || !out || !size) return false;
    *out = 0;
    const size_t length = std::strlen(section);
    const size_t parent_length = parent ? std::strlen(parent) : 0;
    const char* sight = section;
    if (parent_length && parent_length != length)
    {
        if (parent_length + 1 >= length) return false;
        sight = section + parent_length + 1;
    }
    std::snprintf(out, size, "%s", sight);
    return *out != 0;
}

// The layers 3DSS reads its keys from, in order (z_3d_scopes.script
// parse_parameters): the weapon's last installed upgrade (the script keeps
// only the last upgrade's value, even when it has none), the weapon section
// (not with modular attachments), the sight section, then s3ds_defaults.
// `has(section, key)` says whether a section names a key. Returns the index of
// the first layer that has it, or -1. Null or empty layers are skipped,
// except the upgrade: once a weapon has upgrades, a key the last one lacks is
// still looked up below it (the script falls through on nil).
template <class Has>
int S3dsLayer(const char* key, const char* const* layers, int count, Has has)
{
    for (int i = 0; i < count; ++i)
        if (layers[i] && *layers[i] && has(layers[i], key)) return i;
    return -1;
}

// "r, g, b" (s3ds_colors' values) into out; false when it is not three numbers.
inline bool ParseColor3(const char* text, float out[3])
{
    if (!text) return false;
    const char* at = text;
    for (int i = 0; i < 3; ++i)
    {
        while (*at == ' ' || *at == '\t' || (i && *at == ',')) ++at;
        char* end = nullptr;
        const float value = std::strtof(at, &end);
        if (end == at) return false;
        out[i] = value;
        at = end;
    }
    return true;
}
}
