#pragma once
// The small controls a model draws but has no bone for: an AR-15's bolt catch
// paddle and the fire selector. Such a part is a piece of the mesh joined to
// nothing else, and VR draws it moved about its own pin or boss
// (vr_move_mesh_part). An AR's catch and selector are found here by their
// size and place beside the trigger; any other selector is the piece its
// model's line in vr_fire_selectors.ltx names, with where each fire mode has
// it. Whatever does not fit is left as it is drawn.
// Engine-free, so the rules are unit tested (tests/vr/small_parts_tests.cpp).
//
// Model space: x to the weapon's right, y up, z forward, in metres.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include "VrContactField.h"

namespace vr
{
// Triangles joined by shared corners, whatever their normals or texture.
struct MeshPiece
{
    std::vector<Tri> tris;
    V3 lo, hi;
    V3 Size() const { return hi - lo; }
    V3 Centre() const { return (lo + hi) * 0.5f; }
};

inline std::vector<MeshPiece> MeshPieces(const std::vector<Tri>& tris)
{
    struct Key
    {
        int32_t x, y, z;
        bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; }
    };
    struct Hash
    {
        size_t operator()(const Key& k) const
        {
            uint64_t h = uint32_t(k.x) * 0x9E3779B97F4A7C15ull;
            h = (h ^ (h >> 29) ^ uint32_t(k.y)) * 0xBF58476D1CE4E5B9ull;
            h = (h ^ (h >> 31) ^ uint32_t(k.z)) * 0x94D049BB133111EBull;
            return size_t(h ^ (h >> 30));
        }
    };
    const auto cell = [](float v) { return int32_t(std::lround(v * 1e5f)); };
    std::unordered_map<Key, unsigned, Hash> ids;
    ids.reserve(tris.size() * 2);
    std::vector<unsigned> parent, first(tris.size());
    const auto find = [&](unsigned a)
    {
        while (parent[a] != a) a = parent[a] = parent[parent[a]];
        return a;
    };
    for (size_t t = 0; t < tris.size(); ++t)
    {
        unsigned corner[3];
        const V3* p[3] = {&tris[t].a, &tris[t].b, &tris[t].c};
        for (int i = 0; i < 3; ++i)
        {
            const auto at = ids.emplace(Key{cell(p[i]->x), cell(p[i]->y), cell(p[i]->z)}, unsigned(parent.size()));
            if (at.second) parent.push_back(unsigned(parent.size()));
            corner[i] = at.first->second;
        }
        parent[find(corner[1])] = find(corner[0]);
        parent[find(corner[2])] = find(corner[0]);
        first[t] = corner[0];
    }
    std::vector<MeshPiece> out;
    std::unordered_map<unsigned, size_t> slot;
    for (size_t t = 0; t < tris.size(); ++t)
    {
        const auto at = slot.emplace(find(first[t]), out.size());
        if (at.second)
        {
            out.emplace_back();
            out.back().lo = out.back().hi = tris[t].a;
        }
        MeshPiece& piece = out[at.first->second];
        piece.tris.push_back(tris[t]);
        for (const V3* p : {&tris[t].a, &tris[t].b, &tris[t].c})
        {
            piece.lo = Min(piece.lo, *p);
            piece.hi = Max(piece.hi, *p);
        }
    }
    return out;
}

// The corners of what moves, each once: how the renderer knows them again.
inline std::vector<V3> PiecePoints(const std::vector<MeshPiece>& pieces)
{
    std::vector<V3> out;
    for (const MeshPiece& piece : pieces)
        for (const Tri& t : piece.tris) { out.push_back(t.a); out.push_back(t.b); out.push_back(t.c); }
    std::sort(out.begin(), out.end(), PointBefore);
    out.erase(std::unique(out.begin(), out.end(),
        [](const V3& a, const V3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }), out.end());
    return out;
}

