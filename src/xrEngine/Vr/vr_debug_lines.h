#pragma once
#include <array>
#include <cstdint>

namespace vr
{
// Main-thread update producers and stereo rendering share a bounded frame
// snapshot. Submission has no renderer dependency and never allocates.
template<class Point, unsigned Capacity=2048>
class DebugLines
{
public:
    struct Line { Point a,b; uint32_t color; };
    bool Submit(uint32_t frame,const Point& a,const Point& b,uint32_t color)
    {
        if (!valid || frame!=generation) { generation=frame; count=0; valid=true; }
        if (count==Capacity) return false;
        lines[count++]={a,b,color};
        return true;
    }
    template<class Draw> void Render(uint32_t frame,Draw draw) const
    {
        if (!valid || frame!=generation) return;
        // Do not consume the snapshot: both eyes need the same lines.
        for (unsigned i=0;i<count;++i) draw(lines[i]);
    }
    void Clear() { count=0; valid=false; }
private:
    std::array<Line,Capacity> lines{};
    uint32_t generation=0;
    unsigned count=0;
    bool valid=false;
};
}
