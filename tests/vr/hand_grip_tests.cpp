// Whole-hand grip regressions on the stock first-person hand skeleton
// (hand_bind_fixture.h): bottle neck, thin rod, back and side of the hand,
// thumb axes on both hands, penetration recovery, a moving controller and
// left/right symmetry. Each grip runs the order production uses: contact
// side and placement, thumb, fingers knuckle outward, then the whole-digit
// feasibility gate. Clearances are checked by brute force against every
// triangle, independently of the solver's grid.
#include "hand_bind_fixture.h"
#include "check.h"
#include <chrono>
#include <cstdio>
#include <vector>

using namespace vr;

namespace
{
struct Hand
{
    HandRig rig;
    float bind_curl[HandRig::kDigits][HandRig::kJoints]={};
    V3 palm, forward, radial, centre, knuckles, seat;
    int side=0;
};
Hand MakeHand(int side)
{
    Hand h;
    h.side=side;
    fixture::StockHand(side,h.rig,h.palm,h.forward,h.radial,true,h.bind_curl);
    h.knuckles=(h.rig.digit[1].joint[0].local.c+h.rig.digit[2].joint[0].local.c)*0.5f;
    h.centre=h.knuckles-h.forward*0.045f;
    // A power grip's seat: the base of the fingers (production's
    // vr_grip_points).
    h.seat=h.knuckles-h.forward*0.015f;
    return h;
}
// Production's palm skin: the palm sphere's radius plus the placement gap.
constexpr float kPalmSkin=0.012f+0.008f, kSideSkin=0.04f;
// The held-grip rest shapes relative to the bind pose (player_hud_legs.cpp
// `wrap`), thumb / index / the rest.
const float kWrap[3][3]={{0.45f,0.60f,0.50f},{1.0f,1.2f,0.8f},{1.10f,1.30f,0.90f}};

// A closed surface of revolution: `profile` (radius, height) pairs from the
// bottom to the top, about `axis` through `base`.
void AddRevolved(std::vector<Tri>& out, const V3& base, const V3& axis, const V3& across,
    const float (*profile)[2], int points, int sides=40)
{
    const V3 a=Normalized(axis), u=Normalized(across-a*Dot(across,a)), w=Cross(a,u);
    const auto at=[&](int p, int s)
    {
        const float angle=6.2831853f*float(s%sides)/float(sides);
        return base+a*profile[p][1]+(u*std::cos(angle)+w*std::sin(angle))*profile[p][0];
    };
    for (int p=0;p+1<points;++p)
        for (int s=0;s<sides;++s)
        {
            out.push_back({at(p,s),at(p+1,s),at(p+1,s+1)});
            out.push_back({at(p,s),at(p+1,s+1),at(p,s+1)});
        }
}
// The stock vodka bottle's visible shape (dev_vodka.ogf: body 33 mm, neck
// 15.5 mm radius), base at `base`, its top toward `axis`.
std::vector<Tri> Bottle(const V3& base, const V3& axis, const V3& across)
{
    static const float profile[][2]={{0.f,0.f},{0.033f,0.f},{0.033f,0.18f},{0.0155f,0.215f},{0.0155f,0.29f},{0.f,0.29f}};
    std::vector<Tri> tris;
    AddRevolved(tris,base,axis,across,profile,6);
    return tris;
}
std::vector<Tri> Rod(const V3& middle, const V3& axis, const V3& across, float radius, float length)
{
    const float profile[][2]={{0.f,0.f},{radius,0.f},{radius,length},{0.f,length}};
    std::vector<Tri> tris;
    AddRevolved(tris,middle-Normalized(axis)*(length*0.5f),axis,across,profile,4);
    return tris;
}
std::vector<Tri> Box(const V3& centre, const V3& half, const V3& x, const V3& y)
{
    const V3 X=Normalized(x), Y=Normalized(y-X*Dot(y,X)), Z=Cross(X,Y);
    std::vector<Tri> tris;
    V3 p[8];
    for (int n=0;n<8;++n)
        p[n]=centre+X*((n&1) ? half.x : -half.x)+Y*((n&2) ? half.y : -half.y)+Z*((n&4) ? half.z : -half.z);
    static const int faces[6][4]={{0,1,3,2},{4,6,7,5},{0,4,5,1},{2,3,7,6},{0,2,6,4},{1,5,7,3}};
    for (const auto& f:faces) { tris.push_back({p[f[0]],p[f[1]],p[f[2]]}); tris.push_back({p[f[0]],p[f[2]],p[f[3]]}); }
    return tris;
}
std::vector<Tri> Moved(const std::vector<Tri>& tris, const V3& by)
{
    std::vector<Tri> out=tris;
    for (Tri& t:out) { t.a=t.a+by; t.b=t.b+by; t.c=t.c+by; }
    return out;
}
// Exact, brute-force clearance of a posed digit (negative: inside its skin).
float BruteClearance(const HandRig& rig, int d, const Frame* frames, const std::vector<Tri>& tris)
{
    float least=1.f;
    for (int k=0;k<rig.digit[d].count;++k)
    {
        const HandRig::Joint& joint=rig.digit[d].joint[k];
        const V3 a=frames[k].Apply(joint.tip*(k ? 0.f : 0.3f)), b=frames[k].Apply(joint.tip);
        float best=1e30f;
        for (const Tri& t:tris) { V3 s, u; best=std::min(best,SegmentTriangleSq(a,b,t,s,u)); }
        least=std::min(least,std::sqrt(best)-joint.radius);
    }
    return least;
}
float PointClearance(const V3& p, const std::vector<Tri>& tris)
{
    float best=1e30f;
    for (const Tri& t:tris) { const V3 d=p-ClosestOnTriangle(p,t.a,t.b,t.c); best=std::min(best,Dot(d,d)); }
    return std::sqrt(best);
}

struct Grip
{
    float curl[HandRig::kDigits][HandRig::kJoints]={};
    float opposition=0.f;
    float clearance[HandRig::kDigits]={};   // brute force, after the gate
    float depth_before_gate[HandRig::kDigits]={};
    V3 shift;
    bool placed=false;
    double microseconds=0.0, gate_microseconds=0.0;
};

// Fits the hand (wrist = identity) on `tris`: placement first when asked
// (the object moves; the hand is the controller), then the thumb and
// fingers, then the gate. `warm`: the previous grip on the same object.
// What a grab does to a loose item, as VrPickup.cpp's Placement: slid
// across the palm so its nearest surface to the seat (`centre`: its middle,
// for a pointer pull) lies on the palm's normal through the seat at the base
// of the fingers, then laid onto the palm over the hand's own footprint, from
// behind the whole item. Moves `tris`; returns how far.
V3 Place(const Hand& h, std::vector<Tri>& tris, bool centre, const Frame& wrist=Frame())
{
    TriMesh mesh; mesh.Build(tris);
    HandScene scene; scene.Add(&mesh,Frame());
    const V3 seat=wrist.Apply(h.seat), palm=wrist.Rotate(h.palm);
    V3 aim=(mesh.BoundsMin()+mesh.BoundsMax())*0.5f;
    if (!centre) { TriMesh::Hit hit; if (scene.Closest(seat,0.5f,hit)) aim=hit.on; }
    const V3 off=aim-seat;
    const V3 lateral=off-palm*Dot(off,palm);
    HandFootprint footprint=PalmFootprint(h.rig,h.forward);
    for (int n=0;n<footprint.count;++n) footprint.point[n]=wrist.Apply(footprint.point[n])+lateral;
    const float size=Length(mesh.BoundsMax()-mesh.BoundsMin());
    V3 correction;
    if (!HandFootprintPlacement(scene,footprint,palm,correction,kPalmSkin,
        std::min(0.25f,std::max(PlacementDefaults().max_shift,size+0.05f)),std::min(0.3f,std::max(0.06f,size+0.03f))))
        correction=V3(0,0,0);
    const V3 total=correction-lateral;
    tris=Moved(tris,total);
    return total;
}
Grip Fit(const Hand& h, std::vector<Tri>& tris, bool place, const Frame& wrist=Frame(), const Grip* warm=nullptr)
{
    Grip g;
    if (place) { g.shift=Place(h,tris,false,wrist); g.placed=true; }
    TriMesh mesh;
    mesh.Build(tris);
    HandScene scene; scene.Add(&mesh,Frame());
    const auto t0=std::chrono::steady_clock::now();
    Frame fitted[HandRig::kDigits*HandRig::kJoints];
    // Production's order: fingers, then the thumb over them.
    for (int d:{1,2,3,4,0})
    {
        const int group=std::min(d,2);
        DigitGoal goal;
        for (int j=0;j<h.rig.digit[d].count;++j) goal.rest[j]=h.bind_curl[d][j]+kWrap[group][std::min(j,2)];
        goal.opposition=d==0 ? 0.5f : 0.f;
        // As production: a power grip closes to contact, the thumb starting
        // out of the palm's way.
        goal.close_to_contact=true;
        if (d==0) goal.open_opposition=-0.4f;
        goal.avoid_palm=true;
        goal.palm_point=h.knuckles-h.forward*0.055f;
        goal.palm_end=h.knuckles-h.forward*0.025f;
        goal.neighbours=fitted; goal.neighbour_rig=&h.rig;
        goal.neighbour_first=1; goal.neighbour_count=d ? d : HandRig::kDigits;
        float opposition=0.f;
        FitDigit(scene,h.rig,d,wrist,goal,g.curl[d],opposition);
        const auto g0=std::chrono::steady_clock::now();
        OpenUntilClear(scene,h.rig,d,wrist,g.curl[d],opposition);
        g.gate_microseconds+=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-g0).count();
        if (!d) g.opposition=opposition;
        h.rig.Pose(d,wrist,g.curl[d],opposition,&fitted[d*HandRig::kJoints]);
    }
    g.microseconds=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count();
    for (int d=0;d<HandRig::kDigits;++d)
        g.clearance[d]=BruteClearance(h.rig,d,&fitted[d*HandRig::kJoints],tris);
    return g;
}
float Least(const Grip& g) { float m=1.f; for (float c:g.clearance) m=std::min(m,c); return m; }
int Touching(const Grip& g, int from, float within=0.002f)
{
    int n=0;
    for (int d=from;d<HandRig::kDigits;++d) n+=g.clearance[d]<=within;
    return n;
}
void Print(const char* name, const Grip& g)
{
    std::printf("%-34s clearance mm:",name);
    for (float c:g.clearance) std::printf(" %6.2f",c*1000.f);
    std::printf("  | %.0f us (gate %.0f)\n",g.microseconds,g.gate_microseconds);
    std::printf("%-34s curls (rad):","");
    for (int d=0;d<HandRig::kDigits;++d) std::printf("  %.2f/%.2f/%.2f",g.curl[d][0],g.curl[d][1],g.curl[d][2]);
    std::printf("  opp %.2f; depth before gate mm:",g.opposition);
    for (float e:g.depth_before_gate) std::printf(" %.1f",e*1000.f);
    std::printf("\n");
}
V3 TipOf(const Hand& h, int d, const Grip& g, const Frame& wrist=Frame())
{
    Frame frames[HandRig::kJoints];
    h.rig.Pose(d,wrist,g.curl[d],d ? 0.f : g.opposition,frames);
    const int last=h.rig.digit[d].count-1;
    return h.rig.Tip(d,last,frames[last]);
}
}

