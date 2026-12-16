#pragma once
#include <cstdint>
#include <vector>
#include <memory>
#include <utility>
#include "VrMagazineContact.h"

// Kinematic hand fitting on immutable, accelerated triangle geometry.
// Capsules use exact segment/triangle distances against two-sided surfaces.
// Conservative angular sweeps account for every coupled joint's reach and
// refine blocked angles by bisection. Closed, welded topology additionally
// supports winding-independent parity checks for embedded-start recovery.
// Hot-path queries allocate nothing; geometry construction is worker-safe.
namespace vr
{
// What a hand closes on. It selects the shape joints keep where they meet
// nothing; the contact search does the rest.
enum class GripKind { Free, PistolGrip, ForeEnd, Magazine, ChargingHandle, Item };
enum class GripStrategy { Palm, Fist, Pinch, Precision };

struct PlacementDefaults
{
    float palm_gap=0.008f;
    float max_shift=0.08f;
    float settle_seconds=0.12f;
    float pad_gap=0.0002f;
};

inline GripStrategy ItemGrip(const V3& extent)
{
    float size[3]={extent.x,extent.y,extent.z};
    std::sort(size,size+3);
    if (size[1]<0.028f && size[2]<0.13f) return GripStrategy::Pinch;
    if (size[0]<0.018f && size[2]<0.18f) return GripStrategy::Precision;
    return size[1]<0.065f ? GripStrategy::Fist : GripStrategy::Palm;
}

inline float Clamp01(float v) { return v<0.f ? 0.f : v>1.f ? 1.f : v; }

// Closest points of segments p1q1 and p2q2; their squared distance
// (Ericson, Real-Time Collision Detection 5.1.9).
inline float SegmentSegmentSq(const V3& p1, const V3& q1, const V3& p2, const V3& q2, V3& c1, V3& c2)
{
    const V3 d1=q1-p1, d2=q2-p2, r=p1-p2;
    const float a=Dot(d1,d1), e=Dot(d2,d2), f=Dot(d2,r);
    constexpr float eps=1e-14f;
    float s=0.f, t=0.f;
    if (a<=eps && e<=eps) { c1=p1; c2=p2; return Dot(r,r); }
    if (a<=eps) t=Clamp01(f/e);
    else
    {
        const float c=Dot(d1,r);
        if (e<=eps) s=Clamp01(-c/a);
        else
        {
            const float b=Dot(d1,d2), denom=a*e-b*b;
            s=denom>eps*a*e ? Clamp01((b*f-c*e)/denom) : 0.f;
            t=(b*s+f)/e;
            if (t<0.f) { t=0.f; s=Clamp01(-c/a); }
            else if (t>1.f) { t=1.f; s=Clamp01((b-c)/a); }
        }
    }
    c1=p1+d1*s; c2=p2+d2*t;
    const V3 d=c1-c2;
    return Dot(d,d);
}
// Where segment p..q passes through triangle t, if it does.
inline bool SegmentThroughTriangle(const V3& p, const V3& q, const Tri& t, V3& at)
{
    const V3 dir=q-p, e1=t.b-t.a, e2=t.c-t.a, h=Cross(dir,e2);
    const float det=Dot(e1,h);
    if (det==0.f) return false;
    const float inv=1.f/det;
    const V3 s=p-t.a;
    const float u=Dot(s,h)*inv;
    if (u<0.f || u>1.f) return false;
    const V3 qv=Cross(s,e1);
    const float v=Dot(dir,qv)*inv;
    if (v<0.f || u+v>1.f) return false;
    const float w=Dot(e2,qv)*inv;
    if (w<0.f || w>1.f) return false;
    at=p+dir*w;
    return true;
}
// Squared distance between segment p..q and triangle t, and the closest
// points on each (the segment through the triangle: 0).
inline float SegmentTriangleSq(const V3& p, const V3& q, const Tri& t, V3& on_segment, V3& on_triangle)
{
    V3 at;
    if (SegmentThroughTriangle(p,q,t,at)) { on_segment=on_triangle=at; return 0.f; }
    on_segment=p; on_triangle=ClosestOnTriangle(p,t.a,t.b,t.c);
    V3 d=p-on_triangle;
    float best=Dot(d,d);
    {
        const V3 c=ClosestOnTriangle(q,t.a,t.b,t.c);
        d=q-c;
        const float d2=Dot(d,d);
        if (d2<best) { best=d2; on_segment=q; on_triangle=c; }
    }
    const V3* corners[4]={&t.a,&t.b,&t.c,&t.a};
    for (int e=0;e<3;++e)
    {
        V3 c1, c2;
        const float d2=SegmentSegmentSq(p,q,*corners[e],*corners[e+1],c1,c2);
        if (d2<best) { best=d2; on_segment=c1; on_triangle=c2; }
    }
    return best;
}

// Triangles of one rigid part in its own space, with a uniform grid over
// them. Immutable once built.
class TriMesh
{
public:
    struct Hit
    {
        V3 on;              // nearest surface point
        V3 normal;          // its face's normal, wound outward for the mesh as a whole
        float dist=0.f;     // to `on`, never negative
        uint32_t face=0;
        // The query point lies on the side of that face its normal turns
        // from. Orientation only: open meshes and inner faces make it no
        // inside test.
        bool back_side=false;
    };
    static constexpr size_t kMaxSlots=1u<<21;
    static constexpr int kMaxBig=64, kBigCells=512;

    bool Empty() const { return m_tris.empty(); }
    bool Closed() const { return m_closed; }
    size_t Count() const { return m_tris.size(); }
    const Tri& Triangle(uint32_t n) const { return m_tris[n]; }
    const V3& Normal(uint32_t n) const { return m_normal[n]; }
    float Cell() const { return m_cell; }
    V3 BoundsMin() const { return m_lo; }
    V3 BoundsMax() const { return m_hi; }
    size_t Bytes() const
    {
        return m_tris.size()*(sizeof(Tri)+sizeof(V3)*4+sizeof(float)+sizeof(uint16_t)*3)+
            (m_start.size()+m_items.size()+m_big.size())*sizeof(uint32_t)+m_field.Bytes();
    }

    // Meant for a loading thread. Degenerate and non-finite faces are left
    // out. Normals are turned outward for the mesh as a whole (its flux about
    // its centre), so a mesh exported with the other winding reads the same.
    // `field`: false leaves the distance field out (a few dozen triangles
    // built as a hand closes: exact queries cost less than sampling one).
    void Build(const std::vector<Tri>& tris, float cell=0.01f, bool field=true)
    {
        *this=TriMesh();
        m_tris.reserve(tris.size());
        V3 centre(0,0,0);
        float area_sum=0.f;
        for (const Tri& t:tris)
        {
            const V3 n=Cross(t.b-t.a,t.c-t.a);
            const float twice=Length(n);
            if (!(twice>1e-12f) || !(twice<1e12f)) continue;
            m_tris.push_back(t);
            m_normal.push_back(n*(1.f/twice));
            centre=centre+(t.a+t.b+t.c)*(twice/3.f);
            area_sum+=twice;
        }
        if (m_tris.empty()) return;
        // Only closed, welded two-manifold meshes support a volume test.
        // Winding is irrelevant; open/decorative meshes remain two-sided
        // surfaces. Built once, never during a pose query.
        struct Edge { V3 a,b; };
        const auto less=[](const V3& a,const V3& b)
        { return a.x!=b.x ? a.x<b.x : a.y!=b.y ? a.y<b.y : a.z<b.z; };
        const auto edge_less=[&](const Edge& a,const Edge& b)
        { return less(a.a,b.a) || (!less(b.a,a.a) && less(a.b,b.b)); };
        std::vector<Edge> edges;
        edges.reserve(m_tris.size()*3);
        for (const Tri& t:m_tris)
        {
            const V3 v[3]={t.a,t.b,t.c};
            for (int j=0;j<3;++j)
            {
                Edge e{v[j],v[(j+1)%3]};
                if (less(e.b,e.a)) std::swap(e.a,e.b);
                edges.push_back(e);
            }
        }
        std::sort(edges.begin(),edges.end(),edge_less);
        m_closed=(edges.size()%2)==0;
        for (size_t i=0;m_closed && i<edges.size();i+=2)
            m_closed=!edge_less(edges[i],edges[i+1]) && !edge_less(edges[i+1],edges[i]) &&
                (i+2==edges.size() || edge_less(edges[i+1],edges[i+2]));
        centre=centre*(1.f/area_sum);
        float flux=0.f;
        m_lo=m_hi=m_tris[0].a;
        m_tri_lo.resize(m_tris.size()); m_tri_hi.resize(m_tris.size());
        m_centre.resize(m_tris.size()); m_bound.resize(m_tris.size());
        for (size_t n=0;n<m_tris.size();++n)
        {
            const Tri& t=m_tris[n];
            m_centre[n]=(t.a+t.b+t.c)*(1.f/3.f);
            m_bound[n]=std::sqrt(std::max(Dot(t.a-m_centre[n],t.a-m_centre[n]),
                std::max(Dot(t.b-m_centre[n],t.b-m_centre[n]),Dot(t.c-m_centre[n],t.c-m_centre[n]))));
            flux+=Dot(Cross(t.b-t.a,t.c-t.a),(t.a+t.b+t.c)*(1.f/3.f)-centre);
            m_tri_lo[n]=Min(t.a,Min(t.b,t.c)); m_tri_hi[n]=Max(t.a,Max(t.b,t.c));
            m_lo=Min(m_lo,m_tri_lo[n]); m_hi=Max(m_hi,m_tri_hi[n]);
        }
        if (flux<0.f) for (V3& n:m_normal) n=-n;
        // Coarser cells for a huge model, or one with too many faces that
        // span very many cells (those are looked at by every query).
        m_cell=std::max(cell,1e-4f);
        for (int tries=0;tries<40 && !BuildGrid();++tries) { m_cell*=1.5f; m_coarsened=true; }
        if (field) m_field.Build(m_tris,kFieldCell,kFieldBand);
    }
    // The grid had to be coarser than asked (for a log).
    bool Coarsened() const { return m_coarsened; }

