#include "pch.h"
#include "InkInputController.h"
#include "ShapeRecognizer.h"

namespace brink
{

namespace
{

float ExtractPressure(winrt::Microsoft::UI::Input::PointerPoint const& pt, bool isPen) noexcept
{
    if (!isPen) return 0.5f;
    const float raw = pt.Properties().Pressure();
    return (raw <= 0.001f) ? 0.5f : std::clamp(raw, 0.0f, 1.0f);
}

} // namespace

InkInputController::~InkInputController() { Shutdown(); }

bool InkInputController::IsDrawableInkTool(const InkToolSettings& s) noexcept
{
    return s.activeTool == InkTool::Pen || s.activeTool == InkTool::WholeStrokeEraser ||
           s.activeTool == InkTool::PrecisionEraser ||
           (s.activeTool == InkTool::Highlighter && s.highlighterMode == HighlighterMode::Freehand);
}

void InkInputController::Initialize(
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
    GraphicsDevice& graphics, TileRenderer& renderer, AnnotationStore& store, Callbacks callbacks)
{
    Shutdown();
    m_graphics = &graphics; m_renderer = &renderer; m_store = &store;
    m_callbacks = std::move(callbacks);
    m_shuttingDown.store(false, std::memory_order_release);

    m_inkDispatcherController = winrt::Microsoft::UI::Dispatching::DispatcherQueueController::CreateOnDedicatedThread();
    m_inkDispatcherController.DispatcherQueue().TryEnqueue([this, panel]() {
        if (m_shuttingDown.load(std::memory_order_acquire)) return;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        try
        {
            m_inputSource = panel.CreateCoreIndependentInputSource(winrt::Microsoft::UI::Input::InputPointerSourceDeviceKinds::Pen);
            if (m_inputSource)
            {
                m_pressedToken = m_inputSource.PointerPressed({ this, &InkInputController::OnIndependentPointerPressed });
                m_movedToken = m_inputSource.PointerMoved({ this, &InkInputController::OnIndependentPointerMoved });
                m_releasedToken = m_inputSource.PointerReleased({ this, &InkInputController::OnIndependentPointerReleased });
                m_captureLostToken = m_inputSource.PointerCaptureLost({ this, &InkInputController::OnIndependentPointerCaptureLost });
            }
        }
        catch (...) { m_inputSource = nullptr; }
    });
}

void InkInputController::Shutdown()
{
    m_shuttingDown.store(true, std::memory_order_release);
    {
        std::lock_guard lk(m_gestureMutex);
        StopAutoShapeTimerLocked(m_uiGesture);
        m_uiGesture = {};
    }
    if (m_inkDispatcherController)
    {
        auto dq = m_inkDispatcherController.DispatcherQueue();
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const bool enqueued = dq.TryEnqueue([this, done]() {
            { std::lock_guard lk(m_gestureMutex); StopAutoShapeTimerLocked(m_penGesture); m_penGesture = {}; }
            if (m_inputSource)
            {
                if (m_pressedToken.value)     { m_inputSource.PointerPressed(m_pressedToken); m_pressedToken = {}; }
                if (m_movedToken.value)       { m_inputSource.PointerMoved(m_movedToken); m_movedToken = {}; }
                if (m_releasedToken.value)    { m_inputSource.PointerReleased(m_releasedToken); m_releasedToken = {}; }
                if (m_captureLostToken.value) { m_inputSource.PointerCaptureLost(m_captureLostToken); m_captureLostToken = {}; }
                m_inputSource = nullptr;
            }
            if (done) SetEvent(done);
        });
        if (enqueued && done) WaitForSingleObject(done, 1500);
        if (done) CloseHandle(done);
        try { m_inkDispatcherController.ShutdownQueueAsync(); } catch (...) {}
        m_inkDispatcherController = nullptr;
    }
    m_graphics = nullptr; m_renderer = nullptr; m_store = nullptr;
    m_callbacks = {};
}

void InkInputController::UpdateViewportState(const ViewportState& vp) noexcept { std::lock_guard lk(m_sharedMutex); m_viewportState = vp; }
void InkInputController::UpdateToolSettings(const InkToolSettings& s) noexcept { std::lock_guard lk(m_sharedMutex); m_settings = s; }
void InkInputController::SetAutoMarkupOnFirstPen(bool enabled) noexcept { m_autoMarkupOnFirstPen.store(enabled, std::memory_order_release); }

void InkInputController::SetActiveStore(AnnotationStore* store)
{
    std::lock_guard lk(m_gestureMutex);
    StopAutoShapeTimerLocked(m_penGesture); StopAutoShapeTimerLocked(m_uiGesture);
    if (m_renderer && m_graphics)
    {
        m_renderer->CancelWetStroke(*m_graphics);
        m_renderer->SetPreviewShape(false, {});
        m_renderer->SetEraserCursor(false, 0, 0, 0);
    }
    if (m_store) m_store->EndEraseGesture();
    m_penGesture = {}; m_uiGesture = {}; m_forwardedPenId = 0;
    m_store = store;
}

void InkInputController::ArmAutoShapeTimerLocked(ActiveGesture& g, winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dq)
{
    if (!dq) return;
    if (!g.holdTimer)
    {
        g.holdTimer = dq.CreateTimer();
        g.holdTimer.IsRepeating(false);
        g.holdTimer.Interval(std::chrono::milliseconds(450));
        const bool isPen = g.fromPen;
        g.holdTimer.Tick([this, isPen](auto const&, auto const&) { OnAutoShapeHoldFired(isPen); });
    }
    g.holdTimer.Stop();
    g.holdTimer.Start();
}

void InkInputController::StopAutoShapeTimerLocked(ActiveGesture& g)
{
    if (g.holdTimer) { try { g.holdTimer.Stop(); } catch (...) {} g.holdTimer = nullptr; }
}

void InkInputController::OnAutoShapeHoldFired(bool isPen)
{
    if (m_shuttingDown.load(std::memory_order_acquire) || !m_graphics || !m_renderer) return;
    ViewportState vp{};
    { std::lock_guard lk(m_sharedMutex); vp = m_viewportState; }

    std::lock_guard lk(m_gestureMutex);
    ActiveGesture& g = isPen ? m_penGesture : m_uiGesture;
    if (g.op != ActiveOp::Inking || g.inkKind != InkStrokeKind::Pen || g.snappedShape.has_value()) return;
    auto recognized = RecognizeShape(g.pageIndex, g.rawPoints, g.strokeColor, g.strokeWidthPt);
    if (!recognized.has_value()) return;

    // Pen Auto-Shape stays outline-only so it never unexpectedly inherits Shapes tool fill.
    recognized->hasFill = false;
    recognized->hasStroke = true;
    g.snappedShape = *recognized;
    g.snappedDragStarted = false;
    g.anchorXPt = g.lastPageXPt; g.anchorYPt = g.lastPageYPt;
    m_renderer->CancelWetStroke(*m_graphics);
    m_renderer->SetPreviewShape(true, *g.snappedShape);
    m_renderer->Render(*m_graphics, vp);
}

bool InkInputController::BeginGesture(
    ActiveGesture& g, uint32_t pid, float xDip, float yDip, float pressure,
    bool isHardwareEraser, bool isPen, winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dq)
{
    if (m_shuttingDown.load(std::memory_order_acquire) || !m_graphics || !m_renderer || !m_store) return false;
    ViewportState vp{}; InkToolSettings s{};
    { std::lock_guard lk(m_sharedMutex); vp = m_viewportState; s = m_settings; }

    ActiveOp op = ActiveOp::None;
    InkStrokeKind kind = InkStrokeKind::Pen;
    if (isHardwareEraser) op = s.usePrecisionEraser ? ActiveOp::PrecisionErasing : ActiveOp::WholeStrokeErasing;
    else
    {
        if (!IsDrawableInkTool(s)) return false;
        if (s.activeTool == InkTool::WholeStrokeEraser) op = ActiveOp::WholeStrokeErasing;
        else if (s.activeTool == InkTool::PrecisionEraser) op = ActiveOp::PrecisionErasing;
        else { op = ActiveOp::Inking; kind = (s.activeTool == InkTool::Highlighter) ? InkStrokeKind::Highlighter : InkStrokeKind::Pen; }
    }

    uint32_t pageIdx = 0; float px = 0.0f, py = 0.0f;
    if (!m_renderer->HitTestPage(xDip, yDip, vp, pageIdx, px, py)) return false;
    if (m_callbacks.onStrokeStarted) m_callbacks.onStrokeStarted();

    {
        std::lock_guard lk(m_gestureMutex);
        StopAutoShapeTimerLocked(g);
        g = {};
        g.op = op; g.pointerId = pid; g.pageIndex = pageIdx;
        g.lastPageXPt = g.anchorXPt = px; g.lastPageYPt = g.anchorYPt = py;
        g.eraserRadiusPt = std::max(2.0f, s.eraserRadiusPt);
        g.fromPen = isPen; g.inkKind = kind;

        if (op == ActiveOp::Inking)
        {
            g.strokeColor = (kind == InkStrokeKind::Highlighter) ? s.highlighterColor : s.penColor;
            g.strokeWidthPt = (kind == InkStrokeKind::Highlighter) ? s.highlighterWidthPt : s.penWidthPt;
            const InkPoint first{ px, py, pressure };
            g.rawPoints.push_back(first);
            m_renderer->BeginWetStroke(*m_graphics, pageIdx, kind, g.strokeColor, g.strokeWidthPt,
                s.pressureSensitive && (kind == InkStrokeKind::Pen), first);
            if (s.autoShape && kind == InkStrokeKind::Pen) ArmAutoShapeTimerLocked(g, dq);
        }
        else
        {
            m_store->BeginEraseGesture();
            if (op == ActiveOp::WholeStrokeErasing) m_store->ApplyWholeStrokeErase(pageIdx, px, py, px, py, g.eraserRadiusPt);
            else m_store->ApplyPrecisionErase(pageIdx, px, py, px, py, g.eraserRadiusPt);
            m_renderer->SetEraserCursor(true, xDip, yDip, g.eraserRadiusPt * std::max(0.05f, vp.zoom));
        }
    }
    m_renderer->Render(*m_graphics, vp);
    return true;
}

void InkInputController::ContinueGesturePoints(
    ActiveGesture& g, const winrt::Windows::Foundation::Collections::IVector<winrt::Microsoft::UI::Input::PointerPoint>& rawPts)
{
    if (!m_graphics || !m_renderer || !m_store || !rawPts || rawPts.Size() == 0) return;
    ViewportState vp{}; InkToolSettings s{};
    { std::lock_guard lk(m_sharedMutex); vp = m_viewportState; s = m_settings; }

    bool needsRender = false;
    {
        std::lock_guard lk(m_gestureMutex);
        if (g.op == ActiveOp::None) return;

        // GetIntermediatePoints() is newest-first -> iterate Size-1 down to 0.
        const int32_t count = static_cast<int32_t>(rawPts.Size());
        if (g.op == ActiveOp::Inking)
        {
            std::vector<InkPoint> batch;
            batch.reserve(static_cast<size_t>(count));
            for (int32_t i = count - 1; i >= 0; --i)
            {
                const auto pt = rawPts.GetAt(static_cast<uint32_t>(i));
                float px = 0.0f, py = 0.0f;
                if (!m_renderer->CanvasDipToPagePt(g.pageIndex, pt.Position().X, pt.Position().Y, vp, px, py)) continue;
                const float dx = px - g.lastPageXPt, dy = py - g.lastPageYPt;
                if (dx * dx + dy * dy < 0.04f) continue;
                g.lastPageXPt = px; g.lastPageYPt = py;

                if (g.snappedShape.has_value())
                {
                    // Adjust open Line/Arrow endpoint once intentionally dragged > 6pt from hold anchor,
                    // with gentle magnetic snapping to 45-degree multiples when within 4.5 degrees.
                    const bool isOpen = (g.snappedShape->kind == ShapeKind::Line || g.snappedShape->kind == ShapeKind::Arrow);
                    if (isOpen)
                    {
                        if (!g.snappedDragStarted && std::hypot(px - g.anchorXPt, py - g.anchorYPt) > 6.0f)
                            g.snappedDragStarted = true;
                        if (g.snappedDragStarted)
                        {
                            float sx = px, sy = py;
                            SnapLineEndpointAngle(sx, sy, g.snappedShape->x0, g.snappedShape->y0, 4.5f);
                            g.snappedShape->x1 = sx; g.snappedShape->y1 = sy;
                            m_renderer->SetPreviewShape(true, *g.snappedShape);
                            needsRender = true;
                        }
                    }
                }
                else
                {
                    const InkPoint ip{ px, py, ExtractPressure(pt, g.fromPen) };
                    batch.push_back(ip);
                    g.rawPoints.push_back(ip);
                    if (s.autoShape && g.inkKind == InkStrokeKind::Pen && g.holdTimer &&
                        std::hypot(px - g.anchorXPt, py - g.anchorYPt) > 3.0f)
                    {
                        g.anchorXPt = px; g.anchorYPt = py;
                        g.holdTimer.Stop(); g.holdTimer.Start();
                    }
                }
            }
            if (!batch.empty()) { m_renderer->AppendWetPoints(*m_graphics, batch.data(), batch.size()); needsRender = true; }
        }
        else
        {
            const float zoom = std::max(0.05f, vp.zoom);
            for (int32_t i = count - 1; i >= 0; --i)
            {
                const auto pt = rawPts.GetAt(static_cast<uint32_t>(i));
                float px = 0.0f, py = 0.0f;
                if (!m_renderer->CanvasDipToPagePt(g.pageIndex, pt.Position().X, pt.Position().Y, vp, px, py)) continue;
                if (g.op == ActiveOp::WholeStrokeErasing)
                    m_store->ApplyWholeStrokeErase(g.pageIndex, g.lastPageXPt, g.lastPageYPt, px, py, g.eraserRadiusPt);
                else
                    m_store->ApplyPrecisionErase(g.pageIndex, g.lastPageXPt, g.lastPageYPt, px, py, g.eraserRadiusPt);
                g.lastPageXPt = px; g.lastPageYPt = py;
                m_renderer->SetEraserCursor(true, pt.Position().X, pt.Position().Y, g.eraserRadiusPt * zoom);
                needsRender = true;
            }
        }
    }
    if (needsRender) m_renderer->Render(*m_graphics, vp);
}

void InkInputController::EndGesture(ActiveGesture& g, bool commit)
{
    if (!m_graphics || !m_renderer || !m_store) return;
    ViewportState vp{};
    { std::lock_guard lk(m_sharedMutex); vp = m_viewportState; }

    bool notify = false;
    {
        std::lock_guard lk(m_gestureMutex);
        if (g.op == ActiveOp::None) return;
        StopAutoShapeTimerLocked(g);
        if (g.op == ActiveOp::Inking)
        {
            if (g.snappedShape.has_value())
            {
                m_renderer->SetPreviewShape(false, {});
                if (commit) { m_store->AddShape(*g.snappedShape); notify = true; }
            }
            else if (commit)
            {
                InkStroke fin = m_renderer->FinishWetStroke(*m_graphics);
                if (!fin.points.empty()) { m_store->AddStroke(std::move(fin)); notify = true; }
            }
            else m_renderer->CancelWetStroke(*m_graphics);
        }
        else
        {
            m_renderer->SetEraserCursor(false, 0, 0, 0);
            notify = m_store->EndEraseGesture();
        }
        g = {};
    }
    m_renderer->Render(*m_graphics, vp);
    if (notify && m_callbacks.onAnnotationsChanged) m_callbacks.onAnnotationsChanged();
}

// --- Thread 3 Independent Pen events ---

void InkInputController::OnIndependentPointerPressed(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    const auto pt = args.CurrentPoint();
    const bool isHardwareEraser = pt.Properties().IsEraser();

    // First stylus touch after opening a document auto-enters Markup mode and draws seamlessly.
    if (!isHardwareEraser && m_autoMarkupOnFirstPen.exchange(false, std::memory_order_acq_rel))
    {
        {
            std::lock_guard lk(m_sharedMutex);
            m_settings.activeTool = InkTool::Pen;
            m_settings.lastInkKind = InkStrokeKind::Pen;
        }
        if (m_callbacks.onFirstStylusAutoMarkup) m_callbacks.onFirstStylusAutoMarkup();
    }

    InkToolSettings s{};
    { std::lock_guard lk(m_sharedMutex); s = m_settings; }

    if (isHardwareEraser || IsDrawableInkTool(s))
    {
        const auto dq = m_inkDispatcherController ? m_inkDispatcherController.DispatcherQueue() : nullptr;
        if (BeginGesture(m_penGesture, pt.PointerId(), pt.Position().X, pt.Position().Y,
                         ExtractPressure(pt, true), isHardwareEraser, true, dq))
            args.Handled(true);
        return;
    }

    // Non-ink tool (Select/Pan, SmartText Highlighter, Shapes, TextBox, StickyNote):
    // forward stylus input cleanly to the UI thread so every tool works with pen.
    {
        std::lock_guard lk(m_gestureMutex);
        m_forwardedPenId = pt.PointerId();
    }
    if (m_callbacks.onForwardedPenEvent)
    {
        m_callbacks.onForwardedPenEvent({
            ForwardedPenEvent::Kind::Press, pt.PointerId(),
            pt.Position().X, pt.Position().Y, pt.Properties().IsBarrelButtonPressed()
        });
    }
    args.Handled(true);
}

void InkInputController::OnIndependentPointerMoved(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    const auto pt = args.CurrentPoint();
    bool forward = false;
    {
        std::lock_guard lk(m_gestureMutex);
        if (m_forwardedPenId != 0 && m_forwardedPenId == pt.PointerId()) forward = true;
        else if (m_penGesture.op == ActiveOp::None || m_penGesture.pointerId != pt.PointerId()) return;
    }
    if (forward)
    {
        if (m_callbacks.onForwardedPenEvent)
            m_callbacks.onForwardedPenEvent({ ForwardedPenEvent::Kind::Move, pt.PointerId(), pt.Position().X, pt.Position().Y, pt.Properties().IsBarrelButtonPressed() });
        args.Handled(true);
        return;
    }
    ContinueGesturePoints(m_penGesture, args.GetIntermediatePoints());
    args.Handled(true);
}

void InkInputController::OnIndependentPointerReleased(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    const auto pt = args.CurrentPoint();
    bool forward = false;
    {
        std::lock_guard lk(m_gestureMutex);
        if (m_forwardedPenId != 0 && m_forwardedPenId == pt.PointerId()) { m_forwardedPenId = 0; forward = true; }
        else if (m_penGesture.op == ActiveOp::None || m_penGesture.pointerId != pt.PointerId()) return;
    }
    if (forward)
    {
        if (m_callbacks.onForwardedPenEvent)
            m_callbacks.onForwardedPenEvent({ ForwardedPenEvent::Kind::Release, pt.PointerId(), pt.Position().X, pt.Position().Y, pt.Properties().IsBarrelButtonPressed() });
        args.Handled(true);
        return;
    }
    ContinueGesturePoints(m_penGesture, args.GetIntermediatePoints());
    EndGesture(m_penGesture, true);
    args.Handled(true);
}

void InkInputController::OnIndependentPointerCaptureLost(winrt::Microsoft::UI::Input::InputPointerSource const&, winrt::Microsoft::UI::Input::PointerEventArgs const& args)
{
    uint32_t fwdId = 0;
    {
        std::lock_guard lk(m_gestureMutex);
        if (m_forwardedPenId != 0) { fwdId = m_forwardedPenId; m_forwardedPenId = 0; }
    }
    if (fwdId != 0)
    {
        const auto pt = args.CurrentPoint();
        if (m_callbacks.onForwardedPenEvent)
            m_callbacks.onForwardedPenEvent({ ForwardedPenEvent::Kind::Cancel, fwdId, pt.Position().X, pt.Position().Y, false });
        return;
    }
    EndGesture(m_penGesture, true);
}

// --- UI Thread Mouse/Touch events ---

bool InkInputController::HandleUiPointerPressed(winrt::Microsoft::UI::Xaml::UIElement const& rel, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    const auto dev = args.Pointer().PointerDeviceType();
    if (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Pen) return false;
    InkToolSettings s{}; { std::lock_guard lk(m_sharedMutex); s = m_settings; }
    if (!IsDrawableInkTool(s)) return false;
    if (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Touch && !s.drawWithTouchOrMouse) return false;
    const auto pt = args.GetCurrentPoint(rel);
    if (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Mouse && !pt.Properties().IsLeftButtonPressed()) return false;

    const bool started = BeginGesture(m_uiGesture, pt.PointerId(), pt.Position().X, pt.Position().Y,
        0.5f, false, false, rel.DispatcherQueue());
    if (started) { rel.CapturePointer(args.Pointer()); args.Handled(true); }
    return started;
}

bool InkInputController::HandleUiPointerMoved(winrt::Microsoft::UI::Xaml::UIElement const& rel, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    { std::lock_guard lk(m_gestureMutex); if (m_uiGesture.op == ActiveOp::None || m_uiGesture.pointerId != args.Pointer().PointerId()) return false; }
    ContinueGesturePoints(m_uiGesture, args.GetIntermediatePoints(rel));
    args.Handled(true);
    return true;
}

bool InkInputController::HandleUiPointerReleased(winrt::Microsoft::UI::Xaml::UIElement const& rel, winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    { std::lock_guard lk(m_gestureMutex); if (m_uiGesture.op == ActiveOp::None || m_uiGesture.pointerId != args.Pointer().PointerId()) return false; }
    ContinueGesturePoints(m_uiGesture, args.GetIntermediatePoints(rel));
    EndGesture(m_uiGesture, true);
    rel.ReleasePointerCapture(args.Pointer());
    args.Handled(true);
    return true;
}

void InkInputController::HandleUiPointerCaptureLost(winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args)
{
    { std::lock_guard lk(m_gestureMutex); if (m_uiGesture.op == ActiveOp::None || m_uiGesture.pointerId != args.Pointer().PointerId()) return; }
    EndGesture(m_uiGesture, true);
}

} // namespace brink
