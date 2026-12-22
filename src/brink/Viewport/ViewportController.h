#pragma once

#include "Graphics\TileRenderer.h"

#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Composition.Interactions.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>

#include <chrono>
#include <functional>

namespace brink
{

// Compositor-thread inertial scrolling, focal-point pinch-to-zoom, horizontal rails/X-lock,
// discrete single/spread/multi-page stepping, and smooth mouse-wheel scrolling via InteractionTracker.
class ViewportController
{
public:
    using ChangedCallback = std::function<void(const ViewportState& state, bool settled)>;
    using DiscreteStepCallback = std::function<void(int deltaPages)>;

    static constexpr float kMinZoom = 0.10f;
    static constexpr float kMaxZoom = 8.0f;

    ViewportController();
    ~ViewportController();
    ViewportController(const ViewportController&) = delete;
    ViewportController& operator=(const ViewportController&) = delete;

    void Initialize(winrt::Microsoft::UI::Xaml::UIElement const& hostElement, ChangedCallback onChanged);
    void Shutdown();

    void SetContentSize(float contentWidthPt, float contentHeightPt);
    void SetViewportSize(float widthDip, float heightDip, float dpiScale);
    void SetLeftInset(float leftInsetDip, bool animate = true);
    void SetDiscretePageMode(bool enabled, DiscreteStepCallback onStep = nullptr);

    void SetZoomAndScroll(float zoom, float scrollX, float scrollY, bool animate = false);
    void SetZoomCentered(float zoom, float scrollY, bool animate = false);
    void ZoomAroundPoint(float newZoom, float focalXDip, float focalYDip);
    void ScrollBy(float deltaXDip, float deltaYDip, bool animate = true);
    void ScrollToY(float targetYDip, bool animate = true);
    void CancelInertia();

    const ViewportState& State() const noexcept { return m_state; }
    float LeftInsetDip() const noexcept { return m_leftInsetDip; }
    float EffectiveWidthDip() const noexcept { return std::max(1.0f, m_state.viewportWidthDip - m_leftInsetDip); }
    float CenterScrollX(float zoom) const noexcept;
    float MinScrollX(float zoom) const noexcept;
    float MaxScrollX(float zoom) const noexcept;
    float MinScrollY(float zoom) const noexcept;
    float MaxScrollY(float zoom) const noexcept;
    float ClampScrollX(float x, float zoom) const noexcept;
    float ClampScrollY(float y, float zoom) const noexcept;

    void OnPointerPressed(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void OnPointerWheelChanged(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args,
                               winrt::Microsoft::UI::Xaml::UIElement const& relativeTo);

    void HandleValuesChanged(winrt::Windows::Foundation::Numerics::float3 position, float scale);
    void HandleInertiaEntered(winrt::Windows::Foundation::Numerics::float3 velocity,
                              winrt::Windows::Foundation::Numerics::float3 naturalRestingPos);
    void HandleInteractingEntered();
    void HandleStateEntered(bool interacting, bool settled);

private:
    struct TrackerOwner;

    void UpdateBounds();
    void AnimatePositionTo(float x, float y, int durationMs);
    void SetScrollGain(float gain, bool smooth = true);
    void ResetMomentum();
    float DocumentAccelFactor() const noexcept;
    bool DiscreteFitsVertically(float zoom) const noexcept;

    winrt::Microsoft::UI::Composition::Compositor m_compositor{ nullptr };
    winrt::Microsoft::UI::Composition::Interactions::InteractionTracker m_tracker{ nullptr };
    winrt::Microsoft::UI::Composition::Interactions::VisualInteractionSource m_source{ nullptr };
    winrt::Microsoft::UI::Composition::CompositionPropertySet m_boundsProps{ nullptr };
    winrt::com_ptr<TrackerOwner> m_owner;

    ChangedCallback m_onChanged;
    DiscreteStepCallback m_onDiscreteStep;
    ViewportState m_state{};
    float m_leftInsetDip = 0.0f;
    float m_contentWidthPt = 0.0f, m_contentHeightPt = 0.0f;
    float m_pendingWheelTargetY = 0.0f;
    bool m_wheelAnimating = false;
    bool m_discreteMode = false;
    int m_discreteWheelAccum = 0;
    std::chrono::steady_clock::time_point m_lastDiscreteStepTime{};
    std::chrono::steady_clock::time_point m_lastScrollInsideTime{};

    // Discrete multi-page continuous touchpad/touch tracking
    float m_discreteAnchorY = 0.0f;
    float m_interactStartScale = 1.0f;
    int m_discreteSwipeDir = 0;
    int m_discreteStepsThisGesture = 0;
    bool m_pinchedThisGesture = false;
    bool m_suppressDiscreteVirtualCallback = false;

    // Unified momentum state for mouse wheel + touchpad/touch acceleration
    std::chrono::steady_clock::time_point m_lastWheelTime{}, m_lastFlingTime{}, m_lastValueTime{};
    int m_lastWheelSign = 0, m_lastFlingSign = 0;
    float m_wheelEnergy = 0.0f, m_scrollEnergy = 0.0f, m_scrollGain = 1.0f;
    float m_interactStartY = 0.0f, m_lastScrollY = 0.0f;
    bool m_inActiveTouchDrag = false, m_curveArmedThisSwipe = false;
    bool m_scaleClampedThisGesture = false;
};

} // namespace brink
