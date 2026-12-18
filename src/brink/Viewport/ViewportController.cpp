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
            m_owner->HandleStateEntered(true, false);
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

    // Fluid legacy-Edge-like inertia decay (fraction of velocity decayed per second: lower = silkier glide).
    m_tracker.PositionInertiaDecayRate(float3{ 0.965f, 0.965f, 0.965f });
    m_tracker.ScaleInertiaDecayRate(0.97f);

    m_tracker.TryUpdateScale(m_state.zoom, float3{ 0.0f, 0.0f, 0.0f });

    m_source = interactions::VisualInteractionSource::Create(visual);
    m_source.PositionXSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.PositionYSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.ScaleSourceMode(interactions::InteractionSourceMode::EnabledWithInertia);
    m_source.PositionXChainingMode(interactions::InteractionChainingMode::Never);
    m_source.PositionYChainingMode(interactions::InteractionChainingMode::Never);
    m_source.ManipulationRedirectionMode(
        interactions::VisualInteractionSourceRedirectionMode::CapableTouchpadAndPointerWheel);
    m_source.IsPositionXRailsEnabled(false);
    m_source.IsPositionYRailsEnabled(false);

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
}

void ViewportController::UpdateBounds()
{
    if (!m_tracker)
    {
        return;
    }

    const float maxX = std::max(0.0f, m_contentWidthPt * m_state.zoom - m_state.viewportWidthDip);
    const float maxY = std::max(0.0f, m_contentHeightPt * m_state.zoom - m_state.viewportHeightDip);

    // Allow elastic overscroll into blank margin above Page 1 and below the last page;
    // ConfigureOverscrollSprings() pulls the viewport smoothly back to [0, maxY].
    m_tracker.MinPosition(float3{ 0.0f, -kOverscrollDip, 0.0f });
    m_tracker.MaxPosition(float3{ maxX, maxY + kOverscrollDip, 0.0f });
    ConfigureOverscrollSprings(maxY);
}

void ViewportController::ConfigureOverscrollSprings(float maxY)
{
    if (!m_tracker || !m_compositor)
    {
        return;
    }

    // Top overscroll bounce-back spring: if resting above 0, carry velocity into blank space
    // and elastically settle back onto Page 1 (Y = 0).
    auto topCondition = m_compositor.CreateExpressionAnimation(L"this.Target.NaturalRestingPosition.Y < 0.0");
    auto topSpring = m_compositor.CreateSpringScalarAnimation();
    topSpring.FinalValue(0.0f);
    topSpring.DampingRatio(0.82f);
    topSpring.Period(std::chrono::milliseconds(90));
    auto topModifier = interactions::InteractionTrackerInertiaNaturalMotion::Create(m_compositor);
    topModifier.Condition(topCondition);
    topModifier.NaturalMotion(topSpring);

    // Bottom overscroll bounce-back spring: if resting past maxY, carry velocity into blank space
    // and elastically settle back onto the last page (Y = maxY).
    auto bottomCondition = m_compositor.CreateExpressionAnimation(L"this.Target.NaturalRestingPosition.Y > maxY");
    bottomCondition.SetScalarParameter(L"maxY", maxY);
    auto bottomSpring = m_compositor.CreateSpringScalarAnimation();
    bottomSpring.FinalValue(maxY);
    bottomSpring.DampingRatio(0.82f);
    bottomSpring.Period(std::chrono::milliseconds(90));
    auto bottomModifier = interactions::InteractionTrackerInertiaNaturalMotion::Create(m_compositor);
    bottomModifier.Condition(bottomCondition);
    bottomModifier.NaturalMotion(bottomSpring);

    std::vector<interactions::InteractionTrackerInertiaModifier> modifiers;
    modifiers.push_back(topModifier);
    modifiers.push_back(bottomModifier);
    m_tracker.ConfigurePositionYInertiaModifiers(modifiers);
}

float ViewportController::ClampScrollX(float x, float zoom) const noexcept
{
    const float maxX = std::max(0.0f, m_contentWidthPt * zoom - m_state.viewportWidthDip);
    return std::clamp(x, 0.0f, maxX);
}

