#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

namespace vr
{
// Actor-owned, transient callback lifetimes. Resolve before touching a shell:
// IDs may be reused and old objects/shells may already have been destroyed.
template<class Object, class Shell> class HeldCollisionRegistry
{
public:
    struct Record
    {
        uint16_t id=uint16_t(-1);
        const Object* object=nullptr;
        Shell* shell=nullptr;
        uint32_t released_at=0;
        bool released=false;
        bool Same(const Record& other) const { return object==other.object && shell==other.shell; }
    };
    template<class Resolve, class Install, class Remove>
    void Update(uint32_t now, const uint16_t* held, Resolve resolve, Install install, Remove remove)
    {
        for (auto it=records.begin();it!=records.end();)
        {
            const Record live=resolve(it->id);
            if (!it->Same(live)) { it=records.erase(it); continue; }
            if (it->id==held[0] || it->id==held[1]) { it->released=false; ++it; continue; }
            if (!it->released) { it->released=true; it->released_at=now; }
            if (uint32_t(now-it->released_at)<1500) { ++it; continue; }
            remove(it->shell); it=records.erase(it);
        }
        for (int side=0;side<2;++side)
        {
            if (held[side]==uint16_t(-1)) continue;
            const Record live=resolve(held[side]);
            if (!live.object || !live.shell) continue;
            bool known=false;
            for (const Record& record:records) if (record.id==live.id && record.Same(live)) known=true;
            if (!known) { install(live.shell); records.push_back(live); }
        }
    }
    template<class Resolve, class Remove> void Clear(Resolve resolve, Remove remove)
    {
        for (const Record& record:records)
            if (record.Same(resolve(record.id))) remove(record.shell);
        records.clear();
    }
    template<class Remove> void ForgetObject(const Object* object, const Shell* live_shell, Remove remove)
    {
        for (auto it=records.begin();it!=records.end();)
            if (it->object==object)
            {
                if (it->shell==live_shell) remove(it->shell);
                it=records.erase(it);
            }
            else ++it;
    }
    std::size_t Size() const { return records.size(); }
private:
    std::vector<Record> records;
};
}
