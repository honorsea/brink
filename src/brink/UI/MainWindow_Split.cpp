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
constexpr size_t kSplitDisplayListBudget = 24ull * 1024ull * 1024ull;
constexpr size_t kSplitLowResGpuBudget   = 16ull * 1024ull * 1024ull;
constexpr size_t kSplitTileGpuBudget     = 48ull * 1024ull * 1024ull;
}

bool MainWindow::IsSplitFocused() const noexcept
{
    return m_splitOpen && m_splitFocused && m_splitRenderer && m_splitViewport && m_splitRenderer->HasDocument();
}

void MainWindow::SetSplitFocused(bool focused)
{
    const bool next = focused && m_splitOpen;
    if (m_splitFocused == next) return;
    m_splitFocused = next;
    if (m_splitFocusStrip) m_splitFocusStrip.Opacity(next ? 1.0 : 0.0);
    UpdateStatusText();
    RefreshToolbarUi();
}

::brink::TileRenderer* MainWindow::ActiveRenderer() const noexcept
{
    return IsSplitFocused() ? m_splitRenderer.get() : m_renderer.get();
}

::brink::ViewportController* MainWindow::ActiveViewport() const noexcept
{
    return IsSplitFocused() ? m_splitViewport.get() : m_viewport.get();
}

void MainWindow::RequestActivePaneRender()
{
    if (IsSplitFocused()) RequestSplitRender();
    else RequestRender();
}

