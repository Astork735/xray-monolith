#pragma once
#include <ctype.h>
#include <string.h>
#include <string>

namespace vr
{
// Decode complete Windows argument tokens, including quoted segments and
// backslashes before quotes. A flag embedded in a path or token is not a flag.
inline bool HasArgument(const char* command, const char* argument)
{
    if (!command) return false;
    const size_t length = strlen(argument);
    while (*command)
    {
        while (isspace(static_cast<unsigned char>(*command))) ++command;
        std::string token;
        bool quoted = false;
        while (*command && (quoted || !isspace(static_cast<unsigned char>(*command))))
        {
            size_t slashes = 0;
            while (*command == '\\') { ++slashes; ++command; }
            if (*command == '"')
            {
                token.append(slashes / 2, '\\');
                if (slashes % 2) token += '"';
                else if (quoted && command[1] == '"') { token += '"'; ++command; }
                else quoted = !quoted;
                ++command;
            }
            else
            {
                token.append(slashes, '\\');
                if (*command && (quoted || !isspace(static_cast<unsigned char>(*command)))) token += *command++;
            }
        }
        if (token.size() == length)
        {
            size_t index = 0;
            while (index < length && tolower(static_cast<unsigned char>(token[index])) ==
                tolower(static_cast<unsigned char>(argument[index]))) ++index;
            if (index == length) return true;
        }
    }
    return false;
}
inline int LaunchOverride(const char* command)
{
    return HasArgument(command, "-novr") ? 0 : HasArgument(command, "-vr") ? 2 : -1;
}
// Before the swapchains are destroyed, the GPU work on their images (the
// eyes, the mirror's reads, the depth copies) must be finished (OpenXR).
enum class GpuIdle { Finished, DeviceRemoved, Unknown };
// poll(): 1 done, 0 still running, -1 cannot tell (no query to ask);
// removed(): the device is removed (it runs nothing more); elapsed(): ms
// since the wait began; yield() between polls. Unknown when it cannot tell,
// or the work is still running after limit_ms (a hung GPU the driver has not
// reset): then nothing may be destroyed.
template <typename Poll, typename Removed, typename Elapsed, typename Yield>
GpuIdle WaitForGpuIdle(Poll poll, Removed removed, Elapsed elapsed, Yield yield, unsigned long long limit_ms)
{
    for (;;)
    {
        if (removed()) return GpuIdle::DeviceRemoved;
        const int state = poll();
        if (state > 0) return GpuIdle::Finished;
        if (state < 0) return GpuIdle::Unknown;
        if (elapsed() > limit_ms) return removed() ? GpuIdle::DeviceRemoved : GpuIdle::Unknown;
        yield();
    }
}
inline bool SwapchainsDestroyable(GpuIdle idle) { return idle != GpuIdle::Unknown; }
}
