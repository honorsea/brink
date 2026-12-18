#include "pch.h"
#include "ViewportController.h"

namespace brink
{

namespace comp = winrt::Microsoft::UI::Composition;
namespace interactions = winrt::Microsoft::UI::Composition::Interactions;
using winrt::Windows::Foundation::Numerics::float3;

struct ViewportController::TrackerOwner
    : winrt::implements<TrackerOwner, interactions::IInteractionTrackerOwner>
{
    explicit TrackerOwner(ViewportController* owner) : m_owner(owner) {}

    void Detach() noexcept { m_owner = nullptr; }

    void CustomAnimationStateEntered(
        interactions::InteractionTracker const&,
        interactions::InteractionTrackerCustomAnimationStateEnteredArgs const&)
    {
        if (m_owner)
        {
            m_owner->HandleStateEntered(true, false);
        }
    }

    void IdleStateEntered(
        interactions::InteractionTracker const&,
        interactions::InteractionTrackerIdleStateEnteredArgs const&)
    {
        if (m_owner)
        {
            m_owner->HandleStateEntered(false, true);
        }
    }

    void InertiaStateEntered(
        interactions::InteractionTracker const&,
        interactions::InteractionTrackerInertiaStateEnteredArgs const& args)
    {
        if (m_owner)
        {
            m_owner->HandleInertiaEntered(
                args.PositionVelocityInPixelsPerSecond(),
                args.NaturalRestingPosition());
        }
    }

    void InteractingStateEntered(
        interactions::InteractionTracker const&,
        interactions::InteractionTrackerInteractingStateEnteredArgs const&)
    {
        if (m_owner)
        {
            m_owner->HandleInteractingEntered();
        }
    }

    void RequestIgnored(
        interactions::InteractionTracker const&,
        interactions::InteractionTrackerRequestIgnoredArgs const&)
    {
    }

    void ValuesChanged(
        interactions::InteractionTracker const&,
        interactions::InteractionTrackerValuesChangedArgs const& args)
    {
        if (m_owner)
        {
            m_owner->HandleValuesChanged(args.Position(), args.Scale());
        }
    }

private:
    ViewportController* m_owner = nullptr;
};

ViewportController::ViewportController() = default;

ViewportController::~ViewportController()
{
    if (m_owner)
    {
        m_owner->Detach();
    }
}

void ViewportController::Initialize(
    winrt::Microsoft::UI::Xaml::UIElement const& hostElement,
    ChangedCallback onChanged)
{
    m_onChanged = std::move(onChanged);

    auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(hostElement);
    m_compositor = visual.Compositor();

    m_owner = winrt::make_self<TrackerOwner>(this);
    m_tracker = interactions::InteractionTracker::CreateWithOwner(m_compositor, *m_owner);
    m_tracker.MinScale(kMinZoom);
    m_tracker.MaxScale(kMaxZoom);

    // Fluid legacy-Edge-like inertia decay (0..1; closer to 1 stops faster, lower glides longer).
    m_tracker.PositionInertiaDecayRate(float3{ 0.92f, 0.92f, 0.92f });
    m_tracker.ScaleInertiaDecayRate(0.96f);

    // Bind MinPosition and MaxPosition on the compositor thread directly to tracker.Scale so
    // pinch-to-zoom focal point math and horizontal centering stay 100% locked at 120Hz with
    // zero UI-thread lag.
    m_boundsProps = m_compositor.CreatePropertySet();
    m_boundsProps.InsertScalar(L"contentW", 0.0f);
    m_boundsProps.InsertScalar(L"contentH", 0.0f);
    m_boundsProps.InsertScalar(L"viewW", 1.0f);
    m_boundsProps.InsertScalar(L"viewH", 1.0f);
    m_boundsProps.InsertScalar(L"scrollGain", 1.0f);

    auto minPosExpr = m_compositor.CreateExpressionAnimation(
        L"Vector3(Min(0.0, (props.contentW * tracker.Scale - props.viewW) * 0.5), 0.0, 0.0)");
    minPosExpr.SetReferenceParameter(L"props", m_boundsProps);
    minPosExpr.SetReferenceParameter(L"tracker", m_tracker);
    m_tracker.StartAnimation(L"MinPosition", minPosExpr);

    auto maxPosExpr = m_compositor.CreateExpressionAnimation(
        L"Vector3((props.contentW * tracker.Scale < props.viewW) ? "
        L"((props.contentW * tracker.Scale - props.viewW) * 0.5) : "
        L"(props.contentW * tracker.Scale - props.viewW), "
        L"Max(0.0, props.contentH * tracker.Scale - props.viewH), 0.0)");
    maxPosExpr.SetReferenceParameter(L"props", m_boundsProps);
    maxPosExpr.SetReferenceParameter(L"tracker", m_tracker);
    m_tracker.StartAnimation(L"MaxPosition", maxPosExpr);

    m_tracker.TryUpdateScale(m_state.zoom, float3{ 0.0f, 0.0f, 0.0f });

    m_source = interactions::VisualInteractionSource::Create(visual);
    m_source.PositionXSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.PositionYSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.ScaleSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.PositionXChainingMode(interactions::InteractionChainingMode::Never);
    m_source.PositionYChainingMode(interactions::InteractionChainingMode::Never);
    // CapableTouchpadOnly routes touchscreen & Precision Touchpad to InteractionTracker while
    // letting discrete mouse wheel hit OnPointerWheelChanged for velocity-accelerated scrolling.
    m_source.ManipulationRedirectionMode(
        interactions::VisualInteractionSourceRedirectionMode::CapableTouchpadOnly);
    m_source.IsPositionXRailsEnabled(false);
    m_source.IsPositionYRailsEnabled(false);

    // Compositor-native "gas pedal" multiplier on DeltaPosition.Y:
    // Amplifies both drag and native inertia velocity directly inside VisualInteractionSource
    // WITHOUT calling TryUpdatePositionWithAdditionalVelocity, so Precision Touchpad 2-finger
    // rest-to-stop and touchscreen tap-to-stop work 100% instantly and natively!
    // Automatically drops to 1.0x when overscrolling past document edges.
    auto gainMod = interactions::CompositionConditionalValue::Create(m_compositor);
    auto gainCond = m_compositor.CreateExpressionAnimation(
        L"tracker.Position.Y >= 0.0 && tracker.Position.Y <= tracker.MaxPosition.Y && props.scrollGain > 1.0");
    gainCond.SetReferenceParameter(L"tracker", m_tracker);
    gainCond.SetReferenceParameter(L"props", m_boundsProps);
    gainMod.Condition(gainCond);

    auto gainVal = m_compositor.CreateExpressionAnimation(L"source.DeltaPosition.Y * props.scrollGain");
    gainVal.SetReferenceParameter(L"source", m_source);
    gainVal.SetReferenceParameter(L"props", m_boundsProps);
    gainMod.Value(gainVal);

    std::vector<interactions::CompositionConditionalValue> yModifiers;
    yModifiers.push_back(gainMod);
    m_source.ConfigureDeltaPositionYModifiers(yModifiers);

    m_tracker.InteractionSources().Add(m_source);
    UpdateBounds();
}

void ViewportController::SetContentSize(float contentWidthPt, float contentHeightPt)
{
    m_contentWidthPt = std::max(0.0f, contentWidthPt);
    m_contentHeightPt = std::max(0.0f, contentHeightPt);
    UpdateBounds();
}

void ViewportController::SetViewportSize(float widthDip, float heightDip, float dpiScale)
{
    m_state.viewportWidthDip = std::max(0.0f, widthDip);
    m_state.viewportHeightDip = std::max(0.0f, heightDip);
    m_state.dpiScale = std::max(0.5f, dpiScale);
    UpdateBounds();

    if (m_tracker && !m_state.isInteracting && m_contentWidthPt > 0.0f)
    {
        const float clampedX = ClampScrollX(m_state.scrollX, m_state.zoom);
        const float clampedY = ClampScrollY(m_state.scrollY, m_state.zoom);
        m_state.scrollX = clampedX;
        m_state.scrollY = clampedY;
        m_tracker.TryUpdatePosition(float3{ clampedX, clampedY, 0.0f });
    }
}

void ViewportController::UpdateBounds()
{
    if (!m_boundsProps)
    {
        return;
    }

    m_boundsProps.InsertScalar(L"contentW", m_contentWidthPt);
    m_boundsProps.InsertScalar(L"contentH", m_contentHeightPt);
    m_boundsProps.InsertScalar(L"viewW", std::max(1.0f, m_state.viewportWidthDip));
    m_boundsProps.InsertScalar(L"viewH", std::max(1.0f, m_state.viewportHeightDip));
}

void ViewportController::SetScrollGain(float gain)
{
    gain = std::clamp(gain, 1.0f, 80.0f);
    if (std::abs(gain - m_scrollGain) > 0.01f)
    {
        m_scrollGain = gain;
        if (m_boundsProps)
        {
            m_boundsProps.InsertScalar(L"scrollGain", m_scrollGain);
        }
    }
}

float ViewportController::MinScrollX(float zoom) const noexcept
{
    const float scaledW = m_contentWidthPt * zoom;
    if (scaledW < m_state.viewportWidthDip)
    {
        return (scaledW - m_state.viewportWidthDip) * 0.5f;
    }
    return 0.0f;
}

float ViewportController::MaxScrollX(float zoom) const noexcept
{
    const float scaledW = m_contentWidthPt * zoom;
    if (scaledW < m_state.viewportWidthDip)
    {
        return (scaledW - m_state.viewportWidthDip) * 0.5f;
    }
    return scaledW - m_state.viewportWidthDip;
}

float ViewportController::ClampScrollX(float x, float zoom) const noexcept
{
    return std::clamp(x, MinScrollX(zoom), MaxScrollX(zoom));
}

float ViewportController::ClampScrollY(float y, float zoom) const noexcept
{
    const float maxY = std::max(0.0f, m_contentHeightPt * zoom - m_state.viewportHeightDip);
    return std::clamp(y, 0.0f, maxY);
}

float ViewportController::DocumentAccelScale() const noexcept
{
    const float viewH = std::max(1.0f, m_state.viewportHeightDip);
    const float screens = (m_contentHeightPt * m_state.zoom) / viewH;
    // Short docs (<= 8 screens) stay calm and precise (scale ~0);
    // long docs (e.g. 500-page PDF ~550 screens) unlock deep progressive fling acceleration (~6.5).
    if (screens <= 8.0f)
    {
        return 0.0f;
    }
    return std::clamp(std::log2(screens / 8.0f), 0.0f, 6.5f);
}

void ViewportController::SetZoomAndScroll(float zoom, float scrollX, float scrollY, bool animate)
{
    zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    m_state.zoom = zoom;
    UpdateBounds();

    const float clampedX = ClampScrollX(scrollX, zoom);
    const float clampedY = ClampScrollY(scrollY, zoom);

    m_state.scrollX = clampedX;
    m_state.scrollY = clampedY;
    m_wheelAnimating = false;

    if (!m_tracker)
    {
        return;
    }

    m_tracker.TryUpdateScale(zoom, float3{ m_state.viewportWidthDip * 0.5f, m_state.viewportHeightDip * 0.5f, 0.0f });
    if (animate)
    {
        auto anim = m_compositor.CreateVector3KeyFrameAnimation();
        auto easing = m_compositor.CreateCubicBezierEasingFunction({ 0.22f, 1.0f }, { 0.36f, 1.0f });
        anim.InsertKeyFrame(1.0f, float3{ clampedX, clampedY, 0.0f }, easing);
        anim.Duration(std::chrono::milliseconds(160));
        m_tracker.TryUpdatePositionWithAnimation(anim);
    }
    else
    {
        m_tracker.TryUpdatePosition(float3{ clampedX, clampedY, 0.0f });
    }
}

void ViewportController::ZoomAroundPoint(float newZoom, float focalXDip, float focalYDip)
{
    const float oldZoom = std::max(0.05f, m_state.zoom);
    newZoom = std::clamp(newZoom, kMinZoom, kMaxZoom);
    if (std::abs(newZoom - oldZoom) < 0.0005f)
    {
        return;
    }

    // Preserve document point under focal point F: P' = (s' / s) * (P + F) - F
    // Because centering is encoded directly in [MinScrollX, MaxScrollX], this matches
    // InteractionTracker's exact coordinate space with zero offset drift.
    const float ratio = newZoom / oldZoom;
    const float newScrollX = ClampScrollX(ratio * (m_state.scrollX + focalXDip) - focalXDip, newZoom);
    const float newScrollY = ClampScrollY(ratio * (m_state.scrollY + focalYDip) - focalYDip, newZoom);

    m_state.zoom = newZoom;
    m_state.scrollX = newScrollX;
    m_state.scrollY = newScrollY;
    m_wheelAnimating = false;

    if (m_tracker)
    {
        m_tracker.TryUpdateScale(newZoom, float3{ focalXDip, focalYDip, 0.0f });
        m_tracker.TryUpdatePosition(float3{ newScrollX, newScrollY, 0.0f });
    }

    if (m_onChanged)
    {
        m_onChanged(m_state, true);
    }
}

void ViewportController::ScrollBy(float deltaXDip, float deltaYDip, bool animate)
{
    if (!m_tracker)
    {
        return;
    }

    const float baseY = m_wheelAnimating ? m_pendingWheelTargetY : m_state.scrollY;
    const float targetX = ClampScrollX(m_state.scrollX + deltaXDip, m_state.zoom);
    const float targetY = ClampScrollY(baseY + deltaYDip, m_state.zoom);

    if (animate)
    {
        m_pendingWheelTargetY = targetY;
        m_wheelAnimating = true;

        auto anim = m_compositor.CreateVector3KeyFrameAnimation();
        auto easing = m_compositor.CreateCubicBezierEasingFunction({ 0.16f, 1.0f }, { 0.30f, 1.0f });
        anim.InsertKeyFrame(1.0f, float3{ targetX, targetY, 0.0f }, easing);
        anim.Duration(std::chrono::milliseconds(220));
        m_tracker.TryUpdatePositionWithAnimation(anim);
    }
    else
    {
        m_wheelAnimating = false;
        m_tracker.TryUpdatePosition(float3{ targetX, targetY, 0.0f });
    }
}

void ViewportController::ScrollToY(float targetYDip, bool animate)
{
    if (!m_tracker)
    {
        return;
    }

    const float clampedY = ClampScrollY(targetYDip, m_state.zoom);
    m_wheelAnimating = false;

    if (animate)
    {
        auto anim = m_compositor.CreateVector3KeyFrameAnimation();
        auto easing = m_compositor.CreateCubicBezierEasingFunction({ 0.22f, 1.0f }, { 0.36f, 1.0f });
        anim.InsertKeyFrame(1.0f, float3{ m_state.scrollX, clampedY, 0.0f }, easing);
        anim.Duration(std::chrono::milliseconds(180));
        m_tracker.TryUpdatePositionWithAnimation(anim);
    }
    else
    {
        m_tracker.TryUpdatePosition(float3{ m_state.scrollX, clampedY, 0.0f });
    }
}

void ViewportController::CancelInertia()
{
    if (!m_tracker)
    {
        return;
    }
    m_wheelAnimating = false;
    m_flingStreak = 0.0f;
    m_lastFlingSign = 0;
    SetScrollGain(1.0f);
    m_tracker.TryUpdatePosition(m_tracker.Position());
}

void ViewportController::OnPointerPressed(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    if (!m_source)
    {
        return;
    }

    const auto deviceType = args.Pointer().PointerDeviceType();

    // Automatic palm rejection foundation:
    // Touch routes directly to InteractionTracker (pan/zoom + chained fast-swipe acceleration;
    // resting a finger cancels inertia natively). Pen/Mouse cancel inertia immediately.
    if (deviceType == winrt::Microsoft::UI::Input::PointerDeviceType::Touch)
    {
        try
        {
            m_source.TryRedirectForManipulation(args.GetCurrentPoint(nullptr));
        }
        catch (...)
        {
        }
    }
    else
    {
        CancelInertia();
    }
}

void ViewportController::OnPointerWheelChanged(
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args,
    winrt::Microsoft::UI::Xaml::UIElement const& relativeTo)
{
    auto point = args.GetCurrentPoint(relativeTo);
    auto props = point.Properties();
    const int32_t delta = props.MouseWheelDelta();
    if (delta == 0)
    {
        return;
    }

    const auto modifiers = args.KeyModifiers();
    const bool ctrlDown = (modifiers & winrt::Windows::System::VirtualKeyModifiers::Control) !=
                          winrt::Windows::System::VirtualKeyModifiers::None;
    const bool shiftDown = (modifiers & winrt::Windows::System::VirtualKeyModifiers::Shift) !=
                           winrt::Windows::System::VirtualKeyModifiers::None;

    if (ctrlDown)
    {
        const float factor = std::pow(1.12f, static_cast<float>(delta) / 120.0f);
        const auto pos = point.Position();
        ZoomAroundPoint(m_state.zoom * factor, pos.X, pos.Y);
    }
    else if (m_tracker)
    {
        // Velocity-based wheel scrolling with rapid-flick acceleration and native
        // InteractionTracker overscroll rubber-band bounce at document edges.
        const auto now = std::chrono::steady_clock::now();
        const int sign = (delta > 0) ? 1 : -1;
        const auto elapsedMs = (m_lastWheelSign != 0)
            ? std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastWheelTime).count()
            : 1000LL;

        if (sign != m_lastWheelSign)
        {
            // Instant reversal engages brakes cleanly without fighting old momentum.
            CancelInertia();
            m_wheelStreak = 0.0f;
        }
        else if (elapsedMs <= 320)
        {
            // Rapid consecutive wheel notches stack velocity like a gas pedal.
            m_wheelStreak = std::min(16.0f, m_wheelStreak + 1.0f);
        }
        else
        {
            m_wheelStreak = std::max(0.0f, m_wheelStreak - 3.0f);
        }

        m_lastWheelTime = now;
        m_lastWheelSign = sign;

        const float notches = static_cast<float>(delta) / 120.0f;
        const float docScale = DocumentAccelScale();
        // Single notch is always calm/precise (~1.0x). Sustained rapid wheel spinning
        // compounds speed smoothly on long PDFs while staying controlled on short PDFs.
        const float s = m_wheelStreak;
        const float accel = 1.0f + (0.28f + 0.22f * docScale) * s +
                            (0.055f * docScale) * s * s;
        const float maxY = std::max(0.0f, m_contentHeightPt * m_state.zoom - m_state.viewportHeightDip);
        const float maxImpulse = std::max(8000.0f, maxY * 0.9f);
        const float velocity = std::clamp(-notches * 420.0f * accel, -maxImpulse, maxImpulse);

        m_wheelAnimating = false;
        if (shiftDown || props.IsHorizontalMouseWheel())
        {
            m_tracker.TryUpdatePositionWithAdditionalVelocity(float3{ velocity, 0.0f, 0.0f });
        }
        else
        {
            m_tracker.TryUpdatePositionWithAdditionalVelocity(float3{ 0.0f, velocity, 0.0f });
        }
    }

