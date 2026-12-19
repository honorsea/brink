#include "pch.h"
#include "MainWindow.xaml.h"
#include "MuPdfEngine.h"
#include "UI/UiHelpers.h"

#include <winrt/Windows.Storage.Pickers.h>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

namespace
{
constexpr size_t kSplitDisplayListBudget = 32ull * 1024ull * 1024ull;
}

void MainWindow::OpenSplitView(std::wstring const& filePath, uint32_t initialPage)
{
    std::wstring targetPath = filePath;
    if (targetPath.empty())
    {
        // Prefer another open PDF tab if available; otherwise open a second view of the active PDF!
        for (const auto& ses : m_sessions)
            if (ses && ses->isOpen && ses->sessionId != m_activeSessionId && !ses->filePath.empty())
            { targetPath = ses->filePath; break; }
        if (targetPath.empty())
            if (auto act = ActiveSession(); act && act->isOpen)
            {
                targetPath = act->filePath;
                if (m_renderer && m_viewport) initialPage = m_renderer->CurrentPageIndex(m_viewport->State());
            }
    }

    if (!m_splitOpen)
    {
        m_splitOpen = true;
        m_splitGraphics = std::make_unique<::brink::GraphicsDevice>();
        m_splitRenderer = std::make_unique<::brink::TileRenderer>(nullptr);
        m_splitViewport = std::make_unique<::brink::ViewportController>();
        m_splitWorker = std::make_unique<::brink::DocumentWorker>(std::make_unique<::brink::MuPdfEngine>(kSplitDisplayListBudget));

        auto weak = get_weak();
        auto dq = m_dispatcher;
        auto dispatch = [weak, dq](auto&& fn) {
            if (!dq) return;
            dq.TryEnqueue([weak, fn = std::forward<decltype(fn)>(fn)]() mutable {
                if (auto self = weak.get(); self && !self->m_isClosed && self->m_splitOpen) fn(self.get());
            });
        };

        m_splitWorker->SetCallbacks(
            [dispatch](uint64_t docId, ::brink::OpenResult&& res) {
                auto r = std::make_shared<::brink::OpenResult>(std::move(res));
                dispatch([docId, r](MainWindow* self) {
                    if (docId != self->m_splitDocId || !r->success || !self->m_splitRenderer || !self->m_splitViewport) return;
                    self->m_splitRenderer->SetActiveSession(self->m_splitWorker.get(), nullptr, docId,
                        r->metadata, ::brink::ReadingLayoutMode::Continuous, true);
                    self->m_splitRenderer->SetDarkPaperEnabled(self->m_darkPaperInDarkMode);
                    self->m_splitViewport->SetContentSize(self->m_splitRenderer->ContentWidthPt(), self->m_splitRenderer->ContentHeightPt());
                    const auto& vp = self->m_splitViewport->State();
                    const float z = self->m_splitRenderer->FitWidthZoom(vp.viewportWidthDip);
                    self->m_splitViewport->SetZoomAndScroll(z, 0.0f, 0.0f, false);
                    self->m_splitRenderer->ScheduleVisibleTiles(self->m_splitViewport->State(), true);
                    self->RequestSplitRender();
                    if (self->m_splitTitleText) self->m_splitTitleText.Text(ExtractFileName(self->m_splitFilePath));
                    if (self->m_splitPageText) self->m_splitPageText.Text(L"1 / " + std::to_wstring(r->metadata.pageCount));
                });
            },
            [dispatch](::brink::LowResResult&& res) {
                auto r = std::make_shared<::brink::LowResResult>(std::move(res));
                dispatch([r](MainWindow* self) {
                    if (self->m_splitGraphics && self->m_splitRenderer && r->docId == self->m_splitDocId)
                    { self->m_splitRenderer->OnLowResReady(*self->m_splitGraphics, std::move(*r)); self->RequestSplitRender(); }
                });
            },
            [dispatch](::brink::TileResult&& res) {
                auto r = std::make_shared<::brink::TileResult>(std::move(res));
                dispatch([r](MainWindow* self) {
                    if (self->m_splitGraphics && self->m_splitRenderer && r->docId == self->m_splitDocId)
                    { self->m_splitRenderer->OnTileReady(*self->m_splitGraphics, std::move(*r)); self->RequestSplitRender(); }
                });
            });

        // Build compact secondary pane UI (34px header + SwapChainPanel)
        m_splitRoot = ctrl::Grid{};
        SetRows(m_splitRoot, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });

        ctrl::Border hdr; hdr.Height(34); hdr.Padding({ 8, 0, 6, 0 }); hdr.BorderThickness({ 0, 0, 0, 1 });
        if (auto div = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"DividerStrokeColorDefaultBrush")).try_as<media::Brush>())
            hdr.BorderBrush(div);

        ctrl::Grid hdrGrid;
        SetCols(hdrGrid, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });

        // Left: switch document dropdown button
        ctrl::Button docBtn; docBtn.Height(26); docBtn.Padding({ 6, 0, 6, 0 });
        docBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent())); docBtn.BorderThickness({ 0, 0, 0, 0 });
        ctrl::StackPanel docSp; docSp.Orientation(ctrl::Orientation::Horizontal); docSp.Spacing(5);
        m_splitTitleText = ctrl::TextBlock{}; m_splitTitleText.Text(T(Str::SplitViewTitle)); m_splitTitleText.FontSize(12);
        m_splitTitleText.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        m_splitTitleText.TextTrimming(xaml::TextTrimming::CharacterEllipsis); m_splitTitleText.MaxWidth(220);
        m_splitTitleText.VerticalAlignment(xaml::VerticalAlignment::Center);
        docSp.Children().Append(m_splitTitleText); docSp.Children().Append(MakeIcon(L"\xE70D", 9));
        docBtn.Content(docSp);
        docBtn.Click([this, docBtn](auto const&, auto const&) {
            ctrl::MenuFlyout m;
            for (const auto& ses : m_sessions)
                if (ses && ses->isOpen && !ses->filePath.empty())
                    AddMenuItem(m, ses->displayTitle.c_str(), L"\xE8A5", [this, p = ses->filePath]() { LoadSplitDocument(p, 0); });
            if (m.Items().Size() > 0) m.Items().Append(ctrl::MenuFlyoutSeparator{});
            AddMenuItem(m, T(Str::OpenAnotherPdf), L"\xE8E5", [this]() {
                [](MainWindow* self) -> winrt::fire_and_forget {
                    winrt::Windows::Storage::Pickers::FileOpenPicker picker;
                    picker.FileTypeFilter().Append(L".pdf");
                    InitPickerWithHwnd(picker, self->GetHwnd());
                    if (auto f = co_await picker.PickSingleFileAsync())
                        if (!self->m_isClosed && self->m_splitOpen) self->LoadSplitDocument(f.Path().c_str(), 0);
                }(this);
            });
            ApplyThemeToFlyout(m);
            m.ShowAt(docBtn);
        });

        // Right: page counter, zoom -/+, sync scroll toggle, close button
        ctrl::StackPanel rightSp; rightSp.Orientation(ctrl::Orientation::Horizontal); rightSp.Spacing(2); rightSp.VerticalAlignment(xaml::VerticalAlignment::Center);
        m_splitPageText = ctrl::TextBlock{}; m_splitPageText.FontSize(11.5); m_splitPageText.Opacity(0.7);
        m_splitPageText.VerticalAlignment(xaml::VerticalAlignment::Center); m_splitPageText.Margin({ 0, 0, 6, 0 });
        auto zOut = MakeIconBtn(L"\xE738", T(Str::ZoomOut), [this]() {
            if (m_splitViewport) { const auto& vp = m_splitViewport->State(); m_splitViewport->ZoomAroundPoint(vp.zoom / 1.25f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f); }
        }, 26, 26);
        auto zIn = MakeIconBtn(L"\xE710", T(Str::ZoomIn), [this]() {
            if (m_splitViewport) { const auto& vp = m_splitViewport->State(); m_splitViewport->ZoomAroundPoint(vp.zoom * 1.25f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f); }
        }, 26, 26);
        m_splitSyncBtn = ctrl::Primitives::ToggleButton{}; m_splitSyncBtn.Width(26); m_splitSyncBtn.Height(26); m_splitSyncBtn.Padding({ 0, 0, 0, 0 });
        m_splitSyncBtn.BorderThickness({ 0, 0, 0, 0 }); m_splitSyncBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        m_splitSyncBtn.IsChecked(m_splitSyncScroll); m_splitSyncBtn.Content(MakeIcon(L"\xE71B", 12));
        ctrl::ToolTipService::SetToolTip(m_splitSyncBtn, winrt::box_value(T(Str::SyncScrollTip)));
        m_splitSyncBtn.Click([this](auto const&, auto const&) { m_splitSyncScroll = m_splitSyncBtn.IsChecked().GetBoolean(); });
        auto closeBtn = MakeIconBtn(L"\xE711", T(Str::CloseSplitScreen), [this]() { CloseSplitView(); }, 26, 26);

        rightSp.Children().Append(m_splitPageText); rightSp.Children().Append(zOut); rightSp.Children().Append(zIn);
        rightSp.Children().Append(m_splitSyncBtn); rightSp.Children().Append(closeBtn);
        ctrl::Grid::SetColumn(docBtn, 0); ctrl::Grid::SetColumn(rightSp, 1);
        hdrGrid.Children().Append(docBtn); hdrGrid.Children().Append(rightSp);
        hdr.Child(hdrGrid);

        m_splitCanvas = ctrl::SwapChainPanel{};
        m_splitCanvas.Loaded([this](auto const&, auto const&) {
            if (m_splitCanvasReady || !m_splitOpen || !m_splitGraphics) return;
            if (!m_splitGraphics->Initialize(m_splitCanvas)) return;
            m_splitCanvasReady = true;
            m_splitViewport->Initialize(m_splitCanvas, [this](const ::brink::ViewportState& vp, bool settled) {
                if (!m_splitOpen || m_isClosed) return;
                if (m_splitRenderer) m_splitRenderer->ScheduleVisibleTiles(vp, settled);
                RequestSplitRender();
                if (settled && m_splitRenderer && m_splitPageText && m_splitRenderer->PageCount() > 0)
                    m_splitPageText.Text(std::to_wstring(m_splitRenderer->CurrentPageIndex(vp) + 1) + L" / " + std::to_wstring(m_splitRenderer->PageCount()));
            });
            UpdateSplitCanvasSize();
            if (!m_splitFilePath.empty()) LoadSplitDocument(m_splitFilePath, 0);
        });
        m_splitCanvas.SizeChanged([this](auto const&, auto const&) { UpdateSplitCanvasSize(); });
        m_splitCanvas.CompositionScaleChanged([this](auto const&, auto const&) { UpdateSplitCanvasSize(); });
        m_splitCanvas.PointerPressed([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            if (m_splitViewport) m_splitViewport->OnPointerPressed(e);
        });
        m_splitCanvas.PointerWheelChanged([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            if (m_splitViewport) m_splitViewport->OnPointerWheelChanged(e, m_splitCanvas);
        });

        ctrl::Grid::SetRow(hdr, 0); ctrl::Grid::SetRow(m_splitCanvas, 1);
        m_splitRoot.Children().Append(hdr); m_splitRoot.Children().Append(m_splitCanvas);
        ApplyThemeToElement(m_splitRoot);

        SplitPaneHost().Content(m_splitRoot);
        SplitPaneHost().Visibility(xaml::Visibility::Visible);
        SplitPaneSplitter().Visibility(xaml::Visibility::Visible);
        UpdateResponsiveToolbar(RootGrid().ActualWidth());
        RefreshToolbarUi();
    }

    if (!targetPath.empty())
    {
        m_splitFilePath = targetPath;
        if (m_splitCanvasReady) LoadSplitDocument(targetPath, initialPage);
    }
}