void MainWindow::OpenSplitView(std::wstring const& filePath, uint32_t initialPage)
{
    std::wstring targetPath = filePath;
    if (targetPath.empty())
    {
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
        m_splitHorizontal = m_appState.splitHorizontal;
        m_splitLayout = {};
        m_splitLayout.pageMode = m_appState.defaultPageMode;
        m_splitLayout.continuousScroll = m_appState.defaultContinuousScroll;
        m_splitLayout.twoPageCoverOffset = m_appState.defaultTwoPageCoverOffset;
        m_splitLayout.multiPageCount = m_appState.defaultMultiPageCount;
        m_splitLayout.fullScreen = m_fullScreen;
        m_splitZoomFitMode = m_splitLayout.continuousScroll ? ::brink::ZoomFitMode::FitWidth : ::brink::ZoomFitMode::FitPage;
        m_splitPendingInitialPage = initialPage;

        m_splitGraphics = std::make_unique<::brink::GraphicsDevice>();
        m_splitRenderer = std::make_unique<::brink::TileRenderer>(nullptr);
        m_splitRenderer->SetCacheBudgets(kSplitLowResGpuBudget, kSplitTileGpuBudget);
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
                    self->m_splitMetadata = r->metadata;
                    const auto& vp0 = self->m_splitViewport->State();
                    if (vp0.viewportWidthDip > 10.0f && vp0.viewportHeightDip > 10.0f)
                        self->m_splitLayout.viewportAspect = vp0.viewportWidthDip / vp0.viewportHeightDip;
                    self->m_splitRenderer->SetActiveSession(self->m_splitWorker.get(), nullptr, docId,
                        self->m_splitMetadata, self->m_splitLayout);
                    self->m_splitRenderer->SetDarkPaperEnabled(self->m_darkPaperInDarkMode);
                    const uint32_t startPage = (self->m_splitMetadata.pageCount > 0)
                        ? std::min(self->m_splitPendingInitialPage, self->m_splitMetadata.pageCount - 1) : 0u;
                    self->m_splitPendingInitialPage = 0;
                    if (self->m_splitRenderer->IsDiscreteMode()) self->m_splitRenderer->SetDiscreteActivePage(startPage);
                    self->m_splitViewport->SetContentSize(self->m_splitRenderer->ContentWidthPt(), self->m_splitRenderer->ContentHeightPt());
                    self->m_splitViewport->SetDiscretePageMode(self->m_splitRenderer->IsDiscreteMode(),
                        [self](int d) { self->HandleSplitDiscretePageStep(d); });
                    const float effW = self->m_splitViewport->EffectiveWidthDip();
                    const float z = self->m_splitLayout.continuousScroll
                        ? self->m_splitRenderer->FitWidthZoom(effW, startPage)
                        : self->m_splitRenderer->FitPageZoom(effW, vp0.viewportHeightDip, startPage);
                    const float y = self->m_splitLayout.continuousScroll
                        ? self->m_splitRenderer->PageTopYDip(startPage, z)
                        : self->m_splitRenderer->PageCenterYDip(startPage, z, vp0.viewportHeightDip);
                    self->m_splitViewport->SetZoomCentered(z, y, false);
                    self->m_splitRenderer->ScheduleVisibleTiles(self->m_splitViewport->State(), true);
                    self->RequestSplitRender();
                    if (self->m_splitTitleText) self->m_splitTitleText.Text(ExtractFileName(self->m_splitFilePath));
                    if (self->m_splitPageText)
                        self->m_splitPageText.Text(std::to_wstring(startPage + 1) + L" / " + std::to_wstring(self->m_splitMetadata.pageCount));
                    self->UpdateStatusText();
                    self->RefreshToolbarUi();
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

        // Support page rotation on the split pane directly!
        m_splitWorker->SetMilestone4Callbacks(
            [dispatch](::brink::PageOpResult&& res) {
                auto r = std::make_shared<::brink::PageOpResult>(std::move(res));
                dispatch([r](MainWindow* self) {
                    if (r->docId != self->m_splitDocId || !r->success || !self->m_splitRenderer || !self->m_splitViewport) return;
                    self->m_splitMetadata.pageCount = r->newPageCount;
                    self->m_splitMetadata.pageSizes = r->newPageSizes;
                    self->m_splitRenderer->InvalidateAllPagesAndSetSizes(self->m_splitMetadata.pageSizes);
                    self->m_splitViewport->SetContentSize(self->m_splitRenderer->ContentWidthPt(), self->m_splitRenderer->ContentHeightPt());
                    self->m_splitRenderer->ScheduleVisibleTiles(self->m_splitViewport->State(), true);
                    self->RequestSplitRender();
                    self->UpdateStatusText();
                });
            },
            nullptr, nullptr);

        // Build compact secondary pane UI (34px header + SwapChainPanel)
        m_splitRoot = ctrl::Grid{};
        SetRows(m_splitRoot, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });

        ctrl::Border hdr; hdr.Height(34); hdr.Padding({ 8, 0, 6, 0 }); hdr.BorderThickness({ 0, 0, 0, 1 });
        if (auto div = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"DividerStrokeColorDefaultBrush")).try_as<media::Brush>())
            hdr.BorderBrush(div);
        hdr.PointerPressed([this](auto const&, auto const&) { SetSplitFocused(true); });
        m_splitHeader = hdr;

        ctrl::Grid hdrOuter;
        m_splitFocusStrip = ctrl::Border{};
        m_splitFocusStrip.Height(2.0);
        m_splitFocusStrip.VerticalAlignment(xaml::VerticalAlignment::Top);
        m_splitFocusStrip.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
        m_splitFocusStrip.Margin({ -8, 0, -6, 0 });
        auto accCol = winrt::Windows::UI::ColorHelper::FromArgb(255, 0x00, 0x78, 0xD4);
        if (auto a = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"SystemAccentColor")).try_as<winrt::Windows::UI::Color>()) accCol = *a;
        m_splitFocusStrip.Background(media::SolidColorBrush(accCol));
        m_splitFocusStrip.Opacity(0.0);
        m_splitFocusStrip.IsHitTestVisible(false);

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
            SetSplitFocused(true);
            ctrl::MenuFlyout m;
            m.ShouldConstrainToRootBounds(true);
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

        // Right: page counter, zoom -/+, orientation toggle, sync scroll toggle, close button
        ctrl::StackPanel rightSp; rightSp.Orientation(ctrl::Orientation::Horizontal); rightSp.Spacing(2); rightSp.VerticalAlignment(xaml::VerticalAlignment::Center);
        m_splitPageText = ctrl::TextBlock{}; m_splitPageText.FontSize(11.5); m_splitPageText.Opacity(0.7);
        m_splitPageText.VerticalAlignment(xaml::VerticalAlignment::Center); m_splitPageText.Margin({ 0, 0, 6, 0 });
        auto zOut = MakeIconBtn(L"\xE738", T(Str::ZoomOut), [this]() {
            SetSplitFocused(true);
            if (m_splitViewport) { m_splitZoomFitMode = ::brink::ZoomFitMode::Manual; const auto& vp = m_splitViewport->State(); m_splitViewport->ZoomAroundPoint(vp.zoom / 1.25f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f); }
        }, 26, 26);
        auto zIn = MakeIconBtn(L"\xE710", T(Str::ZoomIn), [this]() {
            SetSplitFocused(true);
            if (m_splitViewport) { m_splitZoomFitMode = ::brink::ZoomFitMode::Manual; const auto& vp = m_splitViewport->State(); m_splitViewport->ZoomAroundPoint(vp.zoom * 1.25f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f); }
        }, 26, 26);
        m_splitOrientBtn = MakeIconBtn(m_splitHorizontal ? L"\xE89A" : L"\xE745",
            m_splitHorizontal ? T(Str::SplitVerticalTip) : T(Str::SplitHorizontalTip),
            [this]() { OnToggleSplitOrientationClicked(nullptr, nullptr); }, 26, 26);
        m_splitSyncBtn = ctrl::Primitives::ToggleButton{}; m_splitSyncBtn.Width(26); m_splitSyncBtn.Height(26); m_splitSyncBtn.Padding({ 0, 0, 0, 0 });
        m_splitSyncBtn.BorderThickness({ 0, 0, 0, 0 }); m_splitSyncBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        m_splitSyncBtn.IsChecked(m_splitSyncScroll); m_splitSyncBtn.Content(MakeIcon(L"\xE71B", 12));
        ctrl::ToolTipService::SetToolTip(m_splitSyncBtn, winrt::box_value(T(Str::SyncScrollTip)));
        m_splitSyncBtn.Click([this](auto const&, auto const&) {
            m_splitSyncScroll = m_splitSyncBtn.IsChecked().GetBoolean();
            if (m_splitSyncScroll) SyncSplitPaneFrom(!m_splitFocused);
        });
        auto closeBtn = MakeIconBtn(L"\xE711", T(Str::CloseSplitScreen), [this]() { CloseSplitView(); }, 26, 26);

        rightSp.Children().Append(m_splitPageText); rightSp.Children().Append(zOut); rightSp.Children().Append(zIn);
        rightSp.Children().Append(m_splitOrientBtn); rightSp.Children().Append(m_splitSyncBtn); rightSp.Children().Append(closeBtn);
        ctrl::Grid::SetColumn(docBtn, 0); ctrl::Grid::SetColumn(rightSp, 1);
        hdrGrid.Children().Append(docBtn); hdrGrid.Children().Append(rightSp);
        hdrOuter.Children().Append(m_splitFocusStrip);
        hdrOuter.Children().Append(hdrGrid);
        hdr.Child(hdrOuter);

        m_splitCanvas = ctrl::SwapChainPanel{};
        SetElementCursor(m_splitCanvas, winrt::Microsoft::UI::Input::InputSystemCursorShape::Arrow);
        m_splitCanvas.Loaded([this](auto const&, auto const&) {
            if (m_splitCanvasReady || !m_splitOpen || !m_splitGraphics) return;
            // Share primary's D3D11/D2D1 device so opening Split Screen adds ~0 MB driver overhead!
            const bool ok = (m_graphics && m_graphics->IsReady())
                ? m_splitGraphics->InitializeShared(m_splitCanvas, *m_graphics)
                : m_splitGraphics->Initialize(m_splitCanvas);
            if (!ok) return;
            m_splitCanvasReady = true;
            m_splitViewport->Initialize(m_splitCanvas, [this](const ::brink::ViewportState& vp, bool settled) {
                if (!m_splitOpen || m_isClosed) return;
                if (m_splitRenderer) m_splitRenderer->ScheduleVisibleTiles(vp, settled);
                RequestSplitRender();
                if (m_splitSyncScroll && !m_syncingSplitScroll && m_splitFocused && m_splitRenderer && m_splitRenderer->HasDocument())
                    SyncSplitPaneFrom(false);
                if (settled && m_splitRenderer && m_splitPageText && m_splitRenderer->PageCount() > 0)
                {
                    m_splitPageText.Text(std::to_wstring(m_splitRenderer->CurrentPageIndex(vp) + 1) + L" / " + std::to_wstring(m_splitRenderer->PageCount()));
                    if (m_splitFocused) UpdateStatusText();
                }
            });
            UpdateSplitCanvasSize();
            if (!m_splitFilePath.empty()) LoadSplitDocument(m_splitFilePath, m_splitPendingInitialPage);
        });
        m_splitCanvas.SizeChanged([this](auto const&, auto const&) { UpdateSplitCanvasSize(); });
        m_splitCanvas.CompositionScaleChanged([this](auto const&, auto const&) { UpdateSplitCanvasSize(); });
        m_splitCanvas.PointerPressed([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            SetSplitFocused(true);
            const auto pt = e.GetCurrentPoint(m_splitCanvas);
            if (e.Pointer().PointerDeviceType() == winrt::Microsoft::UI::Input::PointerDeviceType::Mouse &&
                pt.Properties().IsMiddleButtonPressed())
            {
                m_splitMiddlePanning = true;
                m_splitMiddleLastX = pt.Position().X; m_splitMiddleLastY = pt.Position().Y;
                m_splitCanvas.CapturePointer(e.Pointer());
                e.Handled(true); return;
            }
            if (m_splitViewport) m_splitViewport->OnPointerPressed(e);
        });
        m_splitCanvas.PointerMoved([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            if (!m_splitMiddlePanning || !m_splitViewport) return;
            const auto pt = e.GetCurrentPoint(m_splitCanvas);
            const double dx = pt.Position().X - m_splitMiddleLastX, dy = pt.Position().Y - m_splitMiddleLastY;
            m_splitMiddleLastX = pt.Position().X; m_splitMiddleLastY = pt.Position().Y;
            m_splitViewport->ScrollBy(static_cast<float>(-dx), static_cast<float>(-dy), false);
            e.Handled(true);
        });
        m_splitCanvas.PointerReleased([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            if (!m_splitMiddlePanning) return;
            m_splitMiddlePanning = false;
            m_splitCanvas.ReleasePointerCapture(e.Pointer());
            e.Handled(true);
        });
        m_splitCanvas.PointerCaptureLost([this](auto const&, auto const&) { m_splitMiddlePanning = false; });
        m_splitCanvas.PointerWheelChanged([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
            SetSplitFocused(true);
            if (e.KeyModifiers() == winrt::Windows::System::VirtualKeyModifiers::Control)
                m_splitZoomFitMode = ::brink::ZoomFitMode::Manual;
            if (m_splitViewport) m_splitViewport->OnPointerWheelChanged(e, m_splitCanvas);
        });
        m_splitCanvas.RightTapped([this](auto const&, xaml::Input::RightTappedRoutedEventArgs const& e) {
            SetSplitFocused(true);
            if (!m_splitRenderer || !m_splitRenderer->HasDocument()) return;
            ctrl::MenuFlyout menu;
            menu.ShouldConstrainToRootBounds(true);
            AddMenuItem(menu, T(Str::RotateClockwise), L"\xE7AD", [this]() { OnRotateCurrentPageCwClicked(nullptr, nullptr); });
            AddMenuItem(menu, T(Str::ZoomIn), L"\xE710", [this]() { OnZoomInClicked(nullptr, nullptr); });
            AddMenuItem(menu, T(Str::ZoomOut), L"\xE738", [this]() { OnZoomOutClicked(nullptr, nullptr); });
            AddMenuItem(menu, T(Str::FitToPage), L"\xE740", [this]() { OnFitPageClicked(nullptr, nullptr); });
            menu.Items().Append(ctrl::MenuFlyoutSeparator{});
            AddMenuItem(menu, T(Str::Print), L"\xE749", [this]() { TriggerPrintActiveFile(); });
            ApplyThemeToFlyout(menu);
            const auto pt = e.GetPosition(m_splitCanvas);
            ctrl::Primitives::FlyoutShowOptions opts;
            opts.Position(pt);
            opts.ExclusionRect(winrt::Windows::Foundation::Rect{ pt.X - 4.0f, pt.Y - 4.0f, 8.0f, 8.0f });
            menu.ShowAt(m_splitCanvas, opts);
            e.Handled(true);
        });

        ctrl::Grid::SetRow(hdr, 0); ctrl::Grid::SetRow(m_splitCanvas, 1);
        m_splitRoot.Children().Append(hdr); m_splitRoot.Children().Append(m_splitCanvas);
        ApplyThemeToElement(m_splitRoot);

        SplitPaneHost().Content(m_splitRoot);
        SplitPaneHost().Visibility(xaml::Visibility::Visible);
        SplitPaneSplitter().Visibility(xaml::Visibility::Visible);
        ApplySplitOrientationLayout();
        RefreshToolbarUi();
    }

    if (!targetPath.empty())
    {
        m_splitFilePath = targetPath;
        m_splitPendingInitialPage = initialPage;
        if (m_splitCanvasReady) LoadSplitDocument(targetPath, initialPage);
    }
}