    args.Handled(true);
}

void ViewportController::HandleValuesChanged(float3 position, float scale)
{
    const float prevY = m_state.scrollY;
    m_state.zoom = std::clamp(scale, kMinZoom, kMaxZoom);

    // Do NOT hard-clamp position here: allow InteractionTracker's native rubber-band
    // overscroll into the blank area above Page 1 / below the last page and elastic settle-back.
    // Centering is handled atomically on the compositor thread via MinPosition/MaxPosition expressions.
    m_state.scrollX = position.x;
    m_state.scrollY = position.y;

    // Live direction check during active touch/touchpad drag:
    // If the user reverses direction mid-chain, immediately drop back to 1st gear (1.0x)
    // so fine adjustment in the opposite direction is 100% precise.
    if (m_inActiveTouchDrag && !m_gearShiftedThisSwipe && m_lastFlingSign != 0)
    {
        const float dy = position.y - m_interactStartY;
        if (std::abs(dy) >= 3.0f)
        {
            const int dragSign = (dy > 0.0f) ? 1 : -1;
            const auto now = std::chrono::steady_clock::now();
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - m_lastFlingTime).count();

            if (dragSign == m_lastFlingSign && elapsedMs <= 1250)
            {
                // Consecutive same-direction swipe: shift up a gear directly on the compositor!
                const float docScale = DocumentAccelScale();
                if (docScale > 0.01f)
                {
                    m_flingStreak = std::min(7.0f, m_flingStreak + 1.0f);
                    // Short docs stay at 1.0x; 500-page PDF (docScale ~6.0) shifts:
                    // Swipe 2: ~3.2x -> Swipe 3: ~8x -> Swipe 4: ~16x -> Swipe 5: ~28x -> Swipe 6: ~46x -> Swipe 7: ~70x!
                    const float s = m_flingStreak;
                    const float gain = 1.0f + (0.35f * docScale) * s + (0.20f * docScale) * s * s;
                    SetScrollGain(gain);
                }
            }
            else
            {
                // Reversed direction or waited too long: reset cleanly to 1st gear (1.0x).
                m_flingStreak = 0.0f;
                m_lastFlingSign = 0;
                SetScrollGain(1.0f);
            }
            m_gearShiftedThisSwipe = true;
        }
    }
    else if (m_inActiveTouchDrag && m_scrollGain > 1.0f)
    {
        // If user reverses mid-stroke after already shifting up, engage 1st gear immediately.
        const float stepDy = position.y - prevY;
        if (m_lastFlingSign != 0 && ((stepDy > 6.0f && m_lastFlingSign < 0) || (stepDy < -6.0f && m_lastFlingSign > 0)))
        {
            m_flingStreak = 0.0f;
            m_lastFlingSign = 0;
            SetScrollGain(1.0f);
        }
    }

    if (m_onChanged)
    {
        m_onChanged(m_state, false);
    }
}

