#pragma once
#include "VrMagazineContact.h"

namespace vr
{
inline bool SecondaryItemHand(uint32_t time, uint32_t other_time, int side)
{
    return time>other_time || (time==other_time && side==0);
}

// Mean orientation along the shortest rotation, equivalent to slerp at
// one half. Frames expose transformed local axes i,j,k, as Fmatrix does.
inline Frame MeanItemRotation(const Frame& a, const Frame& b)
{
    const auto quaternion=[](const Frame& f, float* q)
    {
        const float m[3][3]={{f.i.x,f.j.x,f.k.x},{f.i.y,f.j.y,f.k.y},{f.i.z,f.j.z,f.k.z}};
        const float trace=m[0][0]+m[1][1]+m[2][2];
        if (trace>0.f)
        {
            const float s=std::sqrt(trace+1.f)*2.f;
            q[3]=s*0.25f; q[0]=(m[2][1]-m[1][2])/s;
            q[1]=(m[0][2]-m[2][0])/s; q[2]=(m[1][0]-m[0][1])/s;
        }
        else
        {
            int i=m[1][1]>m[0][0] ? 1 : 0;
            if (m[2][2]>m[i][i]) i=2;
            const int j=(i+1)%3,k=(i+2)%3;
            const float s=std::sqrt(std::max(0.f,1.f+m[i][i]-m[j][j]-m[k][k]))*2.f;
            q[i]=s*0.25f; q[j]=(m[j][i]+m[i][j])/s;
            q[k]=(m[k][i]+m[i][k])/s; q[3]=(m[k][j]-m[j][k])/s;
        }
    };
    float qa[4],qb[4]; quaternion(a,qa); quaternion(b,qb);
    float dot=0.f; for (int i=0;i<4;++i) dot+=qa[i]*qb[i];
    float length=0.f;
    for (int i=0;i<4;++i) { qa[i]+=dot<0.f ? -qb[i] : qb[i]; length+=qa[i]*qa[i]; }
    for (float& q:qa) q/=std::sqrt(length);
    const V3 v(qa[0],qa[1],qa[2]);
    const auto turn=[&](const V3& p) { return p+Cross(v,Cross(v,p)+p*qa[3])*2.f; };
    Frame result; result.i=turn(result.i); result.j=turn(result.j); result.k=turn(result.k);
    return result;
}

// One authoritative pose for both the physics update and the final snap.
// Offsets map the item into each controller's grip frame.
inline Frame HeldItemPose(const Frame& hand, const Frame& offset,
    const Frame* other_hand=nullptr, const Frame* other_offset=nullptr)
{
    Frame result=offset.Then(hand);
    if (!other_hand || !other_offset) return result;
    result=MeanItemRotation(result,other_offset->Then(*other_hand));
    const V3 a=offset.Inverse().c,b=other_offset->Inverse().c;
    const V3 item_line=result.Rotate(b-a), world_line=other_hand->c-hand.c;
    if (Length(item_line)>0.02f && Length(world_line)>0.02f)
    {
        const V3 from=Normalized(item_line),to=Normalized(world_line);
        V3 axis=Cross(from,to);
        const float sine=Length(axis),cosine=Dot(from,to);
        if (sine>1e-6f || cosine<0.f)
        {
            axis=sine>1e-6f ? axis*(1.f/sine) :
                Normalized(Cross(from,std::abs(from.x)<0.8f ? V3(1,0,0) : V3(0,1,0)));
            const float angle=std::atan2(sine,cosine);
            result.i=RotateVector(result.i,axis,angle);
            result.j=RotateVector(result.j,axis,angle);
            result.k=RotateVector(result.k,axis,angle);
        }
    }
    result.c=(hand.c+other_hand->c)*0.5f-result.Rotate((a+b)*0.5f);
    return result;
}
}