void MainWindow::LoadSplitDocument(std::wstring const& filePath, uint32_t initialPage)
{
    if (!m_splitOpen || !m_splitWorker || filePath.empty()) return;
    m_splitFilePath = filePath;
    m_splitPendingInitialPage = initialPage;
    if (m_splitTitleText) m_splitTitleText.Text(ExtractFileName(filePath));
    m_splitDocId = m_splitWorker->RequestOpen(filePath);
}

void MainWindow::ApplySplitOrientationLayout()
{
    if (!m_splitOpen)
    {
        SplitCol2().Width({ 0, xaml::GridUnitType::Pixel });
        SplitRow2().Height({ 0, xaml::GridUnitType::Pixel });
        return;
    }

    const double totalW = std::max(360.0, SplitContainerGrid().ActualWidth());
    const double totalH = std::max(260.0, SplitContainerGrid().ActualHeight());
    const double sideW = m_sidebarOpen ? m_sidebarWidth : 0.0;

    if (m_splitHorizontal)
    {
        // Top / Bottom split
        SplitCol0().Width({ 1.0, xaml::GridUnitType::Star });
        SplitCol2().Width({ 0, xaml::GridUnitType::Pixel });
        const double availH = std::max(240.0, totalH - 5.0);
        const double splitH = std::clamp(availH * (1.0 - m_splitRatio), 140.0, availH - 140.0);
        SplitRow0().Height({ 1.0, xaml::GridUnitType::Star });
        SplitRow2().Height({ splitH, xaml::GridUnitType::Pixel });

        ctrl::Grid::SetRow(SplitPaneSplitter(), 1); ctrl::Grid::SetColumn(SplitPaneSplitter(), 0);
        SplitPaneSplitter().Width(std::numeric_limits<double>::quiet_NaN());
        SplitPaneSplitter().Height(5.0);
        SetElementCursor(SplitPaneSplitter(), winrt::Microsoft::UI::Input::InputSystemCursorShape::SizeNorthSouth);

        ctrl::Grid::SetRow(SplitPaneHost(), 2); ctrl::Grid::SetColumn(SplitPaneHost(), 0);
        if (m_splitViewport) m_splitViewport->SetLeftInset(static_cast<float>(sideW), false);
        if (m_splitHeader) m_splitHeader.Padding({ 8.0 + sideW, 0.0, 6.0, 0.0 });
    }
    else
    {
        // Side-by-side (Vertical) split
        SplitRow0().Height({ 1.0, xaml::GridUnitType::Star });
        SplitRow2().Height({ 0, xaml::GridUnitType::Pixel });
        const double availW = std::max(360.0, totalW - sideW - 5.0);
        const double splitW = std::clamp(availW * (1.0 - m_splitRatio), 180.0, availW - 180.0);
        SplitCol0().Width({ 1.0, xaml::GridUnitType::Star });
        SplitCol2().Width({ splitW, xaml::GridUnitType::Pixel });

        ctrl::Grid::SetRow(SplitPaneSplitter(), 0); ctrl::Grid::SetColumn(SplitPaneSplitter(), 1);
        SplitPaneSplitter().Width(5.0);
        SplitPaneSplitter().Height(std::numeric_limits<double>::quiet_NaN());
        SetElementCursor(SplitPaneSplitter(), winrt::Microsoft::UI::Input::InputSystemCursorShape::SizeWestEast);

        ctrl::Grid::SetRow(SplitPaneHost(), 0); ctrl::Grid::SetColumn(SplitPaneHost(), 2);
        if (m_splitViewport) m_splitViewport->SetLeftInset(0.0f, false);
        if (m_splitHeader) m_splitHeader.Padding({ 8.0, 0.0, 6.0, 0.0 });
    }

    if (m_splitOrientBtn)
    {
        m_splitOrientBtn.Content(MakeIcon(m_splitHorizontal ? L"\xE89A" : L"\xE745", 13));
        ctrl::ToolTipService::SetToolTip(m_splitOrientBtn, winrt::box_value(
            m_splitHorizontal ? T(Str::SplitVerticalTip) : T(Str::SplitHorizontalTip)));
    }
}

