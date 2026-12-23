#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>

struct ID3D11Device;
struct ID3D11DeviceContext;

#ifdef ENGINE_API
#define VR_PERF_API ENGINE_API
#else
#define VR_PERF_API
#endif

namespace vr
{
enum class PerfStage : unsigned
{
    WaitFrame, BeginFrame, Tracking, Input, UiWait, Simulation, FrameWork,
    Visibility, Geometry, QueryWait, Sun, LocalLights, Post, LeftEye, RightEye,
    // EyeMirror is nested in RightEye; UiMirror is top level (FinishStereoFrame).
    Scope, EyeWait, DepthCopy, EyeMirror, UiMirror, EndFrame, Present, Tail,
    // Consecutive parts of Post (CRenderTarget::phase_combine), in order:
    // AO, sky and clouds, deferred combine, water/SSR/rain, forward
    // (transparents, particles, volumetrics), bloom and distortion,
    // sunshafts/fog/motion blur, blur/bloom/DOF, LUT and vision effects,
    // SMAA/TAA, final combine and post-process.
    PostAo, PostSky, PostCombine, PostWater, PostForward, PostBloom, PostScatter,
    PostBlur, PostGrade, PostAa, PostFinal,
    // Parts of LocalLights (CRender::render_lights): shadow-map setup and
    // rendering, and light accumulation. Volumetric (per shadowed spot) and
    // indirect light (GI) are nested in LightAccum.
    LightShadow, LightAccum, LightVolumetric, LightIndirect,
    // Version 5: SSFX volumetric blur and combine (after the lights), the
    // rain wetness map, the post-process pass split out of PostFinal, and
    // the CPU cost of the occlusion raster in a culling capture.
    VolumetricBlur, RainWet, PostPp, HomDryRun,
    // Version 6: parts of Geometry (HUD, level graph, LODs, grass), the passes
    // between geometry and the sun (wall marks, SSFX screen-space shadows,
    // emissive), and the sun's parts per cascade: caster search (CPU),
    // shadow-map draws, and grass drawn into them.
    GeoHud, GeoLevel, GeoLods, GeoGrass, Wallmarks, SsfxSss, Emissive,
    SunCull, SunShadow, SunGrass,
    // Version 7: parts of Simulation (CPU): game and spawn events, object
    // updates (UpdateCL: the actor, VR hands and weapons, physics shells),
    // the scheduler (AI, A-Life, script binders), the level's scripts and
    // the Lua GC step; and FrameCallback, every per-frame callback of the
    // simulation (physics, sound, level, game persistent) one by one, so a
    // slow one is named.
    SimEvents, SimObjects, SimScheduler, SimScripts, SimLuaGC, FrameCallback,
    // Version 8: the sun's lighting per cascade (the first one includes the
    // stencil mask, the far one the sun shafts) and the shafts alone. Sun less
    // SunShadow and the three cascades is time in front of the shadow maps.
    SunLightNear, SunLightMiddle, SunLightFar, SunShafts, Count
};
constexpr unsigned PerfStageCount = static_cast<unsigned>(PerfStage::Count);
constexpr std::size_t PerfMaxFrames = 4096;
// Stages also recorded per view (version 6), in this order.
constexpr PerfStage PerfViewStages[] = {PerfStage::Visibility, PerfStage::Geometry, PerfStage::Sun,
    PerfStage::LocalLights, PerfStage::Post};
constexpr unsigned PerfViewStageCount = 5;
static_assert(sizeof(PerfViewStages) / sizeof(*PerfViewStages) == PerfViewStageCount, "PerfViewStages");
enum class PerfGpuState : unsigned
{
    Unavailable, Pending, Ready, Busy, Disjoint, Error, Overflow, DeviceLost
};
struct PerfSample
{
    std::uint64_t sequence = 0;
    unsigned engine_frame = 0, width = 0, height = 0;
    std::int64_t predicted_time = 0;
    double start_ms = 0, interval_ms = -1, elapsed_ms = 0, period_ms = 0;
    double cpu_ms[PerfStageCount]{};
    double gpu_ms[PerfStageCount]{};
    double gpu_total_ms = -1;
    std::uint64_t cpu_mask = 0, gpu_mask = 0;
    unsigned draws[3]{}, shadow_lights = 0;
    // Both eyes together, never the scope. Light counts are the lights the
    // eyes' visibility pass kept; the culling counters are only filled in a
    // "start cull" capture and never act on what they find.
    unsigned lights_point = 0, lights_spot = 0, lights_shadowed = 0, lights_volumetric = 0;
    unsigned hom_tested = 0, hom_hidden = 0;
    // Version 6: the right eye's and the scope's own share of the PerfViewStages
    // (view_*[0] right eye, [1] scope); the left eye's is the stage total minus
    // these. A clear mask bit (view * PerfViewStageCount + index) means not run.
    double view_cpu_ms[2][PerfViewStageCount]{}, view_gpu_ms[2][PerfViewStageCount]{};
    unsigned view_cpu_mask = 0, view_gpu_mask = 0;
    unsigned light_issued = 0, light_tested = 0, light_hidden = 0, shadowed_hidden = 0;
    bool legacy = false, cull = false;
    int wait_result = (-2147483647 - 1), begin_result = (-2147483647 - 1), end_result = (-2147483647 - 1);
    PerfGpuState gpu_state = PerfGpuState::Unavailable;
    bool should_render = false, desktop_active = false, scene_rendered = false, aborted = false;
};

// All control/device/frame operations belong to the engine's main thread.
// Worker scopes/counters are ignored before any shared state is examined.
VR_PERF_API void PerfAttach(ID3D11Device*, ID3D11DeviceContext*);
VR_PERF_API void PerfDetach();
VR_PERF_API void PerfRequestStart(bool cull = false);
VR_PERF_API void PerfRequestStop();
VR_PERF_API void PerfPrintStatus();
VR_PERF_API void PerfBeginFrame(unsigned engine_frame);
VR_PERF_API void PerfSetEngineFrame(unsigned);
VR_PERF_API void PerfFrameInfo(unsigned width, unsigned height, std::int64_t predicted_time,
    double period_ms, bool should_render, bool desktop_active);
VR_PERF_API void PerfXrResult(PerfStage, int);
VR_PERF_API void PerfSceneRendered(bool);
VR_PERF_API void PerfBeginGpuFrame();
VR_PERF_API void PerfEndGpuFrame();
VR_PERF_API void PerfEndFrame();
VR_PERF_API void PerfAddDraws(unsigned);
VR_PERF_API void PerfAddShadowLights(unsigned);
VR_PERF_API bool PerfFrameActive();
// Light counts of one eye's visibility pass (the scope's are not counted).
VR_PERF_API void PerfAddLights(unsigned point, unsigned spot, unsigned shadowed);
VR_PERF_API void PerfAddVolumetricLight();
// Culling capture ("vr_perf_capture start cull"), eyes only: what the
// desktop's occlusion tests would hide. The renderer still draws everything.
VR_PERF_API bool PerfCullActive();
VR_PERF_API void PerfAddHom(bool hidden);
// An occlusion query around one light volume's draw; its result is read one
// or more frames later without waiting. Begin returns -1 when none is free.
VR_PERF_API int PerfLightQueryBegin(bool shadowed);
VR_PERF_API void PerfLightQueryEnd(int);
// A/B switch for the VR render optimizations (vr_perf_capture legacy 0|1):
// on, they are bypassed and the earlier passes and copies run. Not saved.
VR_PERF_API void PerfSetLegacy(bool);
VR_PERF_API bool PerfLegacy();
// Diagnostic (vr_perf_capture hint 0|1): VR light predicates made as hints,
// which the GPU may ignore (draws then run) instead of waiting for a result
// that is not ready. Not saved.
VR_PERF_API void PerfSetPredicateHint(bool);
VR_PERF_API bool PerfPredicateHint();
// Version 7: named slow items. One piece of work (a per-frame callback, a
// scheduled object, an object's update) that took PerfSlowMs or more in a
// captured frame is kept with its name and dumped as a "slow" line.
constexpr double PerfSlowMs = 4.0;
// A start time on the main thread of a captured frame; 0 otherwise.
VR_PERF_API std::int64_t PerfNow();
// Milliseconds since a PerfNow time.
VR_PERF_API double PerfSince(std::int64_t start);
VR_PERF_API void PerfSlowItem(PerfStage, double ms, const char* name);
// Ends one item timed from `start` (PerfNow): kept when slow. The name is
// asked for only then.
template<class Name> void PerfSlowCheck(PerfStage stage, std::int64_t start, Name name)
{
    if (!start) return;
    const double ms = PerfSince(start);
    if (ms >= PerfSlowMs) PerfSlowItem(stage, ms, name());
}
#ifdef XR_VR_TEST
struct PerfSlow
{
    std::size_t sample;
    unsigned stage;
    float ms;
    char name[64];
};
VR_PERF_API const PerfSlow* PerfSlowItems(std::size_t& count);
VR_PERF_API const PerfSample* PerfSamples(std::size_t& count);
VR_PERF_API void PerfResetForTests();
#endif

class VR_PERF_API PerfScope
{
public:
    explicit PerfScope(PerfStage, bool gpu = false);
    ~PerfScope();
    PerfScope(const PerfScope&) = delete;
    PerfScope& operator=(const PerfScope&) = delete;
private:
    std::int64_t m_start = 0;
    std::uint64_t m_generation = 0, m_device_generation = 0;
    std::size_t m_sample = PerfMaxFrames;
    unsigned m_stage = 0, m_view = 3;
    int m_packet = -1, m_event = -1;
};

// Consecutive GPU-timed parts of one function body: Next ends the current
// part and starts the next; the last ends with the section.
class PerfSection
{
public:
    void Next(PerfStage stage) { m_scope.reset(); m_scope.emplace(stage, true); }
private:
    std::optional<PerfScope> m_scope;
};

class VR_PERF_API PerfViewScope
{
public:
    explicit PerfViewScope(unsigned view);
    ~PerfViewScope();
    PerfViewScope(const PerfViewScope&) = delete;
    PerfViewScope& operator=(const PerfViewScope&) = delete;
private:
    unsigned m_previous = 3;
    std::uint64_t m_generation = 0;
    std::size_t m_sample = PerfMaxFrames;
};
}
#undef VR_PERF_API