    // The fast path every fit runs on: a sparse distance field sampled from
    // these triangles at build time (VrContactField.h, 2 mm cells), so a
    // clearance is a trilinear lookup of a few nanoseconds instead of exact
    // segment-to-triangle tests. Distances are exact at its samples; between
    // them the error is bounded by `kFieldMargin`, which every fast
    // clearance subtracts, so a fast "clear" is clear. Beyond its band a
    // point reads `kFieldBand` (far). Too large a model has no field and the
    // exact grid answers.
    static constexpr float kFieldCell=0.002f, kFieldBand=0.02f, kFieldMargin=0.0003f;
    bool HasField() const { return !m_field.Empty(); }
    // Distance from `p` to the surface, at most kFieldBand.
    float FastDistance(const V3& p) const
    {
        if (!m_field.Empty()) return std::max(0.f,m_field.Distance(p)-kFieldMargin);
        TriMesh::Hit hit;
        return Closest(p,kFieldBand,hit) ? hit.dist : kFieldBand;
    }
    // The way out of the surface at `p` (unit; zero far from it).
    V3 FastNormal(const V3& p) const
    {
        if (!m_field.Empty()) return m_field.Gradient(p);
        TriMesh::Hit hit;
        return Closest(p,kFieldBand,hit) && hit.dist>1e-6f ? (p-hit.on)*(1.f/hit.dist) : V3(0,0,0);
    }
    // Clearance of the capsule a..b of `radius` (negative: inside its skin),
    // at most `cap`.
    float FastSegment(const V3& a, const V3& b, float radius, float cap) const
    {
        const float reach=cap+radius+kFieldMargin;
        const V3 lo=Min(a,b)-V3(reach,reach,reach), hi=Max(a,b)+V3(reach,reach,reach);
        if (lo.x>m_hi.x || lo.y>m_hi.y || lo.z>m_hi.z || hi.x<m_lo.x || hi.y<m_lo.y || hi.z<m_lo.z) return cap;
        if (m_field.Empty()) return std::min(cap,SegmentDistance(a,b,reach)-radius);
        // Spheres along the axis no further apart than 0.6 of the radius:
        // the capsule between two of them is within 0.045 radius of their
        // union, hence the inflated radius.
        const float length=Length(b-a);
        const int samples=std::max(2,std::min(16,int(length/(0.6f*radius))+2));
        const V3 step=(b-a)*(1.f/float(samples-1));
        float c=cap;
        V3 p=a;
        for (int n=0;n<samples;++n,p=p+step)
            c=std::min(c,m_field.Distance(p)-kFieldMargin-radius*1.045f);
        return c;
    }

    // The nearest surface point within `max_dist`.
    bool Closest(const V3& p, float max_dist, Hit& hit) const { return Nearest(p,max_dist,nullptr,hit); }
    // The nearest point of a face that turns toward -`dir` (faces a palm
    // pressing along `dir`).
    bool ClosestFacing(const V3& p, float max_dist, const V3& dir, Hit& hit) const
    { return Nearest(p,max_dist,&dir,hit); }
    // Distance from segment a..b to the surface, at most `max_dist` (that
    // when nothing is nearer). Exact; bounded by the grid cells around the
    // segment.
    float SegmentDistance(const V3& a, const V3& b, float max_dist) const
    {
        SegmentQuery q(*this,a,b,max_dist);
        const V3 r(max_dist,max_dist,max_dist);
        VisitBox(q.lo-r,q.hi+r,[&](uint32_t n) { q.Test(n); });
        return std::sqrt(q.best);
    }
    // The first face a ray meets within `max_t`; with `facing`, only faces
    // turned toward the ray's origin (normal against `dir` by more than
    // `facing_cos`). Uses the same grid as capsule queries.
    bool Ray(const V3& origin, const V3& dir, float max_t, float& t_hit, V3& normal,
        bool facing=false, float facing_cos=0.f) const
    {
        bool found=false;
        t_hit=max_t;
        const V3 end=origin+dir*max_t;
        VisitBox(Min(origin,end),Max(origin,end),[&](uint32_t n)
        {
            if (facing && Dot(m_normal[n],dir)>-facing_cos) return;
            V3 at;
            if (!SegmentThroughTriangle(origin,end,m_tris[n],at)) return;
            const float t=Dot(at-origin,dir);
            if (t>=t_hit) return;
            t_hit=t; normal=m_normal[n]; found=true;
        });
        return found;
    }

