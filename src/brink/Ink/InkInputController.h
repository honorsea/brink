#pragma once

#include "Graphics\GraphicsDevice.h"
#include "Graphics\TileRenderer.h"
#include "AnnotationStore.h"
#include "InkTypes.h"

#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>

#include <atomic>
#include <functional>
#include <mutex>

namespace brink
{

// Thread 3: Off-UI-thread independent stylus input (SwapChainPanel::CreateCoreIndependentInputSource)
// draining GetIntermediatePoints() at 120-240Hz and streaming directly into Direct2D ID2D1Ink,
// plus shared ink/eraser gesture handling for optional Touch/Mouse drawing mode.
class InkInputController
{
public:
    struct Callbacks
    {
        std::function<void()> onStrokeStarted;      // Cancel viewport inertia on UI thread
        std::function<void()> onAnnotationsChanged; // Refresh Undo/Redo/Dirty UI on UI thread
    };

    InkInputController() = default;
    ~InkInputController();

    InkInputController(const InkInputController&) = delete;
    InkInputController& operator=(const InkInputController&) = delete;

    void Initialize(
        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
        GraphicsDevice& graphics,
        TileRenderer& renderer,
        AnnotationStore& store,
        Callbacks callbacks);

    void Shutdown();

    void UpdateViewportState(const ViewportState& vp) noexcept;
    void UpdateToolSettings(const InkToolSettings& settings) noexcept;
    void SetActiveStore(AnnotationStore* store);
    InkToolSettings ToolSettings() const noexcept;

    // UI-thread pointer entrypoints used ONLY for Mouse / Touch when
    // drawWithTouchOrMouse == true and activeTool != Pan.
    // Returns true if the event was consumed by ink/eraser.
    bool HandleUiPointerPressed(
        winrt::Microsoft::UI::Xaml::UIElement const& relativeTo,
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    bool HandleUiPointerMoved(
        winrt::Microsoft::UI::Xaml::UIElement const& relativeTo,
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    bool HandleUiPointerReleased(
        winrt::Microsoft::UI::Xaml::UIElement const& relativeTo,
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void HandleUiPointerCaptureLost(
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);

private:
    enum class ActiveOp : uint8_t
    {
        None = 0,
        Inking = 1,
        WholeStrokeErasing = 2,
        PrecisionErasing = 3
    };

    struct ActiveGesture
    {
        ActiveOp op = ActiveOp::None;
        uint32_t pointerId = 0;
        uint32_t pageIndex = 0;
        float lastPageXPt = 0.0f;
        float lastPageYPt = 0.0f;
        float eraserRadiusPt = 10.0f;
        bool fromPen = false;
    };

    void OnIndependentPointerPressed(
        winrt::Microsoft::UI::Input::InputPointerSource const& sender,
        winrt::Microsoft::UI::Input::PointerEventArgs const& args);
    void OnIndependentPointerMoved(
        winrt::Microsoft::UI::Input::InputPointerSource const& sender,
        winrt::Microsoft::UI::Input::PointerEventArgs const& args);
    void OnIndependentPointerReleased(
        winrt::Microsoft::UI::Input::InputPointerSource const& sender,
        winrt::Microsoft::UI::Input::PointerEventArgs const& args);
    void OnIndependentPointerCaptureLost(
        winrt::Microsoft::UI::Input::InputPointerSource const& sender,
        winrt::Microsoft::UI::Input::PointerEventArgs const& args);

    bool BeginGesture(
        ActiveGesture& gesture,
        uint32_t pointerId,
        float xDip,
        float yDip,
        float pressure,
        bool isHardwareEraser,
        bool isPen);

    void ContinueGesturePoints(
        ActiveGesture& gesture,
        const winrt::Windows::Foundation::Collections::IVector<winrt::Microsoft::UI::Input::PointerPoint>& rawPts);

    void EndGesture(ActiveGesture& gesture, bool commit);

    GraphicsDevice* m_graphics = nullptr;
    TileRenderer* m_renderer = nullptr;
    AnnotationStore* m_store = nullptr;
    Callbacks m_callbacks{};

    mutable std::mutex m_sharedMutex;
    ViewportState m_viewportState{};
    InkToolSettings m_settings{};

    // Dedicated Thread 3 state (created via CreateOnDedicatedThread)
    winrt::Microsoft::UI::Dispatching::DispatcherQueueController m_inkDispatcherController{ nullptr };
    winrt::Microsoft::UI::Input::InputPointerSource m_inputSource{ nullptr };
    winrt::event_token m_pressedToken{};
    winrt::event_token m_movedToken{};
    winrt::event_token m_releasedToken{};
    winrt::event_token m_captureLostToken{};
    std::atomic<bool> m_shuttingDown{ false };

    // Separate gesture state for Thread 3 (Pen) and UI thread (Mouse/Touch), guarded by m_gestureMutex.
    std::mutex m_gestureMutex;
    ActiveGesture m_penGesture{};
    ActiveGesture m_uiGesture{};
};

} // namespace brink
