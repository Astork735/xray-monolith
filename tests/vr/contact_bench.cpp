// Timing of the geometry-aware contact path: fields, magazine insertion and
// the triangle finger solver. Run the Release build; results are in
// microseconds (mean, median, 95th and 99th percentiles).
#include "contact_fixture.h"
#include "hand_bind_fixture.h"
#include <chrono>
#include <random>

using namespace vr;
using namespace fixture;
using Clock=std::chrono::steady_clock;

template<class F> static void Measure(const char* name, int runs, int repeat, F body)
{
    std::vector<double> us;
    us.reserve(runs);
    for (int r=0;r<runs;++r)
    {
        const auto t0=Clock::now();
        for (int i=0;i<repeat;++i) body();
        us.push_back(std::chrono::duration<double,std::micro>(Clock::now()-t0).count()/repeat);
    }
    std::sort(us.begin(),us.end());
    double mean=0.0;
    for (double v:us) mean+=v;
    mean/=double(us.size());
    std::printf("  %-44s mean %9.3f us   median %9.3f us   p95 %9.3f us   p99 %9.3f us\n",name,mean,
        us[us.size()/2],us[size_t(us.size()*0.95)],us[size_t(us.size()*0.99)]);
}
static volatile float g_sink;

int main()
{
    std::printf("VR contact benchmark\n");
    // --- Builds ----------------------------------------------------------
    for (int density:{6,12,20})
        for (int threads:{1,4})
        {
            const std::vector<Tri> rifle=Rifle(density);
            ContactField field;
            const auto t0=Clock::now();
            field.Build(rifle,0.0025f,0.012f,threads);
            const double ms=std::chrono::duration<double,std::milli>(Clock::now()-t0).count();
            std::printf("  rifle build: %6zu tris, %d thread(s)  %7.1f ms  %5zu bricks  %7.1f KB\n",
                rifle.size(),threads,ms,field.Bricks(),field.Bytes()/1024.0);
        }
    {
        const auto t0=Clock::now();
        Pistol pistol(12);
        const double ms=std::chrono::duration<double,std::milli>(Clock::now()-t0).count();
        std::printf("  pistol build + carve + path: %zu tris  %.1f ms  %zu bricks  %.1f KB, %zu mag samples\n",
            pistol.receiver.size(),ms,pistol.field.Bricks(),pistol.field.Bytes()/1024.0,pistol.body.samples.size());
    }

    // --- Queries ----------------------------------------------------------
    const std::vector<Tri> rifle=Rifle(20);
    ContactField rifle_field; rifle_field.Build(rifle);
    std::mt19937 rng(3);
    std::uniform_real_distribution<float> unit(-1.f,1.f);
    std::vector<V3> points(4096);
    for (V3& p:points) p=V3(unit(rng)*0.04f,unit(rng)*0.1f+0.02f,unit(rng)*0.6f);
    size_t next=0;
    Measure("field query (rifle, near surface)",200,4096,[&]
    { g_sink=rifle_field.Distance(points[next++&4095]); });
    Measure("field gradient",200,4096,[&]
    { g_sink=rifle_field.Gradient(points[next++&4095]).x; });

    // --- Magazine insertion zone ---------------------------------------------
    Pistol pistol(12);
    {
        const InsertZone zone;
        Frame held=pistol.path.At(1.f);
        int frame=0;
        Measure("magazine: insertion zone check",200,1000,[&]
        {
            held.c.y+=0.0001f*std::sin(++frame*0.01f);
            g_sink=float(InsertCheck(pistol.path,held,zone));
        });
    }

    // --- Fingers (VrHandFit.h) ---------------------------------------------
    // Geometry is built first and timed apart: a grab never waits for it.
    for (int density:{6,12,20})
    {
        const std::vector<Tri> mesh=Rifle(density);
        TriMesh built;
        const auto t0=Clock::now();
        built.Build(mesh);
        const double ms=std::chrono::duration<double,std::milli>(Clock::now()-t0).count();
        std::printf("  rifle triangle mesh: %6zu tris  %7.2f ms  %7.1f KB\n",mesh.size(),ms,built.Bytes()/1024.0);
    }
    // Five fingers round the rifle's grip, from beside it; the densest
    // rifle is the worst case near the hand.
    for (int density:{12,20})
    {
        TriMesh mesh; mesh.Build(Rifle(density));
        HandScene grip; grip.Add(&mesh,Frame());
        HandRig hand;
        const float lengths[3]={0.040f,0.025f,0.020f};
        for (int d=0;d<5;++d)
        {
            const float l0[3]={d==0 ? 0.035f : lengths[0],lengths[1],lengths[2]};
            AddFinger(hand,d,V3(-0.035f,-0.03f-0.012f*d,-0.14f),l0,0.008f,V3(0,0,0),nullptr,V3(1,0,0));
        }
        DigitGoal goal;
        goal.rest[0]=0.9f; goal.rest[1]=1.1f; goal.rest[2]=0.7f;
        float curls[5][4]={}, warm[5][4]={}, opposition=0.f;
        for (int d=0;d<5;++d) FitDigit(grip,hand,d,Frame(),goal,warm[d],opposition);
        std::printf("  density %d (%zu tris):\n",density,mesh.Count());
        Measure("    fingers: one hand, cold",300,20,[&]
        { for (int d=0;d<5;++d) FitDigit(grip,hand,d,Frame(),goal,curls[d],opposition); });
        Measure("    fingers: one finger, cold",300,50,[&]
        { FitDigit(grip,hand,2,Frame(),goal,curls[2],opposition); });
        CurlState state;
        const Frame still;
        state.Store(still,&mesh,1,grip,1.f,0.f);
        Measure("    fingers: still grip (reused)",300,1000,[&]
        { g_sink=float(state.Check(still,&mesh,1,grip,1.f,0.f)); });
        const V3 palm[3]={V3(-0.03f,-0.04f,-0.11f),V3(-0.03f,-0.06f,-0.11f),V3(-0.03f,-0.08f,-0.11f)};
        const float radius[3]={0.02f,0.02f,0.02f};
        Measure("    palm fit (3 spheres)",300,200,[&]
        { g_sink=PalmFit(grip,palm,radius,3).x; });
        V3 shift;
        Measure("    palm placement (a grab)",100,5,[&]
        { g_sink=float(PalmPlacement(grip,V3(-0.06f,-0.06f,-0.095f),V3(1,0,0),shift)); });
    }
    {
        HandRig hand; V3 palm,forward,index_side; StockHand(1,hand,palm,forward,index_side);
        const float shape[2][4]={{0.25f,0.4f,0.28f,0.f},{0.55f,0.8f,0.56f,0.f}};
        V3 pad[2]; Frame joints[4];
        for (int d=0;d<2;++d)
        {
            hand.Pose(d,Frame(),shape[d],d ? 0.f : 0.3f,joints);
            pad[d]=joints[2].Apply(hand.digit[d].joint[2].tip*0.8f);
        }
        const V3 centre=(pad[0]+pad[1])*0.5f;
        std::vector<Tri> triangles; AddCylinder(triangles,centre,0.006f,0.025f,24,2);
        TriMesh bolt; bolt.Build(triangles); HandScene scene; scene.Add(&bolt,Frame());
        V3 shift; PinchPlacement(scene,centre,pad[0],pad[1],shift);
        DigitGoal goal[2];
        for (int d=0;d<2;++d)
        {
            goal[d].rest[0]=d ? 0.9f : 0.1f; goal[d].rest[1]=d ? 1.1f : 0.4f; goal[d].rest[2]=d ? 0.7f : 1.1f;
            goal[d].opposition=d ? 0.f : 0.55f;
        }
        float curls[4],opposition;
        Measure("stock hand: bolt pinch, two digits cold",100,10,[&]
        { for (int d=0;d<2;++d) FitDigit(scene,hand,d,Frame(),goal[d],curls,opposition); });
    }
    return 0;
}