    // Parity only on proven closed topology, used at initialization and
    // recovery, never inferred from the sign of a nearest face normal.
    bool Contains(const V3& p) const
    {
        if (!m_closed || p.x<=m_lo.x || p.y<=m_lo.y || p.z<=m_lo.z ||
            p.x>=m_hi.x || p.y>=m_hi.y || p.z>=m_hi.z) return false;
        for (int axis=0;axis<2;++axis)
        {
            const V3 end=axis ? V3(p.x,m_hi.y+m_cell,p.z) : V3(m_hi.x+m_cell,p.y,p.z);
            float hits[128]; int count=0; bool overflow=false;
            VisitBox(Min(p,end),Max(p,end),[&](uint32_t n)
            {
                V3 at;
                if (!SegmentThroughTriangle(p,end,m_tris[n],at)) return;
                const float t=axis ? at.y-p.y : at.x-p.x;
                if (t<=1e-7f) return;
                for (int i=0;i<count;++i) if (std::abs(hits[i]-t)<1e-6f) return;
                if (count<128) hits[count++]=t; else overflow=true;
            });
            if (overflow || !(count&1)) return false;
        }
        return true;
    }

private:
    // A segment's nearest face: cheap lower bounds first, then the exact
    // distance only for faces that may still be nearer than the best.
    struct SegmentQuery
    {
        const TriMesh& mesh;
        V3 a, b, ab, lo, hi;
        float length_sq, best;
        int32_t best_face=-1;
        SegmentQuery(const TriMesh& m, const V3& from, const V3& to, float max_dist)
            : mesh(m), a(from), b(to), ab(to-from), lo(Min(from,to)), hi(Max(from,to)),
              length_sq(Dot(ab,ab)), best(max_dist*max_dist) {}
        // A lower bound of the face's squared distance from the segment.
        float Bound(uint32_t n) const
        {
            const V3 gap=Max(mesh.m_tri_lo[n]-hi,Max(lo-mesh.m_tri_hi[n],V3(0,0,0)));
            float bound=Dot(gap,gap);
            if (bound>=best) return bound;
            // The face's bounding sphere against the segment: most faces
            // near a segment's box are not near the segment.
            const V3 c=mesh.m_centre[n]-a;
            const float along=std::max(0.f,std::min(length_sq,Dot(c,ab)));
            const V3 off=c-ab*(length_sq>0.f ? along/length_sq : 0.f);
            const float reach=std::sqrt(Dot(off,off))-mesh.m_bound[n];
            if (reach>0.f) bound=std::max(bound,reach*reach);
            if (bound>=best) return bound;
            // Both ends on one side of the face's plane: no nearer than the
            // nearer end is to that plane (the faces beside the nearest one
            // on a flat, finely cut surface stop here).
            const float da=Dot(a-mesh.m_tris[n].a,mesh.m_normal[n]), db=Dot(b-mesh.m_tris[n].a,mesh.m_normal[n]);
            if (da*db>0.f)
            {
                const float plane=std::min(std::abs(da),std::abs(db));
                bound=std::max(bound,plane*plane);
            }
            return bound;
        }
        void Test(uint32_t n)
        {
            if (Bound(n)>=best) return;
            V3 s, t;
            const float d2=SegmentTriangleSq(a,b,mesh.m_tris[n],s,t);
            if (d2<best) { best=d2; best_face=int32_t(n); }
        }
    };
    bool BuildGrid()
    {
        m_big.clear();
        size_t slots=1;
        for (int a=0;a<3;++a)
        {
            const float extent=a==0 ? m_hi.x-m_lo.x : a==1 ? m_hi.y-m_lo.y : m_hi.z-m_lo.z;
            m_dims[a]=std::max(1,std::min(65535,int(extent/m_cell)+1));
            slots*=size_t(m_dims[a]);
        }
        if (slots>kMaxSlots) return false;
        m_cell_lo.assign(m_tris.size()*3,0);
        std::vector<uint32_t> counts(slots+1,0);
        std::vector<uint8_t> big(m_tris.size(),0);
        int lo[3], hi[3];
        for (uint32_t n=0;n<m_tris.size();++n)
        {
            CellRange(m_tri_lo[n],m_tri_hi[n],lo,hi);
            for (int a=0;a<3;++a) m_cell_lo[size_t(n)*3+a]=uint16_t(lo[a]);
            const size_t cells=size_t(hi[0]-lo[0]+1)*(hi[1]-lo[1]+1)*(hi[2]-lo[2]+1);
            if (cells>size_t(kBigCells))
            {
                if (int(m_big.size())>=kMaxBig) return false;
                big[n]=1; m_big.push_back(n);
                continue;
            }
            for (int z=lo[2];z<=hi[2];++z) for (int y=lo[1];y<=hi[1];++y) for (int x=lo[0];x<=hi[0];++x)
                ++counts[Slot(x,y,z)+1];
        }
        for (size_t n=0;n<slots;++n) counts[n+1]+=counts[n];
        m_start=counts;
        m_items.assign(m_start[slots],0);
        for (uint32_t n=0;n<m_tris.size();++n)
        {
            if (big[n]) continue;
            CellRange(m_tri_lo[n],m_tri_hi[n],lo,hi);
            for (int z=lo[2];z<=hi[2];++z) for (int y=lo[1];y<=hi[1];++y) for (int x=lo[0];x<=hi[0];++x)
                m_items[counts[Slot(x,y,z)]++]=n;
        }
        return true;
    }
    bool Nearest(const V3& p, float max_dist, const V3* facing, Hit& hit) const
    {
        float best=max_dist*max_dist;
        int at=-1;
        V3 on;
        const V3 r(max_dist,max_dist,max_dist);
        VisitBox(p-r,p+r,[&](uint32_t n)
        {
            if (facing && Dot(m_normal[n],*facing)>=0.f) return;
            if (BoxPointSq(n,p)>=best) return;
            const Tri& t=m_tris[n];
            const V3 q=ClosestOnTriangle(p,t.a,t.b,t.c);
            const V3 d=p-q;
            const float d2=Dot(d,d);
            if (d2<best) { best=d2; at=int(n); on=q; }
        });
        if (at<0) return false;
        hit.on=on; hit.normal=m_normal[at]; hit.dist=std::sqrt(best); hit.face=uint32_t(at);
        hit.back_side=Dot(p-on,hit.normal)<0.f;
        return true;
    }
    size_t Slot(int x, int y, int z) const { return (size_t(z)*m_dims[1]+y)*m_dims[0]+x; }
    static int Clampi(int v, int lo, int hi) { return v<lo ? lo : v>hi ? hi : v; }
    void CellRange(const V3& lo, const V3& hi, int* out_lo, int* out_hi) const
    {
        const float inv=1.f/m_cell;
        const float l[3]={lo.x-m_lo.x,lo.y-m_lo.y,lo.z-m_lo.z}, h[3]={hi.x-m_lo.x,hi.y-m_lo.y,hi.z-m_lo.z};
        for (int a=0;a<3;++a)
        {
            // Clamped as floats first: a far query must not overflow an int.
            const float fl=std::max(-1.f,std::min(float(m_dims[a]),l[a]*inv));
            const float fh=std::max(-1.f,std::min(float(m_dims[a]),h[a]*inv));
            out_lo[a]=Clampi(int(std::floor(fl)),0,m_dims[a]-1);
            out_hi[a]=Clampi(int(std::floor(fh)),0,m_dims[a]-1);
        }
    }
    float BoxPointSq(uint32_t n, const V3& p) const
    {
        const V3 q=Max(m_tri_lo[n]-p,Max(p-m_tri_hi[n],V3(0,0,0)));
        return Dot(q,q);
    }
    // Calls `face(n)` once for every face that may lie within the box lo..hi
    // (conservative: a face in a cell the box touches is always visited).
    template<class Face> void VisitBox(const V3& lo, const V3& hi, Face face) const
    {
        if (m_tris.empty()) return;
        if (lo.x>m_hi.x || lo.y>m_hi.y || lo.z>m_hi.z || hi.x<m_lo.x || hi.y<m_lo.y || hi.z<m_lo.z)
            return;
        for (uint32_t n:m_big) face(n);
        int l[3], h[3];
        CellRange(lo,hi,l,h);
        for (int z=l[2];z<=h[2];++z) for (int y=l[1];y<=h[1];++y) for (int x=l[0];x<=h[0];++x)
        {
            const size_t slot=Slot(x,y,z);
            for (uint32_t i=m_start[slot],end=m_start[slot+1];i<end;++i)
            {
                // A face lies in several cells: taken in the first of them
                // this query looks at.
                const uint32_t n=m_items[i];
                const uint16_t* first=&m_cell_lo[size_t(n)*3];
                if (std::max(int(first[0]),l[0])!=x || std::max(int(first[1]),l[1])!=y ||
                    std::max(int(first[2]),l[2])!=z) continue;
                face(n);
            }
        }
    }
    std::vector<Tri> m_tris;
    std::vector<V3> m_normal, m_tri_lo, m_tri_hi, m_centre;
    std::vector<float> m_bound;
    std::vector<uint16_t> m_cell_lo;
    std::vector<uint32_t> m_start, m_items, m_big;
    V3 m_lo, m_hi;
    int m_dims[3]={1,1,1};
    float m_cell=0.01f;
    ContactField m_field;
    bool m_coarsened=false;
    bool m_closed=false;
};


// The surfaces one hand can touch: meshes placed in a shared space through
// the current poses of their parts. It only points at meshes: the caller
// keeps their owner alive while the scene is in use.
struct HandScene
{
    static constexpr int kMax=16;
    struct Part { const TriMesh* mesh=nullptr; Frame to_part, to_scene; };
    Part parts[kMax];
    int count=0;
    // Keep immutable worker-built geometry alive through this pose update.
    std::shared_ptr<const void> owner;
    GripStrategy strategy=GripStrategy::Palm;
    void Clear() { count=0; owner.reset(); strategy=GripStrategy::Palm; }
    bool Contains(const V3& p) const
    {
        for (int n=0;n<count;++n) if (parts[n].mesh->Contains(parts[n].to_part.Apply(p))) return true;
        return false;
    }
    // Exact nearest boundary of a closed part containing p. Surface distance
    // alone cannot distinguish a deep interior from empty space. Components
    // remain a union; open/decorative parts never acquire an inside sign.
    bool Interior(const V3& p, TriMesh::Hit& hit) const
    {
        bool found=false;
        float best=1e30f;
        for (int n=0;n<count;++n)
        {
            const Part& part=parts[n];
            const V3 local=part.to_part.Apply(p);
            if (!part.mesh->Contains(local)) continue;
            TriMesh::Hit candidate;
            const float limit=std::min(best,Length(part.mesh->BoundsMax()-part.mesh->BoundsMin())+0.001f);
            float reach=std::min(limit,part.mesh->FastDistance(local)+0.004f);
            bool got=false;
            for (;;)
            {
                if (part.mesh->Closest(local,reach,candidate)) { got=true; break; }
                if (reach>=limit) break;
                reach=std::min(limit,reach*2.f);
            }
            if (!got || candidate.dist>=best) continue;
            best=candidate.dist; hit=candidate;
            hit.on=part.to_scene.Apply(candidate.on);
            hit.normal=part.to_scene.Rotate(candidate.normal);
            found=true;
        }
        return found;
    }
    void Add(const TriMesh* mesh, const Frame& part_to_scene)
    {
        if (!mesh || mesh->Empty() || count>=kMax) return;
        parts[count].mesh=mesh;
        parts[count].to_scene=part_to_scene;
        parts[count].to_part=part_to_scene.Inverse();
        ++count;
    }
    // The nearest surface point within `max_dist`, in the scene's space;
    // with `facing`, only faces turned against that direction.
    bool Closest(const V3& p, float max_dist, TriMesh::Hit& hit, const V3* facing=nullptr) const
    {
        bool found=false;
        for (int n=0;n<count;++n)
        {
            TriMesh::Hit local;
            const V3 q=parts[n].to_part.Apply(p);
            const bool got=facing ? parts[n].mesh->ClosestFacing(q,max_dist,parts[n].to_part.Rotate(*facing),local) :
                parts[n].mesh->Closest(q,max_dist,local);
            if (!got) continue;
            max_dist=local.dist;
            hit=local;
            hit.on=parts[n].to_scene.Apply(local.on);
            hit.normal=parts[n].to_scene.Rotate(local.normal);
            found=true;
        }
        return found;
    }
    // Distance to the nearest surface (never negative), `max_dist` when
    // nothing is that near.
    float Distance(const V3& p, float max_dist) const
    {
        TriMesh::Hit hit;
        return Closest(p,max_dist,hit) ? hit.dist : max_dist;
    }
    // `cache`, when given: one list per part, kept by the caller for this
    // segment.
    // Fast (field) queries over every part, in the scene's space.
    float FastSegment(const V3& a, const V3& b, float radius, float cap) const
    {
        for (int n=0;n<count;++n)
            cap=parts[n].mesh->FastSegment(parts[n].to_part.Apply(a),parts[n].to_part.Apply(b),radius,cap);
        return cap;
    }
    float FastDistance(const V3& p, int* nearest=nullptr) const
    {
        float d=TriMesh::kFieldBand;
        for (int n=0;n<count;++n)
        {
            const float e=parts[n].mesh->FastDistance(parts[n].to_part.Apply(p));
            if (e<d) { d=e; if (nearest) *nearest=n; }
        }
        return d;
    }
    V3 FastNormal(const V3& p) const
    {
        int nearest=-1;
        FastDistance(p,&nearest);
        if (nearest<0) return V3(0,0,0);
        const Part& part=parts[nearest];
        return part.to_scene.Rotate(part.mesh->FastNormal(part.to_part.Apply(p)));
    }
    // Exact distance from segment a..b to the surface, at most `max_dist`
    // (a mesh too large for a field answers fast queries with this).
    float SegmentDistance(const V3& a, const V3& b, float max_dist) const
    {
        for (int n=0;n<count;++n)
            max_dist=parts[n].mesh->SegmentDistance(parts[n].to_part.Apply(a),parts[n].to_part.Apply(b),max_dist);
        return max_dist;
    }
    bool Ray(const V3& origin, const V3& dir, float max_t, float& t_hit, V3& normal,
        bool facing=false, float facing_cos=0.f) const
    {
        bool found=false;
        t_hit=max_t;
        for (int n=0;n<count;++n)
        {
            float t; V3 local;
            if (!parts[n].mesh->Ray(parts[n].to_part.Apply(origin),parts[n].to_part.Rotate(dir),t_hit,t,local,
                facing,facing_cos)) continue;
            t_hit=t; normal=parts[n].to_scene.Rotate(local); found=true;
        }
        return found;
    }
};

// One hand's fingers as chains of hinges, measured from the bind pose (the
// open hand). A joint turns about one axis fixed in its own frame, at right
// angles to its segment, so no curl can twist a finger or bend it sideways.
// The thumb's first joint also turns across the palm (opposition), about an
// axis of its own, before it bends.
struct HandRig
{
    static constexpr int kDigits=5, kJoints=4;
    struct Joint
    {
        Frame local;        // in its parent joint's frame (the first: in the wrist's)
        V3 hinge{1,0,0};    // in its own frame (before its own turn)
        V3 tip;             // the end of its segment, in its own frame
        float length=0.f, radius=0.008f;
        float lo=-0.25f, hi=1.6f;   // hyperextension .. full flexion (rad)
        float reach=0.f;    // this segment and those beyond it, end to end
    };
    struct Digit
    {
        int count=0;
        Joint joint[kJoints];
        // Opposition at the first joint (the thumb), about `opposition` in
        // that joint's own frame, 0..opposition_hi.
        bool opposable=false;
        V3 opposition{0,0,1};
        float opposition_hi=0.9f;
        // The bind pose gave no bending plane (a finger pointing the way it
        // should close); its hinges fall back to the joint's own x.
        bool degenerate=false, opposition_fallback=false;
    };
    Digit digit[kDigits];


