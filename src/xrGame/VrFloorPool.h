#pragma once
#include <cstddef>
// Magazines left in the world are a pool of at most a few (session only).
// Engine-free (tests/vr/save_tests.cpp).
namespace vr
{
// A new entry at the pool's end. A full pool first loses its oldest entry no
// hand holds (retire(entry) is called before it is erased). The new entry is
// returned: a full pool keeps its size, so a caller that judged success by
// the size growing took a replaced pool for a failure (a support hand's
// magazine was left on the floor when the weapon was dropped).
template <typename Pool, typename Held, typename Retire>
typename Pool::value_type& AddToPool(Pool& pool, std::size_t limit, Held held, Retire retire)
{
    if (pool.size() >= limit)
        for (auto it = pool.begin(); it != pool.end(); ++it)
            if (!held(*it))
            {
                retire(*it);
                pool.erase(it);
                break;
            }
    pool.emplace_back();
    return pool.back();
}
}