// The same parts among all of the model's pieces. A corner may hang on
// another bone than its triangle (the PP-19 Bizon's selector is skinned to
// two): the piece one bone shows is then only half of it, and moved alone it
// stretches. None if what they belong to is really larger.
inline std::vector<MeshPiece> WholePieces(const std::vector<MeshPiece>& all, const std::vector<MeshPiece>& part)
{
    std::vector<MeshPiece> out;
    for (const MeshPiece& piece : all)
    {
        const MeshPiece* of = nullptr;
        for (const MeshPiece& p : part)
        {
            if (piece.lo.x > p.hi.x || p.lo.x > piece.hi.x || piece.lo.y > p.hi.y || p.lo.y > piece.hi.y ||
                piece.lo.z > p.hi.z || p.lo.z > piece.hi.z) continue;
            const std::vector<V3> points = PiecePoints({p});
            for (const Tri& t : piece.tris)
                for (const V3* c : {&t.a, &t.b, &t.c})
                    if (!of && std::binary_search(points.begin(), points.end(), *c, PointBefore)) of = &p;
            if (of) break;
        }
        if (!of) continue;
        const V3 grown = piece.Size() - of->Size();
        if (std::max(grown.x, std::max(grown.y, grown.z)) > 0.003f) return {};
        out.push_back(piece);
    }
    return out;
}

// ---------------------------------------------------------------------------
// The bolt catch: a paddle on the receiver's left, ahead of the trigger and
// above the rear of the magazine well, taller than deep, on a pin along the
// weapon.
constexpr float catch_held_deg = 10.f;     // its top out from the receiver, the bolt held open
constexpr float catch_pressed_deg = -3.f;  // and in, as it is slapped

struct CatchPart
{
    bool found = false;
    std::vector<MeshPiece> pieces;
    V3 pin;    // a point on its axis
    V3 press;  // the middle of the paddle's outer face above the pin, where a hand slaps it
};

inline bool CatchPaddle(const V3& size)
{
    return size.y >= 0.020f && size.y <= 0.037f && size.z >= 0.005f && size.z <= 0.0165f &&
        size.y >= 1.7f * size.z && size.x <= 0.0095f;
}

// The axis of a paddle filling this box: a third of the way up, 5 mm in from
// its outer face at most.
inline V3 CatchPin(const V3& lo, const V3& hi, bool right = false)
{
    return V3(right ? std::max(lo.x, hi.x - 0.005f) : std::min(hi.x, lo.x + 0.005f),
        lo.y + 0.33f * (hi.y - lo.y), 0.5f * (lo.z + hi.z));
}

inline CatchPart FindCatch(const std::vector<MeshPiece>& pieces, const V3& trigger, float bore)
{
    CatchPart out;
    const MeshPiece* best = nullptr;
    for (const MeshPiece& p : pieces)
    {
        const V3 at = p.Centre() - trigger;
        if (p.tris.size() < 8 || p.hi.x > bore - 0.005f || !CatchPaddle(p.Size())) continue;
        if (at.z < 0.015f || at.z > 0.065f || at.y < 0.022f || at.y > 0.065f) continue;
        if (!best || p.Size().y > best->Size().y) best = &p;
    }
    if (!best) return out;
    out.found = true;
    out.pieces.push_back(*best);
    out.pin = CatchPin(best->lo, best->hi);
    // The pin's ends, or the ears holding it, where the model has them.
    float sum = 0.f;
    int ears = 0;
    const float height = best->Size().y;
    for (const MeshPiece& p : pieces)
    {
        const V3 c = p.Centre();
        if (&p == best || p.hi.x > bore - 0.005f || p.Size().y > 0.55f * height || p.Size().z > 0.020f) continue;
        if (std::fabs(c.z - out.pin.z) > 0.010f || std::fabs(c.x - out.pin.x) > 0.008f) continue;
        if (c.y < best->lo.y + 0.15f * height || c.y > best->lo.y + 0.6f * height) continue;
        sum += c.y;
        ++ears;
    }
    if (ears) out.pin.y = sum / float(ears);
    out.press = V3(best->lo.x, 0.5f * (out.pin.y + best->hi.y), out.pin.z);
    return out;
}

