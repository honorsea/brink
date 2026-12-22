#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "App.xaml.h"
#include "UI/UiHelpers.h"

#include <microsoft.ui.xaml.window.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Microsoft.UI.Interop.h>

#pragma comment(lib, "comctl32.lib")

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;

namespace winrt::brink::implementation
{

MainWindow::MainWindow()
{
    InitializeComponent();
    m_dispatcher = DispatcherQueue();
    m_statePath = ::brink::AppStateStore::DefaultStatePath();
    ::brink::AppStateStore::Load(m_statePath, m_appState);

    m_toolSettings = m_appState.toolPresets;
    m_toolSettings.activeTool = ::brink::InkTool::Pan;
    m_themeMode = m_appState.themeMode;
    m_language = m_appState.language;
    ::brink::ui::L10n::SetLanguage(m_language);
    m_darkPaperInDarkMode = m_appState.darkPaperInDarkMode;
    m_verticalTabs = m_appState.verticalTabs;
    m_splitHorizontal = m_appState.splitHorizontal;

    m_graphics = std::make_unique<::brink::GraphicsDevice>();
    m_renderer = std::make_unique<::brink::TileRenderer>(nullptr);
    m_viewport = std::make_unique<::brink::ViewportController>();
    m_inkInput = std::make_unique<::brink::InkInputController>();

    ConfigureTitleBar();
    ApplyPersistedWindowGeometry();
    ApplyThemeAndChromeColors();

    // Subclass HWND so right-clicking HTCAPTION opens brink's Fluent 2 Title Bar menu instead of OS system menu.
    if (HWND hwnd = GetHwnd())
    {
        if (SetWindowSubclass(hwnd, &MainWindow::TitleBarSubclassProc, 1, reinterpret_cast<DWORD_PTR>(this)))
            m_subclassInstalled = true;
    }

    VisibilityChanged([this](auto const&, xaml::WindowVisibilityChangedEventArgs const& args) {
        if (m_isClosed) return;
        if (!args.Visible())
        {
            if (m_renderer) m_renderer->ReleaseGpuResources();
            if (m_graphics) m_graphics->Trim();
            for (const auto& s : m_sessions) if (s->worker) s->worker->RequestTrimCache(0);
        }
        else if (m_canvasReady && m_renderer && m_viewport)
        {
            m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
            RequestRender();
        }
    });

    // Set explicit WinUI 3 cursors on startup (prevents cold-boot busy/wait cursor before first click!)
    ::brink::ui::SetElementCursor(RootGrid(), winrt::Microsoft::UI::Input::InputSystemCursorShape::Arrow);
    ::brink::ui::SetElementCursor(DocumentCanvas(), winrt::Microsoft::UI::Input::InputSystemCursorShape::Arrow);
    ::brink::ui::SetElementCursor(SplitPaneSplitter(), winrt::Microsoft::UI::Input::InputSystemCursorShape::SizeWestEast);

    // Intercept window close to prompt if any open document has unsaved changes
    if (auto aw = AppWindow())
    {
        aw.Closing([this](auto const&, winrt::Microsoft::UI::Windowing::AppWindowClosingEventArgs const& args) {
            if (m_allowCloseWithoutPrompt || m_isClosed) return;
            CloseAllInlineOverlays(true);
            bool anyDirty = false;
            for (const auto& s : m_sessions)
                if (IsSessionDirty(s)) { anyDirty = true; break; }
            if (anyDirty)
            {
                args.Cancel(true);
                if (!m_closePromptOpen) ConfirmCloseWindowAsync();
            }
        });
    }

    Closed([this](auto const&, xaml::WindowEventArgs const&) {
        if (m_isClosed) return;
        m_isClosed = true;
        SaveActiveSessionReadingState();
        CaptureAndSaveAppState();
        ShutdownAllResources();
        App::UnregisterWindow(*this);
    });

    CreateSession(true);
    PopulateRecentFilesUi(true);
    ApplyVerticalTabsMode(m_verticalTabs, false); // Start collapsed on launch even when vertical tabs are enabled!
    ApplyDarkPaperState();
    ApplyLocalization();
    RefreshToolbarUi();
}

MainWindow::~MainWindow()
{
    ShutdownAllResources();
}

void MainWindow::ShutdownAllResources()
{
    if (m_subclassInstalled)
    {
        if (HWND hwnd = GetHwnd()) RemoveWindowSubclass(hwnd, &MainWindow::TitleBarSubclassProc, 1);
        m_subclassInstalled = false;
    }
    if (m_activeToolFlyout) { try { m_activeToolFlyout.Hide(); } catch (...) {} m_activeToolFlyout = nullptr; }
    CleanupPrintResources();
    StopReadAloudSpeech();
    if (m_mediaPlayer)
    {
        if (m_mediaEndedToken.value) { try { m_mediaPlayer.MediaEnded(m_mediaEndedToken); } catch (...) {} m_mediaEndedToken = {}; }
        try { m_mediaPlayer.Close(); } catch (...) {}
        m_mediaPlayer = nullptr;
    }
    if (m_synthesizer) { try { m_synthesizer.Close(); } catch (...) {} m_synthesizer = nullptr; }
    if (m_shareManager && m_shareDataRequestedToken.value)
    {
        try { m_shareManager.DataRequested(m_shareDataRequestedToken); } catch (...) {}
        m_shareDataRequestedToken = {};
        m_shareManager = nullptr;
    }
    ShutdownSplitView();
    if (m_inkInput) { m_inkInput->Shutdown(); m_inkInput.reset(); }
    if (m_viewport) { m_viewport->Shutdown(); m_viewport.reset(); }
    for (auto& s : m_sessions)
    {
        if (s && s->worker) { s->worker->Shutdown(); s->worker.reset(); }
    }
    m_sessions.clear();
    m_thumbnailImages.clear(); m_thumbSources.clear(); m_organizerImages.clear();
    if (m_renderer) { m_renderer->ReleaseGpuResources(); m_renderer.reset(); }
    if (m_graphics) { m_graphics->Shutdown(); m_graphics.reset(); }
}

LRESULT CALLBACK MainWindow::TitleBarSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR refData)
{
    auto* self = reinterpret_cast<MainWindow*>(refData);
    if (self && !self->m_isClosed)
    {
        if (msg == WM_NCRBUTTONUP && wParam == HTCAPTION)
        {
            POINT pt{ static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
            ScreenToClient(hwnd, &pt);
            const double scale = self->RootGrid().XamlRoot() ? self->RootGrid().XamlRoot().RasterizationScale() : 1.0;
            const winrt::Windows::Foundation::Point dipPt{
                static_cast<float>(pt.x / std::max(0.5, scale)),
                static_cast<float>(pt.y / std::max(0.5, scale))
            };
            if (self->m_dispatcher)
                self->m_dispatcher.TryEnqueue([self, dipPt]() { if (!self->m_isClosed) self->ShowTitleBarContextMenu(dipPt); });
            return 0; // Suppress Win32 system window menu
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

HWND MainWindow::GetHwnd() const noexcept
{
    HWND hwnd = nullptr;
    try
    {
        auto native = const_cast<MainWindow*>(this)->try_as<::IWindowNative>();
        if (native) native->get_WindowHandle(&hwnd);
    }
    catch (...) {}
    return hwnd;
}

bool MainWindow::IsDarkEffectiveTheme()
{
    if (m_themeMode == ::brink::AppThemeMode::Dark) return true;
    if (m_themeMode == ::brink::AppThemeMode::Light) return false;
    return RootGrid().ActualTheme() == xaml::ElementTheme::Dark;
}

xaml::ElementTheme MainWindow::EffectiveElementTheme() const
{
    if (m_themeMode == ::brink::AppThemeMode::Dark) return xaml::ElementTheme::Dark;
    if (m_themeMode == ::brink::AppThemeMode::Light) return xaml::ElementTheme::Light;
    return xaml::ElementTheme::Default;
}

void MainWindow::ApplyThemeToElement(xaml::FrameworkElement const& fe) const
{
    if (fe) fe.RequestedTheme(EffectiveElementTheme());
}

void MainWindow::ApplyThemeToFlyout(ctrl::Primitives::FlyoutBase const& f) const
{
    if (!f) return;
    const auto theme = EffectiveElementTheme();
    if (auto fl = f.try_as<ctrl::Flyout>())
    {
        if (auto fe = fl.Content().try_as<xaml::FrameworkElement>()) fe.RequestedTheme(theme);
    }
    else if (auto mf = f.try_as<ctrl::MenuFlyout>())
    {
        for (auto const& item : mf.Items())
        {
            item.RequestedTheme(theme);
            if (auto sub = item.try_as<ctrl::MenuFlyoutSubItem>())
                for (auto const& child : sub.Items()) child.RequestedTheme(theme);
        }
    }
}

void MainWindow::ConfigureTitleBar()
{
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(TitleBarDragRegion());
    if (auto aw = AppWindow())
    {
        auto tb = aw.TitleBar();
        tb.ButtonBackgroundColor(winrt::Microsoft::UI::Colors::Transparent());
        tb.ButtonInactiveBackgroundColor(winrt::Microsoft::UI::Colors::Transparent());
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
        {
            std::wstring dir(exePath);
            if (auto slash = dir.find_last_of(L"\\/"); slash != std::wstring::npos)
            {
                std::wstring ico = dir.substr(0, slash + 1) + L"Assets\\brink.ico";
                if (GetFileAttributesW(ico.c_str()) != INVALID_FILE_ATTRIBUTES)
                    try { aw.SetIcon(ico); } catch (...) {}
            }
        }
    }
}

void MainWindow::ApplyPersistedWindowGeometry()
{
    auto aw = AppWindow();
    if (!aw) return;
    const auto& w = m_appState.window;
    if (w.valid && w.width >= 480 && w.height >= 320)
    {
        aw.MoveAndResize({ w.x, w.y, w.width, w.height });
        if (w.maximized)
            if (auto op = aw.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>()) op.Maximize();
    }
    else aw.Resize({ 1280, 820 });
}

void MainWindow::CaptureAndSaveAppState()
{
    if (auto aw = AppWindow())
    {
        bool isMax = false;
        if (auto op = aw.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>())
            isMax = (op.State() == winrt::Microsoft::UI::Windowing::OverlappedPresenterState::Maximized);
        m_appState.window.maximized = isMax;
        if (!isMax && !m_fullScreen)
        {
            const auto pos = aw.Position(); const auto sz = aw.Size();
            if (sz.Width >= 480 && sz.Height >= 320)
            { m_appState.window.valid = true; m_appState.window.x = pos.X; m_appState.window.y = pos.Y; m_appState.window.width = sz.Width; m_appState.window.height = sz.Height; }
        }
    }
    m_appState.toolPresets = m_toolSettings;
    m_appState.themeMode = m_themeMode;
    m_appState.language = m_language;
    m_appState.darkPaperInDarkMode = m_darkPaperInDarkMode;
    m_appState.verticalTabs = m_verticalTabs;
    m_appState.splitHorizontal = m_splitHorizontal;
    ::brink::AppStateStore::Save(m_statePath, m_appState);
}

void MainWindow::SaveActiveSessionReadingState()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || s->filePath.empty() || !m_viewport || !m_renderer) return;
    const auto& vp = m_viewport->State();
    s->hasSavedViewport = true; s->scrollX = vp.scrollX; s->scrollY = vp.scrollY; s->zoom = vp.zoom;
    ::brink::FileReadingState rs{
        m_renderer->CurrentPageIndex(vp), vp.zoom,
        s->layout.pageMode, s->layout.continuousScroll,
        s->layout.twoPageCoverOffset, s->layout.multiPageCount
    };
    ::brink::AppStateStore::UpdateFileState(m_appState, s->filePath, rs);
}

void MainWindow::OnCanvasLoaded(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (m_canvasReady) return;
    if (!m_graphics->Initialize(DocumentCanvas())) return;
    m_canvasReady = true;

    m_viewport->Initialize(DocumentCanvas(), [this](const ::brink::ViewportState& vp, bool settled) {
        if (m_isClosed) return;
        if (m_inkInput) m_inkInput->UpdateViewportState(vp);
        if (m_renderer) m_renderer->ScheduleVisibleTiles(vp, settled);
        RequestRender();
        if (m_editingFreeText || m_editingNote || m_editingForm || m_selectedShapeId != 0 || m_selectedStrokeId != 0)
            RepositionActiveInlineOverlay();
        if (m_splitOpen && m_splitSyncScroll && !m_syncingSplitScroll && !m_splitFocused)
            SyncSplitPaneFrom(true);
        if (settled)
        {
            if (!m_splitFocused) UpdateStatusText();
            RequestVisiblePageFormFields();
            if (m_renderer) RequestVisiblePageText(m_renderer->CurrentPageIndex(vp));
        }
    });

    auto s = ActiveSession();
    m_inkInput->Initialize(DocumentCanvas(), *m_graphics, *m_renderer, *s->annotations, {
        [this]() { if (m_dispatcher) m_dispatcher.TryEnqueue([this]() { if (!m_isClosed && m_viewport) m_viewport->CancelInertia(); }); },
        [this]() {
            if (m_dispatcher) m_dispatcher.TryEnqueue([this]() {
                if (m_isClosed) return;
                if (auto act = ActiveSession()) UpdateTabHeader(act);
                RefreshToolbarUi();
                if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
            });
        },
        [this]() {
            if (m_dispatcher) m_dispatcher.TryEnqueue([this]() {
                if (m_isClosed) return;
                if (auto act = ActiveSession()) act->hasStylusAutoEnteredMarkup = true;
                m_toolSettings.activeTool = ::brink::InkTool::Pen;
                m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Pen;
                if (m_barMode != BarMode::Markup) SetBarMode(BarMode::Markup);
                else RefreshToolbarUi();
            });
        },
        [this](const ::brink::ForwardedPenEvent& ev) {
            if (m_dispatcher) m_dispatcher.TryEnqueue([this, ev]() {
                if (!m_isClosed) HandleForwardedPenEvent(ev);
            });
        }
    });
    m_inkInput->UpdateToolSettings(m_toolSettings);
    UpdateCanvasSize();
}

void MainWindow::OnCanvasSizeChanged(winrt::Windows::Foundation::IInspectable const&, xaml::SizeChangedEventArgs const&) { UpdateCanvasSize(); }
void MainWindow::OnCanvasCompositionScaleChanged(ctrl::SwapChainPanel const&, winrt::Windows::Foundation::IInspectable const&) { UpdateCanvasSize(); }

void MainWindow::UpdateCanvasSize()
{
    if (!m_canvasReady || m_isClosed) return;
    const float wDip = static_cast<float>(DocumentCanvas().ActualWidth());
    const float hDip = static_cast<float>(DocumentCanvas().ActualHeight());
    if (wDip <= 1.0f || hDip <= 1.0f) return;

    const float scale = std::max(1.0f, DocumentCanvas().CompositionScaleX());
    m_graphics->Resize(std::max(1u, static_cast<uint32_t>(std::lround(wDip * scale))),
                       std::max(1u, static_cast<uint32_t>(std::lround(hDip * scale))), scale);
    m_viewport->SetViewportSize(wDip, hDip, scale);
    m_inkInput->UpdateViewportState(m_viewport->State());

    if (auto s = ActiveSession(); s && s->isOpen && m_renderer->HasDocument())
    {
        const float effW = m_viewport->EffectiveWidthDip();
        if (m_renderer->SetViewportAspect(effW / std::max(1.0f, hDip)))
        {
            s->layout = m_renderer->Layout();
            m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());
        }
        if (!s->hasSavedViewport)
        {
            const float z = s->layout.continuousScroll
                ? m_renderer->FitWidthZoom(effW, 0)
                : m_renderer->FitPageZoom(effW, hDip, 0);
            const float y = s->layout.continuousScroll ? 0.0f : m_renderer->PageCenterYDip(0, z, hDip);
            m_viewport->SetZoomCentered(z, y, false);
            s->hasSavedViewport = true;
        }
        else if (s->zoomFitMode != ::brink::ZoomFitMode::Manual)
        {
            const auto& vp = m_viewport->State();
            const uint32_t cur = m_renderer->CurrentPageIndex(vp);
            const float z = (s->zoomFitMode == ::brink::ZoomFitMode::FitWidth)
                ? m_renderer->FitWidthZoom(effW, cur)
                : m_renderer->FitPageZoom(effW, hDip, cur);
            const float y = (s->zoomFitMode == ::brink::ZoomFitMode::FitPage || m_renderer->IsDiscreteMode())
                ? m_renderer->PageCenterYDip(cur, z, hDip)
                : std::max(0.0f, vp.scrollY * (z / std::max(0.05f, vp.zoom)));
            m_viewport->SetZoomCentered(z, y, false);
        }
    }
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    RenderFrame(); // Render synchronously on resize to prevent 1-frame left flash when toggling sidebar!
    UpdateStatusText();
}

void MainWindow::RequestRender()
{
    if (!m_canvasReady || m_renderScheduled || !m_dispatcher || m_isClosed) return;
    m_renderScheduled = true;
    auto weak = get_weak();
    m_dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::High, [weak]() {
        if (auto strong = weak.get()) { strong->m_renderScheduled = false; strong->RenderFrame(); }
    });
}

