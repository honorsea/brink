#include "pch.h"
#include "InkInputController.h"

namespace brink
{

namespace
{

float ExtractPressure(winrt::Microsoft::UI::Input::PointerPoint const& pt, bool isPen) noexcept
{
    if (!isPen)
    {
        return 0.5f;
    }
    const float raw = pt.Properties().Pressure();
    // Some digitizers report 0.0 on initial contact or unsupported devices; treat 0 as nominal 0.5.
    if (raw <= 0.001f)
    {
        return 0.5f;
    }
    return std::clamp(raw, 0.0f, 1.0f);
}

} // namespace

InkInputController::~InkInputController()
{
    Shutdown();
}

void InkInputController::Initialize(
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
    GraphicsDevice& graphics,
    TileRenderer& renderer,
    AnnotationStore& store,
    Callbacks callbacks)
{
    Shutdown();

    m_graphics = &graphics;
    m_renderer = &renderer;
    m_store = &store;
    m_callbacks = std::move(callbacks);
    m_shuttingDown.store(false, std::memory_order_release);

    // Spawn Thread 3: dedicated off-UI-thread DispatcherQueue hosting CreateCoreIndependentInputSource(Pen).
    // Touch and Mouse remain on the UI/Compositor paths so InteractionTracker keeps 100% native
    // 120Hz pinch-to-zoom, inertial scrolling, and Precision Touchpad 2-finger braking.
    m_inkDispatcherController = winrt::Microsoft::UI::Dispatching::DispatcherQueueController::CreateOnDedicatedThread();
    auto dq = m_inkDispatcherController.DispatcherQueue();

    dq.TryEnqueue([this, panel]()
    {
        if (m_shuttingDown.load(std::memory_order_acquire))
        {
            return;
        }

        // Elevate stylus thread slightly so 120-240Hz wet-ink frames never stall behind background work.
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

        try
        {
            m_inputSource = panel.CreateCoreIndependentInputSource(
                winrt::Microsoft::UI::Input::InputPointerSourceDeviceKinds::Pen);

            if (m_inputSource)
            {
                m_pressedToken = m_inputSource.PointerPressed({ this, &InkInputController::OnIndependentPointerPressed });
                m_movedToken = m_inputSource.PointerMoved({ this, &InkInputController::OnIndependentPointerMoved });
                m_releasedToken = m_inputSource.PointerReleased({ this, &InkInputController::OnIndependentPointerReleased });
                m_captureLostToken = m_inputSource.PointerCaptureLost({ this, &InkInputController::OnIndependentPointerCaptureLost });
            }
        }
        catch (...)
        {
            m_inputSource = nullptr;
        }
    });
}

void InkInputController::Shutdown()
{
    m_shuttingDown.store(true, std::memory_order_release);

    if (m_inkDispatcherController)
    {
        auto dq = m_inkDispatcherController.DispatcherQueue();
        HANDLE doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        bool enqueued = dq.TryEnqueue([this, doneEvent]()
        {
            if (m_inputSource)
            {
                if (m_pressedToken.value != 0)
                {
                    m_inputSource.PointerPressed(m_pressedToken);
                    m_pressedToken = {};
                }
                if (m_movedToken.value != 0)
                {
                    m_inputSource.PointerMoved(m_movedToken);
                    m_movedToken = {};
                }
                if (m_releasedToken.value != 0)
                {
                    m_inputSource.PointerReleased(m_releasedToken);
                    m_releasedToken = {};
                }
                if (m_captureLostToken.value != 0)
                {
                    m_inputSource.PointerCaptureLost(m_captureLostToken);
                    m_captureLostToken = {};
                }
                m_inputSource = nullptr;
            }
            if (doneEvent)
            {
                SetEvent(doneEvent);
            }
        });

        if (enqueued && doneEvent)
        {
            WaitForSingleObject(doneEvent, 1500);
        }
        if (doneEvent)
        {
            CloseHandle(doneEvent);
        }

        try
        {
            m_inkDispatcherController.ShutdownQueue();
        }
        catch (...)
        {
        }
        m_inkDispatcherController = nullptr;
    }

    {
        std::lock_guard lock(m_gestureMutex);
        m_penGesture = ActiveGesture{};
        m_uiGesture = ActiveGesture{};
    }

    m_graphics = nullptr;
    m_renderer = nullptr;
    m_store = nullptr;
}

void InkInputController::UpdateViewportState(const ViewportState& vp) noexcept
{
    std::lock_guard lock(m_sharedMutex);
    m_viewportState = vp;
}

void InkInputController::UpdateToolSettings(const InkToolSettings& settings) noexcept
{
    std::lock_guard lock(m_sharedMutex);
    m_settings = settings;
}

void InkInputController::SetActiveStore(AnnotationStore* store)
{
    std::lock_guard lock(m_gestureMutex);
    if (m_penGesture.op != ActiveOp::None)
    {
        EndGesture(m_penGesture, true);
    }
    if (m_uiGesture.op != ActiveOp::None)
    {
        EndGesture(m_uiGesture, true);
    }
    m_store = store;
}

InkToolSettings InkInputController::ToolSettings() const noexcept
{
    std::lock_guard lock(m_sharedMutex);
    return m_settings;
}

bool InkInputController::BeginGesture(
    ActiveGesture& gesture,
    uint32_t pointerId,
    float xDip,
    float yDip,
    float pressure,
    bool isHardwareEraser,
    bool isPen)
{
    if (!m_graphics || !m_renderer || !m_store || !m_renderer->HasDocument() || m_shuttingDown.load(std::memory_order_acquire))
    {
        return false;
    }

    ViewportState vp{};
    InkToolSettings settings{};
    {
        std::lock_guard lock(m_sharedMutex);
        vp = m_viewportState;
        settings = m_settings;
    }

    uint32_t pageIdx = 0;
    float pageXPt = 0.0f;
    float pageYPt = 0.0f;
    if (!m_renderer->HitTestPage(xDip, yDip, vp, pageIdx, pageXPt, pageYPt))
    {
        return false;
    }

    // Decide effective tool:
    // - Hardware pen tail eraser always erases (Precision if currently selected, else Whole-Stroke).
    // - Real Pen in Pan mode still writes immediately with lastInkKind (automatic palm rejection UX).
    InkTool effectiveTool = settings.activeTool;
    if (isHardwareEraser)
    {
        effectiveTool = (settings.activeTool == InkTool::PrecisionEraser)
            ? InkTool::PrecisionEraser
            : InkTool::WholeStrokeEraser;
    }
    else if (isPen && effectiveTool == InkTool::Pan)
    {
        effectiveTool = (settings.lastInkKind == InkStrokeKind::Highlighter)
            ? InkTool::Highlighter
            : InkTool::Pen;
    }

    if (effectiveTool == InkTool::Pan ||
        effectiveTool == InkTool::TextBox ||
        effectiveTool == InkTool::StickyNote ||
        effectiveTool == InkTool::Shape)
    {
        return false;
    }
    if (effectiveTool == InkTool::Highlighter &&
        settings.highlighterMode == HighlighterMode::SmartText)
    {
        return false;
    }

    if (m_callbacks.onStrokeStarted)
    {
        m_callbacks.onStrokeStarted();
    }

    gesture = ActiveGesture{};
    gesture.pointerId = pointerId;
    gesture.pageIndex = pageIdx;
    gesture.lastPageXPt = pageXPt;
    gesture.lastPageYPt = pageYPt;
    gesture.eraserRadiusPt = settings.eraserRadiusPt;
    gesture.fromPen = isPen;

    if (effectiveTool == InkTool::WholeStrokeEraser || effectiveTool == InkTool::PrecisionEraser)
    {
        gesture.op = (effectiveTool == InkTool::PrecisionEraser)
            ? ActiveOp::PrecisionErasing
            : ActiveOp::WholeStrokeErasing;

        m_store->BeginEraseGesture();
        if (gesture.op == ActiveOp::WholeStrokeErasing)
        {
            m_store->ApplyWholeStrokeErase(pageIdx, pageXPt, pageYPt, pageXPt, pageYPt, gesture.eraserRadiusPt);
        }
        else
        {
            m_store->ApplyPrecisionErase(pageIdx, pageXPt, pageYPt, pageXPt, pageYPt, gesture.eraserRadiusPt);
        }

        m_renderer->SetEraserCursor(true, xDip, yDip, gesture.eraserRadiusPt * vp.zoom);
        m_renderer->Render(*m_graphics, vp);
        return true;
    }

    // Inking (Pen or Freehand Highlighter)
    gesture.op = ActiveOp::Inking;
    const InkStrokeKind kind = (effectiveTool == InkTool::Highlighter)
        ? InkStrokeKind::Highlighter
        : InkStrokeKind::Pen;
    const InkColor color = (kind == InkStrokeKind::Highlighter)
        ? settings.highlighterColor
        : settings.penColor;
    const float widthPt = (kind == InkStrokeKind::Highlighter)
        ? settings.highlighterWidthPt
        : settings.penWidthPt;
    const bool pressureOn = settings.pressureSensitive && (kind == InkStrokeKind::Pen) && isPen;

    m_renderer->BeginWetStroke(
        *m_graphics,
        pageIdx,
        kind,
        color,
        widthPt,
        pressureOn,
        InkPoint{ pageXPt, pageYPt, pressureOn ? pressure : 0.5f });
    m_renderer->Render(*m_graphics, vp);
    return true;
}

void InkInputController::ContinueGesturePoints(
    ActiveGesture& gesture,
    const winrt::Windows::Foundation::Collections::IVector<winrt::Microsoft::UI::Input::PointerPoint>& rawPts)
{
    if (gesture.op == ActiveOp::None || !m_graphics || !m_renderer || !m_store || m_shuttingDown.load(std::memory_order_acquire))
    {
        return;
    }

    const uint32_t count = rawPts ? rawPts.Size() : 0;
    if (count == 0)
    {
        return;
    }

    ViewportState vp{};
    bool pressureSetting = true;
    {
        std::lock_guard lock(m_sharedMutex);
        vp = m_viewportState;
        pressureSetting = m_settings.pressureSensitive;
    }

    if (gesture.op == ActiveOp::Inking)
    {
        std::vector<InkPoint> batch;
        batch.reserve(count);

        // GetIntermediatePoints() returns newest-first -> iterate backwards for chronological order!
        for (int32_t i = static_cast<int32_t>(count) - 1; i >= 0; --i)
        {
            auto pt = rawPts.GetAt(static_cast<uint32_t>(i));
            const auto pos = pt.Position();
            float pageXPt = 0.0f;
            float pageYPt = 0.0f;
            if (m_renderer->CanvasDipToPagePt(gesture.pageIndex, pos.X, pos.Y, vp, pageXPt, pageYPt))
            {
                const float p = (pressureSetting && gesture.fromPen)
                    ? ExtractPressure(pt, true)
                    : 0.5f;
                batch.push_back(InkPoint{ pageXPt, pageYPt, p });
            }
        }

        if (!batch.empty())
        {
            m_renderer->AppendWetPoints(*m_graphics, batch.data(), batch.size());
            m_renderer->Render(*m_graphics, vp);
        }
        return;
    }

    // Erasing: process each chronological segment as a swept capsule so fast swipes never skip gaps.
    float lastXDip = 0.0f;
    float lastYDip = 0.0f;
    for (int32_t i = static_cast<int32_t>(count) - 1; i >= 0; --i)
    {
        auto pt = rawPts.GetAt(static_cast<uint32_t>(i));
        const auto pos = pt.Position();
        lastXDip = pos.X;
        lastYDip = pos.Y;

        uint32_t hitPage = gesture.pageIndex;
        float pageXPt = 0.0f;
        float pageYPt = 0.0f;
        if (!m_renderer->HitTestPage(pos.X, pos.Y, vp, hitPage, pageXPt, pageYPt))
        {
            if (!m_renderer->CanvasDipToPagePt(gesture.pageIndex, pos.X, pos.Y, vp, pageXPt, pageYPt))
            {
                continue;
            }
            hitPage = gesture.pageIndex;
        }

        if (hitPage != gesture.pageIndex)
        {
            // Crossed into an adjacent page during a continuous erase swipe.
            gesture.pageIndex = hitPage;
            gesture.lastPageXPt = pageXPt;
            gesture.lastPageYPt = pageYPt;
        }

        if (gesture.op == ActiveOp::WholeStrokeErasing)
        {
            m_store->ApplyWholeStrokeErase(
                hitPage,
                gesture.lastPageXPt, gesture.lastPageYPt,
                pageXPt, pageYPt,
                gesture.eraserRadiusPt);
        }
        else
        {
            m_store->ApplyPrecisionErase(
                hitPage,
                gesture.lastPageXPt, gesture.lastPageYPt,
                pageXPt, pageYPt,
                gesture.eraserRadiusPt);
        }

        gesture.lastPageXPt = pageXPt;
        gesture.lastPageYPt = pageYPt;
    }

    m_renderer->SetEraserCursor(true, lastXDip, lastYDip, gesture.eraserRadiusPt * vp.zoom);
    m_renderer->Render(*m_graphics, vp);
}

void InkInputController::EndGesture(ActiveGesture& gesture, bool commit)
{
    if (gesture.op == ActiveOp::None || !m_graphics || !m_renderer || !m_store)
    {
        gesture = ActiveGesture{};
        return;
    }

    ViewportState vp{};
    {
        std::lock_guard lock(m_sharedMutex);
        vp = m_viewportState;
    }

    bool changed = false;
    if (gesture.op == ActiveOp::Inking)
    {
        if (commit)
        {
            InkStroke completed = m_renderer->FinishWetStroke(*m_graphics);
            if (!completed.points.empty())
            {
                m_store->AddStroke(std::move(completed));
                changed = true;
            }
        }
        else
        {
            m_renderer->CancelWetStroke(*m_graphics);
        }
    }
    else
    {
        m_renderer->SetEraserCursor(false, 0.0f, 0.0f, 0.0f);
        changed = m_store->EndEraseGesture();
    }

    gesture = ActiveGesture{};

    if (!m_shuttingDown.load(std::memory_order_acquire))
    {
        m_renderer->Render(*m_graphics, vp);
        if (changed && m_callbacks.onAnnotationsChanged)
        {
            m_callbacks.onAnnotationsChanged();
        }
    }
}

void InkInputController::OnIndependentPointerPressed(
    winrt::Microsoft::UI::Input::InputPointerSource const&,
    winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    if (m_shuttingDown.load(std::memory_order_acquire))
    {
        return;
    }

    auto pt = args.CurrentPoint();
    auto props = pt.Properties();
    const bool isEraser = props.IsEraser() || props.IsInverted();
    const auto pos = pt.Position();

    std::lock_guard lock(m_gestureMutex);
    if (m_penGesture.op != ActiveOp::None)
    {
        EndGesture(m_penGesture, true);
    }

    if (BeginGesture(
            m_penGesture,
            pt.PointerId(),
            pos.X,
            pos.Y,
            ExtractPressure(pt, true),
            isEraser,
            true))
    {
        args.Handled(true);
    }
}

void InkInputController::OnIndependentPointerMoved(
    winrt::Microsoft::UI::Input::InputPointerSource const&,
    winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    if (m_shuttingDown.load(std::memory_order_acquire))
    {
        return;
    }

    auto pt = args.CurrentPoint();
    if (!pt.IsInContact())
    {
        return;
    }

    std::lock_guard lock(m_gestureMutex);
    if (m_penGesture.op == ActiveOp::None || m_penGesture.pointerId != pt.PointerId())
    {
        return;
    }

    ContinueGesturePoints(m_penGesture, args.GetIntermediatePoints());
    args.Handled(true);
}

void InkInputController::OnIndependentPointerReleased(
    winrt::Microsoft::UI::Input::InputPointerSource const&,
    winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    if (m_shuttingDown.load(std::memory_order_acquire))
    {
        return;
    }

    auto pt = args.CurrentPoint();
    std::lock_guard lock(m_gestureMutex);
    if (m_penGesture.op == ActiveOp::None || m_penGesture.pointerId != pt.PointerId())
    {
        return;
    }

    ContinueGesturePoints(m_penGesture, args.GetIntermediatePoints());
    EndGesture(m_penGesture, true);
    args.Handled(true);
}

void InkInputController::OnIndependentPointerCaptureLost(
    winrt::Microsoft::UI::Input::InputPointerSource const&,
    winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    auto pt = args.CurrentPoint();
    std::lock_guard lock(m_gestureMutex);
    if (m_penGesture.op == ActiveOp::None || m_penGesture.pointerId != pt.PointerId())
    {
        return;
    }
    EndGesture(m_penGesture, true);
}

bool InkInputController::HandleUiPointerPressed(
    winrt::Microsoft::UI::Xaml::UIElement const& relativeTo,
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    const auto deviceType = args.Pointer().PointerDeviceType();
    if (deviceType == winrt::Microsoft::UI::Input::PointerDeviceType::Pen)
    {
        // Pen is handled off-UI-thread via CreateCoreIndependentInputSource.
        return false;
    }

    InkToolSettings settings{};
    {
        std::lock_guard lock(m_sharedMutex);
        settings = m_settings;
    }

    // Automatic palm rejection: Touch only draws when "Draw with finger" is explicitly enabled.
    // Mouse draws directly whenever Pen/Freehand Highlighter/Eraser is the active markup tool.
    const bool isTouch = (deviceType == winrt::Microsoft::UI::Input::PointerDeviceType::Touch);
    if ((isTouch && !settings.drawWithTouchOrMouse) ||
        settings.activeTool == InkTool::Pan ||
        settings.activeTool == InkTool::TextBox ||
        settings.activeTool == InkTool::StickyNote ||
        settings.activeTool == InkTool::Shape ||
        (settings.activeTool == InkTool::Highlighter &&
         settings.highlighterMode == HighlighterMode::SmartText))
    {
        return false;
    }

    auto pt = args.GetCurrentPoint(relativeTo);
    if (deviceType == winrt::Microsoft::UI::Input::PointerDeviceType::Mouse &&
        !pt.Properties().IsLeftButtonPressed())
    {
        return false;
    }

    bool started = false;
    {
        std::lock_guard lock(m_gestureMutex);
        if (m_penGesture.op != ActiveOp::None)
        {
            // Active stylus takes strict priority (palm rejection).
            return false;
        }

        const auto pos = pt.Position();
        started = BeginGesture(m_uiGesture, pt.PointerId(), pos.X, pos.Y, 0.5f, false, false);
    }

    if (started)
    {
        // CapturePointer may synchronously invoke XAML events; call outside m_gestureMutex.
        relativeTo.CapturePointer(args.Pointer());
        args.Handled(true);
        return true;
    }
    return false;
}

bool InkInputController::HandleUiPointerMoved(
    winrt::Microsoft::UI::Xaml::UIElement const& relativeTo,
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    std::lock_guard lock(m_gestureMutex);
    if (m_uiGesture.op == ActiveOp::None || m_uiGesture.pointerId != args.Pointer().PointerId())
    {
        return false;
    }

    auto pt = args.GetCurrentPoint(relativeTo);
    if (!pt.IsInContact())
    {
        return false;
    }

    ContinueGesturePoints(m_uiGesture, args.GetIntermediatePoints(relativeTo));
    args.Handled(true);
    return true;
}

bool InkInputController::HandleUiPointerReleased(
    winrt::Microsoft::UI::Xaml::UIElement const& relativeTo,
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    bool handled = false;
    {
        std::lock_guard lock(m_gestureMutex);
        if (m_uiGesture.op == ActiveOp::None || m_uiGesture.pointerId != args.Pointer().PointerId())
        {
            return false;
        }

        ContinueGesturePoints(m_uiGesture, args.GetIntermediatePoints(relativeTo));
        EndGesture(m_uiGesture, true);
        handled = true;
    }

    if (handled)
    {
        // ReleasePointerCapture synchronously raises PointerCaptureLost; MUST be called outside m_gestureMutex.
        relativeTo.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    }
    return handled;
}

void InkInputController::HandleUiPointerCaptureLost(
    winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    std::lock_guard lock(m_gestureMutex);
    if (m_uiGesture.op == ActiveOp::None || m_uiGesture.pointerId != args.Pointer().PointerId())
    {
        return;
    }
    EndGesture(m_uiGesture, true);
}

} // namespace brink
