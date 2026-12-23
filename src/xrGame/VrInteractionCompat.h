#pragma once
// Weapon-specific interactions that only a checked weapon gets: the support
// hand working an AK-style magazine release, a pistol's slide locked back by
// hand, and an AR-15's bolt catch slapped shut. Each weapon is listed by its
// exact section in configs\vr\vr_weapon_interactions.ltx with the HUD model
// it was checked on; nothing is inferred from a name or a weapon category,
// and a weapon that is not listed, not verified or whose model differs keeps
// its usual controls. Engine-free, so the rules are unit tested
// (tests/vr/interaction_tests.cpp).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace vr
{
enum class InteractionProfile { None, SupportMagRelease, WeaponMagRelease, SlideLock, BoltCatchSlap };
// What one weapon has: whose hand works its magazine release, a part the
// support hand works on the action, or both (an AR-15's button and catch).
struct InteractionSet
{
    InteractionProfile mag = InteractionProfile::None;     // support_mag_release or weapon_mag_release
    InteractionProfile action = InteractionProfile::None;  // slide_lock or bolt_catch_slap
    bool Any() const { return mag != InteractionProfile::None || action != InteractionProfile::None; }
};
inline bool IsMagRelease(InteractionProfile p)
{
    return p == InteractionProfile::SupportMagRelease || p == InteractionProfile::WeaponMagRelease;
}
enum class VerificationStatus { Unknown, Verified, Pending, Rejected };

inline const char* InteractionProfileName(InteractionProfile p)
{
    switch (p)
    {
    case InteractionProfile::SupportMagRelease: return "support_mag_release";
    case InteractionProfile::WeaponMagRelease: return "weapon_mag_release";
    case InteractionProfile::SlideLock: return "slide_lock";
    case InteractionProfile::BoltCatchSlap: return "bolt_catch_slap";
    default: return "none";
    }
}

inline std::string InteractionSetName(const InteractionSet& s)
{
    std::string out = s.mag != InteractionProfile::None ? InteractionProfileName(s.mag) : "";
    if (s.action != InteractionProfile::None) out += (out.empty() ? "" : ", ") + std::string(InteractionProfileName(s.action));
    return out.empty() ? "none" : out;
}

inline const char* VerificationStatusName(VerificationStatus s)
{
    switch (s)
    {
    case VerificationStatus::Verified: return "verified";
    case VerificationStatus::Pending: return "pending";
    case VerificationStatus::Rejected: return "rejected";
    default: return "unknown";
    }
}

// A model as the game names it (a HUD section's item_visual), in one
// spelling: lower case, backslashes, no leading separators, no ".ogf".
// "Dynamics/Weapons/wpn_akm/WPN_AKM_HUD.ogf" -> "dynamics\weapons\wpn_akm\wpn_akm_hud".
inline std::string NormalizeModelPath(const char* path)
{
    std::string out;
    if (!path) return out;
    for (const char* c = path; *c; ++c)
        out += *c == '/' ? '\\' : char(std::tolower(static_cast<unsigned char>(*c)));
    const auto blank = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    while (!out.empty() && blank(out.back())) out.pop_back();
    size_t first = 0;
    while (first < out.size() && (blank(out[first]) || out[first] == '\\')) ++first;
    out.erase(0, first);
    if (out.size() > 4 && !out.compare(out.size() - 4, 4, ".ogf")) out.resize(out.size() - 4);
    return out;
}

// The parts of a comma-separated value, each spelt as NormalizeModelPath
// does; empty ones left out.
inline std::vector<std::string> InteractionList(const std::string& v)
{
    std::vector<std::string> out;
    for (size_t start = 0; start <= v.size();)
    {
        const size_t comma = std::min(v.find(',', start), v.size());
        const std::string one = NormalizeModelPath(v.substr(start, comma - start).c_str());
        if (!one.empty()) out.push_back(one);
        start = comma + 1;
    }
    return out;
}

// One weapon's entry: the five keys, each recorded as given or not.
struct InteractionEntry
{
    bool has_mag = false, has_secondary = false, has_profile = false, has_status = false, has_models = false;
    bool supports_mag_interaction = false;
    bool supports_secondary_hand_interaction = false;
    InteractionSet profile;
    VerificationStatus status = VerificationStatus::Unknown;
    std::vector<std::string> models;  // normalized
    std::string error;                // the first key or value refused
};

// Sets one key of an entry. False, with the entry's error set, for an
// unknown key or a value that is not one the key takes (a typo is never
// read as false).
inline bool SetInteractionKey(InteractionEntry& e, const char* key, const char* value)
{
    const auto refuse = [&](const char* why)
    {
        if (e.error.empty()) e.error = std::string(key ? key : "") + " = " + (value ? value : "") + ": " + why;
        return false;
    };
    if (!key || !value) return refuse("empty");
    std::string v = NormalizeModelPath(value);  // lower case, trimmed
    const auto flag = [&](bool& out, bool& had)
    {
        for (const char* yes : {"true", "on", "1", "yes"})
            if (v == yes) { out = true; had = true; return true; }
        for (const char* no : {"false", "off", "0", "no"})
            if (v == no) { out = false; had = true; return true; }
        return refuse("not true or false");
    };
    if (!std::strcmp(key, "supports_mag_interaction")) return flag(e.supports_mag_interaction, e.has_mag);
    if (!std::strcmp(key, "supports_secondary_hand_interaction"))
        return flag(e.supports_secondary_hand_interaction, e.has_secondary);
    if (!std::strcmp(key, "interaction_profile"))
    {
        // One, or a magazine release with one on the action.
        const char* known = "not support_mag_release, weapon_mag_release, slide_lock or bolt_catch_slap";
        InteractionSet set;
        for (const std::string& one : InteractionList(v))
        {
            InteractionProfile found = InteractionProfile::None;
            for (InteractionProfile p : {InteractionProfile::SupportMagRelease, InteractionProfile::WeaponMagRelease,
                     InteractionProfile::SlideLock, InteractionProfile::BoltCatchSlap})
                if (one == InteractionProfileName(p)) found = p;
            if (found == InteractionProfile::None) return refuse(known);
            InteractionProfile& part = IsMagRelease(found) ? set.mag : set.action;
            if (part != InteractionProfile::None && part != found) return refuse("two that do not go together");
            part = found;
        }
        if (!set.Any()) return refuse(known);
        e.profile = set;
        e.has_profile = true;
        return true;
    }
    if (!std::strcmp(key, "verification_status"))
    {
        for (VerificationStatus s : {VerificationStatus::Verified, VerificationStatus::Pending,
                 VerificationStatus::Rejected})
            if (v == VerificationStatusName(s)) { e.status = s; e.has_status = true; return true; }
        return refuse("not verified, pending or rejected");
    }
    // 0.42's; now by model, in vr_fire_selectors.ltx.
    if (!std::strcmp(key, "fire_selector")) return true;
    if (!std::strcmp(key, "model_variant"))
    {
        // A comma-separated list of exact models (a section whose model
        // differs between GAMMA and plain Anomaly lists both).
        e.models = InteractionList(v);
        if (e.models.empty()) return refuse("no model");
        e.has_models = true;
        return true;
    }
    return refuse("unknown key");
}

// The weapon's entry, looked up by its own section only: a variant
// (wpn_akm_custom) or a parent never lends one, since two variants of a
// weapon may differ in their mechanism.
template<class Exists>
inline bool InteractionSectionListed(const char* own, Exists exists)
{
    return own && *own && exists(own);
}

// What the weapon's own model shows, from the derivation.
struct InteractionEvidence
{
    bool detachable_magazine = false;
    bool pistol_slide = false;  // a pistol whose slide VR racks (a cycling part with travel)
    bool slide_stop = false;
    bool internal_bolt = false; // a self-loader's bolt over an internal magazine that holds it open (an SKS)
    bool bolt_catch = false;
};

struct InteractionDecision
{
    InteractionSet profile;
    std::string reason;  // why it, or one of two, is off, or empty
};

// Whether a weapon gets its entry's interaction: only a verified entry with
// all five keys, flags that agree with the profile, the weapon's actual HUD
// model among those it lists, and a model that has the part the
// interaction works. Anything else: none, with the reason. Of two
// interactions, one whose part the model does not show leaves the other on.
inline InteractionDecision DecideInteraction(const InteractionEntry& e, const char* actual_model,
    const InteractionEvidence& evidence)
{
    InteractionDecision d;
    const auto off = [&](std::string why) { d.reason = std::move(why); return d; };
    if (!e.error.empty()) return off(e.error);
    if (!e.has_mag) return off("supports_mag_interaction is missing");
    if (!e.has_secondary) return off("supports_secondary_hand_interaction is missing");
    if (!e.has_profile) return off("interaction_profile is missing");
    if (!e.has_status) return off("verification_status is missing");
    if (!e.has_models) return off("model_variant is missing");
    if (e.status != VerificationStatus::Verified)
        return off(std::string("verification_status is ") + VerificationStatusName(e.status));
    const bool mag = e.profile.mag != InteractionProfile::None, action = e.profile.action != InteractionProfile::None;
    if (e.supports_mag_interaction != mag)
        return off(mag ? std::string("supports_mag_interaction must be true for ") + InteractionProfileName(e.profile.mag) :
            "supports_mag_interaction must be false for this profile");
    if (e.supports_secondary_hand_interaction != action)
        return off(action ? "supports_secondary_hand_interaction must be true for this profile" :
            std::string("supports_secondary_hand_interaction must be false for ") + InteractionProfileName(e.profile.mag));
    const std::string model = NormalizeModelPath(actual_model);
    if (std::find(e.models.begin(), e.models.end(), model) == e.models.end())
    {
        std::string listed;
        for (const std::string& m : e.models) listed += (listed.empty() ? "" : ", ") + m;
        return off("the model is " + (model.empty() ? std::string("unknown") : model) + ", the entry lists " + listed);
    }
    d.profile = e.profile;
    if (mag && !evidence.detachable_magazine)
    {
        d.profile.mag = InteractionProfile::None;
        d.reason = "the model shows no detachable magazine";
    }
    const char* missing = nullptr;
    if (e.profile.action == InteractionProfile::SlideLock && (!evidence.pistol_slide || !evidence.slide_stop) &&
        !evidence.internal_bolt)
        missing = "the model shows no slide with a slide stop, nor a bolt that an internal magazine holds open";
    if (e.profile.action == InteractionProfile::BoltCatchSlap && (!evidence.bolt_catch || !evidence.detachable_magazine))
        missing = "the model shows no bolt catch over a detachable magazine";
    if (missing)
    {
        d.profile.action = InteractionProfile::None;
        d.reason += (d.reason.empty() ? "" : "; ") + std::string(missing);
    }
    return d;
}

// The weapon hand's lower button (A) drops the magazine on every weapon but one whose
// release the support hand works: there only the support hand's grip and
// lower button (then drawing it out) take it out.
inline bool AButtonDropsMagazine(const InteractionSet& s)
{
    return s.mag != InteractionProfile::SupportMagRelease;
}

// A slide locked back by hand, or an SKS's bolt, to top up what it holds:
// while the support hand racks it with the weapon hand's B held, it catches
// once it is nine tenths of its travel back (VrPistolState's LockOpen).
inline bool SlideLockEngages(bool racking, bool b_held, bool cycling, float slide, float travel)
{
    return racking && b_held && !cycling && travel > 0.f && slide >= travel * 0.9f;
}

// support_mag_release: the support trigger holds the seated magazine, that
// hand's lower button presses its release, and the magazine comes out only
// as the hand then pulls it. Letting go of the trigger leaves it seated.
// weapon_mag_release (an AR-15's button by the trigger): the same grip, but
// the weapon hand's lower button is the release, and only while it is held
// (momentary): let go before the magazine has moved, the catch is in again.
constexpr float mag_grip_leash = 0.15f;  // m the real hand may drift from where it closed
struct MagazineGrip
{
    bool held = false;      // the hand is closed on the seated magazine
    bool released = false;  // its release was pressed: it comes with the hand
};
struct MagazineGripInput
{
    bool take = false;      // the trigger closed on the magazine this frame
    bool seated = false;    // it is in the well, none in the hand
    bool tracked = false;
    bool trigger = false;
    bool button = false;    // the release button, held
    bool pressed = false;   // and pressed this frame
    bool momentary = false; // released only while the button is held (weapon_mag_release)
    float drift = 0.f;      // m the hand is from where it closed, in weapon space
    float out = 0.f;        // m it moved out along the well since the release
    float moved = 0.f;      // m it moved at all since the release
    float strain = 0.f;     // m it is out along the well from where it closed
};
enum class MagazineGripEvent { None, Gripped, Released, Locked, Drawn, LetGo };
// Pulled 8 mm out, or 3 cm any way but in (an AK's rocks out forward).
inline bool MagazinePulled(float out, float moved)
{
    return out >= 0.008f || (out > -0.005f && moved >= 0.03f);
}
inline MagazineGripEvent StepMagazineGrip(MagazineGrip& grip, const MagazineGripInput& in)
{
    if (in.take) { grip.held = true; grip.released = false; }
    if (!grip.held) return MagazineGripEvent::None;
    // Out of tracking the hand holds on; only an open or distant one lets go.
    if (!in.seated || (in.tracked && (!in.trigger || (!in.take && in.drift > mag_grip_leash))))
    {
        grip = MagazineGrip{};
        return MagazineGripEvent::LetGo;
    }
    if (!in.tracked) return MagazineGripEvent::None;
    if (!grip.released)
    {
        // Pressed just before the trigger closed counts too: the two are one
        // motion of the hand.
        if (in.button && (in.take || in.pressed || in.momentary)) { grip.released = true; return MagazineGripEvent::Released; }
        return in.take ? MagazineGripEvent::Gripped : MagazineGripEvent::None;
    }
    if (in.momentary && !in.button) { grip.released = false; return MagazineGripEvent::Locked; }
    // Already pulling on the locked magazine as the button went in: it gives.
    if (!MagazinePulled(in.out, in.moved) && !(in.momentary && in.strain >= 0.025f)) return MagazineGripEvent::None;
    grip = MagazineGrip{};
    return MagazineGripEvent::Drawn;
}

// The AR-15's bolt catch slapped or pressed by the support hand.
constexpr float catch_reach = 0.04f;   // m from the catch to the palm or the grip centre (the trigger's release reach)
constexpr float catch_rearm = 0.06f;   // m the hand goes away before another slap counts
constexpr float catch_speed = 0.5f;    // m/s into the receiver, relative to the weapon
constexpr float catch_press = 0.012f;  // m pushed into the receiver at the catch, however slowly

struct CatchSlapInput
{
    bool locked = false;        // the bolt is held open
    bool racking = false;       // the support hand works the charging handle
    bool hand_tracked = false;
    bool hand_free = false;     // holding nothing: not the fore-end, a part, a magazine or an item
    float distance = 1.f;       // m from the catch, the nearest it came since the last frame (SweptDistance)
    float inward_speed = 0.f;   // m/s toward the receiver across the catch, relative to the weapon
    float depth = 0.f;          // m the hand is past the catch, into the receiver (negative: still outside)
};

// How near a point moving straight from `a` to `b` came to the origin: a
// quick slap goes in and out of the catch's reach between two slow frames.
inline float SweptDistance(const float (&a)[3], const float (&b)[3])
{
    float along = 0.f, length = 0.f;
    for (int i = 0; i < 3; ++i) { along -= a[i] * (b[i] - a[i]); length += (b[i] - a[i]) * (b[i] - a[i]); }
    const float t = length > 0.f ? std::max(0.f, std::min(1.f, along / length)) : 0.f;
    float square = 0.f;
    for (int i = 0; i < 3; ++i) { const float at = a[i] + (b[i] - a[i]) * t; square += at * at; }
    return std::sqrt(square);
}

// One release per contact: the hand has to leave the catch before the
// next slap counts (a hand resting on it does not release a bolt locked
// later). True on the frame the slap releases.
struct CatchContact
{
    bool armed = true;
    bool touching = false;  // at the catch with the bolt held open
    float outmost = 0.f;    // the least depth since it touched: a press is measured from there
};

inline bool StepCatchSlap(CatchContact& contact, const CatchSlapInput& in)
{
    if (!in.hand_tracked || in.distance > catch_rearm) contact.armed = true;
    if (!in.locked || in.racking || !in.hand_tracked || !in.hand_free || !contact.armed ||
        in.distance > catch_reach)
    {
        contact.touching = false;
        return false;
    }
    contact.outmost = contact.touching ? std::min(contact.outmost, in.depth) : in.depth;
    contact.touching = true;
    if (in.inward_speed < catch_speed && in.depth - contact.outmost < catch_press) return false;
    contact.armed = contact.touching = false;
    return true;
}
// How far the touching hand has pushed the catch in, 0 to 1 (its release).
inline float CatchPushed(const CatchContact& contact, const CatchSlapInput& in)
{
    return contact.touching ? std::max(0.f, std::min(1.f, (in.depth - contact.outmost) / catch_press)) : 0.f;
}

// Whether a part is the catch by what the weapon's own animation does with
// it: turned or shifted a little while the bolt is held back. An unnamed one
// (the BRN-180's is "slide") only turns, stands out on the left of the bore,
// is small, and goes home with the bolt (`returns`).
struct CatchEvidence
{
    float turn_deg = 0.f;   // from the idle, with the bolt held back
    float shift = 0.f;      // m, the same
    float left = 0.f;       // m its mesh reaches left of the bore
    float size = 0.f;       // m, its longest side
    bool returns = false;   // home when the bolt is, not before
};
inline bool CatchMoves(const CatchEvidence& e)
{
    return (e.turn_deg >= 0.9f || e.shift >= 0.0008f) && e.turn_deg <= 60.f && e.shift <= 0.008f;
}
inline bool CatchUnnamed(const CatchEvidence& e)
{
    return CatchMoves(e) && e.returns && e.turn_deg >= 3.f && e.turn_deg <= 45.f && e.shift < 0.0005f &&
        e.left >= 0.01f && e.size <= 0.045f;
}
// How much farther than its rest a pressed catch goes, as a share of its
// travel: 3 to 6 degrees, at most one and a half times what it turns.
inline float CatchOvertravel(float turn_deg)
{
    if (turn_deg <= 0.f) return 0.5f;
    return std::min(1.5f, std::max(3.f, std::min(6.f, turn_deg * 0.25f)) / turn_deg);
}

// The drawn bolt catch or slide stop: up while the action is held open, down
// with it, and pressed past its rest for a moment as something releases it.
// Drawing only: the action itself goes at once.
struct CatchMotion
{
    float held = 0.f, press = 0.f, hold = 0.f;
};
inline void PressCatch(CatchMotion& m) { m.hold = 0.08f; }
// `pushed`: how far a hand has it in already. Returns where to draw it: 1 held,
// 0 at rest, -1 pressed in.
inline float StepCatchMotion(CatchMotion& m, bool locked, float pushed, float dt)
{
    const auto toward = [&](float& value, float target, float seconds)
    {
        const float step = std::max(0.f, dt) / seconds;
        value = value < target ? std::min(target, value + step) : std::max(target, value - step);
    };
    toward(m.held, locked ? 1.f - 0.5f * std::max(0.f, std::min(1.f, pushed)) : 0.f, 0.04f);
    toward(m.press, m.hold > 0.f ? 1.f : 0.f, m.hold > 0.f ? 0.04f : 0.1f);
    m.hold = std::max(0.f, m.hold - std::max(0.f, dt));
    return m.held - m.press;
}
}