void MainWindow::SyncSplitPaneFrom(bool fromPrimary)
{
    if (!m_splitOpen || !m_splitSyncScroll || m_syncingSplitScroll) return;
    if (!m_renderer || !m_viewport || !m_splitRenderer || !m_splitViewport) return;
    if (!m_renderer->HasDocument() || !m_splitRenderer->HasDocument()) return;

    auto* srcR = fromPrimary ? m_renderer.get() : m_splitRenderer.get();
    auto* srcV = fromPrimary ? m_viewport.get() : m_splitViewport.get();
    auto* dstR = fromPrimary ? m_splitRenderer.get() : m_renderer.get();
    auto* dstV = fromPrimary ? m_splitViewport.get() : m_viewport.get();

    const auto& svp = srcV->State();
    const auto& dvp = dstV->State();
    const uint32_t srcPage = srcR->CurrentPageIndex(svp);
    const uint32_t dstCount = dstR->PageCount();
    if (dstCount == 0) return;
    const uint32_t dstPage = std::min(srcPage, dstCount - 1);

    m_syncingSplitScroll = true;
    if (dstR->IsDiscreteMode())
    {
        if (dstR->CurrentPageIndex(dvp) != dstPage)
        {
            dstR->SetDiscreteActivePage(dstPage);
            dstV->SetContentSize(dstR->ContentWidthPt(), dstR->ContentHeightPt());
            const auto fitMode = fromPrimary ? m_splitZoomFitMode : (ActiveSession() ? ActiveSession()->zoomFitMode : ::brink::ZoomFitMode::Manual);
            float z = dvp.zoom;
            if (fitMode == ::brink::ZoomFitMode::FitPage) z = dstR->FitPageZoom(dstV->EffectiveWidthDip(), dvp.viewportHeightDip, dstPage);
            else if (fitMode == ::brink::ZoomFitMode::FitWidth) z = dstR->FitWidthZoom(dstV->EffectiveWidthDip(), dstPage);
            const bool fitsH = (dstR->ContentHeightPt() * z <= dvp.viewportHeightDip + 2.0f);
            const float y = fitsH ? dstR->PageCenterYDip(dstPage, z, dvp.viewportHeightDip) : 0.0f;
            dstV->SetZoomCentered(z, y, false);
            dstR->ScheduleVisibleTiles(dstV->State(), true);
            if (fromPrimary) RequestSplitRender(); else RequestRender();
            if (fromPrimary && m_splitPageText)
                m_splitPageText.Text(std::to_wstring(dstPage + 1) + L" / " + std::to_wstring(dstCount));
        }
    }
    else
    {
        float targetY = dstR->PageTopYDip(dstPage, dvp.zoom);
        if (!srcR->IsDiscreteMode())
        {
            // Preserve intra-page scroll fraction across differing page heights/zooms!
            float sL = 0, sT = 0, sW = 0, sH = 0;
            float dL = 0, dT = 0, dW = 0, dH = 0;
            if (srcR->PageRectDip(srcPage, svp, sL, sT, sW, sH) && sH > 1.0f &&
                dstR->PageRectDip(dstPage, dvp, dL, dT, dW, dH) && dH > 1.0f)
            {
                const float frac = std::clamp(-sT / sH, 0.0f, 0.98f);
                targetY = dstR->PageTopYDip(dstPage, dvp.zoom) + frac * dH;
            }
        }
        if (std::abs(dvp.scrollY - targetY) > 1.0f) dstV->ScrollToY(targetY, false);
    }
    m_syncingSplitScroll = false;
}