// The catch turned about its pin: `deg` lifts the top away from the receiver.
inline Frame CatchTurn(const V3& pin, float deg)
{
    Frame f;
    if (deg == 0.f) return f;
    const float a = deg * 0.01745329f, s = std::sin(a), c = std::cos(a);
    f.i = V3(c, s, 0.f);
    f.j = V3(-s, c, 0.f);
    f.k = V3(0.f, 0.f, 1.f);
    f.c = pin - V3(c * pin.x - s * pin.y, s * pin.x + c * pin.y, pin.z);
    return f;
}
// Where it is for StepCatchMotion's 1 held, 0 at rest, -1 pressed.
inline float CatchDegrees(float at)
{
    return at >= 0.f ? std::min(1.f, at) * catch_held_deg : std::min(1.f, -at) * catch_pressed_deg;
}

// ---------------------------------------------------------------------------
// The fire selector: what moves, how, and where it is for each fire mode.
//   Ar: an AR-15's, found by FindSelector: a short lever by the trigger, its
//       pointer opposite the handle. Handle to the rear on safe, down on
//       semi, forward on auto or burst.
//   Turn: about an axis across the weapon (x; degrees up from forward and
//       over to the rear, the same seen from either side) or an upright one
//       (y; what points to the rear swings to the weapon's right).
//   Slide: along x (right), y (up) or z (forward).
enum class SelectorKind { None, Ar, Turn, Slide };

// One line of vr_fire_selectors.ltx (tools\\vr_fire_selectors.py): places are
// from where the model has it, in degrees or metres.
struct SelectorSpec
{
    SelectorKind kind = SelectorKind::None;
    int axis = 0;
    V3 pivot;
    float semi = 0.f, burst = 0.f, automatic = 0.f;
    std::vector<V3> at;  // the middle of each piece that moves
};

// "ar", "turn x, px, py, pz, semi, burst, auto, x, y, z ..." or
// "slide z, semi, burst, auto, x, y, z ...", in millimetres and degrees;
// several with "|" between: the first the model has. False, and none, when
// any of it cannot be read. Spaces mean nothing: the engine's ini loader has
// already taken them out ("turnx,0,37.5,...").
inline bool ParseSelectors(const char* text, std::vector<SelectorSpec>& out)
{
    out.clear();
    const auto refuse = [&] { out.clear(); return false; };
    std::string line;
    for (const char* from = text ? text : ""; *from; ++from)
        if (*from != ' ' && *from != '\t') line += *from;
    const char* c = line.c_str();
    for (;;)
    {
        std::string word;
        while (*c >= 'a' && *c <= 'z') word += *c++;
        SelectorSpec spec;
        if (word == "ar") spec.kind = SelectorKind::Ar;
        else if (word == "turnx" || word == "turny") spec.kind = SelectorKind::Turn;
        else if (word == "slidex" || word == "slidey" || word == "slidez") spec.kind = SelectorKind::Slide;
        else return refuse();
        if (spec.kind != SelectorKind::Ar)
        {
            const bool turn = spec.kind == SelectorKind::Turn;
            spec.axis = word.back() - 'x';
            std::vector<float> v;
            while (*c == ',')
            {
                char* end = nullptr;
                const float n = std::strtof(++c, &end);
                if (end == c || !std::isfinite(n)) return refuse();
                v.push_back(n);
                c = end;
            }
            const size_t first = turn ? 6 : 3;
            if (v.size() < first + 3 || (v.size() - first) % 3) return refuse();
            if (turn) spec.pivot = V3(v[0], v[1], v[2]) * 0.001f;
            const float unit = turn ? 1.f : 0.001f;
            spec.semi = v[first - 3] * unit;
            spec.burst = v[first - 2] * unit;
            spec.automatic = v[first - 1] * unit;
            for (size_t i = first; i < v.size(); i += 3) spec.at.push_back(V3(v[i], v[i + 1], v[i + 2]) * 0.001f);
        }
        out.push_back(spec);
        if (!*c) return true;
        if (*c++ != '|') return refuse();
    }
}

// A bone that is a rifle's own selector (not an underbarrel launcher's).
inline bool SelectorName(const char* name)
{
    if (!name) return false;
    for (const char* own : {"fire_select", "fireselector", "wpn_selector", "selector"})
        if (!std::strcmp(name, own)) return true;
    return false;
}

// Any bone a selector may hang on by its name, for one found by its pieces.
inline bool SelectorBone(const char* name)
{
    if (!name) return false;
    for (const char* part : {"select", "firemode", "fire_mode", "safety"})
        if (std::strstr(name, part)) return true;
    return false;
}

