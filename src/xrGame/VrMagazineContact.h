#pragma once
#include "VrContactField.h"

// Magazine insertion: a held
// magazine follows the hand exactly and never collides with the gun in the
// other hand. When its feed lips enter the zone just below the well's mouth,
// lined up within about 28 degrees, the well takes it: a funnel, in which it
// still follows the hand but only as far aside and askew as the well leaves
// room for at that depth (RoomAt), until the catch closes on it
// (MagazineGuide). Measured per weapon from its model and reload animation
// (the well's way in and its mouth).
namespace vr
{
// Released magazines follow only the start of the insertion path, then fall.
// Shared by the simulation and its debug drawing.
constexpr float kMagazineEjectShare = 0.1f;

inline Frame Orthonormal(Frame f)
{
    f.i=Normalized(f.i);
    f.j=Normalized(f.j-f.i*Dot(f.j,f.i));
    f.k=Cross(f.i,f.j);
    return f;
}
inline V3 RotateVector(const V3& v, const V3& axis, float angle)
{
    // Rodrigues; axis is unit.
    const float c=std::cos(angle), s=std::sin(angle);
    return v*c+Cross(axis,v)*s+axis*(Dot(axis,v)*(1.f-c));
}
// Rotates a frame's basis by rotation vector w (axis*angle) about `pivot`.
inline void RotateFrame(Frame& f, const V3& w, const V3& pivot)
{
    const float angle=Length(w);
    if (angle<1e-9f) return;
    const V3 axis=w*(1.f/angle);
    f.i=RotateVector(f.i,axis,angle); f.j=RotateVector(f.j,axis,angle); f.k=RotateVector(f.k,axis,angle);
    f.c=pivot+RotateVector(f.c-pivot,axis,angle);
}
// Rotation vector taking frame a's basis onto b's.
inline V3 RotationBetween(const Frame& a, const Frame& b)
{
    // R = sum b_n (a_n)^T maps a's axes onto b's.
    const V3* A[3]={&a.i,&a.j,&a.k};
    const V3* B[3]={&b.i,&b.j,&b.k};
    float r[3][3]={};
    for (int n=0;n<3;++n)
    {
        const float av[3]={A[n]->x,A[n]->y,A[n]->z}, bv[3]={B[n]->x,B[n]->y,B[n]->z};
        for (int row=0;row<3;++row) for (int col=0;col<3;++col) r[row][col]+=bv[row]*av[col];
    }
    const float trace=r[0][0]+r[1][1]+r[2][2];
    const float angle=std::acos(std::max(-1.f,std::min(1.f,(trace-1.f)*0.5f)));
    V3 axis(r[2][1]-r[1][2],r[0][2]-r[2][0],r[1][0]-r[0][1]);
    const float s=Length(axis);
    if (s<1e-7f)
    {
        if (angle<1e-3f) return V3(0,0,0);
        // Half turn: the axis is the column of R+I with the largest norm.
        int best=0;
        for (int n=1;n<3;++n) if (r[n][n]>r[best][best]) best=n;
        axis=V3(r[0][best]+(best==0),r[1][best]+(best==1),r[2][best]+(best==2));
        return Normalized(axis)*angle;
    }
    return axis*(angle/s);
}
// Interpolates two rigid frames (u in 0..1), turning about `pivot` (local
// space) while it moves in a straight line: no point of a body within r of
// the pivot moves further than u*(pivot travel + angle*r).
inline Frame Blend(const Frame& a, const Frame& b, float u, const V3& pivot=V3(0,0,0))
{
    Frame f=a;
    const V3 from=a.Apply(pivot), to=b.Apply(pivot);
    RotateFrame(f,RotationBetween(a,b)*u,from);
    f=Orthonormal(f);
    f.c=f.c+(Lerp(from,to,u)-f.Apply(pivot));
    return f;
}

// The magazine's surface samples in its own (bone) space.
struct MagazineBody
{
    std::vector<V3> samples;
    void Build(const std::vector<V3>& points) { samples=points; }
};

// The magazine's way into the well, from the weapon's reload animation (or
// a straight line along the measured well axis): magazine poses in weapon
// space from seated (s=0) to just clear of the mouth (s=1).
struct InsertPath
{
    std::vector<Frame> poses;
    V3 lead;              // magazine-space point that enters first (feed lips)
    float length=0.f;     // lead travel from mouth to seat
    bool Valid() const { return poses.size()>=2 && length>0.005f; }
    void Finish()
    {
        length=0.f;
        for (size_t n=1;n<poses.size();++n)
            length+=Length(poses[n].Apply(lead)-poses[n-1].Apply(lead));
    }
    Frame At(float s) const
    {
        // Fewer than two poses (no valid path): no segment to blend.
        if (poses.size()<2) return poses.empty() ? Frame() : poses.front();
        s=std::max(0.f,std::min(1.f,s));
        const float f=s*float(poses.size()-1);
        const size_t n=std::min(poses.size()-2,size_t(f));
        return Blend(poses[n],poses[n+1],f-float(n));
    }
    // Outward unit direction of the lead at s.
    V3 Tangent(float s) const
    {
        if (poses.size()<2) return V3(0,0,0);
        const float h=1.f/float(poses.size()-1);
        const float a=std::max(0.f,s-h*0.5f), b=std::min(1.f,a+h);
        return Normalized(At(b).Apply(lead)-At(a).Apply(lead));
    }
    // Path parameter of the point nearest p (the lead's position), extended
    // past both ends along the end tangents; `lateral` is the offset from it.
    float Project(const V3& p, float& lateral) const
    {
        float best=1e30f, s=0.f;
        const float step=1.f/float(poses.size()-1);
        for (size_t n=0;n+1<poses.size();++n)
        {
            const V3 a=poses[n].Apply(lead), b=poses[n+1].Apply(lead), ab=b-a;
            const float len2=Dot(ab,ab);
            float t=len2>1e-12f ? Dot(p-a,ab)/len2 : 0.f;
            if (n>0) t=std::max(t,0.f);
            if (n+2<poses.size()) t=std::min(t,1.f);
            const V3 q=a+ab*t;
            const float d=Dot(p-q,p-q);
            if (d<best) { best=d; s=(float(n)+t)*step; lateral=std::sqrt(d); }
        }
        return s;
    }
    float mouth=1.f;        // where the magazine starts entering the receiver (path parameter)
    // A shallow well a magazine rocks into (an AK's front lug, then its
    // catch): the way it leans about the weapon's cross axis on the way in,
    // +1 or -1; 0 for a well it slides straight into.
    float rock=0.f;
    // Finds `mouth`: walking in from the outer end, the first place the
    // magazine's samples come within 4 mm of the receiver.
    void MeasureMouth(const ContactField& receiver, const std::vector<V3>& samples)
    {
        mouth=1.f;
        if (!Valid() || samples.empty()) return;
        for (int i=0;i<=64;++i)
        {
            const float s=1.f-float(i)/64.f;
            const Frame f=At(s);
            float d=receiver.Band();
            for (const V3& p:samples) d=std::min(d,receiver.Distance(f.Apply(p)));
            if (d<0.004f) { mouth=std::min(1.f,s+1.f/64.f); return; }
        }
    }
};

// The insertion zone, relative to the well's mouth (InsertPath::mouth).
struct InsertZone
{
    float reach=0.01f;   // how far below the mouth the zone starts (m)
    float radius=0.018f; // how far across the well's line it reaches (m)
    float tilt=0.49f;    // how far off the well's line a magazine may be (~28 degrees)
    float rearm=0.015f;  // a magazine just taken out must first leave the zone by this much
};
enum InsertState { InsertOutside, InsertNear, InsertTaken };
// Where a magazine (its pose in weapon space) is relative to the zone:
// outside it (with the re-arm margin), near it, or in it and lined up.
inline InsertState InsertCheck(const InsertPath& path, const Frame& mag, const InsertZone& zone)
{
    if (!path.Valid()) return InsertOutside;
    float lateral=0.f;
    const float s=path.Project(mag.Apply(path.lead),lateral);
    // Metres below the mouth (negative: inside the well); a magazine pushed
    // 2 cm past its seat has gone through the gun, not into it.
    const float below=(s-path.mouth)*path.length;
    const float deepest=-path.mouth*path.length-0.02f;
    if (below>zone.reach+zone.rearm || below<deepest-zone.rearm || lateral>zone.radius+zone.rearm)
        return InsertOutside;
    if (below>zone.reach || below<deepest || lateral>zone.radius) return InsertNear;
    // Lined up: its way in within `tilt` of the well's, facing the right way.
    const float at=std::min(1.f,std::max(0.f,path.mouth));
    const Frame seat=path.At(at);
    const V3 in=-path.Tangent(at);
    if (Dot(mag.Rotate(seat.InverseRotate(in)),in)<std::cos(zone.tilt)) return InsertNear;
    if (Dot(mag.k,seat.k)<0.f) return InsertNear;
    return InsertTaken;
}

// The room the well leaves a magazine whose lead is at `s` on the path. A
// magazine barely in is loose; deeper, the well's walls hold it straight:
// across, from the zone's own radius just below the mouth to 2 mm once it
// is 1 cm in, and in tilt as far as a few millimetres of play allow over the
// depth that is in. The lean is the extra room of a well a magazine rocks
// into (InsertPath::rock), its front going in first.
struct InsertRoom { float across, tilt, lean; };
constexpr float kWellPlay=0.002f;       // across, once inside (m)
constexpr float kWellTiltPlay=0.0025f;  // at the end of what is inside (m)
constexpr float kRockAtSeat=0.07f;      // lean left at the seat (~4 degrees) ...
constexpr float kRockAtMouth=0.38f;     // ... and at the mouth (~22)
constexpr float kRockNeeds=0.14f;       // half way in it leans at least this much (~8)
inline float InsertDepth(const InsertPath& path, float s) { return (path.mouth-s)*path.length; }
inline InsertRoom RoomAt(const InsertPath& path, const InsertZone& zone, float s)
{
    const float depth=InsertDepth(path,s);
    InsertRoom r;
    const float in=std::max(0.f,std::min(1.f,(depth+zone.reach)/(0.01f+zone.reach)));
    r.across=zone.radius+(kWellPlay-zone.radius)*in;
    r.tilt=depth>1e-4f ? std::min(zone.tilt,kWellTiltPlay/depth) : zone.tilt;
    const float out=path.mouth>1e-4f ? std::max(0.f,std::min(1.f,s/path.mouth)) : 0.f;
    r.lean=path.rock!=0.f ? kRockAtSeat+(kRockAtMouth-kRockAtSeat)*out : 0.f;
    return r;
}
// How far a held magazine leans the way it rocks in, off the path's pose at s.
inline float LeanAt(const InsertPath& path, const Frame& mag, float s)
{
    return RotationBetween(path.At(s),mag).x*(path.rock<0.f ? -1.f : 1.f);
}
// The deepest the well lets a leaning magazine go: `s`, or further out until
// its lean fits. Rotated back, it goes home.
inline float LeanLimit(const InsertPath& path, const InsertZone& zone, const Frame& mag, float s)
{
    if (path.rock==0.f || s>=path.mouth) return s;
    const auto fits=[&](float at)
    {
        const InsertRoom r=RoomAt(path,zone,at);
        return LeanAt(path,mag,at)<=r.tilt+r.lean;
    };
    if (fits(s)) return s;
    float deep=s, out=path.mouth;
    if (!fits(out)) return out;
    for (int n=0;n<10;++n)
    {
        const float middle=(deep+out)*0.5f;
        if (fits(middle)) out=middle; else deep=middle;
    }
    return out;
}

// A magazine the well has taken. The hand drives it: its pose is the hand's,
// limited to the room the well leaves at that depth (RoomAt), so nothing is
// pulled onto a line or timed. Pushed home, the catch takes the last
// millimetres; a quick push carries on at its own speed.
struct MagazineGuide
{
    bool active=false;
    bool armed=false;   // may seat itself (a magazine drawn out of its seat must first come half out)
    bool closing=false; // the catch has it: it goes home by itself
    Frame carry;        // the magazine in the hand's pose (identity but for one grabbed off its own pose)
    Frame pose;         // where it is (weapon space)
    float s=1.f;        // where it is on the path (0 seated)
    float last=1.f;     // where the hand drove it last frame
    float speed=0.f;    // the hand's push along the path (m/s, smoothed)
    float push=0.f;     // the speed a quick push carries on at; 0: none
    float over_across=0.f, over_tilt=0.f; // outside the room when taken: let in over `ease`
    float eased=1.f;
    float part=0.f;     // 1 as it leaves the well, 0 once wholly the hand's
    Frame parted;       // its pose in the hand's as it left
    float seat_at=0.92f;    // pushed in this far, the catch closes
    float close_time=0.04f; // over this long
    float push_speed=0.4f;  // pushed in this fast (m/s), a third in: it carries on
    float push_from=0.33f;
    float ease=0.08f;
    float part_time=0.1f;
    float stays_at=0.85f;   // let go this far in or more, it goes home

