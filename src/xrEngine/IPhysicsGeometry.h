#ifndef __IPHYSICS_GEOMETRY_H__
#define __IPHYSICS_GEOMETRY_H__
struct SBoneShape;

class IPhysicsGeometry
{
public:
	virtual void get_Box(Fmatrix& form, Fvector& sz) const = 0;
	virtual bool collide_fluids() const = 0;
    // Read-only primitive snapshot for kinematic interaction. The shape is
    // centred at the origin; form places it in world space. No ODE handles
    // escape to worker threads. Optional local is the primitive's stable
    // body-local pose for cache keys. Unsupported geometries return false.
    virtual bool get_ContactShape(SBoneShape& shape, Fmatrix& form, Fmatrix* local=nullptr) const { return false; }
};

#endif
