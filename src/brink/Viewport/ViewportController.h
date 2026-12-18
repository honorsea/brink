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

// Manages compositor-thread inertial scrolling, continuous focal-point pinch-to-zoom,
// instant inertia cancellation, and smooth mouse-wheel spring scrolling via InteractionTracker.
class ViewportController
{
public:
    using ChangedCallback = std::function<void(const ViewportState& state, bool settled)>;

    static constexpr float kMinZoom = 0.25f;
    static constexpr float kMaxZoom = 8.0f;

    ViewportController();
    ~ViewportController();

    ViewportController(const ViewportController&) = delete;
    ViewportController& operator=(const ViewportController&) = delete;

    void Initialize(
        winrt::Microsoft::UI::Xaml::UIElement const& hostElement,
        ChangedCallback onChanged);

    void SetContentSize(float contentWidthPt, float contentHeightPt);
    void SetViewportSize(float widthDip, float heightDip, float dpiScale);

    void SetZoomAndScroll(float zoom, float scrollX, float scrollY, bool animate = false);
    void ZoomAroundPoint(float newZoom, float focalXDip, float focalYDip);
    void ScrollBy(float deltaXDip, float deltaYDip, bool animate = true);
    void ScrollToY(float targetYDip, bool animate = true);
    void CancelInertia();

    const ViewportState& State() const noexcept { return m_state; }

    // Input hooks called from the SwapChainPanel event handlers.
    void OnPointerPressed(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void OnPointerWheelChanged(
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args,
        winrt::Microsoft::UI::Xaml::UIElement const& relativeTo);

    // Internal callbacks from IInteractionTrackerOwner.
    void HandleValuesChanged(
        winrt::Windows::Foundation::Numerics::float3 position,
        float scale);
    void HandleInertiaEntered(
        winrt::Windows::Foundation::Numerics::float3 velocityPxPerSec,
        winrt::Windows::Foundation::Numerics::float3 naturalRestingPos);
    void HandleInteractingEntered();
    void HandleStateEntered(bool interacting, bool settled);

private:
    struct TrackerOwner;

    void UpdateBounds();
    void SetScrollGain(float gain, bool smooth = true);
    float MinScrollX(float zoom) const noexcept;
    float MaxScrollX(float zoom) const noexcept;
    float ClampScrollX(float x, float zoom) const noexcept;
    float ClampScrollY(float y, float zoom) const noexcept;
    float DocumentAccelFactor() const noexcept;

    winrt::Microsoft::UI::Composition::Compositor m_compositor{ nullptr };
    winrt::Microsoft::UI::Composition::Interactions::InteractionTracker m_tracker{ nullptr };
    winrt::Microsoft::UI::Composition::Interactions::VisualInteractionSource m_source{ nullptr };
    winrt::Microsoft::UI::Composition::CompositionPropertySet m_boundsProps{ nullptr };
    winrt::com_ptr<TrackerOwner> m_owner;

    ChangedCallback m_onChanged;
    ViewportState m_state{};
    float m_contentWidthPt = 0.0f;
    float m_contentHeightPt = 0.0f;
    float m_pendingWheelTargetY = 0.0f;
    bool m_wheelAnimating = false;

    // Velocity-based discrete mouse-wheel acceleration state
    std::chrono::steady_clock::time_point m_lastWheelTime{};
    int m_lastWheelSign = 0;
    float m_wheelEnergy = 0.0f;

    // Smooth continuous acceleration curve for touchscreen & Precision Touchpad
    std::chrono::steady_clock::time_point m_lastFlingTime{};
    std::chrono::steady_clock::time_point m_lastValueTime{};
    int m_lastFlingSign = 0;
    float m_scrollEnergy = 0.0f; // Continuous [0..1] momentum energy
    float m_scrollGain = 1.0f;
    float m_interactStartY = 0.0f;
    bool m_inActiveTouchDrag = false;
    bool m_curveArmedThisSwipe = false;
};

} // namespace brink
