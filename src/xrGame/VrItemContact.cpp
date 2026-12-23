// Transient contact geometry and palm placement for carried items and pouch props.
#include "stdafx.h"
#include "VrWeaponInteractionInternal.h"
#include "VrItemContactKey.h"
#include "VrBodySlots.h"
#include "Actor.h"
#include "inventory.h"
#include "PhysicsShellHolder.h"
#include "Level.h"
#include "../xrEngine/bone.h"
#include "../Include/xrRender/RenderVisual.h"
#include "../xrPhysics/PhysicsShell.h"
#include "../xrEngine/IPhysicsShell.h"
#include "../xrEngine/IPhysicsGeometry.h"
#include "../xrEngine/Vr/vr_gameplay.h"
#include <atomic>
#include <map>
#include <thread>

using namespace vrwi;

namespace vrwi
{
extern std::atomic<unsigned> g_contact_versions;
}
namespace
{
struct VrItemContact
{
    struct Part
    {
        u16 bone=BI_NONE, element=BI_NONE;
        Fmatrix from_bind=Fidentity;
        vr::TriMesh mesh;
    };
    std::vector<Part> parts;
    unsigned version=0;
    vr::V3 centre, extent;
    std::vector<uint8_t> visible;
};
struct VrItemJob
{
    std::atomic<bool> ready{false};
    std::shared_ptr<const VrItemContact> result;
    u32 used=0;     // when a hand last asked for it (game thread)
};
void AddBoxTriangles(std::vector<vr::Tri>& tris, const Fmatrix& form, const Fvector& half)
{
    Fvector p[8];
    for (int n=0;n<8;++n)
        form.transform_tiny(p[n],Fvector().set(n&1 ? half.x : -half.x,n&2 ? half.y : -half.y,n&4 ? half.z : -half.z));
    AddBoxFaces(tris,p);
}
// Tessellate fallback physics primitives when preparing contact geometry.
// Curved primitives are conservatively tessellated only at geometry build.
void AddShape(std::vector<vr::Tri>& out, const SBoneShape& shape, const Fmatrix& bind)
{
    if (shape.flags.test(SBoneShape::sfNoPhysics)) return;
    if (shape.type==SBoneShape::stBox)
    {
        Fmatrix local; shape.box.xform_get(local);
        AddBoxTriangles(out,Fmatrix().mul_43(bind,local),shape.box.m_halfsize);
        return;
    }
    constexpr int sides=24, rings=12;
    constexpr float pi=3.14159265359f;
    if (shape.type!=SBoneShape::stSphere && shape.type!=SBoneShape::stCylinder) return;
    const bool sphere=shape.type==SBoneShape::stSphere;
    const vr::V3 centre=V(sphere ? shape.sphere.P : shape.cylinder.m_center);
    const vr::V3 axis=sphere ? vr::V3(0,1,0) : vr::Normalized(V(shape.cylinder.m_direction));
    const vr::V3 seed=std::abs(axis.x)<0.8f ? vr::V3(1,0,0) : vr::V3(0,0,1);
    const vr::V3 x=vr::Normalized(vr::Cross(axis,seed)), z=vr::Cross(axis,x);
    const float radius=(sphere ? shape.sphere.R : shape.cylinder.m_radius)/std::cos(pi/sides);
    const float half=sphere ? 0.f : shape.cylinder.m_height*0.5f;
    const vr::Frame frame=ToFrame(bind);
    const auto point=[&](int ring,int side)
    {
        side%=sides;
        const float angle=2*pi*float(side)/sides;
        const float latitude=-pi*0.5f+pi*float(ring)/rings;
        const float r=sphere ? radius*std::cos(latitude)/std::cos(pi/(2*rings)) : radius;
        const float y=sphere ? radius*std::sin(latitude)/std::cos(pi/(2*rings)) : (ring ? half : -half);
        if (sphere && (ring==0 || ring==rings)) return frame.Apply(centre+axis*y);
        return frame.Apply(centre+axis*y+(x*std::cos(angle)+z*std::sin(angle))*r);
    };
    const int count=sphere ? rings : 1;
    for (int ring=0;ring<count;++ring) for (int side=0;side<sides;++side)
    {
        const auto a=point(ring,side), b=point(ring,side+1), c=point(ring+1,side), d=point(ring+1,side+1);
        out.push_back({a,b,d}); out.push_back({a,d,c});
        if (!sphere)
        {
            out.push_back({frame.Apply(centre-axis*half),b,a});
            out.push_back({frame.Apply(centre+axis*half),c,d});
        }
    }
}
// Fingerprint the active shape values, excluding padding, poses and object
// world motion. In-place shape edits invalidate just like visual changes.
uint64_t ShapeVersion(IKinematics* model,CPhysicsShell* shell)
{
    vr::ContactFingerprint hash;
    const auto shape_key=[&](const SBoneShape& shape)
    {
        hash.Number(shape.type); hash.Number(shape.flags.get());
        if (shape.type==SBoneShape::stBox)
        {
            Fmatrix local; shape.box.xform_get(local);
            hash.Transform(ToFrame(local)); hash.Vector(V(shape.box.m_halfsize));
        }
        else if (shape.type==SBoneShape::stSphere) { hash.Vector(V(shape.sphere.P)); hash.Scalar(shape.sphere.R); }
        else if (shape.type==SBoneShape::stCylinder)
        {
            hash.Vector(V(shape.cylinder.m_center)); hash.Vector(V(shape.cylinder.m_direction));
            hash.Scalar(shape.cylinder.m_height); hash.Scalar(shape.cylinder.m_radius);
        }
    };
    hash.Number(shell && shell->isActive());
    if (model) for (u16 b=0;b<model->LL_BoneCount();++b)
    {
        hash.Number(model->LL_GetBoneVisible(b)!=FALSE);
        shape_key(model->GetBoneData(b).get_shape());
    }
    hash.Number(shell ? shell->get_ElementsNumber() : 0);
    if (shell) for (u16 e=0;e<shell->get_ElementsNumber();++e)
    {
        const CPhysicsElement* element=shell->get_ElementByStoreOrder(e);
        hash.Vector(V(element->m_fScale));
        const u16 count=element->numberOfGeoms(); hash.Number(count);
        hash.Number(element->m_SelfID);
        for (u16 g=0;g<count;++g)
        {
            const IPhysicsGeometry* geometry=element->geometry(g);
            Fmatrix form,local; SBoneShape actual;
            if (geometry->get_ContactShape(actual,form,&local))
            {
                hash.Number(1); hash.Transform(ToFrame(local)); shape_key(actual);
            }
            else
            {
                // Unsupported primitives use a box relative to their element,
                // exactly as the geometry collection fallback below does.
                Fmatrix element_pose,inverse;
                element->GetGlobalTransformDynamic(&element_pose); inverse.invert(element_pose);
                Fvector size; geometry->get_Box(form,size);
                hash.Number(0); hash.Transform(ToFrame(Fmatrix().mul_43(inverse,form))); hash.Vector(V(size));
            }
        }
    }
    return hash.value;
}
// Snapshot the model/physics data on the game thread, then publish only
// immutable geometry from the worker. Cache lookup stays in ItemContact.
void StartContactBuild(IRenderVisual* visual, IKinematics* model, CPhysicsShell* shell,
    const vr::ItemContactKey& key, const std::shared_ptr<VrItemJob>& job)
{
    const u16 bones=key.count;
    const u16 elements=shell ? shell->get_ElementsNumber() : 0;
    struct Group { u16 bone; Fmatrix from_bind; std::vector<vr::Tri> tris; u16 element=BI_NONE; };
    std::vector<Group> groups;
    std::vector<uint8_t> visible;
    bool hidden_render_geometry=false;
    // The visible surface first: the triangles the item is drawn
    // with, per bone, placed by that bone's pose. Physics proxies
    // are coarse (the stock vodka bottle's is one 32.9 mm cylinder
    // round a 15.5 mm neck): fingers stopped on them close short of
    // the glass and the palm is laid against air.
    if (model)
    {
        xr_vector<Fmatrix> bind; model->LL_GetBindTransform(bind);
        visible.resize(bones);
        for (u16 b=0;b<bones && b<bind.size();++b)
        {
            visible[b]=model->LL_GetBoneVisible(b)!=FALSE;
            if (!visible[b])
            {
                struct HasVertices : SEnumVerticesCallback
                {
                    bool any=false;
                    void operator()(const Fvector&) override { any=true; }
                } vertices;
                model->EnumBoneVertices(vertices,b);
                hidden_render_geometry|=vertices.any;
                continue;
            }
            Group group{b,Fmatrix().invert(bind[b]),{}};
            TriangleCollector collector(group.tris); model->EnumBoneVertices(collector,b);
            if (!group.tris.empty()) groups.push_back(std::move(group));
        }
        // More bones with faces than a scene holds: the largest keep
        // their own parts, the rest ride the root (their faces are in
        // the model's bind space, so they are placed as bound).
        if (groups.size()>size_t(vr::HandScene::kMax))
        {
            std::sort(groups.begin(),groups.end(),[](const Group& a, const Group& b) { return a.tris.size()>b.tris.size(); });
            const u16 root=model->LL_GetBoneRoot();
            Group rest{root,root<bind.size() ? Fmatrix().invert(bind[root]) : Fidentity,{}};
            for (size_t n=vr::HandScene::kMax-1;n<groups.size();++n)
                rest.tris.insert(rest.tris.end(),groups[n].tris.begin(),groups[n].tris.end());
            groups.resize(vr::HandScene::kMax-1);
            groups.push_back(std::move(rest));
        }
    }
    if (groups.empty() && !hidden_render_geometry && shell && shell->isActive()) for (u16 e=0;e<elements;++e)
    {
        const IPhysicsElement& element=shell->Element(e);
        Fmatrix physics_pose,inverse;
        shell->get_ElementByStoreOrder(e)->GetGlobalTransformDynamic(&physics_pose);
        inverse.invert(physics_pose);
        for (u16 g=0;g<element.numberOfGeoms();++g)
        {
            // A compound element is a union of solids. Keep each
            // primitive's closed volume separate: mesh-wide parity
            // would cancel points inside overlapping primitives.
            Group group{BI_NONE,Fidentity,{}}; group.element=e;
            SBoneShape actual; Fmatrix form;
            if (element.geometry(g)->get_ContactShape(actual,form))
                AddShape(group.tris,actual,Fmatrix().mul_43(inverse,form));
            else
            {
                Fvector size; element.geometry(g)->get_Box(form,size);
                AddBoxTriangles(group.tris,Fmatrix().mul_43(inverse,form),Fvector().mul(size,0.5f));
            }
            if (!group.tris.empty()) groups.push_back(std::move(group));
        }
    }
    // No faces of its own (a static visual): its physics shapes above,
    // else the shapes its bones are authored with.
    if (groups.empty() && !hidden_render_geometry && model)
    {
        xr_vector<Fmatrix> bind; model->LL_GetBindTransform(bind);
        for (u16 b=0;b<bones && b<bind.size();++b)
        {
            if (!visible[b]) continue;
            Group group{b,Fmatrix().invert(bind[b]),{}};
            AddShape(group.tris,model->GetBoneData(b).get_shape(),bind[b]);
            if (!group.tris.empty()) groups.push_back(std::move(group));
        }
    }
    if (groups.size()>size_t(vr::HandScene::kMax))
    {
        Msg("! [VR pickup] %s: %u contact parts exceed budget; using the model bounds",key.visual.c_str(),unsigned(groups.size()));
        groups.clear();
    }
    if (groups.empty() && !hidden_render_geometry && visual->getVisData().box.is_valid())
    {
        const Fbox& box=visual->getVisData().box;
        Fmatrix form=Fidentity; box.getcenter(form.c); Fvector half; box.getradius(half);
        Group bounds{BI_NONE,Fidentity,{}}; AddBoxTriangles(bounds.tris,form,half);
        groups.push_back(std::move(bounds));
    }
    vr::V3 model_lo(1e10f,1e10f,1e10f),model_hi=-model_lo;
    for (const Group& group:groups)
    {
        Fmatrix form=Fidentity;
        if (group.element!=BI_NONE)
            form.mul_43(Fmatrix().invert(shell->XFORM()),shell->Element(group.element).XFORM());
        for (const vr::Tri& triangle:group.tris) for (const vr::V3& p:{triangle.a,triangle.b,triangle.c})
        {
            Fvector at; form.transform_tiny(at,F(p));
            model_lo=vr::Min(model_lo,V(at)); model_hi=vr::Max(model_hi,V(at));
        }
    }
    if (groups.empty()) model_lo=model_hi=vr::V3(0,0,0);
    const unsigned version=++vrwi::g_contact_versions;
    vrwi::ContactJobs().Start([job,groups=std::move(groups),visible=std::move(visible),version,model_lo,model_hi,label=key.visual]() mutable
    {
        auto contact=std::make_shared<VrItemContact>(); contact->version=version;
        contact->visible=std::move(visible);
        for (Group& group:groups)
        {
            contact->parts.emplace_back(); auto& part=contact->parts.back();
            part.bone=group.bone; part.element=group.element; part.from_bind=group.from_bind; part.mesh.Build(group.tris);
        }
        contact->centre=(model_lo+model_hi)*0.5f; contact->extent=model_hi-model_lo;
        if (vr::ContactDebug()>0)
        {
            size_t bytes=0, faces=0;
            for (const auto& part:contact->parts) { bytes+=part.mesh.Bytes(); faces+=part.mesh.Count(); }
            Msg("* [VR pickup] %s: hand surface, %u part(s), %u triangles, %u KB",label.c_str(),
                unsigned(contact->parts.size()),unsigned(faces),unsigned(bytes/1024));
        }
        job->result=contact; job->ready.store(true,std::memory_order_release);
    });
}

std::shared_ptr<const VrItemContact> ItemContact(CPhysicsShellHolder& object)
{
    static std::map<vr::ItemContactKey,std::shared_ptr<VrItemJob>> jobs;
    // Fast, allocation-free lookup for the two actively held instances.
    struct Lookup
    {
        const CObject* object=nullptr; const IRenderVisual* visual=nullptr;
        const void* bones=nullptr; const CPhysicsShell* shell=nullptr;
        uint64_t shape=0; u16 elements=0;
        // When its shape was last read, with what was drawn and simulated
        // then: the same again in that frame is the same shape.
        u32 frame=0; u64 shown=0; bool active=false;
        std::shared_ptr<VrItemJob> job;
    };
    static Lookup recent[2]; static unsigned next=0;
    // Models no hand has asked for in two minutes are dropped (a scene still
    // holding one keeps it alive until it is done); one taken again is
    // rebuilt in the background in milliseconds.
    static u32 next_sweep=0;
    if (Device.dwTimeGlobal>=next_sweep)
    {
        next_sweep=Device.dwTimeGlobal+10000;
        for (auto it=jobs.begin();it!=jobs.end();)
        {
            const bool idle=it->second->ready.load(std::memory_order_acquire) &&
                Device.dwTimeGlobal-it->second->used>120000;
            if (idle)
                for (Lookup& cached:recent) if (cached.job==it->second) cached=Lookup();
            it=idle ? jobs.erase(it) : std::next(it);
        }
    }
    IRenderVisual* visual=object.Visual();
    if (!visual) return nullptr;
    IKinematics* model=visual->dcast_PKinematics();
    const u16 bones=model ? model->LL_BoneCount() : 0;
    const void* bone_data=bones ? &model->LL_GetData(0) : nullptr;
    CPhysicsShell* shell=object.PPhysicsShell();
    const u16 elements=shell ? shell->get_ElementsNumber() : 0;
    const u64 shown=model ? model->LL_GetBonesVisible() : 0;
    const bool active=shell && shell->isActive();
    std::shared_ptr<VrItemJob> job;
    const auto same=[&](const Lookup& cached)
    {
        return cached.job && cached.object==&object && cached.visual==visual && cached.bones==bone_data &&
            cached.shell==shell && cached.elements==elements;
    };
    for (const Lookup& cached:recent)
        if (same(cached) && cached.frame==Device.dwFrame && cached.shown==shown && cached.active==active)
        { job=cached.job; break; }
    const uint64_t shape=job ? 0 : ShapeVersion(model,shell);
    if (!job)
        for (Lookup& cached:recent)
            if (same(cached) && cached.shape==shape)
            {
                cached.frame=Device.dwFrame; cached.shown=shown; cached.active=active;
                job=cached.job;
                break;
            }
    if (!job)
    {
        const vr::ItemContactKey key{object.cNameVisual().c_str(),bone_data,bones,shape};
        auto& entry=jobs[key];
        if (entry) job=entry;
        else
        {
            entry=job=std::make_shared<VrItemJob>();
            StartContactBuild(visual,model,shell,key,job);
        }
        recent[next++%2]={&object,visual,bone_data,shell,shape,elements,Device.dwFrame,shown,active,job};
    }
    job->used=Device.dwTimeGlobal;
    return job->ready.load(std::memory_order_acquire) ? job->result : nullptr;
}
void PlaceItem(CPhysicsShellHolder& object, const std::shared_ptr<const VrItemContact>& contact, vr::HandScene& scene)
{
    scene.Clear(); scene.owner=contact; scene.strategy=vr::ItemGrip(contact->extent);
    IKinematics* model=object.Visual() ? object.Visual()->dcast_PKinematics() : nullptr;
    // Evaluate current pose callbacks before validating the visibility snapshot.
    if (model) model->CalculateBones(FALSE);
    if (model)
    {
        if (contact->visible.size()!=model->LL_BoneCount()) return;
        for (u16 b=0;b<model->LL_BoneCount();++b)
            if (bool(contact->visible[b])!=(model->LL_GetBoneVisible(b)!=FALSE)) return;
    }
    // Bones as they are this frame: computed only if not already (physics
    // keeps a rigid item's current); never a forced recalculation.
    for (const auto& part:contact->parts)
    {
        Fmatrix pose=Fidentity;
        if (part.element!=BI_NONE && object.PPhysicsShell() && part.element<object.PPhysicsShell()->get_ElementsNumber())
        {
            // Match CPHElement::BonesCallback's model-relative transform.
            // VrSnapHeldItems may have already moved object.XFORM while the
            // shell/element render transforms still describe the old root.
            const CPhysicsShell& shell=*object.PPhysicsShell();
            pose.mul_43(Fmatrix().invert(shell.XFORM()),shell.Element(part.element).XFORM());
        }
        else if (part.bone!=BI_NONE && model && part.bone<model->LL_BoneCount())
            pose.mul_43(model->LL_GetTransform(part.bone),part.from_bind);
        scene.Add(&part.mesh,ToFrame(pose));
    }
}
CPhysicsShellHolder* CarriedItem(CActor& actor, int side)
{
    const u16 id=actor.m_vr_pickup.grabbed_id[side];
    return id==u16(-1) ? nullptr : smart_cast<CPhysicsShellHolder*>(Level().Objects.net_Find(id));
}
// Lays a taken item into the palm  The item is first slid across the palm so its nearest surface (or, pulled in by the pointer, its
// middle) lies on the palm's normal through the seat of a power grip, at the base of the fingers (fingers curling from the knuckles wrap an object
// there; one seated mid-palm sits loose in the fist). Then it is laid onto the palm over the hand's own footprint (its knuckles, finger bases and
// palm, from its skeleton): its nearest point under the hand ends at the palm's skin. A grab always seats the item on the palm's side.
bool Placement(CActor& actor,int side,CPhysicsShellHolder& object,const Fmatrix& target,
    const std::shared_ptr<const VrItemContact>& contact, Fvector& shift, bool centre=false)
{
    vr::HandScene scene; PlaceItem(object,contact,scene);
    if (!scene.count) return false;
    Fvector palm,normal,thumb{},index{},radial,seat;
    VrPalmFrame(side,Fidentity,palm,normal);
    seat=palm;
    radial.set(0,0,0);
    vr::HandFootprint footprint;
    const bool measured=actor.m_legs_controller.vr_grip_points(side,Fidentity,palm,normal,thumb,index,&radial,&seat,&footprint);
    // Into the item's space: the hand's points move, not the item.
    Fmatrix to_item; to_item.invert(target);
    Fvector n,s; to_item.transform_dir(n,normal); to_item.transform_tiny(s,seat);
    to_item.transform_tiny(thumb); to_item.transform_tiny(index);
    for (int f=0;f<footprint.count;++f)
    {
        Fvector at; to_item.transform_tiny(at,F(footprint.point[f]));
        footprint.point[f]=V(at);
    }
    // Rays start behind the whole item (it may lie behind the hand, under
    // its back) and may move it through the hand by as much.
    const float size=vr::Length(contact->extent);
    const float behind=std::min(0.3f,std::max(0.06f,size+0.03f));
    const float reach=std::min(0.25f,std::max(vr::PlacementDefaults().max_shift,size+0.05f));
    const float skin=VR_PALM_RADIUS+vr::PlacementDefaults().palm_gap;
    // Across the palm first, onto the seat's normal line.
    const vr::V3 seat_point=V(s), palm_normal=vr::Normalized(V(n));
    vr::V3 aim=contact->centre;
    if (!centre)
    {
        vr::TriMesh::Hit hit;
        if (scene.Closest(seat_point,0.5f,hit)) aim=hit.on;
    }
    const vr::V3 off=aim-seat_point;
    const vr::V3 lateral=off-palm_normal*vr::Dot(off,palm_normal);
    for (int f=0;f<footprint.count;++f) footprint.point[f]=footprint.point[f]+lateral;
    thumb.add(F(lateral)); index.add(F(lateral));
    // Then onto the palm: pinched between thumb and index pads for a small
    // item, else laid on the hand's footprint.
    vr::V3 correction;
    bool placed=false;
    if (measured && (scene.strategy==vr::GripStrategy::Pinch || scene.strategy==vr::GripStrategy::Precision))
        placed=vr::PinchPlacement(scene,contact->centre,V(thumb),V(index),correction);
    if (!placed && measured && footprint.count)
        placed=vr::HandFootprintPlacement(scene,footprint,palm_normal,correction,skin,reach,behind);
    if (!placed) placed=vr::PalmPlacement(scene,seat_point+lateral,palm_normal,correction,skin,reach,behind);
    if (placed) correction=correction-lateral;
    else { correction=-lateral; placed=vr::Length(lateral)>1e-4f; }
    if (vr::ContactDebug()>0)
        Msg("* [VR pickup] hand %d: %s into the palm (%s), across %.0f mm, total %.0f mm",side,object.cName().c_str(),
            centre ? "centred" : "where the hand was on it",vr::Length(lateral)*1000.f,vr::Length(correction)*1000.f);
    if (placed) target.transform_dir(shift,F(correction));
    return placed;
}
}