float ViewportController::ClampScrollY(float y, float zoom) const noexcept
{
    const float maxY = std::max(0.0f, m_contentHeightPt * zoom - m_state.viewportHeightDip);
    return std::clamp(y, 0.0f, maxY);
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

    // Preserve document point under focal point F: T' = F - (s' / s) * (F - T)
    const float oldCenterOffsetX = std::max(0.0f, (m_state.viewportWidthDip - m_contentWidthPt * oldZoom) * 0.5f);
    const float newCenterOffsetX = std::max(0.0f, (m_state.viewportWidthDip - m_contentWidthPt * newZoom) * 0.5f);

    const float docX = (focalXDip - oldCenterOffsetX + m_state.scrollX) / oldZoom;
    const float docY = (focalYDip + m_state.scrollY) / oldZoom;

    const float newScrollX = ClampScrollX(docX * newZoom - (focalXDip - newCenterOffsetX), newZoom);
    const float newScrollY = ClampScrollY(docY * newZoom - focalYDip, newZoom);

    m_state.zoom = newZoom;
    m_state.scrollX = newScrollX;
    m_state.scrollY = newScrollY;
    m_wheelAnimating = false;

    UpdateBounds();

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
            // Instant reversal feels crisp without fighting old momentum.
            CancelInertia();
            m_wheelStreak = 0.0f;
        }
        else if (elapsedMs <= 260)
        {
            // Rapid consecutive wheel notches ramp up momentum smoothly (up to ~3.2x).
            m_wheelStreak = std::min(6.0f, m_wheelStreak + 1.0f);
        }
        else
        {
            m_wheelStreak = std::max(0.0f, m_wheelStreak - 2.0f);
        }

        m_lastWheelTime = now;
        m_lastWheelSign = sign;

        const float notches = static_cast<float>(delta) / 120.0f;
        const float accel = 1.0f + 0.36f * m_wheelStreak;
        // Base impulse ~420 DIP/s per notch -> ~125 DIP travel at 0.965 decay, scaling smoothly on fast flicks.
        const float velocity = -notches * 420.0f * accel;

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
    const bool scaleChanged = std::abs(scale - m_state.zoom) > 0.0005f;
    m_state.zoom = std::clamp(scale, kMinZoom, kMaxZoom);

    if (scaleChanged)
    {
        UpdateBounds();
    }

    // Do NOT hard-clamp position here: allow InteractionTracker's native rubber-band
    // overscroll into the blank area above Page 1 / below the last page and elastic settle-back.
    m_state.scrollX = position.x;
    m_state.scrollY = position.y;

    if (m_onChanged)
    {
        m_onChanged(m_state, false);
    }
}

void ViewportController::HandleInertiaEntered(float3 velocityPxPerSec, float3 /*naturalRestingPos*/)
{
    m_state.isInteracting = true;

    // Consecutive fast touch/touchpad swipe acceleration:
    // When flicking repeatedly in the same direction within 800ms, smoothly ramp up velocity
    // so you can rocket across long PDFs with natural momentum.
    if (m_canBoostNextInertia && m_tracker)
    {
        m_canBoostNextInertia = false;
        const float vy = velocityPxPerSec.y;
        const float absVy = std::abs(vy);

        if (absVy > 350.0f)
        {
            const auto now = std::chrono::steady_clock::now();
            const int sign = (vy > 0.0f) ? 1 : -1;
            const auto elapsedMs = (m_lastFlingSign != 0)
                ? std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastFlingTime).count()
                : 10000LL;

            if (sign == m_lastFlingSign && elapsedMs <= 850)
            {
                m_flingStreak = std::min(5.0f, m_flingStreak + 1.0f);
            }
            else
            {
                m_flingStreak = 0.0f;
            }

            m_lastFlingTime = now;
            m_lastFlingSign = sign;

            if (m_flingStreak >= 1.0f)
            {
                // Swipe 2: 1.55x, Swipe 3: 2.10x, Swipe 4: 2.65x, Swipe 5: 3.20x, Swipe 6: 3.75x
                const float extraFactor = 0.55f * m_flingStreak;
                const float maxY = std::max(0.0f, m_contentHeightPt * m_state.zoom - m_state.viewportHeightDip);
                // Only boost when we are not already overscrolling past the edge we're heading toward.
                const bool headingIntoTopEdge = (vy < 0.0f && m_state.scrollY <= 0.0f);
                const bool headingIntoBottomEdge = (vy > 0.0f && m_state.scrollY >= maxY);
                if (!headingIntoTopEdge && !headingIntoBottomEdge)
                {
                    m_tracker.TryUpdatePositionWithAdditionalVelocity(float3{ 0.0f, vy * extraFactor, 0.0f });
                }
            }
        }
        else
        {
            m_flingStreak = 0.0f;
            m_lastFlingSign = 0;
        }
    }
}

void ViewportController::HandleStateEntered(bool interacting, bool settled)
{
    m_state.isInteracting = interacting;
    if (interacting && !settled)
    {
        // A new user interaction started — arm fling boost for when they release into inertia.
        m_canBoostNextInertia = true;
    }
    if (settled)
    {
        m_wheelAnimating = false;
        m_canBoostNextInertia = false;
    }
    if (m_onChanged && settled)
    {
        m_onChanged(m_state, true);
    }
}

} // namespace brink
