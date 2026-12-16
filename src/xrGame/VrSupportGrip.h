#pragma once
// A support hand's own hold on a weapon where the first-person animation's
// hand does not fit (VrWeaponInteraction.cpp DetectSupport). From the
// visible model's points round the hand it finds the part the hand closes on
// (along the bore, or along the hand for a grip across it), turns the hand
// onto that part with its palm toward it, lays the palm on its surface and
// keeps the hand within the part's ends and clear of what stands out of it.
// The part comes back as small closed prisms round it (sixteen-sided
// outlines 1.5 mm off its points, run together along it while they agree,
// 7 cm each side of the hand's middle), each closed on its own (an inside
// test needs that), which the palm push and the finger solver close on
// (VrHandFit.h): no finger enters the gun, none hangs in the air, and a hand
// on a part thinner than the one beside it is not held off by the other.
// Worked out once, as the hand closes; steady holds reuse it. Engine-free:
// tests/vr/support_grip_tests.cpp.
#include "VrHandFit.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace vr
{
// The hand as the controller frames it, in the weapon's space: the handle's
// centre in the fist, wrist to knuckles (the controller's -j), little finger
// to index (its +k).
struct SupportHand
{
    V3 centre, knuckles, axis;
};
struct SupportGripResult
{
    bool valid=false;
    SupportHand hand;           // where and how the hand holds the part
    V3 part_axis;               // along the part (the hand lies slantwise across it)
    bool along_bore=false;      // the part runs along the bore
    bool inside=false;          // the controller was inside the part
    float turn=0.f;             // the hand's turn about the part to face it, radians
    float moved=0.f;            // how far the handle's centre moved
    float width=0.f, depth=0.f; // the part across the hand (its near 3 cm) and away from the palm
    int points=0;
    // Closed prisms round the part, weapon space: prism n is shape[start[n]]
    // up to shape[start[n+1]].
    std::vector<Tri> shape;
    int prisms=0;
    int start[15]={};
    int obstacles=0;            // the last prisms are what stands out toward the palm
    bool blocked=false;         // something beside the hand moved it along the part
};

namespace support_grip
{
constexpr float kHalfLength=0.05f;  // along the part, each side of the hand (a hand is 8-9 cm wide)
constexpr float kCover=0.07f;       // the prisms' reach each side: a little finger curled round reaches 6 cm back
constexpr float kSpan=0.05f;        // across the part, each side of the hand's middle (fingers wrap within it)
constexpr float kSpanAcross=0.09f;  // the same for a hand across the bore, round a part along it
constexpr float kAcrossWidth=0.06f; // the widest part a hand across the bore closes round
constexpr float kDepth=0.07f;       // away from the palm: deeper than fingers reach round
constexpr float kStrip=0.035f;      // the palm and finger roots, each side of the hand's middle
constexpr float kBehind=0.045f;     // the controller may sit this far inside the part
constexpr float kHandle=0.015f;     // the controller handle's radius: the palm lies this far from its centre
constexpr float kSkin=0.0015f;      // the prisms stand this far off the points
constexpr float kAlongBore=0.643f;  // cos 50 deg: a hand this near the bore holds a part along it
constexpr float kFreeTurn=0.52f;    // 30 deg: the palm may face this far off the part
constexpr float kMaxTurn=2.36f;     // 135 deg: a part behind the hand is no hold
constexpr float kNear=0.07f;        // the part's nearest point at most this far from the controller
constexpr float kNarrow=0.012f;     // where the hand is along the part, each side of its middle
// The hand's middle this far along the part from what stands out of it
// toward the palm: the stock hand's palm and opened fingers reach 67 mm from
// the handle's centre on the little finger's side and 22 mm on the index's
// (tests/vr/support_grip_tests.cpp), 5 mm more.
constexpr float kClearBack=0.072f, kClearAhead=0.027f;
constexpr float kSearch=0.1f;       // the part's ends and what stands out, sought this far each side
constexpr float kSlice=0.01f;       // the prisms are built from slices this long
constexpr int kSlices=14;
// The part's slant across the palm (radians): on the stock hand 0.6 brings
// the thumb onto a 4.6 cm handguard round the other way from the fingers
// and over the fingers on a 1.6 cm barrel; 0.45 left it 2-3 mm off, 0.7
// pressed the palm in (tests/vr/support_grip_tests.cpp).
constexpr float kSlant=0.6f;           // over the hand's reach (2 x kCover)
constexpr int kPartPrisms=8;        // the part's
constexpr int kMaxPrisms=14;        // with what stands out of it: a hand scene holds 16
static_assert(kMaxPrisms<15,"SupportGripResult::start holds kMaxPrisms+1 offsets");
}

namespace support_grip_detail
{
// Sixteen directions 22.5 degrees apart (cosine, sine).
constexpr int kDirections=16;
constexpr float kDirection[kDirections][2]={
    {1.f,0.f},{0.92387953f,0.38268343f},{0.70710678f,0.70710678f},{0.38268343f,0.92387953f},
    {0.f,1.f},{-0.38268343f,0.92387953f},{-0.70710678f,0.70710678f},{-0.92387953f,0.38268343f},
    {-1.f,0.f},{-0.92387953f,-0.38268343f},{-0.70710678f,-0.70710678f},{-0.38268343f,-0.92387953f},
    {0.f,-1.f},{0.38268343f,-0.92387953f},{0.70710678f,-0.70710678f},{0.92387953f,-0.38268343f}};
// A sixteen-sided outline round points in the plane (e1, e2): the largest
// reach in each direction. Round a round handguard it stands at most 2% of
// its radius off (eight sides: 8%, enough to hold a palm 5 mm off it).
struct Outline
{
    float reach[kDirections];
    float t_lo=1e30f, t_hi=-1e30f;
    int count=0;
    Outline() { for (float& r:reach) r=-1e30f; }
    void Add(float x, float y, float t)
    {
        for (int k=0;k<kDirections;++k) reach[k]=std::max(reach[k],x*kDirection[k][0]+y*kDirection[k][1]);
        t_lo=std::min(t_lo,t); t_hi=std::max(t_hi,t);
        ++count;
    }
    void Merge(const Outline& o)
    {
        for (int k=0;k<kDirections;++k) reach[k]=std::max(reach[k],o.reach[k]);
        t_lo=std::min(t_lo,o.t_lo); t_hi=std::max(t_hi,o.t_hi);
        count+=o.count;
    }
};
// The closed prism over the outline from a to b along `axis` (origin `o`,
// across e1 and e2, e1 x e2 = axis), wound outward, its corners shared
// exactly between faces. The outline's lines all touch one convex set (the
// points, grown by the skin), so each corner where two neighbours meet lies
// within every other line.
inline void AddPrism(std::vector<Tri>& out, const Outline& outline, const V3& o, const V3& e1, const V3& e2,
    const V3& axis, float a, float b)
{
    float x[kDirections], y[kDirections];
    int count=0;
    for (int k=0;k<kDirections;++k)
    {
        const int n=(k+1)%kDirections;
        const float* ck=kDirection[k];
        const float* cn=kDirection[n];
        const float dk=outline.reach[k]+support_grip::kSkin, dn=outline.reach[n]+support_grip::kSkin;
        // Lines k and k+1 (22.5 degrees apart: determinant sin 22.5).
        const float det=ck[0]*cn[1]-ck[1]*cn[0];
        const float px=(dk*cn[1]-dn*ck[1])/det, py=(ck[0]*dn-cn[0]*dk)/det;
        if (count && std::abs(px-x[count-1])<0.0002f && std::abs(py-y[count-1])<0.0002f) continue;
        x[count]=px; y[count]=py; ++count;
    }
    if (count>1 && std::abs(x[0]-x[count-1])<0.0002f && std::abs(y[0]-y[count-1])<0.0002f) --count;
    if (count<3) return;
    float mx=0.f, my=0.f;
    for (int k=0;k<count;++k) { mx+=x[k]; my+=y[k]; }
    mx/=float(count); my/=float(count);
    const auto at=[&](float px, float py, float t) { return o+e1*px+e2*py+axis*t; };
    for (int k=0;k<count;++k)
    {
        const int n=(k+1)%count;
        const V3 ka=at(x[k],y[k],a), na=at(x[n],y[n],a), kb=at(x[k],y[k],b), nb=at(x[n],y[n],b);
        out.push_back({ka,na,nb});
        out.push_back({ka,nb,kb});
        out.push_back({at(mx,my,a),na,ka});
        out.push_back({at(mx,my,b),kb,nb});
    }
}
}

namespace support_grip_detail
{
// The hold on a part running along A (unit): see SolveSupportGrip.
template<class Cloud>
SupportGripResult SolveAlong(const SupportHand& in, bool right, const V3& A, bool along_bore, const Cloud& cloud)
{
    using namespace support_grip;
    SupportGripResult r;
    r.along_bore=along_bore;
    const V3 c=in.centre;
    // The palm: knuckles x index side for a right hand, its reverse for a left.
    const auto palm_of=[&](const V3& n) { const V3 b=Cross(n,A); return right ? b : -b; };
    // The hand's roll about the part from its knuckles; turned onto a part
    // its knuckles run along, from where its palm faces.
    V3 N=in.knuckles-A*Dot(in.knuckles,A);
    if (Length(N)<0.5f)
    {
        const V3 axis=Normalized(in.axis);
        const V3 back=Cross(in.knuckles,axis);
        const V3 palm=right ? back : -back;
        const V3 p=palm-A*Dot(palm,A);
        N=right ? Cross(A,p) : Cross(p,A);
    }
    N=Normalized(N);
    if (Length(N)<0.5f) return r;
    V3 P=palm_of(N);
    // 1. Which way the part lies: in front of the palm when anything is
    // within 45 degrees of it no more than 2 cm further than the nearest
    // point, or when the controller is inside it (points all round within
    // 3 cm); otherwise toward its nearest point. Judged where the hand is
    // along the part (1.2 cm each side), not by what ends beside it (a
    // receiver 1.5 cm behind a hand under the handguard's end surrounds it
    // seen along the bore); the hand's whole width on a sparse model.
    struct Look
    {
        float nearest=1e30f, front=1e30f;
        V3 nearest_dir;
        Outline round;
        int count=0;
    } looks[2];
    cloud([&](const V3& p)
    {
        const V3 q=p-c;
        const float t=Dot(q,A);
        if (std::abs(t)>kHalfLength) return;
        const V3 o=q-A*t;
        const float d=Length(o);
        for (int n=0;n<2;++n)
        {
            if (n==0 && std::abs(t)>kNarrow) continue;
            Look& l=looks[n];
            ++l.count;
            if (d<l.nearest) { l.nearest=d; l.nearest_dir=o; }
            if (d>1e-4f && Dot(o,P)>=0.7071f*d) l.front=std::min(l.front,d);
            if (d<=0.03f) l.round.Add(Dot(o,N),Dot(o,P),t);
        }
    });
    const bool narrow=looks[0].count>=4 && looks[0].nearest<=kNear;
    const Look& look=looks[narrow ? 0 : 1];
    const float nearest=look.nearest, front=look.front;
    const V3 nearest_dir=look.nearest_dir;
    if (!look.count || nearest>kNear) return r;
    bool inside=look.round.count>=(narrow ? 4 : 8);
    for (float reach:look.round.reach) inside=inside && reach>0.004f;
    r.inside=inside;
    const V3 toward=inside || front<=nearest+0.02f || nearest<0.005f ? P : nearest_dir*(1.f/nearest);
    // 2. The hand turns about the part until its palm is within 30 degrees
    // of it; a part behind the hand (beyond 135 degrees) is not held.
    const float angle=std::atan2(Dot(Cross(P,toward),A),Dot(P,toward));
    if (std::abs(angle)>kMaxTurn) return r;
    const float turn=angle>kFreeTurn ? angle-kFreeTurn : angle<-kFreeTurn ? angle+kFreeTurn : 0.f;
    if (turn!=0.f)
    {
        N=Normalized(RotateVector(N,A,turn));
        N=Normalized(N-A*Dot(N,A));
        P=palm_of(N);
    }
    r.turn=turn;
    // 3. The part's face toward the palm: the nearest point in front of the
    // palm and finger roots (or within the part, the controller inside it),
    // where the hand is along it (else over the hand's width).
    float faces[2]={1e30f,1e30f};
    cloud([&](const V3& p)
    {
        const V3 q=p-c;
        const float t=Dot(q,A);
        if (std::abs(t)>kHalfLength) return;
        const float u=Dot(q,N), s=Dot(q,P);
        if (std::abs(u)>kStrip || s<(inside ? -kBehind : -0.01f)) return;
        faces[1]=std::min(faces[1],s);
        if (std::abs(t)<=kNarrow) faces[0]=std::min(faces[0],s);
    });
    const float face=narrow && faces[0]<=kNear ? faces[0] : faces[1];
    if (face>kNear) return r;
    // 4. The part: its points within 5 cm across the hand's middle and 7 cm
    // from that face. Its ends along it, and its width near the palm (the
    // hand centred on a part as narrow as a hand, kept within a wider one).
    // What stands out of it toward the palm beside the hand (a receiver
    // below a handguard's end, a sight on a carry handle) is no part of it:
    // the hand slides along the part until its palm and fingers are clear
    // of it (kClearBack, kClearAhead), as a real hand stops against it.
    float t_lo=1e30f, t_hi=-1e30f, u_lo=1e30f, u_hi=-1e30f, s_hi=-1e30f;
    float block_behind=-1e30f, block_ahead=1e30f;
    int part=0;
    const float span=along_bore ? kSpan : kSpanAcross;
    const auto in_part=[&](float u, float s) { return std::abs(u)<=span && s>=face-0.005f && s<=face+kDepth; };
    cloud([&](const V3& p)
    {
        const V3 q=p-c;
        const float t=Dot(q,A);
        if (std::abs(t)>kSearch) return;
        const float u=Dot(q,N), s=Dot(q,P);
        if (std::abs(u)<=kStrip+0.01f && s<face-0.005f && s>=face-0.04f)
        {
            if (t<0.f) block_behind=std::max(block_behind,t); else block_ahead=std::min(block_ahead,t);
            return;
        }
        if (!in_part(u,s)) return;
        t_lo=std::min(t_lo,t); t_hi=std::max(t_hi,t);
        if (std::abs(t)>kHalfLength) return;
        ++part;
        s_hi=std::max(s_hi,s);
        // Its width where the palm is.
        if (s<=face+0.03f && std::abs(t)<=0.03f && std::abs(u)<=kSpan) { u_lo=std::min(u_lo,u); u_hi=std::max(u_hi,u); }
    });
    if (part<8 || u_hi<u_lo) return r;
    r.points=part;
    r.width=u_hi-u_lo;
    r.depth=s_hi-face;
    float t_min=std::max(t_lo+0.02f,block_behind+kClearBack), t_max=std::min(t_hi-0.02f,block_ahead-kClearAhead);
    if (t_hi-t_lo<0.04f) t_min=t_max=0.5f*(t_lo+t_hi);
    const float t_at=t_min<=t_max ? std::min(std::max(0.f,t_min),t_max) : 0.5f*(t_min+t_max);
    r.blocked=block_behind+kClearBack>t_lo+0.02f || block_ahead-kClearAhead<t_hi-0.02f;
    const float u_at=r.width<=0.05f ? 0.5f*(u_lo+u_hi) : std::min(std::max(0.f,u_lo+0.025f),u_hi-0.025f);
    // The palm on the face (the prism's skin): the handle's centre a handle's
    // radius in front of it, as the controller sits in the real hand.
    const V3 centre=c+A*t_at+N*u_at+P*(face-kSkin+kHandle);
    // 5. The prisms over the hand's reach round where it now holds: 1 cm
    // slices, each outlined by its own points, run together while each next
    // one stays within 3 mm of the run's outline all round (a uniform
    // handguard is one prism; a neighbouring part's outline is kept to its
    // own centimetre). A slice with too few points between two that have
    // them (a sparse model's long face) takes the nearest of theirs on both
    // sides; one beyond the last that has them is left out (the part ends
    // there). Too many prisms: the 3 mm doubles.
    V3 e1, e2;
    if (along_bore)
    {
        // Upright across the bore, as handguards are shaped.
        V3 side=Cross(V3(0.f,1.f,0.f),A);
        if (Length(side)<0.5f) side=N;
        e1=Normalized(side);
    }
    else e1=N;
    e2=Cross(A,e1);
    // What stands out toward the palm (the obstacles above, up to 6 cm in
    // front of the face) gets prisms of its own: the palm and fingers keep
    // off it too, without it widening the part's.
    Outline slices[kSlices], blocks[kSlices];
    cloud([&](const V3& p)
    {
        const V3 q=p-c;
        const float t=Dot(q,A)-t_at;
        if (!(t>=-kCover && t<kCover)) return;  // a NaN fails it too: its slice index would be off the array
        const float u=Dot(q,N), s=Dot(q,P);
        const int n=std::min(kSlices-1,int((t+kCover)/kSlice));
        if (in_part(u,s)) slices[n].Add(Dot(q,e1),Dot(q,e2),t);
        else if (std::abs(u)<=span && s<face-0.005f && s>=face-0.06f) blocks[n].Add(Dot(q,e1),Dot(q,e2),t);
    });
    // Slices run together into at most `cap` prisms.
    const auto build=[&](const Outline* raw, bool fill, int cap)
    {
        bool used[kSlices]={};
        Outline filled[kSlices];
        for (int n=0;n<kSlices;++n)
        {
            if (raw[n].count>=3) { filled[n]=raw[n]; used[n]=true; continue; }
            if (!fill) continue;
            int before=n-1, after=n+1;
            while (before>=0 && raw[before].count<3) --before;
            while (after<kSlices && raw[after].count<3) ++after;
            if (before<0 || after>=kSlices) continue;
            filled[n]=raw[before];
            filled[n].Merge(raw[after]);
            filled[n].t_lo=-kCover+kSlice*float(n); filled[n].t_hi=filled[n].t_lo+kSlice;
            used[n]=true;
        }
        struct Run { Outline outline; float lo, hi; };
        Run runs[kMaxPrisms];
        int run_count=0;
        for (float tolerance=0.003f;tolerance<0.05f;tolerance*=2.f)
        {
            run_count=0;
            bool fits=true;
            for (int n=0;n<kSlices && fits;++n)
            {
                if (!used[n]) continue;
                const float lo=std::max(-kCover+kSlice*float(n),filled[n].t_lo-kSkin);
                const float hi=std::min(-kCover+kSlice*float(n+1),filled[n].t_hi+kSkin);
                bool join=n>0 && run_count>0 && used[n-1];
                if (join)
                {
                    const Outline& o=runs[run_count-1].outline;
                    for (int k=0;k<kDirections && join;++k) join=std::abs(o.reach[k]-filled[n].reach[k])<=tolerance;
                }
                if (join)
                {
                    runs[run_count-1].outline.Merge(filled[n]);
                    runs[run_count-1].hi=hi;
                }
                else if (run_count<cap) runs[run_count++]=Run{filled[n],lo,hi};
                else fits=false;
            }
            if (fits) break;
        }
        for (int n=0;n<run_count;++n)
        {
            if (runs[n].hi-runs[n].lo<0.002f) continue;
            const size_t first=r.shape.size();
            AddPrism(r.shape,runs[n].outline,c,e1,e2,A,runs[n].lo+t_at,runs[n].hi+t_at);
            if (r.shape.size()==first) continue;
            r.start[r.prisms++]=int(first);
            r.start[r.prisms]=int(r.shape.size());
        }
    };
    build(slices,true,kPartPrisms);
    const int part_prisms=r.prisms;
    if (!part_prisms) return r;
    build(blocks,false,kMaxPrisms-part_prisms);
    r.obstacles=r.prisms-part_prisms;
    if (!r.prisms) return r;
    r.hand.centre=centre;
    // The part across the palm slantwise, as in a real power grip: from the
    // index's knuckle to the heel of the hand on the little finger's side
    // (the knuckle line turned kSlant off the part, its index end toward
    // the fingers). Along the knuckle line, the thumb's bend (toward the
    // little finger) only laid it along the part, its tip 1-2 cm off it.
    r.part_axis=A;
    r.hand.axis=Normalized(A*std::cos(kSlant)-N*std::sin(kSlant));
    r.hand.knuckles=Normalized(A*std::sin(kSlant)+N*std::cos(kSlant));
    r.moved=Length(centre-c);
    r.valid=true;
    return r;
}
}

// `cloud(visit)` calls visit(const V3&) once for every point of the visible
// model in the weapon's space; it is walked four to eight times. `right`:
// the support hand is a right hand. `bore`: unit, toward the muzzle.
template<class Cloud>
SupportGripResult SolveSupportGrip(const SupportHand& in, bool right, const V3& bore, const Cloud& cloud)
{
    using namespace support_grip;
    const V3 hand_axis=Normalized(in.axis);
    if (Length(hand_axis)<0.5f) return SupportGripResult();
    // A fist within 50 degrees of the bore holds a part along it (a
    // handguard, barrel, carry handle or rail), whichever way it points.
    const float along=Dot(hand_axis,bore);
    const V3 lengthwise=along>=0.f ? bore : -bore;
    if (std::abs(along)>=kAlongBore) return support_grip_detail::SolveAlong(in,right,lengthwise,true,cloud);
    // Further round, a part along the hand that it closes round (a vertical
    // grip, at most 6 cm across near the palm); a longer one (a handguard
    // held across) is held lengthwise, the hand turned onto the bore: flat
    // along it, its fingers met parts the prisms across it leave out.
    SupportGripResult across=support_grip_detail::SolveAlong(in,right,hand_axis,false,cloud);
    if (across.valid && across.width<=kAcrossWidth) return across;
    return support_grip_detail::SolveAlong(in,right,lengthwise,true,cloud);
}

// Lays the hand on the part: the least move along `out` (unit, away from it:
// the palm's normal reversed) that leaves every sphere clear of the scene,
// none inside a prism and each its radius off the surface, up to `limit`.
// The palm's own volume and each finger's first segment opened as far as it
// goes: a curl cannot take those out of the way, so the hand moves instead.
// Along one line (the hand keeps its alignment on the part): 2 mm steps out,
// then halved three times back toward the part. Bounded: at most 17 passes.
inline V3 LayPalm(const HandScene& scene, const V3* centres, const float* radii, int count, const V3& out,
    float limit=0.025f)
{
    const auto clear=[&](float s)
    {
        for (int n=0;n<count;++n)
        {
            const V3 p=centres[n]+out*s;
            if (scene.FastDistance(p)<radii[n]-0.0002f) return false;
            if (scene.Contains(p)) return false;
        }
        return true;
    };
    if (clear(0.f)) return V3(0,0,0);
    float lo=0.f, hi=-1.f;
    for (float s=0.002f;s<=limit+1e-6f;s+=0.002f)
    {
        if (clear(s)) { hi=s; break; }
        lo=s;
    }
    if (hi<0.f) return out*limit;
    for (int n=0;n<3;++n)
    {
        const float mid=0.5f*(lo+hi);
        if (clear(mid)) hi=mid; else lo=mid;
    }
    return out*hi;
}
}
