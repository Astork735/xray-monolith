#pragma once
// VR: turns a small part of a skinned model that has no bone of its own (an
// AR-15's bolt catch, a fire selector) by moving its vertices on this one
// instance. Drawing only: bone vertices are still enumerated as modelled.
class IRenderVisual;

// part: which of the instance's parts (0 to 7). points: the part's corners in
// the model's bind space, sorted by x, y, z; they stay the caller's and must
// not change while the part is used; every vertex at one of them moves,
// whatever bones it follows. move: where they go, in the same space.
// Costs a comparison while the pose stays the same. Returns how many vertices
// it moves.
extern u32 vr_move_mesh_part(IRenderVisual* visual, u32 part, const Fvector* points, u32 count, const Fmatrix& move);
// Every part back where the model has it.
extern void vr_reset_mesh_parts(IRenderVisual* visual);
