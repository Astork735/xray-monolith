#include "../../src/xrEngine/Vr/vr_debug_lines.h"
#include "check.h"
struct Point { float x,y,z; };
int main()
{
    vr::DebugLines<Point,2> queue;
    unsigned drawn=0;
    auto draw=[&](const vr::DebugLines<Point,2>::Line& line)
    {
        CHECK(line.a.x==1.f && line.b.z==6.f && line.color==0x1234);
        ++drawn;
    };
    queue.Render(10,draw); CHECK(drawn==0);
    Point a{1,2,3}, b{4,5,6};
    CHECK(queue.Submit(10,a,b,0x1234));
    CHECK(drawn==0); // update submission cannot call the renderer
    a.x=99; b.z=99; // submitted points are immutable copies
    queue.Render(10,draw); CHECK(drawn==1); // left eye
    queue.Render(10,draw); CHECK(drawn==2); // right eye, not consumed
    queue.Render(11,draw); CHECK(drawn==2); // no stale previous-frame lines
    CHECK(queue.Submit(10,Point{1,2,3},Point{4,5,6},0x1234));
    CHECK(!queue.Submit(10,Point{1,2,3},Point{4,5,6},0x1234)); // bounded overflow
    CHECK(queue.Submit(11,Point{1,2,3},Point{4,5,6},0x1234));
    queue.Render(11,draw); CHECK(drawn==3); // fresh frame resets capacity
    queue.Clear(); queue.Render(11,draw); CHECK(drawn==3);
    CHECK(queue.Submit(0,Point{1,2,3},Point{4,5,6},0x1234));
    queue.Render(0,draw); CHECK(drawn==4); // frame zero is valid after reset
    return 0;
}
