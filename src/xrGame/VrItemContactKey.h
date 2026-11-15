#pragma once
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <tuple>
#include "VrContactField.h"

namespace vr
{
// Content only: neither a physics allocation nor world motion identifies
// immutable geometry. The bone-data address identifies shared model data.
struct ItemContactKey
{
    std::string visual;
    const void* bones=nullptr;
    uint16_t count=0;
    uint64_t shape=0;
    bool operator<(const ItemContactKey& b) const
    {
        if (visual!=b.visual) return visual<b.visual;
        if (bones!=b.bones) return std::less<const void*>()(bones,b.bones);
        return std::tie(count,shape)<std::tie(b.count,b.shape);
    }
};
struct ContactFingerprint
{
    uint64_t value=1469598103934665603ull;
    void Number(uint64_t n)
    {
        for (int i=0;i<8;++i) { value=(value^(n&255))*1099511628211ull; n>>=8; }
    }
    void Scalar(float f)
    {
        // Treat signed zero alike; no padding or native handles enter keys.
        if (f==0.f) f=0.f;
        uint32_t bits; std::memcpy(&bits,&f,sizeof(bits)); Number(bits);
    }
    void Vector(const V3& v) { Scalar(v.x); Scalar(v.y); Scalar(v.z); }
    void Transform(const Frame& f) { Vector(f.i); Vector(f.j); Vector(f.k); Vector(f.c); }
};
}