void MainWindow::RenderFrame()
{
    if (!m_canvasReady || m_isClosed || !m_graphics || !m_renderer || !m_viewport) return;
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    m_renderer->Render(*m_graphics, m_viewport->State());
}

void MainWindow::UpdateStatusText()
{
    auto* r = ActiveRenderer();
    auto* v = ActiveViewport();
    auto s = ActiveSession();
    const bool hasActiveDoc = (r && v && r->HasDocument());
    if (!hasActiveDoc)
    {
        PageJumpPanel().Visibility(xaml::Visibility::Collapsed);
        PageJumpDivider().Visibility(xaml::Visibility::Collapsed);
        ZoomPercentText().Text(L"100%");
        Title(L"brink");
        return;
    }
    const bool compact = (RootGrid().ActualWidth() > 10.0 && RootGrid().ActualWidth() < 660.0);
    PageJumpPanel().Visibility(compact ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
    PageJumpDivider().Visibility(compact ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);

    const auto& vp = v->State();
    const uint32_t cur = r->CurrentPageIndex(vp);
    const uint32_t total = r->PageCount();
    const int pct = static_cast<int>(std::lround((vp.zoom / 1.333333f) * 100.0f));
    if (PageJumpBox().FocusState() == xaml::FocusState::Unfocused) PageJumpBox().Text(std::to_wstring(cur + 1));
    PageCountText().Text(std::wstring(::brink::ui::T(::brink::ui::Str::OfTotalFormat)) + std::to_wstring(total));
    ZoomPercentText().Text(std::to_wstring(pct) + L"%");

    if (s && s->isOpen)
    {
        std::wstring title = s->displayTitle;
        if (IsSessionDirty(s)) title += L" *";
        title += L" - brink";
        Title(title);
    }
}

void MainWindow::HandleDiscretePageStep(int delta)
{
    if (IsSplitFocused()) { HandleSplitDiscretePageStep(delta); return; }
    auto s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer || !m_viewport) return;
    const auto& vp = m_viewport->State();
    const uint32_t cur = m_renderer->CurrentPageIndex(vp);
    const uint32_t next = (delta > 0) ? m_renderer->NextSpreadRowPage(cur) : m_renderer->PrevSpreadRowPage(cur);
    if (next == cur) return;
    const bool center = m_renderer->IsDiscreteMode() &&
        (s->zoomFitMode == ::brink::ZoomFitMode::FitPage || m_renderer->ContentHeightPt() * vp.zoom <= vp.viewportHeightDip + 2.0f);
    JumpToPage(next, center, false);
}

} // namespace winrt::brink::implementation
