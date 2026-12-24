#pragma once
#include <cstddef>
// Live rounds worked out of a chamber by hand (a slide racked, a bolt or a
// pump pulled). Each becomes the game's ammunition item, which the server
// creates a moment later where it was asked for: how it leaves the port waits
// here until then, found again by its section and place.
// Engine-free (tests/vr/pistol_tests.cpp).
namespace vr
{
// The first of `points` (model space) that can be an ejection port: some
// models have none (0,0,0), others park theirs off the model (-50,-50,-50).
template <typename Point>
const Point* UsablePort(const Point* const* points, std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i)
    {
        const Point& p = *points[i];
        const float square = p.x * p.x + p.y * p.y + p.z * p.z;
        if (square > 1e-6f && square <= 1.5f * 1.5f) return &p;
    }
    return nullptr;
}

template <typename Throw, std::size_t Limit = 8>
class ThrownRounds
{
public:
    // kind: the ammunition section's address (names are interned), only
    // ever compared. Full, the oldest goes.
    void Add(const void* kind, float x, float y, float z, unsigned now, const Throw& thrown)
    {
        if (m_count == Limit) Erase(0);
        Entry& entry = m_entries[m_count++];
        entry.kind = kind;
        entry.x = x;
        entry.y = y;
        entry.z = z;
        entry.since = now;
        entry.thrown = thrown;
    }
    // The oldest round of this kind asked for here (within 1 cm).
    bool Take(const void* kind, float x, float y, float z, Throw& thrown)
    {
        for (std::size_t i = 0; i < m_count; ++i)
        {
            const Entry& entry = m_entries[i];
            const float dx = entry.x - x, dy = entry.y - y, dz = entry.z - z;
            if (entry.kind != kind || !(dx * dx + dy * dy + dz * dz <= 0.0001f)) continue;
            thrown = entry.thrown;
            Erase(i);
            return true;
        }
        return false;
    }
    // Drops those waiting longer than `life`; how many.
    unsigned Expire(unsigned now, unsigned life)
    {
        unsigned expired = 0;
        while (m_count && now - m_entries[0].since > life)
        {
            Erase(0);
            ++expired;
        }
        return expired;
    }
    std::size_t Waiting() const { return m_count; }

private:
    struct Entry
    {
        const void* kind = nullptr;
        float x = 0.f, y = 0.f, z = 0.f;
        unsigned since = 0;
        Throw thrown{};
    };
    void Erase(std::size_t at)
    {
        for (; at + 1 < m_count; ++at) m_entries[at] = m_entries[at + 1];
        --m_count;
    }
    Entry m_entries[Limit]{};
    std::size_t m_count = 0;
};
}
