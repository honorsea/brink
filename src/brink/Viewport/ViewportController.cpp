#include "pch.h"
#include "ViewportController.h"

#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>

namespace brink
{

namespace comp = winrt::Microsoft::UI::Composition;
namespace interactions = winrt::Microsoft::UI::Composition::Interactions;
using winrt::Windows::Foundation::Numerics::float3;

struct ViewportController::TrackerOwner : winrt::implements<TrackerOwner, interactions::IInteractionTrackerOwner>
{
    explicit TrackerOwner(ViewportController* o) : m_o(o) {}
    void Detach() noexcept { m_o = nullptr; }

    void ValuesChanged(interactions::InteractionTracker const&, interactions::InteractionTrackerValuesChangedArgs const& a)
    { if (m_o) m_o->HandleValuesChanged(a.Position(), a.Scale()); }
    void InteractingStateEntered(interactions::InteractionTracker const&, interactions::InteractionTrackerInteractingStateEnteredArgs const&)
    { if (m_o) m_o->HandleInteractingEntered(); }
    void InertiaStateEntered(interactions::InteractionTracker const&, interactions::InteractionTrackerInertiaStateEnteredArgs const& a)
    { if (m_o) m_o->HandleInertiaEntered(a.PositionVelocityInPixelsPerSecond(), a.NaturalRestingPosition()); }
    void IdleStateEntered(interactions::InteractionTracker const&, interactions::InteractionTrackerIdleStateEnteredArgs const&)
    { if (m_o) m_o->HandleStateEntered(false, true); }
    void CustomAnimationStateEntered(interactions::InteractionTracker const&, interactions::InteractionTrackerCustomAnimationStateEnteredArgs const&)
    { if (m_o) m_o->HandleStateEntered(true, false); }
    void RequestIgnored(interactions::InteractionTracker const&, interactions::InteractionTrackerRequestIgnoredArgs const&) {}

private:
    ViewportController* m_o = nullptr;
};

ViewportController::ViewportController() = default;
ViewportController::~ViewportController() { Shutdown(); }

void ViewportController::Shutdown()
{
    if (m_owner) { m_owner->Detach(); m_owner = nullptr; }
    if (m_tracker) { try { m_tracker.InteractionSources().RemoveAll(); } catch (...) {} m_tracker = nullptr; }
    m_source = nullptr; m_boundsProps = nullptr; m_compositor = nullptr;
    m_onChanged = nullptr; m_onDiscreteStep = nullptr;
}

void ViewportController::Initialize(winrt::Microsoft::UI::Xaml::UIElement const& host, ChangedCallback onChanged)
{
    Shutdown();
    m_onChanged = std::move(onChanged);

    auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(host);
    m_compositor = visual.Compositor();
    m_owner = winrt::make_self<TrackerOwner>(this);
    m_tracker = interactions::InteractionTracker::CreateWithOwner(m_compositor, *m_owner);
    m_tracker.MinScale(kMinZoom);
    m_tracker.MaxScale(kMaxZoom);
    m_tracker.PositionInertiaDecayRate(float3{ 0.92f, 0.92f, 0.92f });
    m_tracker.ScaleInertiaDecayRate(0.84f);

    m_boundsProps = m_compositor.CreatePropertySet();
    m_boundsProps.InsertScalar(L"contentW", 0.0f);
    m_boundsProps.InsertScalar(L"contentH", 0.0f);
    m_boundsProps.InsertScalar(L"viewW", 1.0f);
    m_boundsProps.InsertScalar(L"viewH", 1.0f);
    m_boundsProps.InsertScalar(L"scrollGain", 1.0f);
    m_boundsProps.InsertScalar(L"leftInset", m_leftInsetDip);
    m_boundsProps.InsertScalar(L"discreteVirtY", m_discreteMode ? 1.0f : 0.0f);

    // Clamp tracker.Scale inside bounds expressions so rubber-band overscale past min/max
    // never shifts horizontal/vertical centering off-center, respect leftInset without resizing SwapChainPanel,
    // and provide a virtual continuous Y track in discrete mode when page fits vertically so long touchpad
    // scrolls step smoothly across multiple pages!
    auto startExpr = [&](const wchar_t* prop, const wchar_t* expr) {
        auto anim = m_compositor.CreateExpressionAnimation(expr);
        anim.SetReferenceParameter(L"props", m_boundsProps);
        anim.SetReferenceParameter(L"tracker", m_tracker);
        m_tracker.StartAnimation(prop, anim);
    };
    startExpr(L"MinPosition",
        L"Vector3((props.contentW * Clamp(tracker.Scale, 0.10, 8.0) < Max(1.0, props.viewW - props.leftInset)) ? "
        L"((props.contentW * Clamp(tracker.Scale, 0.10, 8.0) - Max(1.0, props.viewW - props.leftInset)) * 0.5 - props.leftInset) : "
        L"-props.leftInset, "
        L"(props.discreteVirtY > 0.5 && props.contentH * Clamp(tracker.Scale, 0.10, 8.0) <= props.viewH + 4.0) ? -1000000.0 : "
        L"Min(0.0, (props.contentH * Clamp(tracker.Scale, 0.10, 8.0) - props.viewH) * 0.5), 0.0)");
    startExpr(L"MaxPosition",
        L"Vector3((props.contentW * Clamp(tracker.Scale, 0.10, 8.0) < Max(1.0, props.viewW - props.leftInset)) ? "
        L"((props.contentW * Clamp(tracker.Scale, 0.10, 8.0) - Max(1.0, props.viewW - props.leftInset)) * 0.5 - props.leftInset) : "
        L"(props.contentW * Clamp(tracker.Scale, 0.10, 8.0) - props.viewW), "
        L"(props.discreteVirtY > 0.5 && props.contentH * Clamp(tracker.Scale, 0.10, 8.0) <= props.viewH + 4.0) ? 1000000.0 : "
        L"((props.contentH * Clamp(tracker.Scale, 0.10, 8.0) < props.viewH) ? "
        L"((props.contentH * Clamp(tracker.Scale, 0.10, 8.0) - props.viewH) * 0.5) : "
        L"(props.contentH * Clamp(tracker.Scale, 0.10, 8.0) - props.viewH)), 0.0)");

    m_tracker.TryUpdateScale(m_state.zoom, { 0.0f, 0.0f, 0.0f });

    m_source = interactions::VisualInteractionSource::Create(visual);
    m_source.PositionXSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.PositionYSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.ScaleSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.PositionXChainingMode(interactions::InteractionChainingMode::Never);
    m_source.PositionYChainingMode(interactions::InteractionChainingMode::Never);
    m_source.ManipulationRedirectionMode(interactions::VisualInteractionSourceRedirectionMode::CapableTouchpadOnly);
    m_source.IsPositionXRailsEnabled(true);
    m_source.IsPositionYRailsEnabled(true);

    auto makeMod = [&](const wchar_t* condExpr, const wchar_t* valExpr) {
        auto m = interactions::CompositionConditionalValue::Create(m_compositor);
        auto c = m_compositor.CreateExpressionAnimation(condExpr);
        c.SetReferenceParameter(L"tracker", m_tracker);
        c.SetReferenceParameter(L"props", m_boundsProps);
        auto v = m_compositor.CreateExpressionAnimation(valExpr);
        v.SetReferenceParameter(L"source", m_source);
        v.SetReferenceParameter(L"props", m_boundsProps);
        m.Condition(c); m.Value(v);
        return m;
    };
    m_source.ConfigureDeltaPositionXModifiers({
        makeMod(L"props.contentW * Clamp(tracker.Scale, 0.10, 8.0) <= Max(1.0, props.viewW - props.leftInset) + 1.0", L"0.0")
    });
    m_source.ConfigureDeltaPositionYModifiers({
        makeMod(L"props.discreteVirtY < 0.5 && tracker.Position.Y >= 0.0 && tracker.Position.Y <= tracker.MaxPosition.Y && props.scrollGain > 1.0",
                L"source.DeltaPosition.Y * props.scrollGain")
    });

    m_tracker.InteractionSources().Add(m_source);
    UpdateBounds();
}

void ViewportController::SetContentSize(float w, float h)
{
    m_contentWidthPt = std::max(0.0f, w);
    m_contentHeightPt = std::max(0.0f, h);
    UpdateBounds();
}

void ViewportController::SetViewportSize(float w, float h, float dpiScale)
{
    m_state.viewportWidthDip = std::max(0.0f, w);
    m_state.viewportHeightDip = std::max(0.0f, h);
    m_state.dpiScale = std::max(0.5f, dpiScale);
    UpdateBounds();
    if (m_tracker && !m_state.isInteracting && m_contentWidthPt > 0.0f)
    {
        const float cx = ClampScrollX(m_state.scrollX, m_state.zoom);
        const float cy = ClampScrollY(m_state.scrollY, m_state.zoom);
        if (std::abs(cx - m_state.scrollX) > 0.5f || std::abs(cy - m_state.scrollY) > 0.5f)
        {
            m_state.scrollX = cx; m_state.scrollY = cy;
            m_tracker.TryUpdatePosition({ cx, cy, 0.0f });
        }
    }
}

void ViewportController::SetLeftInset(float leftInsetDip, bool animate)
{
    const float next = std::max(0.0f, leftInsetDip);
    if (std::abs(next - m_leftInsetDip) < 0.25f) return;
    const bool growing = (next > m_leftInsetDip);
    m_leftInsetDip = next;
    UpdateBounds();
    if (m_tracker && !m_state.isInteracting && m_contentWidthPt > 0.0f)
    {
        const float effW = EffectiveWidthDip();
        const float targetX = (growing && m_contentWidthPt * m_state.zoom > effW)
            ? MinScrollX(m_state.zoom)
            : ClampScrollX(m_state.scrollX, m_state.zoom);
        const float cy = ClampScrollY(m_state.scrollY, m_state.zoom);
        if (std::abs(targetX - m_state.scrollX) > 0.5f || std::abs(cy - m_state.scrollY) > 0.5f)
        {
            if (animate) AnimatePositionTo(targetX, cy, 160);
            else { m_state.scrollX = targetX; m_state.scrollY = cy; m_tracker.TryUpdatePosition({ targetX, cy, 0.0f }); }
        }
    }
}

void ViewportController::SetDiscretePageMode(bool enabled, DiscreteStepCallback onStep)
{
    m_discreteMode = enabled;
    m_onDiscreteStep = std::move(onStep);
    m_discreteWheelAccum = 0;
    m_discreteSwipeDir = 0;
    m_discreteStepsThisGesture = 0;
    UpdateBounds();
}

void ViewportController::UpdateBounds()
{
    if (!m_boundsProps) return;
    m_boundsProps.InsertScalar(L"contentW", m_contentWidthPt);
    m_boundsProps.InsertScalar(L"contentH", m_contentHeightPt);
    m_boundsProps.InsertScalar(L"viewW", std::max(1.0f, m_state.viewportWidthDip));
    m_boundsProps.InsertScalar(L"viewH", std::max(1.0f, m_state.viewportHeightDip));
    m_boundsProps.InsertScalar(L"leftInset", m_leftInsetDip);
    m_boundsProps.InsertScalar(L"discreteVirtY", m_discreteMode ? 1.0f : 0.0f);
}

void ViewportController::AnimatePositionTo(float x, float y, int durationMs)
{
    if (!m_tracker || !m_compositor) return;
    auto anim = m_compositor.CreateVector3KeyFrameAnimation();
    auto easing = m_compositor.CreateCubicBezierEasingFunction({ 0.22f, 1.0f }, { 0.36f, 1.0f });
    anim.InsertKeyFrame(1.0f, { x, y, 0.0f }, easing);
    anim.Duration(std::chrono::milliseconds(durationMs));
    m_tracker.TryUpdatePositionWithAnimation(anim);
}

void ViewportController::SetScrollGain(float gain, bool smooth)
{
    gain = std::clamp(gain, 1.0f, 18.0f);
    if (std::abs(gain - m_scrollGain) <= 0.01f) return;
    m_scrollGain = gain;
    if (!m_boundsProps) return;
    if (smooth && m_compositor)
    {
        auto anim = m_compositor.CreateScalarKeyFrameAnimation();
        anim.InsertKeyFrame(1.0f, m_scrollGain, m_compositor.CreateCubicBezierEasingFunction({ 0.22f, 1.0f }, { 0.36f, 1.0f }));
        anim.Duration(std::chrono::milliseconds(180));
        m_boundsProps.StartAnimation(L"scrollGain", anim);
    }
    else { m_boundsProps.StopAnimation(L"scrollGain"); m_boundsProps.InsertScalar(L"scrollGain", m_scrollGain); }
}

void ViewportController::ResetMomentum()
{
    m_scrollEnergy = 0.0f; m_lastFlingSign = 0; m_wheelEnergy = 0.0f; m_lastWheelSign = 0;
    m_inActiveTouchDrag = false; m_curveArmedThisSwipe = false; m_wheelAnimating = false;
    SetScrollGain(1.0f, false);
}

float ViewportController::CenterScrollX(float z) const noexcept
{
    const float effW = EffectiveWidthDip();
    const float w = m_contentWidthPt * z;
    return (w - effW) * 0.5f - m_leftInsetDip;
}
float ViewportController::MinScrollX(float z) const noexcept
{
    const float effW = EffectiveWidthDip();
    const float w = m_contentWidthPt * z;
    return (w < effW) ? ((w - effW) * 0.5f - m_leftInsetDip) : -m_leftInsetDip;
}
float ViewportController::MaxScrollX(float z) const noexcept
{
    const float effW = EffectiveWidthDip();
    const float w = m_contentWidthPt * z;
    return (w < effW) ? ((w - effW) * 0.5f - m_leftInsetDip) : (w - m_state.viewportWidthDip);
}
float ViewportController::MinScrollY(float z) const noexcept { float h = m_contentHeightPt * z; return h < m_state.viewportHeightDip ? (h - m_state.viewportHeightDip) * 0.5f : 0.0f; }
float ViewportController::MaxScrollY(float z) const noexcept { float h = m_contentHeightPt * z; return h < m_state.viewportHeightDip ? (h - m_state.viewportHeightDip) * 0.5f : (h - m_state.viewportHeightDip); }
float ViewportController::ClampScrollX(float x, float z) const noexcept { return std::clamp(x, MinScrollX(z), MaxScrollX(z)); }
float ViewportController::ClampScrollY(float y, float z) const noexcept { return std::clamp(y, MinScrollY(z), MaxScrollY(z)); }

bool ViewportController::DiscreteFitsVertically(float z) const noexcept
{
    return m_discreteMode && (m_contentHeightPt * z <= m_state.viewportHeightDip + 4.0f);
}

float ViewportController::DocumentAccelFactor() const noexcept
{
    const float screens = (m_contentHeightPt * m_state.zoom) / std::max(1.0f, m_state.viewportHeightDip);
    return (screens <= 20.0f) ? 0.0f : std::clamp(std::log2(screens / 20.0f) / 4.7f, 0.0f, 1.0f);
}

void ViewportController::SetZoomAndScroll(float zoom, float scrollX, float scrollY, bool animate)
{
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    const bool scaleChanged = std::abs(zoom - m_state.zoom) > 0.0005f;
    m_state.zoom = zoom;
    UpdateBounds();
    const float cx = ClampScrollX(scrollX, zoom), cy = ClampScrollY(scrollY, zoom);
    m_state.scrollX = cx; m_state.scrollY = cy;
    m_lastScrollY = cy;
    m_wheelAnimating = false;
    if (!m_tracker) return;

    // Do not interrupt an active discrete touchpad virtual swipe unless scale changed!
    if (m_suppressDiscreteVirtualCallback && !scaleChanged) return;

    if (scaleChanged) m_tracker.TryUpdateScale(zoom, { 0.0f, 0.0f, 0.0f });
    if (animate) AnimatePositionTo(cx, cy, 160);
    else m_tracker.TryUpdatePosition({ cx, cy, 0.0f });
}

void ViewportController::SetZoomCentered(float zoom, float scrollY, bool animate)
{
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    SetZoomAndScroll(zoom, CenterScrollX(zoom), scrollY, animate);
}

void ViewportController::ZoomAroundPoint(float newZoom, float focalX, float focalY)
{
    const float oldZoom = std::max(0.05f, m_state.zoom);
    newZoom = std::clamp(newZoom, kMinZoom, kMaxZoom);
    if (std::abs(newZoom - oldZoom) < 0.0005f) return;

    const float ratio = newZoom / oldZoom;
    const float nx = ClampScrollX(ratio * (m_state.scrollX + focalX) - focalX, newZoom);
    const float ny = ClampScrollY(ratio * (m_state.scrollY + focalY) - focalY, newZoom);
    m_state.zoom = newZoom; m_state.scrollX = nx; m_state.scrollY = ny;
    m_lastScrollY = ny;
    m_wheelAnimating = false;
    if (m_tracker)
    {
        // Always update scale around origin then set exact computed position to avoid InteractionTracker drift.
        m_tracker.TryUpdateScale(newZoom, { 0.0f, 0.0f, 0.0f });
        m_tracker.TryUpdatePosition({ nx, ny, 0.0f });
    }
    if (m_onChanged) m_onChanged(m_state, true);
}

void ViewportController::ScrollBy(float dx, float dy, bool animate)
{
    if (!m_tracker) return;
    const float nx = ClampScrollX(m_state.scrollX + dx, m_state.zoom);
    const float ny = ClampScrollY(m_state.scrollY + dy, m_state.zoom);
    m_wheelAnimating = false;
    if (animate) AnimatePositionTo(nx, ny, 130);
    else
    {
        m_state.scrollX = nx; m_state.scrollY = ny; m_lastScrollY = ny;
        m_tracker.TryUpdatePosition({ nx, ny, 0.0f });
        if (m_onChanged) m_onChanged(m_state, true);
    }
}

void ViewportController::ScrollToY(float targetY, bool animate)
{
    if (!m_tracker) return;
    const float cx = ClampScrollX(m_state.scrollX, m_state.zoom);
    const float cy = ClampScrollY(targetY, m_state.zoom);
    m_wheelAnimating = false;
    if (animate) AnimatePositionTo(cx, cy, 160);
    else
    {
        m_state.scrollX = cx; m_state.scrollY = cy; m_lastScrollY = cy;
        m_tracker.TryUpdatePosition({ cx, cy, 0.0f });
        if (m_onChanged) m_onChanged(m_state, true);
    }
}

void ViewportController::CancelInertia()
{
    if (!m_tracker) return;
    ResetMomentum();
    const float cx = ClampScrollX(m_state.scrollX, m_state.zoom);
    const float cy = ClampScrollY(m_state.scrollY, m_state.zoom);
    m_state.scrollX = cx; m_state.scrollY = cy;
    m_tracker.TryUpdatePosition({ cx, cy, 0.0f });
}

void ViewportController::OnPointerPressed(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    if (!m_source) return;
    const auto dev = args.Pointer().PointerDeviceType();
    if (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Touch ||
        dev == winrt::Microsoft::UI::Input::PointerDeviceType::Touchpad)
    {
        try { m_source.TryRedirectForManipulation(args.GetCurrentPoint(nullptr)); } catch (...) {}
    }
}

void ViewportController::OnPointerWheelChanged(
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args,
    winrt::Microsoft::UI::Xaml::UIElement const& relativeTo)
{
    if (!m_tracker) return;
    const auto pt = args.GetCurrentPoint(relativeTo);
    const auto props = pt.Properties();
    const int delta = props.MouseWheelDelta();
    if (delta == 0) return;

    const auto mods = args.KeyModifiers();
    const bool ctrlDown = (mods & winrt::Windows::System::VirtualKeyModifiers::Control) == winrt::Windows::System::VirtualKeyModifiers::Control;
    const bool shiftDown = (mods & winrt::Windows::System::VirtualKeyModifiers::Shift) == winrt::Windows::System::VirtualKeyModifiers::Shift;

    if (ctrlDown)
    {
        const float factor = std::pow(1.12f, static_cast<float>(delta) / 120.0f);
        ZoomAroundPoint(m_state.zoom * factor, pt.Position().X, pt.Position().Y);
        args.Handled(true);
        return;
    }

    if (props.IsHorizontalMouseWheel() || shiftDown)
    {
        const float dx = -(static_cast<float>(delta) / 120.0f) * 96.0f;
        ScrollBy(dx, 0.0f, true);
        args.Handled(true);
        return;
    }

    const auto now = std::chrono::steady_clock::now();

    // Discrete page/spread stepping when continuous scroll is OFF.
    if (m_discreteMode && m_onDiscreteStep)
    {
        const bool fitsVertically = DiscreteFitsVertically(m_state.zoom);
        const bool atTop = (m_state.scrollY <= MinScrollY(m_state.zoom) + 2.0f);
        const bool atBot = (m_state.scrollY >= MaxScrollY(m_state.zoom) - 2.0f);
        if (fitsVertically || (delta > 0 && atTop) || (delta < 0 && atBot))
        {
            const float gapMs = std::chrono::duration<float, std::milli>(now - m_lastDiscreteStepTime).count();
            if (gapMs > 320.0f || (m_discreteWheelAccum != 0 && ((m_discreteWheelAccum > 0) != (delta > 0))))
                m_discreteWheelAccum = 0;

            // When zoomed taller than viewport and just reached the edge, require 2 notches (240)
            // so scrolling to the bottom of a single page doesn't accidentally flip!
            const float sinceInsideMs = std::chrono::duration<float, std::milli>(now - m_lastScrollInsideTime).count();
            const int stepThresh = (!fitsVertically && sinceInsideMs < 350.0f) ? 240 : 120;

            m_discreteWheelAccum += delta;
            while (std::abs(m_discreteWheelAccum) >= stepThresh)
            {
                const int dir = (m_discreteWheelAccum < 0) ? 1 : -1;
                m_discreteWheelAccum += (dir > 0) ? stepThresh : -stepThresh;
                m_lastDiscreteStepTime = now;
                m_onDiscreteStep(dir);
            }
            args.Handled(true);
            return;
        }
        m_lastScrollInsideTime = now;
    }

    const int sign = (delta < 0) ? 1 : -1;
    const float dt = (m_lastWheelSign != 0) ? std::chrono::duration<float>(now - m_lastWheelTime).count() : 999.0f;
    m_lastWheelTime = now;

    if (sign != m_lastWheelSign || dt > 0.35f) { m_wheelEnergy = 0.0f; m_lastWheelSign = sign; }
    else
    {
        const float docA = DocumentAccelFactor();
        const float rate = std::clamp(0.14f / std::max(dt, 0.012f), 0.35f, 3.0f);
        m_wheelEnergy = std::min(1.0f, m_wheelEnergy * std::exp(-dt * 2.2f) + 0.10f * rate * docA);
    }

    const float mult = 1.0f + 13.0f * (m_wheelEnergy * m_wheelEnergy * m_wheelEnergy);
    const float step = -(static_cast<float>(delta) / 120.0f) * 110.0f * mult;
    const float baseY = m_wheelAnimating ? m_pendingWheelTargetY : m_state.scrollY;
    m_pendingWheelTargetY = ClampScrollY(baseY + step, m_state.zoom);
    m_wheelAnimating = true;
    AnimatePositionTo(ClampScrollX(m_state.scrollX, m_state.zoom), m_pendingWheelTargetY, 130);
    args.Handled(true);
}

void ViewportController::HandleValuesChanged(float3 pos, float scale)
{
    const float clampedScale = std::clamp(scale, kMinZoom, kMaxZoom);
    const bool overScaled = (scale < kMinZoom - 0.001f || scale > kMaxZoom + 0.001f);
    if (overScaled) m_scaleClampedThisGesture = true;
    if (m_state.isInteracting && std::abs(clampedScale - m_interactStartScale) > 0.015f)
        m_pinchedThisGesture = true;

    m_state.zoom = clampedScale;
    const bool fitsX = (m_contentWidthPt * clampedScale <= EffectiveWidthDip() + 1.0f);
    const bool discreteVirt = DiscreteFitsVertically(clampedScale);

    if (discreteVirt)
    {
        // Keep rendered page rock-solid centered while virtual tracker Y smoothly tracks continuous swipe!
        m_state.scrollX = ClampScrollX(pos.x, clampedScale);
        m_state.scrollY = MinScrollY(clampedScale);

        if (m_onDiscreteStep && !m_pinchedThisGesture && m_state.isInteracting)
        {
            float delta = pos.y - m_discreteAnchorY;
            const int sign = (delta > 0.0f) ? 1 : ((delta < 0.0f) ? -1 : 0);
            if (sign != 0 && m_discreteSwipeDir != 0 && sign != m_discreteSwipeDir && std::abs(delta) > 12.0f)
            {
                // Direction reversed mid-swipe: re-anchor cleanly so minor jitter never bounces pages back!
                m_discreteAnchorY = pos.y;
                m_discreteSwipeDir = 0;
                delta = 0.0f;
            }
            float thresh = (m_discreteStepsThisGesture == 0) ? 72.0f : 56.0f;
            int stepsNow = 0;
            while (std::abs(delta) >= thresh && stepsNow < 4)
            {
                const int dir = (delta > 0.0f) ? 1 : -1;
                m_discreteAnchorY += dir * thresh;
                m_discreteSwipeDir = dir;
                ++m_discreteStepsThisGesture;
                ++stepsNow;
                m_lastDiscreteStepTime = std::chrono::steady_clock::now();
                m_suppressDiscreteVirtualCallback = true;
                m_onDiscreteStep(dir);
                m_suppressDiscreteVirtualCallback = false;
                delta = pos.y - m_discreteAnchorY;
                thresh = 56.0f;
            }
        }
        if (m_onChanged) m_onChanged(m_state, false);
        return;
    }

    if (fitsX || overScaled)
    {
        m_state.scrollX = ClampScrollX(pos.x, clampedScale);
        m_state.scrollY = overScaled ? ClampScrollY(pos.y, clampedScale) : pos.y;
    }
    else
    {
        m_state.scrollX = pos.x;
        m_state.scrollY = pos.y;
    }

    if (m_inActiveTouchDrag)
    {
        const float disp = pos.y - m_interactStartY;
        const int sign = (disp > 0.0f) ? 1 : ((disp < 0.0f) ? -1 : 0);
        if (sign != 0 && std::abs(disp) > 6.0f && !m_curveArmedThisSwipe)
        {
            const auto now = std::chrono::steady_clock::now();
            const float gap = (m_lastFlingSign != 0) ? std::chrono::duration<float>(now - m_lastFlingTime).count() : 999.0f;
            if (sign == m_lastFlingSign && gap < 0.60f && m_scrollEnergy > 0.05f)
            {
                const float decayed = m_scrollEnergy * std::exp(-gap * 1.15f);
                const float g = 1.0f + 12.0f * (decayed * decayed * decayed);
                if (g > 1.04f) { SetScrollGain(g, true); m_curveArmedThisSwipe = true; }
            }
            else if (sign != m_lastFlingSign) { m_scrollEnergy = 0.0f; SetScrollGain(1.0f, false); }
        }
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_state.isInteracting && m_lastValueTime.time_since_epoch().count() > 0)
    {
        const float dt = std::chrono::duration<float>(now - m_lastValueTime).count();
        if (dt > 0.001f && dt < 0.25f)
            m_state.isFastScrolling = (std::abs(m_state.scrollY - m_lastScrollY) / dt > 2400.0f);
    }
    m_lastScrollY = m_state.scrollY;
    m_lastValueTime = now;
    if (m_onChanged) m_onChanged(m_state, false);
}

void ViewportController::HandleInteractingEntered()
{
    if (m_lastFlingSign != 0 && std::chrono::duration<float>(std::chrono::steady_clock::now() - m_lastFlingTime).count() > 0.65f)
        ResetMomentum();
    m_state.isInteracting = true;
    m_state.isFastScrolling = false;
    m_wheelAnimating = false;
    m_inActiveTouchDrag = true;
    m_curveArmedThisSwipe = false;
    m_scaleClampedThisGesture = false;
    m_pinchedThisGesture = false;
    m_discreteSwipeDir = 0;
    m_discreteStepsThisGesture = 0;
    m_interactStartScale = m_state.zoom;
    m_interactStartY = m_tracker ? m_tracker.Position().y : m_state.scrollY;
    m_discreteAnchorY = m_interactStartY;
    m_lastScrollY = m_state.scrollY;
    if (m_onChanged) m_onChanged(m_state, false);
}

void ViewportController::HandleInertiaEntered(float3 vel, float3 naturalResting)
{
    m_state.isInteracting = true;
    m_inActiveTouchDrag = false;
    m_curveArmedThisSwipe = false;
    const float absVy = std::abs(vel.y);
    m_state.isFastScrolling = (absVy > 2400.0f);

    if (m_discreteMode && m_onDiscreteStep && !m_pinchedThisGesture)
    {
        if (DiscreteFitsVertically(m_state.zoom))
        {
            // If the user performed a quick flick that hasn't crossed the drag threshold yet, step once.
            // If they swiped fast and lifted, natural inertia will keep stepping cleanly via HandleValuesChanged
            // (or stop promptly for gentle swipes).
            if (m_discreteStepsThisGesture == 0)
            {
                const float delta = naturalResting.y - m_interactStartY;
                if (std::abs(delta) > 52.0f || absVy > 480.0f)
                {
                    const int dir = ((vel.y != 0.0f ? vel.y : delta) > 0.0f) ? 1 : -1;
                    m_discreteStepsThisGesture = 1;
                    m_discreteSwipeDir = dir;
                    m_lastDiscreteStepTime = std::chrono::steady_clock::now();
                    CancelInertia();
                    m_onDiscreteStep(dir);
                    return;
                }
            }
            if (absVy < 550.0f) CancelInertia();
            if (m_onChanged) m_onChanged(m_state, false);
            return;
        }
        else
        {
            // Zoomed taller than viewport: ONLY flip if gesture STARTED already resting at top/bottom edge!
            const bool startedAtTop = (m_interactStartY <= MinScrollY(m_state.zoom) + 2.0f);
            const bool startedAtBot = (m_interactStartY >= MaxScrollY(m_state.zoom) - 2.0f);
            if ((startedAtTop && (vel.y < -600.0f || naturalResting.y < m_interactStartY - 68.0f)) ||
                (startedAtBot && (vel.y > 600.0f || naturalResting.y > m_interactStartY + 68.0f)))
            {
                const int dir = startedAtBot ? 1 : -1;
                m_lastDiscreteStepTime = std::chrono::steady_clock::now();
                CancelInertia();
                m_onDiscreteStep(dir);
                return;
            }
        }
    }

    if (m_wheelAnimating || absVy < 250.0f) { ResetMomentum(); if (m_onChanged) m_onChanged(m_state, false); return; }

    const auto now = std::chrono::steady_clock::now();
    const int sign = (vel.y > 0.0f) ? 1 : -1;
    const float dt = (m_lastFlingSign != 0) ? std::chrono::duration<float>(now - m_lastFlingTime).count() : 999.0f;
    m_lastFlingTime = now;

    if (sign != m_lastFlingSign || dt > 0.75f)
    {
        m_lastFlingSign = sign; m_scrollEnergy = 0.0f; SetScrollGain(1.0f, false);
    }
    else
    {
        const float docA = DocumentAccelFactor();
        const float cadence = std::clamp(0.45f / std::max(dt, 0.08f), 0.5f, 2.2f);
        const float velB = std::clamp(absVy / 2200.0f, 0.35f, 1.5f);
        m_scrollEnergy = std::min(1.0f, m_scrollEnergy * std::exp(-dt * 1.15f) + 0.24f * cadence * velB * docA);
        SetScrollGain(1.0f + 12.0f * (m_scrollEnergy * m_scrollEnergy * m_scrollEnergy), true);
    }
    if (m_onChanged) m_onChanged(m_state, false);
}

void ViewportController::HandleStateEntered(bool interacting, bool settled)
{
    m_state.isInteracting = interacting;
    if (settled)
    {
        m_state.isFastScrolling = false;
        m_wheelAnimating = false;
        m_inActiveTouchDrag = false;
        m_curveArmedThisSwipe = false;
        m_pinchedThisGesture = false;
        m_discreteSwipeDir = 0;
        m_discreteStepsThisGesture = 0;

        const float cx = ClampScrollX(m_state.scrollX, m_state.zoom);
        const float cy = ClampScrollY(m_state.scrollY, m_state.zoom);
        const bool needPosSync = m_tracker && (
            m_scaleClampedThisGesture ||
            std::abs(cx - m_state.scrollX) > 0.5f ||
            std::abs(cy - m_state.scrollY) > 0.5f ||
            (DiscreteFitsVertically(m_state.zoom) && std::abs(m_tracker.Position().y - cy) > 1.0f));
        if (needPosSync)
        {
            const bool fixScale = m_scaleClampedThisGesture;
            m_scaleClampedThisGesture = false;
            m_state.scrollX = cx; m_state.scrollY = cy; m_lastScrollY = cy;
            if (fixScale) m_tracker.TryUpdateScale(m_state.zoom, { 0.0f, 0.0f, 0.0f });
            m_tracker.TryUpdatePosition({ cx, cy, 0.0f });
        }
        if (m_lastFlingSign == 0 || std::chrono::duration<float>(std::chrono::steady_clock::now() - m_lastFlingTime).count() > 0.65f)
            ResetMomentum();
    }
    if (m_onChanged) m_onChanged(m_state, settled);
}

} // namespace brink