struct SelectorPart
{
    bool found = false;
    std::vector<MeshPiece> pieces;
    SelectorKind kind = SelectorKind::None;
    int axis = 0;
    V3 pivot;
    float rest_deg = 0.f;  // Ar: the lever as modelled, 0 forward, 90 up
    float semi = 0.f, burst = 0.f, automatic = 0.f;  // from there
};

// Where it is for a fire mode, as the game counts them: -1 auto, 1 semi, 2
// and more a burst. `has_auto`: the weapon has auto as well (a burst alone
// is where auto would be).
inline float SelectorPlace(const SelectorPart& part, int mode, bool has_auto)
{
    return mode == 1 ? part.semi : mode > 1 && has_auto ? part.burst : part.automatic;
}

// The pieces a model's line names. All of them, or it is another model.
inline SelectorPart MatchSelector(const std::vector<MeshPiece>& pieces, const SelectorSpec& spec)
{
    SelectorPart part;
    for (const V3& at : spec.at)
    {
        const size_t before = part.pieces.size();
        for (const MeshPiece& p : pieces)
        {
            const V3 off = p.Centre() - at;
            if (std::max(std::fabs(off.x), std::max(std::fabs(off.y), std::fabs(off.z))) < 0.0003f)
                part.pieces.push_back(p);
        }
        if (part.pieces.size() == before) return SelectorPart();
    }
    part.found = !part.pieces.empty();
    part.kind = spec.kind;
    part.axis = spec.axis;
    part.pivot = spec.pivot;
    part.semi = spec.semi;
    part.burst = spec.burst;
    part.automatic = spec.automatic;
    return part;
}