void vrwi::PlaceCarriedItem(CActor& actor, int side, CPhysicsShellHolder& object)
{
    auto& state=actor.m_vr_pickup;
    const auto contact=ItemContact(object);
    if (!contact) return;
    struct PlacementKey { const CActor* actor=nullptr; const CObject* item=nullptr; unsigned version=0; };
    static PlacementKey placed_keys[2];
    auto& key=placed_keys[side];
    if (state.grab_placed[side] && key.actor==&actor && key.item==&object && key.version==contact->version) return;
    if (state.grab_placed[side]) state.grab_target[side]=state.grab_offset[side];
    key={&actor,&object,contact->version};
    Fvector shift{};
    const bool placed=Placement(actor,side,object,state.grab_target[side],contact,shift,state.grab_pointed[side]);
    state.grab_placed[side]=true;
    state.grab_from[side]=state.grab_offset[side].c;
    if (placed) state.grab_target[side].c.add(shift);
    state.grab_settle_start[side]=Device.dwTimeGlobal;
}

// Pouch props use the same geometry and placement as loose world objects.
// This cache contains presentation only; native inventory/throw ownership
// stays in VrBodySlots. Both eyes and the finger solver read one offset.
bool VrHeldItemContactPose(CActor& actor,int side,CPhysicsShellHolder& item,Fmatrix& world)
{
    Fmatrix hand;
    if (!vr::HandTransform(side,false,hand)) return false;
    const auto contact=ItemContact(item);
    if (!contact) return false;
    struct Hold
    {
        const CActor* actor=nullptr; const CObject* item=nullptr;
        unsigned version=0; u32 started=0,last_frame=0;
        Fmatrix offset=Fidentity; Fvector from{},target{};
    };
    static Hold held[2]; auto& hold=held[side];
    if (hold.actor!=&actor || hold.item!=&item || hold.version!=contact->version || Device.dwFrame-hold.last_frame>1)
    {
        hold=Hold(); hold.actor=&actor; hold.item=&item; hold.version=contact->version;
        hold.started=Device.dwTimeGlobal;
        // Start near the pad region, with the existing item orientation.
        Fvector palm,normal,thumb,index;
        VrPalmFrame(side,Fidentity,palm,normal);
        actor.m_legs_controller.vr_grip_points(side,Fidentity,palm,normal,thumb,index);
        Fvector centre=F(contact->centre);
        hold.offset.c.sub(palm,centre); hold.from=hold.offset.c;
        Fvector shift{};
        if (Placement(actor,side,item,hold.offset,contact,shift)) hold.offset.c.add(shift);
        hold.target=hold.offset.c;
    }
    hold.last_frame=Device.dwFrame;
    const float t=clampr(float(Device.dwTimeGlobal-hold.started)/(vr::PlacementDefaults().settle_seconds*1000.f),0.f,1.f);
    hold.offset.c.lerp(hold.from,hold.target,vr::SmoothStep(t));
    world.mul_43(hand,hold.offset);
    return true;
}

bool VrCarriedItemScene(CActor& actor, int side, const Fmatrix& hand, vr::HandScene& scene, Fmatrix& item_world,
    const void*& object, unsigned& version)
{
    scene.Clear();
    CPhysicsShellHolder* item=CarriedItem(actor,side);
    const bool loose=item!=nullptr;
    if (!item && VrHands(actor).Holds(vr::SideFromIndex(side),vr::Holding::Bolt))
        item=smart_cast<CPhysicsShellHolder*>(actor.inventory().ItemFromSlot(BOLT_SLOT));
    if (!item || !item->Visual()) return false;
    const auto contact=ItemContact(*item);
    if (!contact) return false;
    if (loose) item_world=item->XFORM(); // includes the physical-hand wall correction
    else if (!VrHeldItemContactPose(actor,side,*item,item_world)) return false;
    PlaceItem(*item,contact,scene);
    object=item; version=contact->version;
    return scene.count>0;
}