    // Taken at the mouth, from the hand.
    void Take(const Frame& held, const InsertPath& path, const InsertZone& zone, float at)
    {
        *this=MagazineGuide();
        active=armed=true; s=last=at; pose=held;
        // Taken where the well leaves less room than it needs (put straight
        // to the side of its line, or a fast hand well inside at once).
        const float top=path.mouth+zone.reach/path.length;
        const Frame on=path.At(std::max(0.f,std::min(top,at)));
        const InsertRoom room=RoomAt(path,zone,at);
        over_across=std::max(0.f,Length(Off(path,on,held,at))-room.across);
        over_tilt=std::max(0.f,Length(RotationBetween(on,held))-room.tilt);
        eased=0.f;
    }
    // The hand closed on a magazine in the well (seated, or on its way out:
    // `at`), usually nowhere near lined up with it: held there rigidly.
    void TakeFromSeat(const Frame& held, const InsertPath& path, float at=0.f)
    {
        *this=MagazineGuide();
        active=true; s=last=at; pose=path.At(at);
        carry=pose.Then(held.Inverse());
    }
    // How far in it is: 0 at the mouth, 1 seated.
    float In(const InsertPath& path) const
    {
        return path.mouth>1e-4f ? std::max(0.f,std::min(1.f,(path.mouth-s)/path.mouth)) : 1.f;
    }
    // Where the magazine is drawn: in the well, or easing from there into the
    // hand's own hold as it leaves.
    bool Drawn() const { return active || part>0.f; }
    Frame Pose(const Frame& held) const
    {
        if (active || part<=0.f) return active ? pose : held;
        return Blend(held,parted.Then(held),SmoothStep(part));
    }
    // The magazine's lead off the path's, across the way in.
    static V3 Off(const InsertPath& path, const Frame& on, const Frame& mag, float at)
    {
        const V3 d=mag.Apply(path.lead)-on.Apply(path.lead), along=path.Tangent(at);
        return d-along*Dot(d,along);
    }
    void Leave(const Frame& held)
    {
        active=closing=false; push=0.f;
        part=1.f; parted=pose.Then(held.Inverse());
    }
};
enum GuideEvent { GuideNone, GuideSeated, GuideLeft };
enum ReleaseOutcome { ReleaseDrops, ReleaseSeats };
// What letting go of the magazine does: nearly home the catch takes it, short
// of that it slides back out. This does not depend on `armed`, which only
// stops it seating itself while it is being drawn out.
inline ReleaseOutcome OnRelease(const MagazineGuide& g, const InsertPath& path)
{
    return g.active && g.In(path)>=g.stays_at ? ReleaseSeats : ReleaseDrops;
}
// The magazine's pose with its lead at `s`: the hand's, limited to the room.
inline Frame RoomPose(const MagazineGuide& g, const InsertPath& path, const InsertZone& zone, const Frame& mag, float s)
{
    const Frame on=path.At(s);
    const InsertRoom room=RoomAt(path,zone,s);
    const float left=1.f-SmoothStep(g.eased);
    const float across=room.across+g.over_across*left, tilt=room.tilt+g.over_tilt*left;
    V3 turn=RotationBetween(on,mag);
    if (path.rock!=0.f)
    {
        // The lean has its own room, one way only; the rest is the well's.
        const float way=path.rock<0.f ? -1.f : 1.f;
        // Pushed straight up it still goes in front first: its rear cannot
        // pass before the front has hooked. None at the mouth or the seat.
        const float out=std::max(0.f,std::min(1.f,s/std::max(path.mouth,1e-4f)));
        const float needs=kRockNeeds*4.f*out*(1.f-out)-LeanAt(path,on,0.f);
        const float lean=std::max(std::max(-tilt,needs),std::min(tilt+room.lean,turn.x*way));
        const float others=std::sqrt(turn.y*turn.y+turn.z*turn.z);
        const float keep=others>tilt ? tilt/others : 1.f;
        turn=V3(lean*way,turn.y*keep,turn.z*keep);
    }
    else if (Length(turn)>tilt) turn=turn*(tilt/Length(turn));
    V3 off=MagazineGuide::Off(path,on,mag,s);
    if (Length(off)>across) off=off*(across/Length(off));
    // Drawn out past the zone it goes on out with the hand.
    float lateral=0.f;
    const float beyond=path.Project(mag.Apply(path.lead),lateral)-(path.mouth+zone.reach/path.length);
    if (beyond>0.f) off=off+path.Tangent(s)*(beyond*path.length);
    Frame f=on;
    RotateFrame(f,turn,on.Apply(path.lead));
    f=Orthonormal(f);
    f.c=f.c+(on.Apply(path.lead)+off-f.Apply(path.lead));
    return f;
}
// One frame: the hand's magazine pose `held` (weapon space).
inline GuideEvent StepGuide(MagazineGuide& g, const InsertPath& path, const InsertZone& zone,
    const Frame& held, float dt)
{
    if (!g.active)
    {
        g.part=std::max(0.f,g.part-dt/g.part_time);
        return GuideNone;
    }
    if (!path.Valid()) return GuideNone;
    if (g.closing)
    {
        // The rest of the way at the push's speed, or in close_time.
        const float rate=std::max((1.f-g.stays_at)*path.mouth/g.close_time,g.push/path.length);
        const float before=g.s;
        g.s=std::max(0.f,g.s-rate*dt);
        g.pose=Blend(path.At(0.f),g.pose,before>1e-6f ? g.s/before : 0.f,path.lead);
        if (g.s>0.f) return GuideNone;
        g.active=g.closing=false;
        return GuideSeated;
    }
    const Frame mag=g.carry.Then(held);
    float lateral=0.f;
    const float wanted=path.Project(mag.Apply(path.lead),lateral);
    // Drawn back out of the zone (or pulled well off the line): it is the
    // hand's again.
    const float top=path.mouth+zone.reach/path.length;
    if (wanted>top+zone.rearm/path.length || lateral>zone.radius+2.f*zone.rearm)
    {
        g.Leave(held);
        return GuideLeft;
    }
    const float seconds=std::max(dt,1e-3f);
    g.speed+=((g.last-wanted)*path.length/seconds-g.speed)*0.5f;
    g.last=wanted;
    g.eased=std::min(1.f,g.eased+dt/g.ease);
    float s=std::max(0.f,std::min(top,wanted));
    if (g.push>0.f) s=std::min(s,std::max(0.f,g.s-g.push*dt/path.length));
    const float fits=LeanLimit(path,zone,mag,s);
    // Stopped by its own lean, a push is spent.
    if (fits>s) g.push=0.f;
    g.s=fits;
    g.pose=RoomPose(g,path,zone,mag,g.s);
    const float in=g.In(path);
    if (in<0.5f) g.armed=true;
    if (g.armed && g.push<=0.f && in>=g.push_from && g.speed>=g.push_speed && fits<=s) g.push=g.speed;
    if (g.armed && in>=g.seat_at) g.closing=true;
    return GuideNone;
}
}
