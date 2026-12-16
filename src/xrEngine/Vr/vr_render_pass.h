#pragma once
// Which pass the VR renderer draws (the desktop, the UI panel, an eye, the
// scope's view) and into what. The renderer reads the pass from flags
// (g_vr_ui_pass, g_vr_eye_index, g_vr_rendering_eye); they follow the target
// actually bound, never the one asked for: a target that fails to bind (its
// depth buffer or the scope's texture not created) leaves the desktop's bound
// and no pass flagged, so nothing draws one pass's content into another's
// target or with another's settings (the UI's 16:9 font narrowing in an eye).
// Engine-free, so the rule is unit tested.
namespace vr
{
enum class RenderPass { Desktop, Ui, Eye, Scope };
struct RenderPassState
{
    RenderPass pass = RenderPass::Desktop;
    void* target = nullptr;     // Ui, Eye: the runtime's image
    unsigned width = 0, height = 0;
    int eye = -1;               // Eye: 0 left, 1 right
    bool Ui() const { return pass == RenderPass::Ui; }
    int EyeIndex() const { return pass == RenderPass::Eye ? eye : -1; }
    // Scene passes: the eyes and the scope's view (g_vr_rendering_eye).
    bool Scene() const { return pass == RenderPass::Eye || pass == RenderPass::Scope; }
};
// Binds wanted through bind(state) (true once its target is bound) and
// records what is bound in current. On failure the desktop is bound again
// (bind of a Desktop state) and current says so; false then.
template <typename Bind>
bool BindRenderPass(RenderPassState& current, const RenderPassState& wanted, Bind&& bind)
{
    if (wanted.pass != RenderPass::Desktop && bind(wanted))
    {
        current = wanted;
        return true;
    }
    const RenderPassState desktop;
    bind(desktop);
    current = desktop;
    return wanted.pass == RenderPass::Desktop;
}
// A pass for a scope of code: Bind binds it, and leaving the scope binds the
// pass that was bound when it began again (target and flags together), even
// when Bind failed or was never called.
template <typename BindFn>
class ScopedRenderPass
{
public:
    ScopedRenderPass(RenderPassState& current, BindFn bind) : current_(current), previous_(current), bind_(bind) {}
    ScopedRenderPass(const ScopedRenderPass&) = delete;
    ScopedRenderPass& operator=(const ScopedRenderPass&) = delete;
    bool Bind(const RenderPassState& wanted) { return BindRenderPass(current_, wanted, bind_); }
    ~ScopedRenderPass() { BindRenderPass(current_, previous_, bind_); }
private:
    RenderPassState& current_;
    RenderPassState previous_;
    BindFn bind_;
};
}