    // `joints`: each joint's bind frame in the wrist's frame, knuckle first.
    // `tip`: the fingertip there. `toward`: the way the finger closes (the
    // palm's side). `opposition_axis` (wrist frame), for the thumb: the line
    // it turns about to come across the palm; it is turned so a positive
    // opposition brings the tip toward `toward`.
    void SetDigit(int d, const Frame* joints, int count, const V3& tip, const V3& toward,
        const float* radius=nullptr, const V3* opposition_axis=nullptr, const V3* opposition_toward=nullptr)
    {
        static const float most[kJoints]={1.6f,1.7f,1.2f,1.2f};
        Digit& g=digit[d];
        g=Digit();
        g.count=std::max(0,std::min(count,int(kJoints)));
        if (!g.count) return;
        float reach=0.f;
        for (int j=g.count-1;j>=0;--j)
        {
            const V3 end=j+1<g.count ? joints[j+1].c : tip;
            reach+=Length(end-joints[j].c);
            g.joint[j].reach=reach;
        }
        for (int j=0;j<g.count;++j)
        {
            Joint& joint=g.joint[j];
            joint.local=j ? joints[j].Then(joints[j-1].Inverse()) : joints[0];
            const V3 end=j+1<g.count ? joints[j+1].c : tip;
            const V3 segment=end-joints[j].c;
            joint.length=Length(segment);
            joint.tip=joints[j].InverseRotate(segment);
            if (radius) joint.radius=radius[j];
            joint.hi=d==0 ? (j==0 ? 0.95f : j==1 ? 1.2f : 1.35f) : most[j];
            joint.lo=j ? 0.f : -0.15f;
            // The finger's bending plane, squared up to this segment.
            const V3 unit=Normalized(segment);
            V3 axis=Cross(unit,toward);
            axis=axis-unit*Dot(axis,unit);
            if (Length(axis)<0.05f)
            {
                axis=joints[j].i-unit*Dot(joints[j].i,unit);
                if (Length(axis)<0.05f) axis=joints[j].j-unit*Dot(joints[j].j,unit);
                g.degenerate=true;
            }
            joint.hinge=joints[j].InverseRotate(Normalized(axis));
        }
        if (opposition_axis)
        {
            const V3 flex=joints[0].Rotate(g.joint[0].hinge);
            const V3 unit=Normalized(joints[0].Rotate(g.joint[0].tip));
            V3 axis=*opposition_axis;
            axis=axis-flex*Dot(axis,flex)-unit*Dot(axis,unit);
            if (Length(axis)<0.05f) { axis=Cross(unit,flex); g.opposition_fallback=true; }
            axis=Normalized(axis);
            // Across the palm towards the index, independently of flexion.
            const V3 from=tip-joints[0].c;
            const V3 across=opposition_toward ? *opposition_toward : Cross(flex,unit);
            if (Dot(Cross(axis,from),across)<0.f) axis=-axis;
            g.opposable=true;
            g.opposition=joints[0].InverseRotate(axis);
        }
    }
    // Turns digit `d`'s joints back about their own hinges into an extended
    // reference: the first joint until its segment lies in the palm's plane
    // (not the thumb's: its first joint keeps its bind turn), each later one
    // until its segment continues the one before it. Only hinge turns are
    // removed, so lengths and hinges stay as measured and the bind pose is
    // exactly this reference at `bind_curl` (the angles removed). Fitting
    // from the reference starts a finger open, as a hand reaching to grab.
    void Extend(int d, const V3& palm, bool keep_first, float* bind_curl)
    {
        Digit& g=digit[d];
        for (int j=0;j<kJoints;++j) bind_curl[j]=0.f;
        Frame frames[kJoints];
        const float zero[kJoints]={};
        const Frame wrist;
        for (int j=0;j<g.count;++j)
        {
            if (!j && keep_first) continue;
            const Frame original=g.joint[j].local;
            float best=1e30f, best_angle=0.f;
            for (int step=0;step<=3000;++step)
            {
                const float angle=-1.f+0.001f*float(step);
                g.joint[j].local=original;
                Turn(g.joint[j].local,original.Rotate(g.joint[j].hinge),-angle);
                Pose(d,wrist,zero,0.f,frames,j);
                const V3 segment=Normalized(frames[j].Rotate(g.joint[j].tip));
                const float error=j ? 1.f-Dot(segment,Normalized(frames[j-1].Rotate(g.joint[j-1].tip))) :
                    std::abs(Dot(segment,palm));
                if (error<best) { best=error; best_angle=angle; }
            }
            g.joint[j].local=original;
            Turn(g.joint[j].local,original.Rotate(g.joint[j].hinge),-best_angle);
            bind_curl[j]=best_angle;
        }
    }
    // The joints' frames for `curl` (and the thumb's `opposition`), in the
    // space `wrist` is in; joints past `last` are not posed.
    void Pose(int d, const Frame& wrist, const float* curl, float opposition, Frame* out, int last=kJoints-1) const
    {
        const Digit& g=digit[d];
        const Frame* parent=&wrist;
        for (int j=0;j<g.count && j<=last;++j)
        {
            Frame local=g.joint[j].local;
            if (!j && g.opposable && opposition!=0.f) Turn(local,local.Rotate(g.opposition),opposition);
            if (curl[j]!=0.f) Turn(local,local.Rotate(g.joint[j].hinge),curl[j]);
            out[j]=local.Then(*parent);
            parent=&out[j];
        }
    }
    V3 Tip(int d, int j, const Frame& joint) const { return joint.Apply(digit[d].joint[j].tip); }
    // A joint's hinge where it is drawn (its parent's frame turns it).
    V3 Hinge(int d, int j, const Frame& parent) const
    { return parent.Rotate(digit[d].joint[j].local.Rotate(digit[d].joint[j].hinge)); }
private:
    static void Turn(Frame& f, const V3& axis, float angle)
    {
        f.i=RotateVector(f.i,axis,angle); f.j=RotateVector(f.j,axis,angle); f.k=RotateVector(f.k,axis,angle);
    }
};

// The way a digit flexes, read from how the artist bent it in the bind pose
// (a relaxed hand is bound slightly curled): the bend of each segment away
// from the one before it, summed. For the four fingers this is mostly toward
// the palm and a little toward the index (fingers converge as they close);
// for the stock thumb it is across the palm toward the little finger, about
// 80 degrees from the palm normal. Bending a thumb toward the palm normal
// turns it sideways out of its own plane. `fallback` (the palm normal) is
// used when the bind chain is too straight to show a plane.
inline V3 BindBend(const Frame* joints, int count, const V3& tip, const V3& fallback, float min_angle=0.07f)
{
    V3 bend(0,0,0);
    float total=0.f;
    for (int j=0;j+1<count;++j)
    {
        const V3 from=joints[j+1].c-joints[j].c;
        const V3 to=(j+2<count ? joints[j+2].c : tip)-joints[j+1].c;
        if (Length(from)<1e-6f || Length(to)<1e-6f) continue;
        const V3 a=Normalized(from), b=Normalized(to);
        total+=std::acos(std::max(-1.f,std::min(1.f,Dot(a,b))));
        bend=bend+(b-a);
    }
    // The part of the bend across the chain's first segment.
    const V3 first=Normalized((count>1 ? joints[1].c : tip)-joints[0].c);
    bend=bend-first*Dot(bend,first);
    if (total<min_angle || Length(bend)<1e-4f) return Normalized(fallback);
    return Normalized(bend);
}

// Neighbouring fingers press together where they meet, as their soft tissue
// gives: against each other a finger's capsule counts at this share of its
// radius. Against objects it always counts in full.
constexpr float kFingerPress=0.8f;


// What one digit's fit aims for. Hard limits: the joints' range, the
// ceiling, and contact (no joint is turned into a surface). Goals: `rest`
// (where joints that meet nothing settle) and the thumb's `opposition`.
struct DigitGoal
{
    float open[HandRig::kJoints]={};    // the shape it closes from
    float rest[HandRig::kJoints]={};    // kept by joints that meet nothing
    float opposition=0.f;               // the thumb turns across the palm this far, or to contact
    // Where the thumb's opposition starts: an open hand holds its thumb out
    // of the palm's way (negative: away from the palm), so an object laid
    // across the palm is not already inside it.
    float open_opposition=0.f;
    // Close each joint until the digit meets the object (a power grip), not
    // only as far as `rest`; a joint that meets nothing still settles at
    // `rest`.
    bool close_to_contact=false;
    // No joint of it rises above this height (the scene's y) once it is
    // higher than where it started: a thumb lies along a weapon's frame,
    // never over the sights.
    bool has_ceiling=false;
    float ceiling=0.f;
    // How much of the knuckle's segment lies in the palm (not tested: the
    // palm itself rests on the surface).
    float knuckle_skip=0.3f;
    V3 palm_point, palm_end;          // wrist-local palm capsule
    bool avoid_palm=false;
    const Frame* neighbours=nullptr;  // already fitted digits, three capsules each
    const HandRig* neighbour_rig=nullptr;
    int neighbour_count=0;            // digits neighbour_first..neighbour_count-1 are fitted
    int neighbour_first=0;
};

// How far clear the chain of digit `d` from joint `first` outward is
// (capsule to triangle, exact); negative inside the skin. At most `look`.
inline float ChainClearance(const HandScene& scene, const HandRig& rig, int d, const Frame* frames,
    int first, float knuckle_skip, float look=0.004f, float radius_scale=1.f)
{
    const HandRig::Digit& g=rig.digit[d];
    float clearance=look;
    for (int k=first;k<g.count;++k)
    {
        const HandRig::Joint& joint=g.joint[k];
        const V3 a=frames[k].Apply(joint.tip*(k ? 0.f : knuckle_skip)), b=frames[k].Apply(joint.tip);
        clearance=scene.FastSegment(a,b,joint.radius*radius_scale,clearance);
    }
    return clearance;
}

// Sweep a joint coordinate conservatively in either direction. The caller
// supplies a Lipschitz bound including coupled rotations. There is no
// minimum angular step; reaching the work budget keeps the last clear pose.
// A penetrating start may use bounded maximum-minimum-clearance recovery;
// callers must disable disconnected recovery for initially clear objects.
template<class Clear>
float SweepJoint(Clear clear, float from, float to, float lo, float reach, bool& touched, bool recover=true,
    float tolerance=0.0002f, int budget=40)
{
    // Steps never exceed what the clearance allows (no point of the chain
    // can move further than it), and there is no minimum step: a step that
    // still meets something is bisected back. Contact is within `tolerance`.
    touched=true;
    float c=clear(from);
    if (c<0.f)
    {
        if (!recover) return from;
        // Starting inside: the clear angle nearest the start over the whole
        // range (opened, or closed past what it is caught in), else the
        // least deep one. Only an embedded start pays for this.
        float best=c, chosen=from, nearest=1e30f;
        bool found=false;
        for (int i=0;i<=24;++i)
        {
            const float a=lo+(std::max(to,from)-lo)*float(i)/24.f;
            const float e=clear(a);
            if (e>=0.f && std::abs(a-from)<nearest) { nearest=std::abs(a-from); chosen=a; found=true; }
            else if (!found && e>best) { best=e; chosen=a; }
        }
        // No clear sample: refined about the least deep one (a clear window
        // may lie between two samples).
        float span=(std::max(to,from)-lo)/24.f;
        for (int pass=0;!found && pass<6;++pass)
        {
            for (float sign:{-1.f,1.f})
            {
                const float a=std::max(lo,std::min(std::max(to,from),chosen+span*sign));
                const float e=clear(a);
                if (e>best) { best=e; chosen=a; }
            }
            span*=0.5f;
        }
        return chosen;
    }
    const float direction=to>=from ? 1.f : -1.f;
    float a=from;
    for (int n=0;n<budget;++n)
    {
        if (direction*(to-a)<=1e-6f) { touched=false; return to; }
        if (c<=tolerance) return a;
        const float b=a+direction*std::min(std::abs(to-a),std::min(0.35f,c/std::max(reach,0.005f)));
        const float e=clear(b);
        if (e<0.f)
        {
            float blocked=b;
            for (int k=0;k<6;++k)
            {
                const float m=(a+blocked)*0.5f;
                if (clear(m)>=0.f) a=m; else blocked=m;
            }
            return a;
        }
        a=b; c=e;
    }
    return a;
}

// Closes digit `d` on the scene, knuckle outward (`wrist`: the hand bone in
// the scene's space). `curl` and `opposition` receive the pose; `touched`,
// when given, which joints rest on the surface. `scratch` is the caller's.
inline void FitDigit(const HandScene& scene, const HandRig& rig, int d, const Frame& wrist,
    const DigitGoal& goal, float* curl, float& opposition, bool* touched_out=nullptr)
{
    // From the open hand every time (no warm start): the same input gives
    // the same pose, so a re-solve never flips a finger between two answers.
    const HandRig::Digit& g=rig.digit[d];
    Frame frames[HandRig::kJoints];
    for (int j=0;j<g.count;++j) curl[j]=std::max(g.joint[j].lo,std::min(g.joint[j].hi,goal.open[j]));
    const float opposition_lo=g.opposable ? std::max(-g.opposition_hi,std::min(0.f,goal.open_opposition)) : 0.f;
    opposition=opposition_lo;
    if (touched_out) for (int j=0;j<HandRig::kJoints;++j) touched_out[j]=false;
    if (!g.count) return;
    rig.Pose(d,wrist,curl,opposition,frames);
    float start_height=-1e30f;
    for (int k=0;k<g.count;++k) start_height=std::max(start_height,rig.Tip(d,k,frames[k]).y);
    const float ceiling=std::max(goal.ceiling,start_height+0.0005f);
    const V3 palm_a=wrist.Apply(goal.palm_point), palm_b=wrist.Apply(goal.palm_end);
    int first=0;
    // Clearance of the moving part of the chain: the object (field), the
    // palm, the neighbouring fitted digit, and the ceiling.
    const auto clearance=[&]()
    {
        rig.Pose(d,wrist,curl,opposition,frames);
        float c=ChainClearance(scene,rig,d,frames,first,goal.knuckle_skip,TriMesh::kFieldBand);
        for (int k=std::max(first,1);k<g.count;++k)
        {
            const V3 end=rig.Tip(d,k,frames[k]);
            V3 x, y;
            if (goal.avoid_palm)
                c=std::min(c,std::sqrt(SegmentSegmentSq(frames[k].c,end,palm_a,palm_b,x,y))-0.012f-g.joint[k].radius);
            if (goal.neighbours && goal.neighbour_rig)
                for (int other=goal.neighbour_first;other<goal.neighbour_count;++other)
                {
                    if (other==d || std::abs(other-d)>1) continue;
                    const auto& n=goal.neighbour_rig->digit[other];
                    if (k>=n.count) continue;
                    const Frame& f=goal.neighbours[other*HandRig::kJoints+k];
                    c=std::min(c,std::sqrt(SegmentSegmentSq(frames[k].c,end,f.c,goal.neighbour_rig->Tip(other,k,f),x,y))-
                        kFingerPress*(g.joint[k].radius+n.joint[k].radius));
                }
        }
        if (goal.has_ceiling)
            for (int k=first;k<g.count;++k) c=std::min(c,ceiling-rig.Tip(d,k,frames[k]).y);
        return c;
    };
    // The thumb comes across the palm first.
    if (g.opposable && goal.opposition>opposition)
    {
        bool touched=false;
        opposition=SweepJoint([&](float a) { opposition=a; return clearance(); },opposition,
            std::min(g.opposition_hi,goal.opposition),opposition_lo,g.joint[0].reach+g.joint[0].radius,touched);
    }
    // Knuckle outward, each joint with those beyond it following in the
    // hold's proportions, until the digit meets something.
    for (int j=0;j<g.count;++j)
    {
        first=j;
        const auto& joint=g.joint[j];
        const float open=curl[j];
        float base[HandRig::kJoints]={}, ratio[HandRig::kJoints]={};
        float reach=joint.reach+joint.radius;
        for (int k=j+1;k<g.count;++k)
        {
            base[k]=curl[k];
            ratio[k]=std::max(0.f,std::min(2.f,goal.rest[k]/std::max(goal.rest[j],0.1f)));
            if (d!=0 && k==2) ratio[k]=j==1 ? 0.7f : 0.7f*ratio[1];
            reach+=ratio[k]*(g.joint[k].reach+g.joint[k].radius);
        }
        const auto set=[&](float a)
        {
            curl[j]=a;
            for (int k=j+1;k<g.count;++k)
                curl[k]=std::max(g.joint[k].lo,std::min(g.joint[k].hi,base[k]+(a-open)*ratio[k]));
        };
        // A power grip closes until contact; a held shape only to its rest.
        // Meeting nothing, it ends where it was going: continuous with a
        // contact at that angle, so a finger that only just misses does not
        // jump between two poses.
        const float destination=goal.close_to_contact ? joint.hi : std::max(joint.lo,std::min(joint.hi,goal.rest[j]));
        bool touched=false;
        const float found=SweepJoint([&](float a) { set(a); return clearance(); },open,std::max(open,destination),
            joint.lo,reach,touched);
        set(found);
        if (touched_out) touched_out[j]=touched;
    }
    rig.Pose(d,wrist,curl,opposition,frames);
}

// The weapon hand's index on the trigger: the curl of `shape` that brings
// its pad nearest the trigger, short of where its outer segments meet
// something solid. They are tested with a thin skin, so the finger passes
// the guard to reach the blade it is placed behind.
inline void TriggerCurl(const HandScene& scene, const HandRig& rig, int d, const Frame& wrist,
    const V3& trigger, const float* shape, float* curl)
{
    const HandRig::Digit& g=rig.digit[d];
    Frame frames[HandRig::kJoints];
    if (!g.count) return;
    // Along `shape` from open, never into anything; the amount whose pad is
    // nearest the trigger. The weapon hand is placed by the trigger and its
    // index can begin wholly inside a closed grip, where an unsigned
    // distance reads clear: checked once, at the open pose (closed meshes
    // only), and then that volume counts as inside throughout.
    rig.Pose(d,wrist,curl,0.f,frames);
    float zero[HandRig::kJoints]={};
    rig.Pose(d,wrist,zero,0.f,frames);
    bool embedded=false;
    for (int j=0;j<g.count;++j) embedded=embedded || scene.Contains(Lerp(frames[j].c,rig.Tip(d,j,frames[j]),0.5f));
    const auto clear=[&](float amount)
    {
        for (int j=0;j<g.count;++j) curl[j]=std::min(g.joint[j].hi,shape[j]*amount);
        rig.Pose(d,wrist,curl,0.f,frames);
        float c=ChainClearance(scene,rig,d,frames,0,0.3f,TriMesh::kFieldBand);
        if (embedded) for (int j=0;j<g.count;++j)
        {
            const V3 middle=Lerp(frames[j].c,rig.Tip(d,j,frames[j]),0.5f);
            if (scene.Contains(middle)) c=std::min(c,-scene.FastDistance(middle)-g.joint[j].radius);
        }
        return c;
    };
    float reach=0.f;
    for (int j=0;j<g.count;++j) reach+=shape[j]*(g.joint[j].reach+g.joint[j].radius);
    float start=0.f;
    if (embedded)
    {
        // The first clear amount along the shape, else the least deep.
        float best=-1e30f;
        for (int step=0;step<=32;++step)
        {
            const float amount=0.05f*float(step), e=clear(amount);
            if (e>best) { best=e; start=amount; }
            if (e>=0.f) break;
        }
    }
    bool touched=false;
    const float most=SweepJoint(clear,start,std::max(start,1.6f),start,reach,touched,false);
    float best=1e30f, chosen=start;
    for (int step=0;step<=16;++step)
    {
        const float amount=start+(most-start)*float(step)/16.f;
        for (int j=0;j<g.count;++j) curl[j]=std::min(g.joint[j].hi,shape[j]*amount);
        rig.Pose(d,wrist,curl,0.f,frames);
        const int last=g.count-1;
        const V3 pad=frames[last].Apply(g.joint[last].tip*0.6f);
        const float error=Dot(pad-trigger,pad-trigger);
        if (error<best) { best=error; chosen=amount; }
    }
    for (int j=0;j<g.count;++j) curl[j]=std::min(g.joint[j].hi,shape[j]*chosen);
}

inline void PressTrigger(const HandScene& scene,const HandRig& rig,int d,const Frame& wrist,float amount,float* curl)
{
    const auto& digit=rig.digit[d];
    if (amount<=0.f || !digit.count) return;
    float base[HandRig::kJoints];
    for (int j=0;j<digit.count;++j) base[j]=curl[j];
    const auto clear=[&](float press)
    {
        for (int j=0;j<digit.count;++j)
            curl[j]=std::min(digit.joint[j].hi,base[j]+(j<2 ? press : 0.f));
        Frame frames[HandRig::kJoints]; rig.Pose(d,wrist,curl,0.f,frames);
        return ChainClearance(scene,rig,d,frames,0,0.3f,TriMesh::kFieldBand);
    };
    bool touched=false;
    float reach=digit.joint[0].reach+digit.joint[0].radius;
    if (digit.count>1) reach+=digit.joint[1].reach+digit.joint[1].radius;
    const float press=SweepJoint(clear,0.f,amount,0.f,reach,touched,false);
    clear(press);
}

// Bounded synchronous palm correction. Closed-volume membership, rather
// than a nearest-face normal sign, distinguishes an embedded sphere from
// an exterior one. Open surfaces are always handled as two-sided skins.
inline V3 PalmFit(const HandScene& scene, const V3* centres, const float* radii, int count,
    float limit=0.03f, int passes=6)
{
    V3 offset(0,0,0);
    for (int pass=0;pass<passes;++pass)
    {
        V3 push(0,0,0);
        int touching=0;
        for (int n=0;n<count;++n)
        {
            const V3 p=centres[n]+offset;
            float d=scene.FastDistance(p);
            // The field has no sign: a centre inside a closed solid is
            // pushed back out through its nearest surface (rare: only a
            // sphere already that deep).
            TriMesh::Hit boundary;
            const bool inside=scene.Interior(p,boundary);
            if (!inside && d>=radii[n]) continue;
            V3 out;
            if (inside)
            {
                d=boundary.dist;
                out=d>1e-6f ? (boundary.on-p)*(1.f/d) : boundary.normal;
            }
            else
            {
                out=scene.FastNormal(p);
                if (Length(out)<0.5f && scene.Closest(p,radii[n]+0.001f,boundary))
                    out=boundary.dist>1e-6f ? Normalized(p-boundary.on) : boundary.normal;
            }
            push=push+out*(inside ? radii[n]+d : radii[n]-d);
            ++touching;
        }
        if (!touching) break;
        push=push*(1.f/float(touching));
        const float step=Length(push);
        if (step<1e-6f) break;
        if (step>0.005f) push=push*(0.005f/step);
        offset=offset+push;
        const float len=Length(offset);
        if (len>limit) { offset=offset*(limit/len); break; }
    }
    return offset;
}

// Bring the palm-sized visible exterior surface to the requested skin gap.
// First-hit rays and a median reject isolated decorative faces without
// relying on mesh winding. Preserve orientation and bound translation.
// `behind`: how far behind the palm the rays start. A grab passes more than
// the item's size, so an item lying behind the hand is met by its back
// surface and brought whole to the palm's side.
inline bool PalmPlacement(const HandScene& scene, const V3& palm_point, const V3& palm_normal,
    V3& shift, float skin=PlacementDefaults().palm_gap, float limit=PlacementDefaults().max_shift, float behind=0.06f)
{
    const V3 dir=Normalized(palm_normal);
    if (Length(dir)<0.5f) return false;
    const V3 seed=std::abs(dir.x)<0.8f ? V3(1,0,0) : V3(0,1,0);
    const V3 u=Normalized(Cross(dir,seed)), v=Cross(dir,u);
    const V3 offsets[5]={V3(0,0,0),u*0.012f,u*(-0.012f),v*0.012f,v*(-0.012f)};
    float depth[5]; int count=0;
    // First-hit visibility, independent of winding. A small isolated
    // decorative face should not beat the surrounding palm-sized surface.
    for (const V3& offset:offsets)
    {
        const V3 origin=palm_point+offset-dir*behind;
        float t; V3 normal;
        if (scene.Ray(origin,dir,limit+behind,t,normal) && std::abs(Dot(normal,dir))>=0.342f)
            depth[count++]=t;
    }
    V3 on;
    if (count)
    {
        std::sort(depth,depth+count);
        on=palm_point+dir*(depth[count/2]-behind);
    }
    else
    {
        TriMesh::Hit hit;
        if (!scene.Closest(palm_point,limit,hit) || std::abs(Dot(hit.normal,dir))<0.342f) return false;
        on=hit.on;
    }
    shift=palm_point+dir*skin-on;
    const float len=Length(shift);
    if (len>limit) shift=shift*(limit/len);
    return true;
}

// How deep digit `d` is in the scene in the pose `frames` (positive: that
// far inside the skin; 0 or less: clear). Exact capsule-to-triangle
// distance, plus closed-volume membership along each segment, so a finger
// lying wholly inside a thick closed part (deeper than its own radius, where
// the unsigned distance alone reads "clear") is caught.
inline float DigitDepth(const HandScene& scene, const HandRig& rig, int d, const Frame* frames, float knuckle_skip)
{
    float depth=-TriMesh::kFieldBand;
    for (int j=0;j<rig.digit[d].count;++j)
    {
        const auto& joint=rig.digit[d].joint[j];
        const V3 a=frames[j].Apply(joint.tip*(j ? 0.f : knuckle_skip)),b=rig.Tip(d,j,frames[j]);
        // Only penetration needs its exact magnitude. A half millimetre of
        // positive clearance is sufficient here; a full field-band query
        // needlessly visits far-away grid cells on every final gate.
        depth=std::max(depth,joint.radius-scene.SegmentDistance(a,b,joint.radius+0.0005f));
        for (const V3& point:{a,Lerp(a,b,0.5f),b})
        {
            TriMesh::Hit hit;
            if (scene.Interior(point,hit)) depth=std::max(depth,joint.radius+hit.dist);
        }
    }
    return depth;
}

// The final whole-digit check (run after every fit, trigger presses
// included): a digit whose pose ends inside the object is moved, all its
// joints together, to the nearest clear pose: opened toward the extended
// reference or closed further; if none is clear, to the least deep. Contact outranks every grip goal:
// a trigger or wrap target never keeps a finger inside a surface. Returns
// the depth that remains (0 or less: clear).
inline float OpenUntilClear(const HandScene& scene, const HandRig& rig, int d, const Frame& wrist, float* curl,
    float& opposition, float knuckle_skip=0.3f, float tolerance=0.0005f)
{
    const HandRig::Digit& g=rig.digit[d];
    Frame frames[HandRig::kJoints];
    rig.Pose(d,wrist,curl,opposition,frames);
    float depth=DigitDepth(scene,rig,d,frames,knuckle_skip);
    if (depth<=tolerance) return depth;
    float start[HandRig::kJoints];
    for (int j=0;j<g.count;++j) start[j]=curl[j];
    const float start_opposition=opposition;
    float best=depth, best_scale=1.f;
    // Nearest first, both ways: opened toward the reference, or closed
    // further (a finger caught on a shoulder may only clear by wrapping).
    for (int step=1;step<=20;++step)
    {
        for (float sign:{-1.f,1.f})
        {
            const float scale=1.f+sign*float(step)/20.f;
            float trial[HandRig::kJoints]={};
            for (int j=0;j<g.count;++j)
                trial[j]=std::max(g.joint[j].lo,std::min(g.joint[j].hi,scale<=1.f ? start[j]*scale :
                    start[j]+(g.joint[j].hi-start[j])*(scale-1.f)));
            rig.Pose(d,wrist,trial,start_opposition*std::min(scale,1.f),frames);
            const float e=DigitDepth(scene,rig,d,frames,knuckle_skip);
            if (e<best) { best=e; best_scale=scale; }
            if (e<=tolerance) break;
        }
        if (best<=tolerance) break;
    }
    for (int j=0;j<g.count;++j)
        curl[j]=std::max(g.joint[j].lo,std::min(g.joint[j].hi,best_scale<=1.f ? start[j]*best_scale :
            start[j]+(g.joint[j].hi-start[j])*(best_scale-1.f)));
    opposition=start_opposition*std::min(best_scale,1.f);
    return best;
}

// Points on the bone lines of the hand's palm and finger bases, from its
// skeleton (wrist frame): each finger's knuckle, two points along its
// extended first segment, and two behind the knuckle in the palm. An object
// laid against the hand is kept `skin` off all of them.
struct HandFootprint
{
    static constexpr int kMax=24;
    V3 point[kMax];
    int count=0;
    void Add(const V3& p) { if (count<kMax) point[count++]=p; }
};
// `fingers`: also the points along the extended first segments (for laying
// an object against an open hand); without them, only the palm itself (the
// hand's own volume, which no grip may bend out of the way).
inline HandFootprint PalmFootprint(const HandRig& rig, const V3& forward, bool fingers=true)
{
    HandFootprint f;
    for (int d=1;d<HandRig::kDigits;++d)
    {
        const HandRig::Digit& g=rig.digit[d];
        if (!g.count) continue;
        const V3 knuckle=g.joint[0].local.c;
        const V3 along=Normalized(g.joint[0].local.Rotate(g.joint[0].tip));
        f.Add(knuckle);
        if (fingers)
        {
            f.Add(knuckle+along*(g.joint[0].length*0.4f));
            f.Add(knuckle+along*(g.joint[0].length*0.8f));
        }
        f.Add(knuckle-forward*0.02f);
        f.Add(knuckle-forward*0.045f);
    }
    return f;
}
// Lays an object against a whole face of the hand, not one point of it:
// rays along `out` over a footprint (`across` and `along` the face, half
// extents given) find the object's first surface under each, and the object
// is moved so the nearest of them sits `skin` out. No part of the object
// under the hand is left inside it: a bottle's shoulder under the little
// finger keeps the neck off the palm by as much as it must, instead of
// entering the hand. Falls back to the single-point placement when no ray
// meets the object.
inline bool FootprintPlacement(const HandScene& scene, const V3& point, const V3& out, const V3& across, const V3& along,
    float half_across, float half_along, V3& shift, float skin, float limit=PlacementDefaults().max_shift,
    float behind=0.06f)
{
    const V3 dir=Normalized(out);
    const V3 u=Normalized(across-dir*Dot(across,dir)), v=Normalized(along-dir*Dot(along,dir)-u*Dot(along,u));
    float nearest=1e30f;
    int hits=0;
    for (int a=-2;a<=2;++a)
        for (int b=-1;b<=1;++b)
        {
            const V3 origin=point+u*(half_across*0.5f*float(a))+v*(half_along*float(b))-dir*behind;
            float t; V3 normal;
            if (!scene.Ray(origin,dir,limit+behind,t,normal)) continue;
            // A face the ray runs along (within 20 degrees of edge-on) is
            // grazed, not met: as in PalmPlacement.
            if (std::abs(Dot(normal,dir))<0.342f) continue;
            nearest=std::min(nearest,t-behind);
            ++hits;
        }
    if (!hits) return PalmPlacement(scene,point,dir,shift,skin,limit,behind);
    shift=dir*(skin-nearest);
    const float len=Length(shift);
    if (len>limit) shift=shift*(limit/len);
    return true;
}
// Lays a taken object onto the palm over the hand's own footprint
// (PalmFootprint, the same space as the scene): rays along the palm's
// outward normal from `behind` the palm, from each knuckle, finger base and
// palm point, meet the object's first surface; it is moved so the nearest of
// them, then every point's true distance, is `skin` out. Rays starting
// behind the whole object bring one lying under the back of the hand
// through to the palm. Grazed faces (within 20 degrees of edge-on) are
// skipped. False when no ray meets the object.
inline bool HandFootprintPlacement(const HandScene& scene, const HandFootprint& footprint, const V3& palm,
    V3& shift, float skin, float limit=PlacementDefaults().max_shift, float behind=0.06f)
{
    const V3 dir=Normalized(palm);
    float nearest=1e30f;
    for (int n=0;n<footprint.count;++n)
    {
        float t; V3 normal;
        if (scene.Ray(footprint.point[n]-dir*behind,dir,limit+behind,t,normal) && std::abs(Dot(normal,dir))>=0.342f)
            nearest=std::min(nearest,t-behind);
    }
    if (nearest>=1e29f) return false;
    shift=dir*(skin-nearest);
    for (int pass=0;pass<4;++pass)
    {
        float least=skin;
        for (int n=0;n<footprint.count;++n) least=std::min(least,scene.Distance(footprint.point[n]-shift,skin));
        if (least>=skin-0.0003f) break;
        shift=shift+dir*(skin-least);
    }
    const float len=Length(shift);
    if (len>limit) shift=shift*(limit/len);
    return true;
}

// Opposing first-hit surfaces through the model's centre. No palm-centred
// offset for a small prop: put the middle of the chord between the pads.
// Regions remain in the object's frame as it moves with the hand.
inline bool PinchPlacement(const HandScene& scene, const V3& centre, const V3& thumb, const V3& index,
    V3& shift, float limit=PlacementDefaults().max_shift)
{
    const V3 axis=Normalized(index-thumb);
    if (Length(axis)<0.5f) return false;
    constexpr float span=0.18f;
    float a,b; V3 normal;
    if (!scene.Ray(centre-axis*span,axis,2.f*span,a,normal) ||
        !scene.Ray(centre+axis*span,-axis,2.f*span,b,normal)) return false;
    // Its two surfaces facing the pads, brought to where the pads meet.
    const V3 near_thumb=centre-axis*span+axis*a, near_index=centre+axis*span-axis*b;
    shift=(thumb+index-near_thumb-near_index)*0.5f;
    const float length=Length(shift);
    if (length>limit) shift=shift*(limit/length);
    return true;
}

// One hand's palm push-out, reused while nothing it depends on changed:
// the object, its geometry, its placed parts, and where the palm is on it
// (its first two points within 0.3 mm). A still grip costs a few compares.
struct PalmCache
{
    const void* object=nullptr;
    unsigned version=0;
    int parts=0;
    Frame part[HandScene::kMax];
    V3 key[2], offset;
    bool valid=false;
    static bool Same(const Frame& a, const Frame& b)
    {
        const V3 d=a.c-b.c;
        return Dot(d,d)<0.0003f*0.0003f && 1.f-Dot(a.i,b.i)<4e-5f && 1.f-Dot(a.j,b.j)<4e-5f;
    }
    bool Find(const void* on, unsigned geometry, const HandScene& scene, const V3* points, V3& out) const
    {
        if (!valid || on!=object || geometry!=version || scene.count!=parts) return false;
        for (int n=0;n<2;++n) { const V3 d=points[n]-key[n]; if (Dot(d,d)>=0.0003f*0.0003f) return false; }
        for (int n=0;n<parts;++n) if (!Same(scene.parts[n].to_scene,part[n])) return false;
        out=offset;
        return true;
    }
    void Store(const void* on, unsigned geometry, const HandScene& scene, const V3* points, const V3& result)
    {
        object=on; version=geometry; parts=scene.count;
        for (int n=0;n<parts;++n) part[n]=scene.parts[n].to_scene;
        key[0]=points[0]; key[1]=points[1]; offset=result; valid=true;
    }
};

// One hand's fit on what it holds. Solved again only when it no longer
// fits: the hand moved on the object past the dead bands (4 mm, 2 degrees,
// above controller jitter, measured from where it was last solved), the
// object, its geometry or a moving part of it changed, or the grip inputs
// changed. The fingers show the solution as it is, so they never trail a
// moving object or the controller's trigger. Held poses are never blended;
// only free-hand transitions may ease towards their animation goals.
struct CurlState
{
    static constexpr int kDigits=HandRig::kDigits, kJoints=HandRig::kJoints;
    Frame hand_in_object;
    const void* object=nullptr;
    unsigned version=0;
    float squeeze=-1.f, trigger=-1.f;
    int parts=0;
    Frame part[HandScene::kMax];
    const TriMesh* mesh[HandScene::kMax]={};
    float solved[kDigits][kJoints]={}, shown[kDigits][kJoints]={};
    float opposition[kDigits]={}, shown_opposition[kDigits]={};
    bool touched[kDigits]={};       // the solution rests that digit on the surface
    const void* shown_on=nullptr;   // what the shown pose holds (none: free)
    bool valid=false, showing=false, easing=false;
    unsigned hits=0, misses=0;
    unsigned dirty=(1u<<kDigits)-1;

