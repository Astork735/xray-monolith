#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdio>
#include <ctime>

// Anomaly XR's version, in Semantic Versioning 2.0.0 (https://semver.org):
// MAJOR.MINOR.PATCH-PRERELEASE+BUILD, for example 0.3.0-alpha+20261114.1938.
//
// Bump it in the same change as the work it describes (docs/VR.md, "Version"):
//   MAJOR  a change that breaks saves or settings carried from an earlier one;
//          stays 0 while in alpha;
//   MINOR  new features or behaviour (a mechanic, a renderer optimization);
//          PATCH goes back to 0;
//   PATCH  fixes only.
// PRERELEASE marks the stage (alpha, beta; empty for a release). BUILD is
// never edited: it is the executable's link time (UTC), so every build
// differs and a log names the build it came from.
#define VR_VERSION_MAJOR 0
#define VR_VERSION_MINOR 33
#define VR_VERSION_PATCH 11
#define VR_VERSION_PRERELEASE "alpha"
#define VR_PRODUCT_NAME "Anomaly XR"

namespace vr
{
// MAJOR.MINOR.PATCH[-PRERELEASE], without build metadata.
inline void VersionCore(char* out, std::size_t size)
{
    if (VR_VERSION_PRERELEASE[0])
        std::snprintf(out, size, "%d.%d.%d-%s", VR_VERSION_MAJOR, VR_VERSION_MINOR, VR_VERSION_PATCH,
            VR_VERSION_PRERELEASE);
    else
        std::snprintf(out, size, "%d.%d.%d", VR_VERSION_MAJOR, VR_VERSION_MINOR, VR_VERSION_PATCH);
}
// The running executable's link time (UTC), as YYYYMMDD.HHMM; empty when the
// header cannot be read.
inline void BuildStamp(char* out, std::size_t size)
{
    out[0] = 0;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleA(nullptr));
    if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(dos) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    const std::time_t linked = std::time_t(nt->FileHeader.TimeDateStamp);
    std::tm utc{};
    if (gmtime_s(&utc, &linked) != 0) return;
    std::snprintf(out, size, "%04d%02d%02d.%02d%02d", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour,
        utc.tm_min);
}
// The full version: MAJOR.MINOR.PATCH[-PRERELEASE][+BUILD].
inline void VersionString(char* out, std::size_t size)
{
    char core[64], build[32];
    VersionCore(core, sizeof(core));
    BuildStamp(build, sizeof(build));
    if (build[0]) std::snprintf(out, size, "%s+%s", core, build);
    else std::snprintf(out, size, "%s", core);
}
}
