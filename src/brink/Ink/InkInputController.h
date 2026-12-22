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
#include <optional>
#include <vector>

namespace brink
{

struct ForwardedPenEvent
{
    enum class Kind : uint8_t { Press = 0, Move, Release, Cancel };
    Kind kind = Kind::Press;
    uint32_t pointerId = 0;
    float xDip = 0.0f, yDip = 0.0f;
    bool isBarrelButton = false;
};

// Thread 3: Off-UI-thread independent stylus input into Direct2D ID2D1Ink, shared UI Mouse/Touch
// drawing/erasing, GoodNotes-style Hold-to-Snap Auto-Shape (0% idle CPU), and transparent stylus
// forwarding to UI-thread tools (Select/Pan, SmartText Highlighter, Shapes, TextBox, StickyNote).
class InkInputController
{
public:
    struct Callbacks
    {
        std::function<void()> onStrokeStarted;
        std::function<void()> onAnnotationsChanged;
        std::function<void()> onFirstStylusAutoMarkup;
        std::function<void(const ForwardedPenEvent&)> onForwardedPenEvent;
    };

    InkInputController() = default;
    ~InkInputController();
    InkInputController(const InkInputController&) = delete;
    InkInputController& operator=(const InkInputController&) = delete;

    void Initialize(winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
                    GraphicsDevice& graphics, TileRenderer& renderer, AnnotationStore& store,
                    Callbacks callbacks);
    void Shutdown();

    void UpdateViewportState(const ViewportState& vp) noexcept;
    void UpdateToolSettings(const InkToolSettings& settings) noexcept;
    void SetAutoMarkupOnFirstPen(bool enabled) noexcept;
    void SetActiveStore(AnnotationStore* store);

    bool HandleUiPointerPressed(winrt::Microsoft::UI::Xaml::UIElement const& rel, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    bool HandleUiPointerMoved(winrt::Microsoft::UI::Xaml::UIElement const& rel, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    bool HandleUiPointerReleased(winrt::Microsoft::UI::Xaml::UIElement const& rel, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void HandleUiPointerCaptureLost(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);

private:
    enum class ActiveOp : uint8_t { None = 0, Inking, WholeStrokeErasing, PrecisionErasing };

    struct ActiveGesture
    {
        ActiveOp op = ActiveOp::None;
        uint32_t pointerId = 0, pageIndex = 0;
        float lastPageXPt = 0.0f, lastPageYPt = 0.0f;
        float anchorXPt = 0.0f, anchorYPt = 0.0f;
        float eraserRadiusPt = 10.0f;
        bool fromPen = false;
        bool snappedDragStarted = false;
        InkStrokeKind inkKind = InkStrokeKind::Pen;
        InkColor strokeColor{};
        float strokeWidthPt = 2.0f;
        std::vector<InkPoint> rawPoints;
        std::optional<ShapeAnnot> snappedShape;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer holdTimer{ nullptr };
    };

    static bool IsDrawableInkTool(const InkToolSettings& s) noexcept;
    void OnIndependentPointerPressed(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args);
    void OnIndependentPointerMoved(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args);
    void OnIndependentPointerReleased(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args);
    void OnIndependentPointerCaptureLost(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args);

    bool BeginGesture(ActiveGesture& g, uint32_t pid, float xDip, float yDip, float pressure,
                      bool isHardwareEraser, bool isPen, winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dq);
    void ContinueGesturePoints(ActiveGesture& g, const winrt::Windows::Foundation::Collections::IVector<winrt::Microsoft::UI::Input::PointerPoint>& rawPts);
    void EndGesture(ActiveGesture& g, bool commit);
    void ArmAutoShapeTimerLocked(ActiveGesture& g, winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dq);
    void StopAutoShapeTimerLocked(ActiveGesture& g);
    void OnAutoShapeHoldFired(bool isPen);

    GraphicsDevice* m_graphics = nullptr;
    TileRenderer* m_renderer = nullptr;
    AnnotationStore* m_store = nullptr;
    Callbacks m_callbacks{};

    mutable std::mutex m_sharedMutex;
    ViewportState m_viewportState{};
    InkToolSettings m_settings{};
    std::atomic<bool> m_autoMarkupOnFirstPen{ false };

    winrt::Microsoft::UI::Dispatching::DispatcherQueueController m_inkDispatcherController{ nullptr };
    winrt::Microsoft::UI::Input::InputPointerSource m_inputSource{ nullptr };
    winrt::event_token m_pressedToken{}, m_movedToken{}, m_releasedToken{}, m_captureLostToken{};
    std::atomic<bool> m_shuttingDown{ false };

    std::mutex m_gestureMutex;
    ActiveGesture m_penGesture{};
    ActiveGesture m_uiGesture{};
    uint32_t m_forwardedPenId = 0;
};

} // namespace brink