int main()
{
    std::printf("Stock hand skeleton (wpn_hand_00), both hands. Clearances: thumb, index, middle, ring, little.\n");
    Grip bottle_grip[2];
    for (int side=0;side<2;++side)
    {
        const Hand h=MakeHand(side);
        const char* hand=side ? "right" : "left";
        std::printf("--- %s hand\n",hand);

        // Anatomy. The extended reference plus the measured bind curls puts
        // every joint back where the bind pose has it (the free hand looks
        // as bound; held shapes are relative to it).
        {
            HandRig bind; V3 p,f,r;
            fixture::StockHand(side,bind,p,f,r);
            float worst=0.f;
            for (int d=0;d<5;++d)
            {
                Frame a[4], b[4];
                const float zero[4]={};
                bind.Pose(d,Frame(),zero,0.f,a);
                h.rig.Pose(d,Frame(),h.bind_curl[d],0.f,b);
                for (int j=0;j<3;++j)
                {
                    worst=std::max(worst,Length(a[j].c-b[j].c));
                    worst=std::max(worst,Length(bind.Tip(d,j,a[j])-h.rig.Tip(d,j,b[j])));
                }
            }
            std::printf("bind pose reproduced on the extended rig within %.2f mm\n",worst*1000.f);
            CHECK(worst<0.001f);
            // The thumb flexes in the plane the bind pose bends it in: across
            // the palm toward the little finger, not toward the palm normal.
            Frame n[4], f1[4];
            const float zero[4]={}, small[4]={0.1f,0.1f,0.1f,0.f};
            h.rig.Pose(0,Frame(),zero,0.f,n); h.rig.Pose(0,Frame(),small,0.f,f1);
            const V3 moved=Normalized(h.rig.Tip(0,2,f1[2])-h.rig.Tip(0,2,n[2]));
            std::printf("thumb flexion moves its tip: palm %+.2f, radial %+.2f, forward %+.2f\n",
                Dot(moved,h.palm),Dot(moved,h.radial),Dot(moved,h.forward));
            CHECK(Dot(moved,h.radial)<-0.5f);
            // Opposition brings it toward the palm and the fingers.
            Frame o[4];
            h.rig.Pose(0,Frame(),zero,0.3f,o);
            const V3 opp=Normalized(h.rig.Tip(0,2,o[2])-h.rig.Tip(0,2,n[2]));
            const V3 across=Normalized(h.rig.digit[1].joint[0].local.c-h.rig.digit[0].joint[0].local.c);
            std::printf("thumb opposition moves its tip: palm %+.2f, toward the index knuckle %+.2f\n",
                Dot(opp,h.palm),Dot(opp,across));
            CHECK(Dot(opp,h.palm)>0.5f);
            // Pinch: within its joints' range the thumb's tip reaches the
            // curled index finger's pad, so the two pads can touch (centre
            // lines closer than the two finger radii).
            {
                Frame index[4], t[4];
                const float index_curl[4]={0.7f,0.8f,0.5f,0.f};
                h.rig.Pose(1,Frame(),index_curl,0.f,index);
                const V3 pad=index[2].Apply(h.rig.digit[1].joint[2].tip*0.5f);
                float best=1e9f;
                for (float o=0.f;o<=0.9f;o+=0.1f)
                    for (float a=-0.1f;a<=0.9f;a+=0.05f)
                        for (float b=0.f;b<=1.2f;b+=0.1f)
                            for (float c=0.f;c<=1.3f;c+=0.1f)
                            {
                                const float curl[4]={a,b,c,0.f};
                                h.rig.Pose(0,Frame(),curl,o,t);
                                best=std::min(best,Length(h.rig.Tip(0,2,t[2])-pad));
                            }
                const float reach=h.rig.digit[0].joint[2].radius+h.rig.digit[1].joint[2].radius;
                std::printf("pinch: thumb tip reaches %.1f mm from the index pad (pads touch within %.1f)\n",
                    best*1000.f,reach*1000.f);
                CHECK(best<reach);
            }
            // Each finger alone curls toward the palm.
            for (int d=1;d<5;++d)
            {
                Frame c[4];
                const float curl[4]={0.6f,0.8f,0.5f,0.f};
                h.rig.Pose(d,Frame(),zero,0.f,n); h.rig.Pose(d,Frame(),curl,0.f,c);
                CHECK(Dot(h.rig.Tip(d,2,c[2])-h.rig.Tip(d,2,n[2]),h.palm)>0.01f);
            }
        }

        // Bottle neck: the neck across the palm, its top toward the thumb,
        // 1 cm further out than it should end; placement brings it to the
        // palm and the fingers wrap it.
        {
            const V3 neck_middle=h.seat+h.palm*(0.0155f+kPalmSkin+0.01f)-h.radial*0.012f;
            std::vector<Tri> tris=Bottle(neck_middle-h.radial*0.2525f,h.radial,h.palm);
            Grip g=Fit(h,tris,true);
            bottle_grip[side]=g;
            Print("bottle neck",g);
            // The palm's gap: the nearest of the hand's own palm and knuckle
            // points (the stock palm is cupped: its ring and little knuckles
            // lie 7 and 17 mm palmward of the index and middle ones, so a
            // neck across it meets the ulnar side first).
            float palm_gap=1.f;
            {
                const HandFootprint footprint=PalmFootprint(h.rig,h.forward);
                for (int n=0;n<footprint.count;++n) palm_gap=std::min(palm_gap,PointClearance(footprint.point[n],tris));
            }
            int wrapped=0;
            const V3 axis_point=neck_middle+g.shift;
            std::printf("  neck moved %.1f mm onto the seat at the base of the fingers\n",Length(g.shift)*1000.f);
            for (int d=1;d<5;++d) wrapped+=Dot(TipOf(h,d,g)-axis_point,h.palm)>0.f;
            const V3 thumb=TipOf(h,0,g)-axis_point;
            std::printf("  nearest palm point to the neck %.1f mm (palm skin %.1f); fingertips past the neck's axis: %d of 4; "
                "thumb tip %.1f mm off, on the %s side\n",palm_gap*1000.f,kPalmSkin*1000.f,wrapped,
                g.clearance[0]*1000.f+0.f,Dot(thumb,h.palm)>0.f ? "far" : "palm");
            CHECK(g.placed);
            CHECK(std::abs(palm_gap-kPalmSkin)<0.002f);
            CHECK(Least(g)>-0.0005f);
            CHECK(Touching(g,1)>=3);
            CHECK(wrapped>=3);
        }

        // A thin rod (6 mm radius) across the palm: wrapped, never entered.
        {
            // Along the hand's own knuckle line (index to little knuckle), as a
            // hand holds a rod: the stock palm is cupped, so a rod square
            // across it would lie 17 mm off the index and middle knuckles.
            const V3 line=Normalized(h.rig.digit[1].joint[0].local.c-h.rig.digit[4].joint[0].local.c);
            std::vector<Tri> tris=Rod(h.seat+h.palm*(0.006f+kPalmSkin+0.01f),line,h.palm,0.006f,0.2f);
            Grip g=Fit(h,tris,true);
            Print("thin rod",g);
            CHECK(Least(g)>-0.0005f);
            CHECK(Touching(g,1)>=3);
        }

        // Starting inside: the neck through the extended fingers, no
        // placement. The fit and the gate never leave a finger deeper than
        // it started, and the result is clear.
        {
            const V3 neck_middle=h.knuckles+h.forward*0.03f+h.palm*0.004f;
            std::vector<Tri> tris=Bottle(neck_middle-h.radial*0.2525f,h.radial,h.palm);
            float start=1.f;
            {
                Frame frames[4];
                const float zero[4]={};
                for (int d=0;d<5;++d) { h.rig.Pose(d,Frame(),zero,0.f,frames); start=std::min(start,BruteClearance(h.rig,d,frames,tris)); }
            }
            Grip g=Fit(h,tris,false);
            Print("start inside the neck",g);
            std::printf("  extended hand starts %.1f mm inside; after the fit the least clearance is %.2f mm\n",
                -start*1000.f,Least(g)*1000.f);
            CHECK(start<-0.002f);
            CHECK(Least(g)>=std::min(start,-0.0005f));
        }

        // A moving controller: the hand drifts and turns on the bottle in
        // small steps, refitted from the last grip each time.
        {
            const V3 neck_middle=h.centre+h.palm*(0.0155f+kPalmSkin);
            std::vector<Tri> tris=Bottle(neck_middle-h.radial*0.2525f,h.radial,h.palm);
            Grip last=Fit(h,tris,false);
            float worst=Least(last);
            Frame wrist;
            for (int step=1;step<=24;++step)
            {
                const float t=float(step);
                wrist=Frame();
                RotateFrame(wrist,h.forward*(0.004f*t)+h.radial*(0.002f*t),h.centre);
                wrist.c=wrist.c+h.palm*(0.0004f*t)+h.radial*(0.001f*t);
                // As production, before the fingers: the palm's own volume
                // is pushed out of the object, moving the whole hand.
                {
                    TriMesh mesh; mesh.Build(tris);
                    HandScene scene; scene.Add(&mesh,Frame());
                    const HandFootprint palm_volume=PalmFootprint(h.rig,h.forward,false);
                    V3 centres[HandFootprint::kMax]; float radii[HandFootprint::kMax];
                    for (int n=0;n<palm_volume.count;++n) { centres[n]=wrist.Apply(palm_volume.point[n]); radii[n]=0.012f; }
                    wrist.c=wrist.c+PalmFit(scene,centres,radii,palm_volume.count);
                }
                Grip g=Fit(h,tris,false,wrist,&last);
                worst=std::min(worst,Least(g));
                last=g;
            }
            std::printf("moving controller (24 steps, 24 mm, 5.5 deg): least clearance %.2f mm\n",worst*1000.f);
            CHECK(worst>-0.0005f);
        }
    }

    // Grabs always seat the item in the palm, centred: a pointer pull that
    // brings it in straddling the hand, and an item lying on the back of
    // the hand when grabbed, both end on the palm's side.
    for (int side=0;side<2;++side)
    {
        const Hand h=MakeHand(side);
        const auto check_in_palm=[&](const char* name, std::vector<Tri>& tris, bool centre)
        {
            Place(h,tris,centre);
            float nearest=1.f;
            V3 lo(1e9f,1e9f,1e9f), hi=-lo;
            for (const Tri& t:tris) for (const V3* q:{&t.a,&t.b,&t.c})
            {
                nearest=std::min(nearest,Dot(*q-h.centre,h.palm));
                lo=Min(lo,*q); hi=Max(hi,*q);
            }
            const V3 middle=(lo+hi)*0.5f-h.seat;
            const float across=Length(middle-h.palm*Dot(middle,h.palm));
            std::printf("%s hand, %s: nearest point %.1f mm in front of the palm line (palm skin %.1f), "
                "middle %.1f mm off the grip seat's normal line\n",side ? "right" : "left",name,nearest*1000.f,kPalmSkin*1000.f,
                across*1000.f);
            CHECK(nearest>kPalmSkin-0.001f);
            if (centre) CHECK(across<0.001f);
            return nearest;
        };
        // Pulled by the pointer: arrives centred on the palm's bone line,
        // half of it behind the hand.
        std::vector<Tri> pulled=Box(h.centre,V3(0.03f,0.02f,0.04f),h.forward,h.radial);
        check_in_palm("pointer pull straddling the hand",pulled,true);
        // Grabbed with the hand lying on it: the item under the back of the
        // hand and off to one side.
        std::vector<Tri> under=Box(h.centre-h.palm*0.045f+h.radial*0.03f,V3(0.03f,0.02f,0.025f),h.forward,h.radial);
        check_in_palm("grabbed lying on the back of the hand",under,false);
    }

    // Left and right, each in its own hand frame, grip the bottle alike.
    {
        float worst=0.f;
        for (int d=0;d<5;++d) for (int j=0;j<3;++j)
            worst=std::max(worst,std::abs(bottle_grip[0].curl[d][j]-bottle_grip[1].curl[d][j]));
        std::printf("bottle grip, left against right: largest joint difference %.3f rad\n",worst);
        CHECK(worst<0.05f);
    }
    // Timing on the bottle grip (Release): a cold fit of the whole hand
    // (five digits and their checks), and a still grip's per-frame cost
    // (the fit's cache check and the palm push-out's cache lookup).
    {
        const Hand h=MakeHand(1);
        const V3 neck_middle=h.seat+h.palm*(0.0155f+kPalmSkin)-h.radial*0.012f;
        std::vector<Tri> tris=Bottle(neck_middle-h.radial*0.2525f,h.radial,h.palm);
        Grip g=Fit(h,tris,false);
        double cold=0.0;
        const int runs=200;
        for (int n=0;n<runs;++n) cold+=Fit(h,tris,false).microseconds;
        TriMesh mesh; mesh.Build(tris);
        HandScene scene; scene.Add(&mesh,Frame());
        CurlState state; PalmCache palm;
        const Frame hand;
        const V3 points[2]={h.centre,h.seat};
        state.Store(hand,&mesh,1,scene,1.f,0.f);
        palm.Store(&mesh,1,scene,points,V3(0,0,0));
        const int checks=1000000;
        volatile int reused=0;
        const auto t0=std::chrono::steady_clock::now();
        for (int n=0;n<checks;++n)
        {
            V3 push;
            const bool hit=state.Check(hand,&mesh,1,scene,1.f,0.f);
            // The production cache-hit path includes the exact-gate guard.
            const bool unchanged=hit && state.Unchanged(hand,scene);
            reused+=unchanged && palm.Find(&mesh,1,scene,points,push);
        }
        const double cached=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count()/checks;
        std::printf("timing: cold whole-hand fit %.1f us (mean of %d); still grip %.3f us per frame\n",cold/runs,runs,cached);
        CHECK(reused==checks);
        Frame jitter=hand; jitter.c.x+=0.0001f;
        CHECK(state.Check(jitter,&mesh,1,scene,1.f,0.f) && !state.Unchanged(jitter,scene));
        // Also measure the actual stricter gate on a solved stock grip,
        // separately from geometry building and the cached production path.
        const auto gate_start=std::chrono::steady_clock::now();
        volatile float depth=0.f;
        constexpr int gates=1000;
        for (int n=0;n<gates;++n) for (int d=0;d<HandRig::kDigits;++d)
        {
            float angles[HandRig::kJoints];
            for (int k=0;k<HandRig::kJoints;++k) angles[k]=g.curl[d][k];
            float opposition=d ? 0.f : g.opposition;
            depth=OpenUntilClear(scene,h.rig,d,hand,angles,opposition);
        }
        const double gate=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-gate_start).count()/gates;
        std::printf("timing: exact final gate, five solved stock digits %.1f us per hand; cached identical poses skip it\n",gate);
        (void)depth;
        (void)g;
    }
    std::printf("PASS: VR hand grips (stock skeleton)\n");
    return 0;
}