void MainWindow::HandleSplitDiscretePageStep(int delta)
{
    if (!m_splitOpen || !m_splitRenderer || !m_splitViewport || !m_splitRenderer->HasDocument()) return;
    const auto& vp = m_splitViewport->State();
    const uint32_t cur = m_splitRenderer->CurrentPageIndex(vp);
    const uint32_t next = (delta > 0) ? m_splitRenderer->NextSpreadRowPage(cur) : m_splitRenderer->PrevSpreadRowPage(cur);
    if (next == cur) return;
    const bool wasFocused = m_splitFocused;
    m_splitFocused = true;
    const bool center = m_splitRenderer->IsDiscreteMode() &&
        (m_splitZoomFitMode == ::brink::ZoomFitMode::FitPage || m_splitRenderer->ContentHeightPt() * vp.zoom <= vp.viewportHeightDip + 2.0f);
    JumpToPage(next, center, false);
    m_splitFocused = wasFocused;
    if (m_splitSyncScroll) SyncSplitPaneFrom(false);
}

void MainWindow::CloseSplitView()
{
    if (!m_splitOpen) return;
    ShutdownSplitView();
    SplitPaneHost().Content(nullptr);
    SplitPaneHost().Visibility(xaml::Visibility::Collapsed);
    SplitPaneSplitter().Visibility(xaml::Visibility::Collapsed);
    SplitCol2().Width({ 0, xaml::GridUnitType::Pixel });
    SplitRow2().Height({ 0, xaml::GridUnitType::Pixel });
    m_splitFocused = false;
    // Trim shared DXGI residency + compact CRT/process heap so closing Split Screen returns RAM immediately!
    if (m_graphics) m_graphics->Trim();
    HeapCompact(GetProcessHeap(), 0);
    UpdateStatusText();
    RefreshToolbarUi();
}