void MainWindow::LoadSplitDocument(std::wstring const& filePath, uint32_t)
{
    if (!m_splitOpen || !m_splitWorker || filePath.empty()) return;
    m_splitFilePath = filePath;
    if (m_splitTitleText) m_splitTitleText.Text(ExtractFileName(filePath));
    m_splitDocId = m_splitWorker->RequestOpen(filePath);
}

void MainWindow::CloseSplitView()
{
    if (!m_splitOpen) return;
    ShutdownSplitView();
    SplitPaneHost().Content(nullptr);
    SplitPaneHost().Visibility(xaml::Visibility::Collapsed);
    SplitPaneSplitter().Visibility(xaml::Visibility::Collapsed);
    SplitPaneCol().Width({ 0, xaml::GridUnitType::Pixel });
    RefreshToolbarUi();
}

void MainWindow::ShutdownSplitView()
{
    m_splitOpen = false; m_splitCanvasReady = false; m_splitRenderScheduled = false;
    if (m_splitViewport) { m_splitViewport->Shutdown(); m_splitViewport.reset(); }
    if (m_splitWorker) { m_splitWorker->Shutdown(); m_splitWorker.reset(); }
    if (m_splitRenderer) { m_splitRenderer->ReleaseGpuResources(); m_splitRenderer.reset(); }
    if (m_splitGraphics) { m_splitGraphics->Shutdown(); m_splitGraphics.reset(); }
    m_splitRoot = nullptr; m_splitCanvas = nullptr; m_splitTitleText = nullptr; m_splitPageText = nullptr; m_splitSyncBtn = nullptr;
}