    void Reset() { valid=false; object=nullptr; }
    // Nothing is shown any more: the next pose is shown at once.
    void Release() { Reset(); showing=false; easing=false; }
    // Only an identical geometric snapshot can skip the final exact gate.
    // Check's wider dead bands may reuse curls after small hand movement;
    // those poses still need their penetration checked.
    bool Unchanged(const Frame& hand, const HandScene& scene) const
    {
        const auto same=[](const Frame& a,const Frame& b)
        {
            for (const auto pair:{std::pair<V3,V3>{a.c,b.c},{a.i,b.i},{a.j,b.j},{a.k,b.k}})
                if (pair.first.x!=pair.second.x || pair.first.y!=pair.second.y || pair.first.z!=pair.second.z) return false;
            return true;
        };
        if (!valid || parts!=scene.count || !same(hand,hand_in_object)) return false;
        for (int n=0;n<parts;++n)
            if (mesh[n]!=scene.parts[n].mesh || !same(part[n],scene.parts[n].to_scene)) return false;
        return true;
    }
    // Reused only while nothing that decides the fit has changed: the hand
    // on the object within 0.5 mm and 0.5 degree of where it was solved,
    // every placed part as it was, the same object and geometry, the grip
    // inputs. Otherwise solved again (fast, and the same each time).
    bool Check(const Frame& hand, const void* on, unsigned geometry, const HandScene& scene,
        float squeeze_now, float trigger_now, float move=0.0005f, float turn=0.0087f)
    {
        const auto same=[&](const Frame& a, const Frame& b, float m, float t)
        {
            const V3 d=a.c-b.c;
            if (Dot(d,d)>=m*m) return false;
            // 1 - cos(angle) of the three axes, against the turn's limit.
            const float limit=1.f-std::cos(t);
            return 1.f-Dot(a.i,b.i)<limit && 1.f-Dot(a.j,b.j)<limit && 1.f-Dot(a.k,b.k)<limit;
        };
        bool reuse=valid && on==object && geometry==version && scene.count==parts && same(hand,hand_in_object,move,turn);
        for (int n=0;reuse && n<parts;++n)
            reuse=scene.parts[n].mesh==mesh[n] && same(scene.parts[n].to_scene,part[n],move,turn);
        dirty=reuse ? 0u : (1u<<kDigits)-1;
        if (std::abs(squeeze_now-squeeze)>=0.03f) dirty=(1u<<kDigits)-1;
        if (std::abs(trigger_now-trigger)>=0.03f) dirty|=1u<<1;
        reuse=dirty==0;
        if (reuse) ++hits; else ++misses;
        return reuse;
    }
    void Store(const Frame& hand, const void* on, unsigned geometry, const HandScene& scene,
        float squeeze_now, float trigger_now)
    {
        hand_in_object=hand; object=on; version=geometry; squeeze=squeeze_now; trigger=trigger_now;
        parts=scene.count;
        for (int n=0;n<parts;++n) { part[n]=scene.parts[n].to_scene; mesh[n]=scene.parts[n].mesh; }
        valid=true;
    }
    // Moves what is shown to `target` (`on`: what it holds, none when
    // free): at once, or by at most `rate` rad/s from a change of what is
    // held until it gets there.
    void Show(const float (*target)[kJoints], const float* target_opposition, float dt, const void* on,
        float rate=12.f)
    {
        // Interpolation between two collision-free joint poses is not
        // necessarily collision-free. Held corrections are synchronous.
        if (on) easing=false;
        else if (showing && on!=shown_on) easing=true;
        shown_on=on;
        const float most=easing ? std::max(0.f,dt)*rate : 1e9f;
        bool there=true;
        const auto toward=[&](float& value, float goal)
        {
            const float delta=goal-value;
            if (std::abs(delta)<=most) value=goal;
            else { value+=delta>0.f ? most : -most; there=false; }
        };
        for (int d=0;d<kDigits;++d)
        {
            for (int j=0;j<kJoints;++j) toward(shown[d][j],target[d][j]);
            toward(shown_opposition[d],target_opposition[d]);
        }
        showing=true;
        easing=easing && !there;
    }
};
}