namespace small_parts
{
// The outline of some triangles seen from the side, along a line: the lowest
// and highest corner or edge crossing it, `along` from the origin.
struct SideView
{
    float oz = 0.f, oy = 0.f, dz = 1.f, dy = 0.f;
    float Along(const V3& p) const { return (p.z - oz) * dz + (p.y - oy) * dy; }
    float Across(const V3& p) const { return (p.y - oy) * dz - (p.z - oz) * dy; }
    V3 At(float along, float across) const
    { return V3(0.f, oy + along * dy + across * dz, oz + along * dz - across * dy); }
};
inline bool Section(const std::vector<MeshPiece>& pieces, const SideView& side, float along, float& low, float& high)
{
    low = 1e9f;
    high = -1e9f;
    for (const MeshPiece& piece : pieces)
        for (const Tri& t : piece.tris)
        {
            const V3* p[3] = {&t.a, &t.b, &t.c};
            for (int i = 0; i < 3; ++i)
            {
                const float a = side.Along(*p[i]) - along, b = side.Along(*p[(i + 1) % 3]) - along;
                if (a * b > 0.f || a == b) continue;
                const float u = a / (a - b), x = side.Across(*p[i]), y = side.Across(*p[(i + 1) % 3]);
                low = std::min(low, x + (y - x) * u);
                high = std::max(high, x + (y - x) * u);
            }
        }
    return high >= low;
}
inline float Degrees(const V3& from, const V3& to)
{
    return std::atan2(to.y - from.y, to.z - from.z) * 57.29578f;
}

// A short lever made of these pieces: its boss (the pivot) and which way the
// handle points. boss_z: where the boss is when both ends are alike; with
// `clear` they may not be.
inline bool ShortLever(SelectorPart& part, float boss_z, bool clear = false)
{
    double n = 0, mz = 0, my = 0, zz = 0, zy = 0, yy = 0;
    for (const MeshPiece& piece : part.pieces)
        for (const Tri& t : piece.tris)
            for (const V3* p : {&t.a, &t.b, &t.c}) { n += 1; mz += p->z; my += p->y; }
    if (n < 24) return false;
    mz /= n;
    my /= n;
    for (const MeshPiece& piece : part.pieces)
        for (const Tri& t : piece.tris)
            for (const V3* p : {&t.a, &t.b, &t.c})
            { zz += (p->z - mz) * (p->z - mz); zy += (p->z - mz) * (p->y - my); yy += (p->y - my) * (p->y - my); }
    const double turn = 0.5 * std::atan2(2 * zy, zz - yy);
    SideView side{float(mz), float(my), float(std::cos(turn)), float(std::sin(turn))};
    float first = 1e9f, last = -1e9f, low = 1e9f, high = -1e9f;
    for (const MeshPiece& piece : part.pieces)
        for (const Tri& t : piece.tris)
            for (const V3* p : {&t.a, &t.b, &t.c})
            {
                first = std::min(first, side.Along(*p)); last = std::max(last, side.Along(*p));
                low = std::min(low, side.Across(*p)); high = std::max(high, side.Across(*p));
            }
    const float length = last - first;
    if (length < 0.017f || length > 0.037f || high - low > 0.75f * length || high - low > 0.022f) return false;
    constexpr int stations = 21;
    float width[stations] = {}, middle[stations] = {}, near_end = 0.f, far_end = 0.f;
    for (int i = 0; i < stations; ++i)
    {
        float a, b;
        if (!Section(part.pieces, side, first + length * (0.04f + 0.92f * float(i) / float(stations - 1)), a, b)) return false;
        width[i] = b - a;
        middle[i] = 0.5f * (a + b);
        if (i < stations / 3) near_end = std::max(near_end, width[i]);
        if (i >= stations - stations / 3) far_end = std::max(far_end, width[i]);
    }
    bool boss_first = near_end > far_end;
    if (std::max(near_end, far_end) < 1.12f * std::min(near_end, far_end))
    {
        if (clear) return false;
        boss_first = std::fabs(side.At(first, 0.f).z - boss_z) < std::fabs(side.At(last, 0.f).z - boss_z);
    }
    // The middle of the boss's widest stretch, in its half of the lever.
    const int from = boss_first ? 0 : stations / 2, to = boss_first ? stations / 2 : stations - 1;
    float widest = 0.f;
    for (int i = from; i <= to; ++i) widest = std::max(widest, width[i]);
    int start = -1, end = -1;
    for (int i = from; i <= to; ++i)
        if (width[i] >= 0.8f * widest) { if (start < 0) start = i; end = i; }
    const float boss = 0.5f * float(start + end);
    const auto along = [&](float i) { return first + length * (0.04f + 0.92f * i / float(stations - 1)); };
    const int tip = boss_first ? stations - 2 : 1;
    part.pivot = side.At(along(boss), middle[int(boss + 0.5f)]);
    part.rest_deg = Degrees(part.pivot, side.At(along(float(tip)), middle[tip]));
    return true;
}

// The pieces of a short lever on one side of the receiver, joined up (a boss
// drawn apart from its lever). Empty when none is there.
inline std::vector<MeshPiece> LeverPieces(const std::vector<MeshPiece>& pieces, const V3& trigger, float bore,
    float side)
{
    const float most = 0.037f;
    std::vector<const MeshPiece*> near_trigger;
    for (const MeshPiece& p : pieces)
    {
        const V3 size = p.Size(), at = p.Centre() - trigger;
        const float inner = side > 0.f ? p.lo.x - bore : bore - p.hi.x;
        if (p.tris.size() < 14 || inner < 0.004f || size.x > 0.0095f) continue;
        if (size.y > most || size.z > most || std::max(size.y, size.z) < 0.012f) continue;
        if (at.z < -0.052f || at.z > -0.008f || at.y < 0.005f || at.y > 0.050f) continue;
        near_trigger.push_back(&p);
    }
    const auto touch = [](const MeshPiece& a, const MeshPiece& b)
    {
        const float gap = 0.0005f;
        return a.lo.y <= b.hi.y + gap && b.lo.y <= a.hi.y + gap && a.lo.z <= b.hi.z + gap && b.lo.z <= a.hi.z + gap &&
            a.lo.x <= b.hi.x + 0.003f && b.lo.x <= a.hi.x + 0.003f;
    };
    // From the one with the most length, whatever touches it.
    std::vector<MeshPiece> out;
    std::vector<bool> used(near_trigger.size());
    size_t start = near_trigger.size();
    const auto reach = [](const MeshPiece& p) { return std::hypot(p.Size().y, p.Size().z); };
    for (size_t i = 0; i < near_trigger.size(); ++i)
        if (start == near_trigger.size() || reach(*near_trigger[i]) > reach(*near_trigger[start])) start = i;
    if (start == near_trigger.size()) return out;
    used[start] = true;
    out.push_back(*near_trigger[start]);
    for (bool grew = true; grew;)
    {
        grew = false;
        for (size_t i = 0; i < near_trigger.size(); ++i)
        {
            if (used[i]) continue;
            bool joined = false;
            for (const MeshPiece& have : out) joined = joined || touch(have, *near_trigger[i]);
            if (!joined) continue;
            used[i] = grew = true;
            out.push_back(*near_trigger[i]);
        }
    }
    return out;
}
}

