// SkeletonX.h: interface for the CSkeletonX class.
//
//////////////////////////////////////////////////////////////////////

#ifndef		FSkinnedH
#define		FSkinnedH
#pragma		once

#include	"FVisual.h"
#include	"FProgressive.h"
#ifdef _EDITOR
#	include	"SkeletonX.h"
#else
#	include	"SkeletonX.h"
#endif
struct SEnumVerticesCallback;

class CSkeletonX_ext : public CSkeletonX // shared code for SkeletonX derivates
{
protected:
	virtual void _Load_hw(Fvisual& V, void* data);
	virtual void _CollectBoneFaces(Fvisual* V, u32 iBase, u32 iCount);
	void _EnumBoneVertices(SEnumVerticesCallback& C, Fvisual* V, u16 bone_id, u32 iBase, u32 iCount) const;
	virtual void _FillVerticesHW1W(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                               Fvisual* V, u16* indices, CBoneData::FacesVec& faces);
	virtual void _FillVerticesHW2W(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                               Fvisual* V, u16* indices, CBoneData::FacesVec& faces);
	virtual void _FillVerticesHW3W(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                               Fvisual* V, u16* indices, CBoneData::FacesVec& faces);
	virtual void _FillVerticesHW4W(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                               Fvisual* V, u16* indices, CBoneData::FacesVec& faces);
	virtual void _FillVertices(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                           Fvisual* V, u16 bone_id, u32 iBase, u32 iCount);

	virtual BOOL _PickBoneHW1W(IKinematics::pick_result& r, float range, const Fvector& S, const Fvector& D, Fvisual* V,
	                           u16* indices, CBoneData::FacesVec& faces);
	virtual BOOL _PickBoneHW2W(IKinematics::pick_result& r, float range, const Fvector& S, const Fvector& D, Fvisual* V,
	                           u16* indices, CBoneData::FacesVec& faces);
	virtual BOOL _PickBoneHW3W(IKinematics::pick_result& r, float range, const Fvector& S, const Fvector& D, Fvisual* V,
	                           u16* indices, CBoneData::FacesVec& faces);
	virtual BOOL _PickBoneHW4W(IKinematics::pick_result& r, float range, const Fvector& S, const Fvector& D, Fvisual* V,
	                           u16* indices, CBoneData::FacesVec& faces);

	virtual BOOL _PickBone(IKinematics::pick_result& r, float range, const Fvector& S, const Fvector& D, Fvisual* V,
	                       u16 bone_id, u32 iBase, u32 iCount);

	// VR: pieces of this mesh drawn turned from where the model has them
	// (vr_move_mesh_part). Only an instance with one gets a vertex buffer
	// of its own; every other shares its model's.
	struct VrMeshPart
	{
		const Fvector* points = nullptr;
		u32 count = 0;
		Fvector first = {0.f, 0.f, 0.f};
		Fmatrix move;
		xr_vector<u32> vertices;
	};
	xr_vector<VrMeshPart> m_vr_parts;
	// dirty: the buffer is not as the parts are; all: not only within them.
	bool m_vr_dirty = false, m_vr_all = false, m_vr_own_vertices = false;
	void _VrUploadParts(Fvisual& V);

public:
	// The vertices moved: those of `bone` at one of `points`, which are
	// sorted by x, y, z and stay the caller's.
	u32 VrMovePart(u32 part, const Fvector* points, u32 count, const Fmatrix& move);
	void VrResetParts();
};

class CSkeletonX_ST : public Fvisual, public CSkeletonX_ext
{
private:
	typedef Fvisual inherited1;
	typedef CSkeletonX_ext inherited2;
public:
	CSkeletonX_ST()
	{
	}

	virtual ~CSkeletonX_ST()
	{
	}

	virtual void Render(float LOD);
	virtual void Load(const char* N, IReader* data, u32 dwFlags);
	virtual void Copy(dxRender_Visual* pFrom);
	virtual void Release();
	virtual void AfterLoad(CKinematics* parent, u16 child_idx);
	virtual void EnumBoneVertices(SEnumVerticesCallback& C, u16 bone_id);
	virtual BOOL PickBone(IKinematics::pick_result& r, float dist, const Fvector& start, const Fvector& dir,
	                      u16 bone_id);
	virtual void FillVertices(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                          u16 bone_id);
private:
	CSkeletonX_ST(const CSkeletonX_ST& other);
	void operator=(const CSkeletonX_ST& other);
};

class CSkeletonX_PM : public FProgressive, public CSkeletonX_ext
{
private:
	typedef FProgressive inherited1;
	typedef CSkeletonX_ext inherited2;
public:
	CSkeletonX_PM()
	{
	}

	virtual ~CSkeletonX_PM()
	{
	}

	virtual void Render(float LOD);
	virtual void Load(const char* N, IReader* data, u32 dwFlags);
	virtual void Copy(dxRender_Visual* pFrom);
	virtual void Release();
	virtual void AfterLoad(CKinematics* parent, u16 child_idx);
	virtual void EnumBoneVertices(SEnumVerticesCallback& C, u16 bone_id);
	virtual BOOL PickBone(IKinematics::pick_result& r, float dist, const Fvector& start, const Fvector& dir,
	                      u16 bone_id);
	virtual void FillVertices(const Fmatrix& view, CSkeletonWallmark& wm, const Fvector& normal, float size,
	                          u16 bone_id);
private:
	CSkeletonX_PM(const CSkeletonX_PM& other);
	void operator=(const CSkeletonX_PM& other);
};

#endif // FSkinnedH
