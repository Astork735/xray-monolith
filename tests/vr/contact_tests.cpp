#include "contact_fixture.h"
#include "hand_bind_fixture.h"
#include "../../src/xrGame/VrMagazineWayIn.h"
#include <atomic>
#include <cstring>
#include <new>
#include <random>
#include "check.h"

// Per-frame solves must not touch the heap.
static std::atomic<long> g_allocations{0};
void* operator new(size_t size) { ++g_allocations; if (void* p=std::malloc(size?size:1)) return p; throw std::bad_alloc(); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

using namespace vr;
using namespace fixture;

static Frame At(const V3& c, const V3& rotation=V3(0,0,0))
{
    Frame f; RotateFrame(f,rotation,V3(0,0,0)); f.c=c; return f;
}
static void EmbeddedVolumes()
{
    HandRig rig; const float lengths[3]={0.04f,0.025f,0.02f};
    AddFinger(rig,2,V3(0,0,0),lengths,0.003f);
    for (bool reverse:{false,true})
    {
        std::vector<Tri> tris;
        AddBox(tris,{{-0.02f,-0.008f,-0.01f},{0.02f,0.008f,0.10f}},1);
        if (reverse) for (Tri& t:tris) std::swap(t.b,t.c);
        TriMesh mesh; mesh.Build(tris); HandScene scene; scene.Add(&mesh,Frame());
        float curl[4]={},opposition=0.f; Frame frames[4];
        rig.Pose(2,Frame(),curl,opposition,frames);
        CHECK(ChainClearance(scene,rig,2,frames,0,0.6f)>0.f);
        CHECK(DigitDepth(scene,rig,2,frames,0.6f)>0.003f);
        const float remaining=OpenUntilClear(scene,rig,2,Frame(),curl,opposition,0.6f);
        rig.Pose(2,Frame(),curl,opposition,frames);
        CHECK(remaining<=0.0005f && DigitDepth(scene,rig,2,frames,0.6f)<=0.0005f);
        for (int j=0;j<3;++j)
        {
            const V3 a=frames[j].Apply(rig.digit[2].joint[j].tip*(j ? 0.f : 0.6f));
            const V3 b=rig.Tip(2,j,frames[j]);
            CHECK(!scene.Contains(a) && !scene.Contains(Lerp(a,b,0.5f)) && !scene.Contains(b));
        }
    }
    // Every admissible pose is enclosed: report positive residual depth.
    std::vector<Tri> enclosed; AddBox(enclosed,{{-0.12f,-0.12f,-0.12f},{0.12f,0.12f,0.12f}},1);
    TriMesh solid; solid.Build(enclosed); HandScene trapped; trapped.Add(&solid,Frame());
    float curl[4]={},opposition=0.f;
    CHECK(OpenUntilClear(trapped,rig,2,Frame(),curl,opposition)>0.003f);
    const V3 centre(0,0,0); const float radius=0.002f;
    const V3 bounded=PalmFit(trapped,&centre,&radius,1);
    CHECK(Length(bounded)>0.001f && Length(bounded)<=0.03001f);
    for (bool reverse:{false,true})
    {
        std::vector<Tri> tris; AddBox(tris,{{-0.008f,-0.008f,-0.008f},{0.008f,0.008f,0.008f}},1);
        if (reverse) for (Tri& t:tris) std::swap(t.b,t.c);
        TriMesh mesh; mesh.Build(tris); HandScene scene; scene.Add(&mesh,Frame());
        const V3 point(0.001f,0,0);
        const V3 shift=PalmFit(scene,&point,&radius,1);
        CHECK(!scene.Contains(point+shift));
        CHECK(scene.Distance(point+shift,0.02f)>=radius-0.0003f);
        // An open face remains a skin, never a volume.
        tris.resize(1); mesh.Build(tris);
        CHECK(!scene.Contains(point));
        CHECK(Length(PalmFit(scene,&point,&radius,1))<1e-6f);
    }
    HandScene compound; compound.Add(&solid,Frame());
    Frame moved; moved.c.x=0.01f; compound.Add(&solid,moved);
    Frame frames[4]; const float zero[4]={}; rig.Pose(2,Frame(),zero,0.f,frames);
    CHECK(DigitDepth(compound,rig,2,frames,0.3f)>0.003f);
}

int main()
{
    EmbeddedVolumes();
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> unit(-1.f,1.f);

    // --- Field accuracy against exact triangle distances --------------------
    {
        std::vector<Tri> tris;
        AddBox(tris,{{-0.02f,-0.02f,-0.05f},{0.02f,0.02f,0.05f}},5);
        AddCylinder(tris,{0,0.05f,0},0.015f,0.04f,32,8);
        ContactField field; field.Build(tris);
        CHECK(!field.Empty());
        float worst=0.f;
        for (int n=0;n<20000;++n)
        {
            const V3 p(unit(rng)*0.04f,unit(rng)*0.06f+0.015f,unit(rng)*0.07f);
            float exact=1e9f;
            for (const Tri& t:tris) exact=std::min(exact,TriangleDistanceSq(p,t));
            exact=std::sqrt(exact);
            if (exact>field.Band()-2*field.Cell()) continue;
            worst=std::max(worst,std::abs(field.Distance(p)-exact));
        }
        // Trilinear sampling of an unsigned distance errs by at most half a
        // cell, at the surface itself; quantisation adds 0.05 mm.
        std::printf("field error max %.3f mm (cell %.1f mm)\n",worst*1000,field.Cell()*1000);
        CHECK(worst<=field.Cell()*0.5f+0.0001f);
        // Far from everything: exactly the band.
        CHECK(field.Distance(V3(1,1,1))==field.Band());
        // Push-out direction off a flat face is the face normal.
        const V3 g=field.Gradient(V3(0,0.025f,0));
        CHECK(g.y>0.95f);
    }

    Pistol pistol;
    ContactScene scene; scene.Add(&pistol.field,Frame());
    const InsertPath& path=pistol.path;
    const MagazineBody& body=pistol.body;
    CHECK(path.Valid() && std::abs(path.length-0.12f)<0.001f);

    // The carved well is open along the path.
    {
        float clear=1e9f;
        for (int i=0;i<=20;++i)
            for (const V3& p:body.samples) clear=std::min(clear,scene.Distance(path.At(i/20.f).Apply(p)));
        std::printf("well: field clearance along path %.2f mm\n",clear*1000);
        CHECK(clear>0.001f);
        CHECK(scene.Distance(V3(0.0145f,-0.11f,-0.04f))<0.001f);  // lip beside the hole
    }

    // --- Insertion zone (H3VR-style) ----------------------------------------
    {
        const InsertZone zone;
        // The mouth is found where the magazine starts entering the grip.
        const float mouth_y=path.At(path.mouth).Apply(path.lead).y;
        std::printf("well mouth: lead at y %.1f mm (grip bottom %.1f mm)\n",mouth_y*1000,pistol.grip.lo.y*1000);
        CHECK(std::abs(mouth_y-pistol.grip.lo.y)<0.01f);
        const auto below=[&](float metres) { Frame f=path.At(path.mouth); f.c=f.c+V3(0,-metres,0); return f; };
        // Far below, beside the gun or above it: outside.
        CHECK(InsertCheck(path,below(0.2f),zone)==InsertOutside);
        Frame beside=below(0.f); beside.c=beside.c+V3(0.1f,0,0);
        CHECK(InsertCheck(path,beside,zone)==InsertOutside);
        // Lined up, 5 mm below the mouth: taken; 3 cm below: not yet.
        CHECK(InsertCheck(path,below(0.005f),zone)==InsertTaken);
        CHECK(InsertCheck(path,below(0.03f),zone)!=InsertTaken);
        // Forgiving: 1 cm aside and 20 degrees off is still taken.
        Frame sloppy=below(0.003f);
        RotateFrame(sloppy,V3(0.35f,0,0),sloppy.Apply(path.lead));
        sloppy.c=sloppy.c+V3(0.01f,0,0);
        CHECK(InsertCheck(path,sloppy,zone)==InsertTaken);
        // Already in the well, or at the seat: taken.
        CHECK(InsertCheck(path,path.At(0.5f*path.mouth),zone)==InsertTaken);
        CHECK(InsertCheck(path,path.At(0.f),zone)==InsertTaken);
        // Crossways (60 degrees) or turned round: near, not taken.
        Frame crossways=below(0.01f);
        RotateFrame(crossways,V3(1.05f,0,0),crossways.Apply(path.lead));
        CHECK(InsertCheck(path,crossways,zone)==InsertNear);
        Frame backwards=below(0.01f);
        RotateFrame(backwards,V3(0,3.14159f,0),backwards.Apply(path.lead));
        CHECK(InsertCheck(path,backwards,zone)==InsertNear);
        // Pushed right through the gun (5 cm past its seat): not taken.
        Frame through=path.At(0.f); through.c=through.c+V3(0,0.05f,0);
        CHECK(InsertCheck(path,through,zone)!=InsertTaken);
        // Just outside the zone is "near" (the re-arm margin), then outside.
        CHECK(InsertCheck(path,below(0.02f),zone)==InsertNear);
        CHECK(InsertCheck(path,below(0.04f),zone)==InsertOutside);
        // A rock-in (AK) path: following its entry angle is taken.
        Pistol ak(6,true);
        CHECK(InsertCheck(ak.path,ak.path.At(ak.path.mouth),zone)==InsertTaken);
        const long before=g_allocations;
        for (int n=0;n<1000;++n) InsertCheck(path,below(0.001f*n),zone);
        CHECK(g_allocations==before);
    }

    // --- The hand-driven slide ------------------------------------------------
    {
        const InsertZone zone;
        const float dt=1.f/90.f;
        const auto at=[&](float in) { return path.At(path.mouth*(1.f-in)); };  // in: 0 mouth, 1 seat
        // Taken crooked at the mouth, it eases onto the well's line.
        Frame crooked=at(0.f);
        RotateFrame(crooked,V3(0.3f,0,0),crooked.Apply(path.lead));
        MagazineGuide guide;
        float lateral=0.f;
        guide.Take(crooked,path.Project(crooked.Apply(path.lead),lateral));
        CHECK(Length(RotationBetween(guide.Pose(path),crooked))<1e-3f);  // no jump when taken
        for (int f=0;f<10;++f) CHECK(StepGuide(guide,path,zone,crooked,dt)==GuideNone);
        CHECK(Length(RotationBetween(guide.Pose(path),path.At(guide.s)))<1e-3f);  // on the line
        // Pushed in slowly, it follows the hand and seats two thirds in.
        GuideEvent event=GuideNone;
        float seated_at=0.f;
        for (int f=0;f<=100 && event==GuideNone;++f)
        {
            seated_at=0.01f*f;
            event=StepGuide(guide,path,zone,at(seated_at),dt);
            if (event==GuideNone) CHECK(std::abs(guide.In(path)-seated_at)<0.02f);
        }
        CHECK(event==GuideSeated && seated_at>=0.66f && seated_at<=0.69f);
        // A quick push (1 cm in one frame) from a third of the way seats it.
        guide.Take(at(0.f),path.mouth);
        for (int f=0;f<=30;++f) StepGuide(guide,path,zone,at(0.3f*f/30.f),dt);
        CHECK(guide.active);
        CHECK(StepGuide(guide,path,zone,path.At(guide.s-0.01f/path.length),dt)==GuideSeated);
        // Drawn back out of the mouth, it is the hand's again.
        guide.Take(at(0.f),path.mouth);
        for (int f=0;f<=30;++f) StepGuide(guide,path,zone,at(0.2f*f/30.f),dt);
        event=GuideNone;
        for (int f=0;f<=60 && event==GuideNone;++f)
        {
            Frame out=at(0.f); out.c=out.c+V3(0,-0.001f*f,0);
            event=StepGuide(guide,path,zone,out,dt);
        }
        CHECK(event==GuideLeft && !guide.active);
        // Drawn from its seat: pushing straight back does not re-seat it;
        // half out and pushed back two thirds in, it does.
        guide.TakeFromSeat(path.At(0.f),path);
        CHECK(StepGuide(guide,path,zone,at(0.95f),dt)==GuideNone);
        for (int f=0;f<=30;++f) CHECK(StepGuide(guide,path,zone,at(0.95f-0.55f*f/30.f),dt)==GuideNone);
        event=GuideNone;
        for (int f=0;f<=60 && event==GuideNone;++f) event=StepGuide(guide,path,zone,at(0.4f+0.005f*f),dt);
        CHECK(event==GuideSeated);
        // Letting go: from the seat or anywhere past a third of the way in it
        // goes home, armed or not; short of that it falls.
        const auto released=[&](float in, bool armed)
        {
            MagazineGuide g;
            g.TakeFromSeat(path.At(0.f),path);
            g.armed=armed; g.s=path.mouth*(1.f-in);
            return OnRelease(g,path);
        };
        CHECK(released(1.f,false)==ReleaseSeats);
        CHECK(released(0.9f,false)==ReleaseSeats);
        CHECK(released(0.4f,true)==ReleaseSeats);
        CHECK(released(0.2f,true)==ReleaseDrops);
        CHECK(OnRelease(MagazineGuide(),path)==ReleaseDrops);
        // The hand closes on a seated magazine 5 cm aside and turned: nothing
        // jumps, and the magazine moves by what the hand does from there.
        Frame grabbed=At(path.At(0.f).c+V3(0.05f,0.f,0.02f),V3(0.4f,0.f,0.f));
        MagazineGuide offset;
        offset.TakeFromSeat(grabbed,path);
        CHECK(StepGuide(offset,path,zone,grabbed,dt)==GuideNone);
        CHECK(offset.active && offset.In(path)>0.99f);
        const float down=0.3f*path.mouth*path.length;
        Frame lower=grabbed; lower.c=lower.c+V3(0,-down,0);
        CHECK(StepGuide(offset,path,zone,lower,dt)==GuideNone);
        CHECK(offset.active && std::abs(offset.In(path)-0.7f)<0.02f);
    }

    // --- Fingers (VrHandFit.h) -----------------------------------------------
    {
        const float lengths[3]={0.040f,0.025f,0.020f};
        const float radius=0.008f;
        // The least exact clearance of a posed finger from an analytic
        // surface, sampled densely (the knuckle's first 30% lies in the palm).
        const auto worst=[&](const HandRig& rig, int d, const float* curl, float opposition, auto clearance)
        {
            V3 p[5];
            const int n=Points(rig,d,Frame(),curl,opposition,p);
            float w=1e9f;
            for (int k=0;k+1<n;++k)
                for (int i=k ? 0 : 12;i<=40;++i) w=std::min(w,clearance(Lerp(p[k],p[k+1],i/40.f)));
            return w;
        };
        DigitGoal hold;
        hold.rest[0]=0.9f; hold.rest[1]=1.1f; hold.rest[2]=0.7f;

        // A grip cylinder below and ahead of a straight finger: wrapped, its
        // skin on the surface, never in it.
        std::vector<Tri> tris;
        AddCylinder(tris,{0,-0.03f,0.035f},0.017f,0.05f,48,10);
        TriMesh grip; grip.Build(tris);
        HandScene scene; scene.Add(&grip,Frame());
        HandRig rig;
        AddFinger(rig,0,V3(0,0,0),lengths,radius);
        float curl[4]={}, opposition=0.f;
        bool touched[4]={};
        long before=g_allocations;
        FitDigit(scene,rig,0,Frame(),hold,curl,opposition,touched);
        CHECK(g_allocations==before);
        const auto cylinder=[&](const V3& q)
        {
            const V3 d=q-V3(0,-0.03f,0.035f);
            return std::sqrt(d.y*d.y+d.z*d.z)-0.017f-radius;
        };
        float w=worst(rig,0,curl,0.f,cylinder);
        std::printf("finger wrap: curls %.2f %.2f %.2f, clearance %.2f mm\n",curl[0],curl[1],curl[2],w*1000);
        CHECK(w>-0.0005f && w<0.003f);
        CHECK(curl[1]+curl[2]>0.5f);   // it wraps, not just rests its tip
        CHECK(touched[0] || touched[1] || touched[2]);
        for (int j=0;j<3;++j) CHECK(curl[j]>=rig.digit[0].joint[j].lo && curl[j]<=rig.digit[0].joint[j].hi);
        // Solved again, the same pose (deterministic from the open hand).
        {
            float again[4]={};
            FitDigit(scene,rig,0,Frame(),hold,again,opposition);
            for (int j=0;j<3;++j) CHECK(again[j]==curl[j]);
        }
        // A finger meeting nothing keeps the hold's shape.
        {
            HandScene empty;
            float free_curl[4]={};
            FitDigit(empty,rig,0,Frame(),hold,free_curl,opposition,touched);
            CHECK(Near(free_curl[0],0.9f) && Near(free_curl[1],1.1f) && Near(free_curl[2],0.7f));
            CHECK(!touched[0] && !touched[1] && !touched[2]);
        }

        // Thin parts stop it: a 1 mm plate, a single two-sided quad (no
        // thickness, either winding), and a 3 mm plate at every height the
        // finger passes. Nothing ends up on the plate's far side.
        {
            const auto plate_test=[&](const std::vector<Tri>& plate, float top, bool reached=true)
            {
                TriMesh mesh; mesh.Build(plate);
                HandScene on; on.Add(&mesh,Frame());
                float c[4]={}, o=0.f;
                bool t[4]={};
                FitDigit(on,rig,0,Frame(),hold,c,o,t);
                const float least=worst(rig,0,c,0.f,[&](const V3& q) { return q.y-top-radius; });
                if (least<-0.0005f) std::printf("plate at %.1f mm: %.2f mm deep\n",top*1000,-least*1000);
                CHECK(least>-0.0005f);
                CHECK(!reached || t[0] || t[1] || t[2]);
            };
            std::vector<Tri> plate;
            AddBox(plate,{{-0.05f,-0.021f,-0.05f},{0.05f,-0.020f,0.15f}},4);
            plate_test(plate,-0.020f);
            for (int winding=0;winding<2;++winding)
            {
                std::vector<Tri> quad;
                if (winding) AddQuad(quad,V3(-0.05f,-0.02f,-0.05f),V3(0.1f,0,0),V3(0,0,0.2f),1);
                else AddQuad(quad,V3(-0.05f,-0.02f,-0.05f),V3(0,0,0.2f),V3(0.1f,0,0),1);
                plate_test(quad,-0.02f);
            }
            for (float top=-0.010f;top>-0.09f;top-=0.004f)
            {
                std::vector<Tri> thick;
                AddBox(thick,{{-0.05f,top-0.003f,-0.05f},{0.05f,top,0.15f}},2);
                plate_test(thick,top,top>-0.05f);
            }
        }

        // A finger that starts through a wall never ends deeper in it.
        {
            std::vector<Tri> wall;
            AddBox(wall,{{-0.01f,-0.004f,0.05f},{0.01f,0.004f,0.056f}},2);
            TriMesh mesh; mesh.Build(wall);
            HandScene on; on.Add(&mesh,Frame());
            Frame frames[HandRig::kJoints];
            const float open[4]={};
            rig.Pose(0,Frame(),open,0.f,frames);
            const float start=ChainClearance(on,rig,0,frames,0,0.3f,0.05f);
            float c[4]={}, o=0.f;
            FitDigit(on,rig,0,Frame(),hold,c,o);
            rig.Pose(0,Frame(),c,0.f,frames);
            const float end=ChainClearance(on,rig,0,frames,0,0.3f,0.05f);
            std::printf("finger in a wall: %.2f mm -> %.2f mm\n",start*1000,end*1000);
            CHECK(start<0.f && end>=start-1e-4f);
            for (int j=0;j<3;++j) CHECK(c[j]>=rig.digit[0].joint[j].lo-1e-5f && c[j]<=rig.digit[0].joint[j].hi+1e-5f);
        }

        // Hinges only: in a spread hand whose joints are all turned in their
        // own frames, any curl turns each joint about its own hinge, which
        // stays at right angles to its segment; joints stay where their
        // parents put them. No twist, no sideways bend.
        {
            HandRig hand;
            for (int d=0;d<5;++d)
                AddFinger(hand,d,V3(-0.03f+0.015f*d,0,0),lengths,radius,V3(0.2f*d,-0.15f*d,0.1f+0.05f*d));
            std::mt19937 local(11);
            std::uniform_real_distribution<float> share(0.f,1.f);
            for (int trial=0;trial<50;++trial)
                for (int d=0;d<5;++d)
                {
                    const HandRig::Digit& g=hand.digit[d];
                    float c[4]={};
                    for (int j=0;j<g.count;++j) c[j]=g.joint[j].lo+(g.joint[j].hi-g.joint[j].lo)*share(local);
                    Frame out[HandRig::kJoints];
                    const Frame wrist=At(V3(0.1f,0.2f,0.3f),V3(0.3f,-0.2f,0.5f));
                    hand.Pose(d,wrist,c,0.f,out);
                    for (int j=0;j<g.count;++j)
                    {
                        const Frame& parent=j ? out[j-1] : wrist;
                        const V3 h=hand.Hinge(d,j,parent);
                        CHECK(Length(out[j].Rotate(g.joint[j].hinge)-h)<1e-4f);
                        CHECK(Length(out[j].c-parent.Apply(g.joint[j].local.c))<1e-5f);
                        CHECK(std::abs(Dot(out[j].Rotate(g.joint[j].tip),h))<1e-4f);
                    }
                }
        }

        // The thumb: opposition turns it across the palm, as far as asked;
        // a ceiling keeps it from rising above the given height.
        {
            HandRig hand;
            Frame joints[3];
            const V3 dir=Normalized(V3(0.6f,0,0.8f));
            V3 at(0.02f,0,0);
            for (int j=0;j<3;++j) { joints[j].c=at; at=at+dir*lengths[j]; }
            const float radii[3]={radius,radius,radius};
            const V3 axis(0,0,1);
            hand.SetDigit(0,joints,3,at,V3(0,-1,0),radii,&axis);
            CHECK(hand.digit[0].opposable);
            HandScene empty;
            DigitGoal goal;
            goal.opposition=0.6f;
            float c[4]={}, o=0.f;
            FitDigit(empty,hand,0,Frame(),goal,c,o);
            CHECK(Near(o,0.6f));
            V3 p[5];
            Points(hand,0,Frame(),c,o,p);
            const auto& thumb=hand.digit[0];
            CHECK(std::abs(Dot(thumb.opposition,thumb.joint[0].hinge))<1e-5f);
            CHECK(std::abs(Dot(thumb.opposition,Normalized(thumb.joint[0].tip)))<1e-5f);
            CHECK(Length(p[3]-at)>0.01f);
            // Closing upward against a ceiling 5 mm above where it starts.
            HandRig up;
            up.SetDigit(0,joints,3,at,V3(0,1,0),radii);
            DigitGoal capped;
            capped.rest[0]=1.f; capped.rest[1]=1.f; capped.rest[2]=1.f;
            capped.has_ceiling=true; capped.ceiling=0.005f;
            FitDigit(empty,up,0,Frame(),capped,c,o);
            Points(up,0,Frame(),c,o,p);
            for (int k=0;k<4;++k) CHECK(p[k].y<=0.0056f);
        }

        // The trigger: the index's pad comes to it.
        {
            const float shape[3]={0.9f,1.1f,0.7f};
            float c[4]={};
            for (int j=0;j<3;++j) c[j]=shape[j]*0.5f;
            Frame frames[HandRig::kJoints];
            rig.Pose(0,Frame(),c,0.f,frames);
            const V3 trigger=frames[2].Apply(rig.digit[0].joint[2].tip*0.6f);
            HandScene empty;
            float got[4]={};
            TriggerCurl(empty,rig,0,Frame(),trigger,shape,got);
            rig.Pose(0,Frame(),got,0.f,frames);
            CHECK(Length(frames[2].Apply(rig.digit[0].joint[2].tip*0.6f)-trigger)<0.003f);
        }

        // Solved again only when it no longer fits.
        {
            CurlState state;
            const Frame h=At(V3(0.01f,0,0));
            CHECK(!state.Check(h,&grip,1,scene,1.f,0.f));
            state.Store(h,&grip,1,scene,1.f,0.f);
            // Within the 0.5 mm dead band: reused.
            Frame jitter=h; jitter.c=jitter.c+V3(0.0003f,0,0);
            CHECK(state.Check(jitter,&grip,1,scene,1.f,0.f));
            CHECK(!state.Check(jitter,&grip,1,scene,0.5f,0.f));
            CHECK(!state.Check(jitter,&grip,2,scene,1.f,0.f));
            HandScene moved; moved.Add(&grip,At(V3(0,0,-0.002f)));
            CHECK(!state.Check(jitter,&grip,1,moved,1.f,0.f));
            jitter.c=jitter.c+V3(0.004f,0,0);
            CHECK(!state.Check(jitter,&grip,1,scene,1.f,0.f));
            // Held poses are applied synchronously even on first grab.
            // Only free-hand transitions may interpolate.
            float zero[5][4]={}, one[5][4], half[5][4], none[5]={};
            for (auto& d:one) for (float& v:d) v=1.f;
            for (auto& d:half) for (float& v:d) v=0.5f;
            state.Show(zero,none,0.01f,nullptr);
            state.Show(half,none,0.01f,nullptr);
            CHECK(Near(state.shown[2][1],0.5f));
            state.Show(zero,none,0.01f,nullptr);
            state.Show(one,none,0.01f,&grip);
            CHECK(Near(state.shown[2][1],1.f));
            state.Show(one,none,0.01f,&grip);
            CHECK(Near(state.shown[2][1],1.f));
            for (int n=0;n<20;++n) state.Show(one,none,0.01f,&grip);
            CHECK(Near(state.shown[2][1],1.f) && !state.easing);
            state.Show(half,none,0.01f,&grip);
            CHECK(Near(state.shown[2][1],0.5f));
        }

        // The palm: pushed out of a face, from in front of it or behind it.
        {
            std::vector<Tri> plate;
            AddBox(plate,{{-0.05f,-0.02f,-0.05f},{0.05f,0.0f,0.05f}},4);
            TriMesh face; face.Build(plate);
            HandScene palm_scene; palm_scene.Add(&face,Frame());
            const float r[1]={0.01f};
            const V3 above[1]={V3(0,0.005f,0)};
            before=g_allocations;
            V3 out=PalmFit(palm_scene,above,r,1);
            CHECK(g_allocations==before);
            CHECK(out.y>0.0035f && out.y<0.0065f && std::abs(out.x)<0.001f);
            const V3 below[1]={V3(0,-0.004f,0)};
            out=PalmFit(palm_scene,below,r,1);
            CHECK(out.y>0.012f && out.y<0.016f);
        }

        // An item laid onto the palm: the face the palm looks at, not a
        // nearer one turned away from it; a cylinder by its near side.
        {
            std::vector<Tri> box;
            AddBox(box,{{-0.03f,-0.06f,-0.03f},{0.03f,0.0f,0.03f}},2);
            AddQuad(box,V3(-0.01f,0.02f,-0.01f),V3(0.02f,0,0),V3(0,0,0.02f),1);
            TriMesh item; item.Build(box);
            HandScene on; on.Add(&item,Frame());
            V3 shift;
            CHECK(PalmPlacement(on,V3(0,0.04f,0),V3(0,-1,0),shift));
            CHECK(Near(shift.y,0.032f,0.0005f) && std::abs(shift.x)<1e-4f);
            std::vector<Tri> can;
            AddCylinder(can,{0,0,0},0.017f,0.05f,48,4);
            TriMesh round; round.Build(can);
            HandScene by; by.Add(&round,Frame());
            CHECK(PalmPlacement(by,V3(0,0.05f,0),V3(0,-1,0),shift));
            CHECK(Near(shift.y,0.025f,0.0005f));
            HandScene empty;
            CHECK(!PalmPlacement(empty,V3(0,0.05f,0),V3(0,-1,0),shift));
        }

        // Exact distances match brute force; the fast (field) clearance is
        // never above the exact one and within 1.5 mm of it near surfaces.
        {
            const std::vector<Tri> mesh=Rifle(6);
            TriMesh rifle; rifle.Build(mesh);
            CHECK(rifle.Count()==mesh.size() && rifle.HasField());
            HandScene whole; whole.Add(&rifle,Frame());
            float worst=0.f, over=0.f, missed=0.f, point_over=0.f;
            for (int trial=0;trial<2000;++trial)
            {
                const V3 a(unit(rng)*0.05f,unit(rng)*0.1f,unit(rng)*0.6f), b=a+V3(unit(rng),unit(rng),unit(rng))*0.04f;
                float brute=0.05f;
                for (const Tri& t:mesh) { V3 s, u; brute=std::min(brute,std::sqrt(SegmentTriangleSq(a,b,t,s,u))); }
                before=g_allocations;
                CHECK(std::abs(rifle.SegmentDistance(a,b,0.05f)-brute)<1e-5f);
                const float radius=0.008f;
                const float fast=whole.FastSegment(a,b,radius,0.012f);
                CHECK(g_allocations==before);
                const float exact=std::min(0.012f,brute-radius);
                over=std::max(over,fast-exact);
                {
                    // The field alone, at a point: against its exact distance.
                    TriMesh::Hit hit;
                    const float point_exact=rifle.Closest(a,0.02f,hit) ? hit.dist : 0.02f;
                    if (point_exact<0.012f) point_over=std::max(point_over,rifle.FastDistance(a)-point_exact);
                }
                // What matters: a segment the fast check calls clear that is
                // in fact inside the skin, and by how much.
                if (fast>=0.f && exact<0.f) missed=std::max(missed,-exact);
                if (exact<0.01f) worst=std::max(worst,exact-fast);
            }
            std::printf("fast clearance: at most %.2f mm below exact; called clear while inside: at most %.3f mm deep\n",
                worst*1000.f,missed*1000.f);
            std::printf("field at points: at most %.3f mm above exact\n",point_over*1000.f);
            CHECK(worst<0.0015f);
            CHECK(missed<0.0005f);
        }
    }
    // A clearance trough narrower than the old minimum two-degree step.
    // Both endpoints beyond it are clear, so endpoint-only sampling tunnels.
    {
        bool touched=false;
        const auto clear=[](float angle) { return std::abs(angle-0.017f)-0.0002f; };
        const float angle=SweepJoint(clear,0.f,0.1f,0.f,1.f,touched);
        CHECK(touched && angle<0.01681f && clear(angle)>=0.f);
        const float recovery=SweepJoint([](float a) { return 0.01f-std::abs(a-1.2f); },0.f,1.6f,-0.15f,0.1f,touched);
        CHECK(std::abs(recovery-1.2f)<0.003f);
    }
    // Deep interior is detected only for proven closed geometry. Inverted
    // winding gives the same answer; a single open face is not a volume.
    {
        std::vector<Tri> tris; AddBox(tris,{{-0.2f,-0.2f,-0.2f},{0.2f,0.2f,0.2f}},1);
        TriMesh mesh; mesh.Build(tris);
        CHECK(mesh.Closed() && mesh.Contains(V3(0,0,0)) && !mesh.Contains(V3(0.3f,0,0)));
        for (Tri& t:tris) std::swap(t.a,t.b);
        mesh.Build(tris); CHECK(mesh.Contains(V3(0,0,0)));
        tris.resize(1); mesh.Build(tris); CHECK(!mesh.Closed() && !mesh.Contains(V3(0,0,0)));
    }
    // Compound physics shapes are a UNION, including overlapping solids.
    // Each primitive has its own mesh even when both follow one element.
    {
        std::vector<Tri> a,b;
        AddBox(a,{{-0.03f,-0.03f,-0.03f},{0.01f,0.03f,0.03f}},1);
        AddBox(b,{{-0.01f,-0.03f,-0.03f},{0.03f,0.03f,0.03f}},1);
        TriMesh left,right; left.Build(a); right.Build(b);
        HandScene compound; compound.Add(&left,Frame()); compound.Add(&right,Frame());
        CHECK(left.Contains(V3(0,0,0)) && right.Contains(V3(0,0,0)));
        CHECK(compound.Contains(V3(0,0,0)) && !compound.Contains(V3(0.04f,0,0)));
    }
    // The trigger branch must recover an index whose entire bind chain is
    // deep inside a closed solid, even with positive unsigned clearance.
    {
        HandRig hand; const float lengths[3]={0.1f,0.05f,0.04f};
        AddFinger(hand,1,V3(0,0,0),lengths,0.003f);
        std::vector<Tri> tris; AddBox(tris,{{-0.02f,-0.015f,-0.2f},{0.02f,0.015f,0.2f}},1);
        TriMesh mesh; mesh.Build(tris); HandScene scene; scene.Add(&mesh,Frame());
        Frame frames[4]; const float open[4]={}; hand.Pose(1,Frame(),open,0.f,frames);
        CHECK(ChainClearance(scene,hand,1,frames,0,0.3f)>0.f);
        CHECK(scene.Contains(Lerp(frames[1].c,hand.Tip(1,1,frames[1]),0.5f)));
        const float shape[3]={0.9f,1.1f,0.7f}; float curl[4]={};
        TriggerCurl(scene,hand,1,Frame(),V3(0,-0.05f,0.02f),shape,curl);
        hand.Pose(1,Frame(),curl,0.f,frames);
        CHECK(ChainClearance(scene,hand,1,frames,0,0.3f)>=0.f);
        for (int k=0;k<3;++k) CHECK(!scene.Contains(Lerp(frames[k].c,hand.Tip(1,k,frames[k]),0.5f)));
        bool touched=false;
        CHECK(Near(SweepJoint([](float a) { return a-0.5f; },0.f,1.f,0.f,0.1f,touched,false),0.f));
    }
    // Production stock skeleton metadata: each hinge is orthogonal to its
    // own phalanx, both thumb DOFs are independent, and curls preserve bone
    // lengths with the differently oriented left and right local frames.
    for (int side=0;side<2;++side)
    {
        HandRig rig; V3 palm,forward,index_side;
        StockHand(side,rig,palm,forward,index_side);
        const auto& thumb=rig.digit[0];
        CHECK(thumb.opposable);
        CHECK(std::abs(Dot(thumb.opposition,thumb.joint[0].hinge))<1e-5f);
        Frame base[4], opposed[4]; const float open[4]={};
        rig.Pose(0,Frame(),open,0.f,base); rig.Pose(0,Frame(),open,0.15f,opposed);
        // Flexion takes the stock thumb across the palm (its bind pose bends
        // it toward the little finger, BindBend); opposition is the other
        // independent CMC turn, palmar abduction: in front of the palm.
        CHECK(Dot(rig.Tip(0,2,opposed[2])-rig.Tip(0,2,base[2]),palm)>0.f);
        for (int d=0;d<5;++d)
        {
            const float curl[4]={0.4f,0.7f,0.49f,0.f}; Frame posed[4];
            rig.Pose(d,Frame(),curl,d==0 ? 0.6f : 0.f,posed);
            for (int j=0;j<3;++j)
            {
                const auto& joint=rig.digit[d].joint[j];
                CHECK(std::abs(Dot(joint.hinge,Normalized(joint.tip)))<1e-5f);
                CHECK(std::abs(Length(rig.Tip(d,j,posed[j])-posed[j].c)-joint.length)<1e-6f);
            }
        }
    }
    // Both hands on a small prop using the stock skeleton's pad workspace.
    for (int side=0;side<2;++side)
    {
        // As production: the extended rig, shapes relative to the bind pose
        // (player_hud_legs.cpp vr_grip_points and the pinch goals).
        HandRig rig; V3 palm,forward,index_side; float bind_curl[5][4]={};
        StockHand(side,rig,palm,forward,index_side,true,bind_curl);
        // The pinch's own shapes and opposition (player_hud_legs.cpp
        // kPinchIndex, kPinchThumb, kPinchOpposition).
        const float shape[4]={0.39f,0.01f,0.42f,0.f}; Frame posed[2][4]; V3 pads[2];
        for (int d=0;d<2;++d)
        {
            const float thumb_shape[4]={0.10f,0.03f,0.00f,0.f};
            float pose[4];
            for (int j=0;j<4;++j) pose[j]=bind_curl[d][j]+(d ? shape[j] : thumb_shape[j]);
            rig.Pose(d,Frame(),pose,d ? 0.f : 0.05f,posed[d]);
            pads[d]=posed[d][2].Apply(rig.digit[d].joint[2].tip*0.8f);
        }
        const V3 centre=(pads[0]+pads[1])*0.5f;
        std::vector<Tri> tris; AddCylinder(tris,centre,0.006f,0.025f,24,2);
        TriMesh bolt; bolt.Build(tris); HandScene scene; scene.Add(&bolt,Frame());
        V3 shift;
        CHECK(PinchPlacement(scene,centre,pads[0],pads[1],shift));
        for (int d=0;d<2;++d)
        {
            DigitGoal goal; goal.rest[0]=d ? 0.39f : 0.10f; goal.rest[1]=d ? 0.01f : 0.03f; goal.rest[2]=d ? 0.42f : 0.00f;
            for (int j=0;j<3;++j) goal.rest[j]+=bind_curl[d][j];
            goal.opposition=d ? 0.f : 0.05f;
            if (!d) goal.open_opposition=-0.4f; float curl[4],opposition;
            FitDigit(scene,rig,d,Frame(),goal,curl,opposition);
            rig.Pose(d,Frame(),curl,opposition,posed[d]);
            const V3 pad=posed[d][2].Apply(rig.digit[d].joint[2].tip*0.8f);
            std::printf("stock %s %s clearance %.3f mm\n",side ? "right" : "left",d ? "index" : "thumb",
                ChainClearance(scene,rig,d,posed[d],0,0.3f)*1000.f);
            std::printf("  curls %.2f %.2f %.2f op %.2f actual pad %.2f mm\n",curl[0],curl[1],curl[2],opposition,
                (scene.Distance(pad,0.1f)-rig.digit[d].joint[2].radius)*1000.f);
            TriMesh::Hit hit; CHECK(scene.Closest(pad,0.1f,hit));
            CHECK(hit.dist-rig.digit[d].joint[2].radius<0.001f);
            CHECK(Dot(hit.on-centre,Normalized(pads[1]-pads[0]))*(d ? 1.f : -1.f)>0.f);
            CHECK(ChainClearance(scene,rig,d,posed[d],0,0.3f)>=0.f);
        }
    }
    // A bolt is centred between opposing surface regions, preserving its
    // orientation. Contact seeking improves the pad objective while keeping
    // the final full-size capsules clear and allocating nothing.
    {
        std::vector<Tri> tris; AddCylinder(tris,V3(0,0,0),0.006f,0.025f,24,2);
        TriMesh bolt; bolt.Build(tris); HandScene scene; scene.Add(&bolt,Frame());
        scene.strategy=ItemGrip(bolt.BoundsMax()-bolt.BoundsMin());
        CHECK(scene.strategy==GripStrategy::Pinch);
        V3 shift;
        CHECK(PinchPlacement(scene,V3(0,0,0),V3(0,-0.02f,0),V3(0,0.02f,0),shift));
        CHECK(Length(shift)<0.0001f);
        HandRig rig; const float lengths[3]={0.04f,0.025f,0.02f};
        AddFinger(rig,1,V3(0,0.03f,-0.035f),lengths,0.005f);
        DigitGoal goal; goal.rest[0]=0.15f; goal.rest[1]=0.2f; goal.rest[2]=0.14f; float curl[4],opposition; Frame posed[4];
        FitDigit(scene,rig,1,Frame(),goal,curl,opposition);
        // The fit (no contact search: the pinch is placed so its pads meet
        // the object) stays clear and allocates nothing.
        const long allocations=g_allocations.load();
        FitDigit(scene,rig,1,Frame(),goal,curl,opposition);
        CHECK(g_allocations==allocations);
        rig.Pose(1,Frame(),curl,opposition,posed);
        CHECK(ChainClearance(scene,rig,1,posed,0,0.3f)>=0.f);
        CHECK(std::abs(curl[2]-0.7f*curl[1])<=0.12001f);
    }
    // --- Way in (VrMagazineWayIn.h) -----------------------------------------
    {
        const Frame seat=path.poses.front();
        const V3 grip_bottom(0.f,pistol.grip.lo.y,0.f);
        // The animator's approach: straight in for `straight` metres of lead
        // travel, then swung out sideways and rolled (clipping the grip).
        const auto swung=[&](float straight)
        {
            InsertPath raw; raw.lead=path.lead;
            for (int i=0;i<32;++i)
            {
                const float travel=0.12f*float(i)/31.f;
                Frame f=seat;
                f.c=f.c-V3(0,std::min(travel,straight),0);
                const float beyond=std::max(0.f,travel-straight);
                if (beyond>0.f)
                {
                    RotateFrame(f,V3(0,0,6.f*beyond),f.Apply(raw.lead));
                    f.c=f.c+V3(-0.9f*beyond,-0.4f*beyond,0);
                }
                raw.poses.push_back(f);
            }
            raw.Finish();
            return raw;
        };
        const auto finish=[&](WayInResult& r, float extra)
        {
            r.path.MeasureMouth(pistol.field,body.samples);
            FinishWayIn(r,extra);
        };
        const auto across=[](const InsertPath& p) { return std::abs(p.Tangent(std::min(1.f,p.mouth)).x); };
        // A pistol: swung in from the side over the last 6 cm. The old path's
        // ring ran sideways; the way in is straight up its grip.
        {
            WayInInput in; in.raw=swung(0.06f); in.animated=true; in.handgun=true;
            InsertPath old=in.raw; old.MeasureMouth(pistol.field,body.samples);
            std::printf("way in: swung path's mouth tangent across %.2f\n",across(old));
            CHECK(across(old)>0.3f);
            WayInResult r=ChooseWayIn(in,pistol.field,body.samples);
            CHECK(r.centred && r.kind==WayInMagazine);
            finish(r,in.extra);
            const InsertPath& p=r.path;
            const float mouth_y=p.At(p.mouth).Apply(p.lead).y;
            std::printf("way in: pistol straight, mouth y %.1f mm (grip bottom %.1f), covered %.0f mm, across %.3f\n",
                mouth_y*1000,pistol.grip.lo.y*1000,r.enclosed*1000,across(p));
            CHECK(across(p)<0.02f);
            CHECK(std::abs(mouth_y-pistol.grip.lo.y)<0.012f);
            CHECK((1.f-p.mouth)*p.length>=in.extra-0.002f);
            // The seat is unchanged and the zone takes a magazine lined up below the mouth.
            CHECK(Length(p.At(0.f).c-seat.c)<1e-4f);
            Frame below=p.At(p.mouth); below.c=below.c+V3(0,-0.005f,0);
            CHECK(InsertCheck(p,below,InsertZone())==InsertTaken);
        }
        // A long gun pushed straight in, swinging only once clear: the push
        // is kept and the tail straightened.
        {
            WayInInput in; in.raw=swung(0.108f); in.animated=true; in.handgun=false;
            WayInResult r=ChooseWayIn(in,pistol.field,body.samples);
            std::printf("way in: long gun %s, turn %.1f deg, off line %.1f mm\n",WayInName(r.kind),r.pitch_deg,
                r.deviation*1000);
            CHECK(r.kind==WayInPush || r.kind==WayInMagazine);
            finish(r,in.extra);
            CHECK(across(r.path)<0.02f);
        }
        // The fixture's straight path is kept (equal within 1 mm).
        {
            WayInInput in; in.raw=path; in.animated=true;
            WayInResult r=ChooseWayIn(in,pistol.field,body.samples);
            finish(r,in.extra);
            for (int i=0;i<=10;++i)
            {
                const float travel=std::min(path.length,r.path.length)*float(i)/10.f;
                CHECK(Length(r.path.At(travel/r.path.length).Apply(path.lead)-path.At(travel/path.length).Apply(path.lead))<0.001f);
            }
        }
        // An AK in a shallow well: rocked in as animated.
        {
            std::vector<Tri> socket;
            // Walls round the magazine's top 3 cm, 2.5 mm clear, open below.
            const Box m=pistol.mag; const float g=0.0025f, w=0.0025f;
            const V3 top=seat.Apply(V3(0,m.hi.y,0));
            const float lo=top.y-0.03f, hi=top.y+0.005f;
            const float x0=seat.c.x+m.lo.x-g, x1=seat.c.x+m.hi.x+g, z0=seat.c.z+m.lo.z-g, z1=seat.c.z+m.hi.z+g;
            AddBox(socket,{{x0-w,lo,z0-w},{x0,hi,z1+w}},4);
            AddBox(socket,{{x1,lo,z0-w},{x1+w,hi,z1+w}},4);
            AddBox(socket,{{x0,lo,z0-w},{x1,hi,z0}},4);
            AddBox(socket,{{x0,lo,z1},{x1,hi,z1+w}},4);
            AddBox(socket,{{x0-w,hi,z0-w},{x1+w,hi+w,z1+w}},4);
            ContactField shallow; shallow.Build(socket);
            InsertPath rock; rock.lead=path.lead;
            for (int i=0;i<32;++i)
            {
                const float s=float(i)/31.f;
                Frame f=seat;
                RotateFrame(f,V3(0.35f*std::min(1.f,s*4.f),0,0),seat.Apply(rock.lead));
                f.c=f.c-V3(0,0.12f*s,0);
                rock.poses.push_back(f);
            }
            rock.Finish();
            WayInInput in; in.raw=rock; in.animated=true;
            WayInResult r=ChooseWayIn(in,shallow,body.samples);
            std::printf("way in: shallow rock-in %s, covered %.0f mm, turn %.1f deg\n",WayInName(r.kind),
                r.enclosed*1000,r.pitch_deg);
            CHECK(r.kind==WayInRock);
            for (int i=0;i<=10;++i)
                CHECK(Length(r.path.At(i/10.f).Apply(rock.lead)-rock.At(i/10.f).Apply(rock.lead))<0.002f);
        }
        // A box hung on the side (a PKM's): kept as animated.
        {
            WayInInput in; in.raw=swung(0.06f); in.animated=true; in.centre_x=0.06f;
            WayInResult r=ChooseWayIn(in,pistol.field,body.samples);
            CHECK(!r.centred && r.kind==WayInRaw);
            for (size_t n=0;n<in.raw.poses.size();++n) CHECK(Length(r.path.poses[n].c-in.raw.poses[n].c)<1e-6f);
        }
    }
    // A handgun magazine raked 20 degrees, with a floorplate sticking out
    // forward at its base: its long axis, not the slab line.
    {
        std::vector<Tri> mag;
        AddBox(mag,{{-0.011f,0.f,-0.015f},{0.011f,0.11f,0.015f}},4);
        AddBox(mag,{{-0.013f,-0.008f,-0.017f},{0.013f,0.f,0.03f}},4);
        std::vector<V3> samples=SurfaceSamples(mag,0.004f,1024);
        const float rake=0.349f;
        for (V3& p:samples) p=V3(p.x,p.y*std::cos(rake)-p.z*std::sin(rake),p.y*std::sin(rake)+p.z*std::cos(rake));
        const V3 axis=PlaneAxis(samples,V3(0,1,0));
        const float angle=std::atan2(axis.z,axis.y);
        std::printf("way in: principal axis %.1f deg (raked 20.0)\n",angle*57.29578f);
        CHECK(std::abs(angle-rake)<0.035f);
        // A kept (motion-found) magazine's path is its animation's.
        WayInInput in; in.raw=path; in.animated=true; in.keep=true;
        WayInResult r=ChooseWayIn(in,pistol.field,body.samples);
        CHECK(r.kind==WayInRaw && !r.centred);
    }
    std::printf("PASS: VR contact (field, insertion zone, fingers, way in)\n");
    return 0;
}