// An AR's selector among these pieces (the receiver's, or those of its own
// bone).
inline SelectorPart FindSelector(const std::vector<MeshPiece>& pieces, const V3& trigger, float bore)
{
    using namespace small_parts;
    SelectorPart none;
    // The lever modelled in one of its three places, whichever.
    const auto reads = [&](SelectorPart& part, bool clear)
    {
        if (!ShortLever(part, trigger.z - 0.028f, clear)) return false;
        float& rest = part.rest_deg;
        if (rest < 135.f) rest += 360.f;
        const float place = 90.f * std::round(rest / 90.f);
        if (place < 180.f || place > 360.f || std::fabs(rest - place) > 20.f) return false;
        rest = place;
        return true;
    };
    const auto lever = [&](float side)
    {
        SelectorPart part;
        part.pieces = LeverPieces(pieces, trigger, bore, side);
        if (part.pieces.empty()) return part;
        part.found = reads(part, false);
        if (!part.found && part.pieces.size() > 1)
        {
            // A stop it rests against was taken in: the lever alone, if
            // it has its boss.
            part.pieces.resize(1);
            part.found = reads(part, true);
        }
        return part;
    };
    SelectorPart left = lever(-1.f);
    if (!left.found) return none;
    // One on each side of the same shaft.
    const SelectorPart right = lever(1.f);
    if (right.found && std::hypot(right.pivot.y - left.pivot.y, right.pivot.z - left.pivot.z) < 0.005f &&
        std::fabs(right.rest_deg - left.rest_deg) < 8.f)
        left.pieces.insert(left.pieces.end(), right.pieces.begin(), right.pieces.end());
    left.kind = SelectorKind::Ar;
    left.semi = 270.f - left.rest_deg;
    left.burst = 315.f - left.rest_deg;
    left.automatic = 360.f - left.rest_deg;
    return left;
}

// The selector moved to `at` (SelectorPlace; 0 as modelled).
inline Frame SelectorMove(const SelectorPart& part, float at)
{
    Frame f;
    if (at == 0.f) return f;
    if (part.kind == SelectorKind::Slide)
    {
        f.c = V3(part.axis == 0 ? at : 0.f, part.axis == 1 ? at : 0.f, part.axis == 2 ? at : 0.f);
        return f;
    }
    const float a = at * 0.01745329f, s = std::sin(a), c = std::cos(a);
    const float x = part.pivot.x, y = part.pivot.y, z = part.pivot.z;
    if (part.axis == 1)
    {
        f.i = V3(c, 0.f, s);
        f.j = V3(0.f, 1.f, 0.f);
        f.k = V3(-s, 0.f, c);
        f.c = V3(x - (c * x - s * z), 0.f, z - (s * x + c * z));
        return f;
    }
    f.i = V3(1.f, 0.f, 0.f);
    f.j = V3(0.f, c, -s);
    f.k = V3(0.f, s, c);
    f.c = V3(0.f, y - (c * y + s * z), z - (-s * y + c * z));
    return f;
}

// The selector on its way to `target`: 0.12 s from one end to the other.
inline float StepSelector(const SelectorPart& part, float at, float target, float dt)
{
    const float low = std::min(part.semi, std::min(part.burst, part.automatic));
    const float high = std::max(part.semi, std::max(part.burst, part.automatic));
    const float step = (high - low) * std::max(0.f, dt) / 0.12f;
    return at < target ? std::min(target, at + step) : std::max(target, at - step);
}
}