void MainWindow::ShutdownSplitView()
{
    m_splitOpen = false; m_splitCanvasReady = false; m_splitRenderScheduled = false;
    m_splitFocused = false; m_splitMiddlePanning = false;
    if (m_splitViewport) { m_splitViewport->Shutdown(); m_splitViewport.reset(); }
    if (m_splitWorker) { m_splitWorker->RequestClose(); m_splitWorker->Shutdown(); m_splitWorker.reset(); }
    if (m_splitRenderer) { m_splitRenderer->ClearDocument(); m_splitRenderer->ReleaseGpuResources(); m_splitRenderer.reset(); }
    if (m_splitGraphics) { m_splitGraphics->Shutdown(); m_splitGraphics.reset(); }
    m_splitMetadata = {};
    m_splitRoot = nullptr; m_splitHeader = nullptr; m_splitFocusStrip = nullptr;
    m_splitCanvas = nullptr; m_splitTitleText = nullptr; m_splitPageText = nullptr;
    m_splitSyncBtn = nullptr; m_splitOrientBtn = nullptr;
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
    if (m_splitRenderer->HasDocument())
    {
        const float effW = m_splitViewport->EffectiveWidthDip();
        if (m_splitRenderer->SetViewportAspect(effW / std::max(1.0f, h)))
            m_splitViewport->SetContentSize(m_splitRenderer->ContentWidthPt(), m_splitRenderer->ContentHeightPt());
        if (m_splitZoomFitMode != ::brink::ZoomFitMode::Manual)
        {
            const auto& vp = m_splitViewport->State();
            const uint32_t cur = m_splitRenderer->CurrentPageIndex(vp);
            const float z = (m_splitZoomFitMode == ::brink::ZoomFitMode::FitWidth)
                ? m_splitRenderer->FitWidthZoom(effW, cur)
                : m_splitRenderer->FitPageZoom(effW, h, cur);
            const float y = (m_splitZoomFitMode == ::brink::ZoomFitMode::FitPage || m_splitRenderer->IsDiscreteMode())
                ? m_splitRenderer->PageCenterYDip(cur, z, h) : vp.scrollY * (z / std::max(0.05f, vp.zoom));
            m_splitViewport->SetZoomCentered(z, y, false);
        }
    }
    m_splitRenderer->ScheduleVisibleTiles(m_splitViewport->State(), true);
    RenderSplitFrame();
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
    const auto p = e.GetCurrentPoint(SplitContainerGrid()).Position();
    m_splitDragStartPos = m_splitHorizontal ? p.Y : p.X;
    m_splitDragStartRatio = m_splitRatio;
    SplitPaneSplitter().CapturePointer(e.Pointer());
    e.Handled(true);
}

void MainWindow::OnSplitSplitterMoved(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& e)
{
    if (!m_resizingSplit || !m_splitOpen) return;
    const auto p = e.GetCurrentPoint(SplitContainerGrid()).Position();
    if (m_splitHorizontal)
    {
        const double avail = std::max(240.0, SplitContainerGrid().ActualHeight() - 5.0);
        m_splitRatio = std::clamp(m_splitDragStartRatio + (p.Y - m_splitDragStartPos) / avail, 0.25, 0.75);
    }
    else
    {
        const double avail = std::max(360.0, SplitContainerGrid().ActualWidth() - (m_sidebarOpen ? m_sidebarWidth : 0.0) - 5.0);
        m_splitRatio = std::clamp(m_splitDragStartRatio + (p.X - m_splitDragStartPos) / avail, 0.25, 0.75);
    }
    ApplySplitOrientationLayout();
    e.Handled(true);
}

void MainWindow::OnSplitSplitterReleased(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& e)
{
    m_resizingSplit = false; m_cursorIsSizeWE = false;
    SplitPaneSplitter().ReleasePointerCapture(e.Pointer());
    e.Handled(true);
}

} // namespace winrt::brink::implementation