void MainWindow::UpdateSplitCanvasSize()
{
    if (!m_splitCanvasReady || !m_splitOpen || !m_splitCanvas || !m_splitGraphics || !m_splitViewport || !m_splitRenderer) return;
    const float w = static_cast<float>(m_splitCanvas.ActualWidth());
    const float h = static_cast<float>(m_splitCanvas.ActualHeight());
    if (w <= 1.0f || h <= 1.0f) return;
    const float sc = std::max(1.0f, m_splitCanvas.CompositionScaleX());
    m_splitGraphics->Resize(std::max(1u, static_cast<uint32_t>(std::lround(w * sc))),
                            std::max(1u, static_cast<uint32_t>(std::lround(h * sc))), sc);
    m_splitViewport->SetViewportSize(w, h, sc);
    m_splitRenderer->ScheduleVisibleTiles(m_splitViewport->State(), true);
    RequestSplitRender();
}

void MainWindow::RequestSplitRender()
{
    if (!m_splitCanvasReady || !m_splitOpen || m_splitRenderScheduled || !m_dispatcher || m_isClosed) return;
    m_splitRenderScheduled = true;
    auto weak = get_weak();
    m_dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::High, [weak]() {
        if (auto self = weak.get()) { self->m_splitRenderScheduled = false; self->RenderSplitFrame(); }
    });
}