void ViewportController::HandleInertiaEntered(float3 velocityPxPerSec, float3 /*naturalRestingPos*/)
{
    m_state.isInteracting = true;
    m_inActiveTouchDrag = false;

    const float vy = velocityPxPerSec.y;
    if (std::abs(vy) >= 120.0f)
    {
        m_lastFlingSign = (vy > 0.0f) ? 1 : -1;
        m_lastFlingTime = std::chrono::steady_clock::now();
    }
    else
    {
        // Resting fingers / slow release: reset to 1st gear.
        m_flingStreak = 0.0f;
        m_lastFlingSign = 0;
        SetScrollGain(1.0f);
    }
}

void ViewportController::HandleInteractingEntered()
{
    m_state.isInteracting = true;
    // Entering active touch/touchpad drag: start at 1.0x until 3 DIPs of motion confirms
    // same-direction continuation (so resting fingers or reversing NEVER jumps!).
    m_inActiveTouchDrag = true;
    m_gearShiftedThisSwipe = false;
    m_interactStartY = m_state.scrollY;
    SetScrollGain(1.0f);
}

void ViewportController::HandleStateEntered(bool interacting, bool settled)
{
    m_state.isInteracting = interacting;
    if (settled)
    {
        m_wheelAnimating = false;
        m_inActiveTouchDrag = false;
        m_gearShiftedThisSwipe = false;
        m_flingStreak = 0.0f;
        m_lastFlingSign = 0;
        SetScrollGain(1.0f);
    }
    if (m_onChanged && settled)
    {
        m_onChanged(m_state, true);
    }
}

} // namespace brink