void MainWindow::RenderSplitFrame()
{
    if (!m_splitCanvasReady || !m_splitOpen || m_isClosed || !m_splitGraphics || !m_splitRenderer || !m_splitViewport) return;
    if (m_splitRenderer->HasDocument()) m_splitRenderer->Render(*m_splitGraphics, m_splitViewport->State());
}

void MainWindow::OnSplitSplitterPressed(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& e)
{
    if (!m_splitOpen) return;
    m_resizingSplit = true;
    m_splitDragStartX = e.GetCurrentPoint(WorkspaceGrid()).Position().X;
    m_splitDragStartRatio = m_splitRatio;
    SplitPaneSplitter().CapturePointer(e.Pointer());
    e.Handled(true);
}

void MainWindow::OnSplitSplitterMoved(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& e)
{
    if (!m_resizingSplit || !m_splitOpen) return;
    const double avail = std::max(360.0, WorkspaceGrid().ActualWidth() - (m_sidebarOpen ? m_sidebarWidth : 0.0) - 5.0);
    const double dx = e.GetCurrentPoint(WorkspaceGrid()).Position().X - m_splitDragStartX;
    m_splitRatio = std::clamp(m_splitDragStartRatio + dx / avail, 0.25, 0.75);
    SplitPaneCol().Width({ std::clamp(avail * (1.0 - m_splitRatio), 180.0, avail - 180.0), xaml::GridUnitType::Pixel });
    e.Handled(true);
}

void MainWindow::OnSplitSplitterReleased(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& e)
{
    m_resizingSplit = false; m_cursorIsSizeWE = false;
    SplitPaneSplitter().ReleasePointerCapture(e.Pointer());
    e.Handled(true);
}

} // namespace winrt::brink::implementation
