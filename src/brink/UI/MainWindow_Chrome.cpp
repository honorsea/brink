#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

#include <commdlg.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Pickers.h>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "gdi32.lib")

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

namespace
{

void SetOrClearResource(xaml::ResourceDictionary const& rd, std::wstring const& key, winrt::Windows::Foundation::IInspectable const& val)
{
    auto k = winrt::box_value(key);
    if (val) rd.Insert(k, val);
    else if (rd.HasKey(k)) rd.Remove(k);
}

} // namespace

void MainWindow::SetBarMode(BarMode mode)
{
    if (m_barMode == mode) return;
    if (m_activeToolFlyout) { try { m_activeToolFlyout.Hide(); } catch (...) {} m_activeToolFlyout = nullptr; }
    CloseAllInlineOverlays(true);
    if (m_barMode == BarMode::ReadAloud) StopReadAloudSpeech();

    m_barMode = mode;
    ReadingCenterPanel().Visibility(mode == BarMode::Reading ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    ReadingRightGroup().Visibility(mode == BarMode::Reading ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    MarkupCenterPanel().Visibility(mode == BarMode::Markup ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    MarkupRightGroup().Visibility(mode == BarMode::Markup ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    ReadAloudCenterPanel().Visibility(mode == BarMode::ReadAloud ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    ReadAloudRightGroup().Visibility(mode == BarMode::ReadAloud ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);

    if (mode == BarMode::Reading) m_toolSettings.activeTool = ::brink::InkTool::Pan;
    else if (mode == BarMode::Markup && m_toolSettings.activeTool == ::brink::InkTool::Pan)
        m_toolSettings.activeTool = ::brink::InkTool::Pen;

    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    ApplyThemeAndChromeColors();
    RefreshToolbarUi();
    if (m_verticalTabs) RefreshVerticalTabsList();
    UpdateCenterToolbarAlignment();
}

void MainWindow::SyncTabThemeAndColors()
{
    const bool dark = IsDarkEffectiveTheme();
    const bool colored = (m_barMode != BarMode::Reading);
    const auto theme = EffectiveElementTheme();
    const auto plum = winrt::Windows::UI::ColorHelper::FromArgb(255, 0x5B, 0x35, 0x66);
    const auto teal = winrt::Windows::UI::ColorHelper::FromArgb(255, 0x26, 0x59, 0x5E);
    const auto surfCol = dark
        ? winrt::Windows::UI::ColorHelper::FromArgb(255, 0x28, 0x28, 0x28)
        : winrt::Windows::UI::ColorHelper::FromArgb(255, 0xF9, 0xF9, 0xF9);
    const auto selBgCol = colored ? ((m_barMode == BarMode::Markup) ? plum : teal) : surfCol;
    const auto selFgCol = (colored || dark)
        ? winrt::Microsoft::UI::Colors::White()
        : winrt::Windows::UI::ColorHelper::FromArgb(255, 24, 24, 28);
    const auto unselFgCol = dark
        ? winrt::Windows::UI::ColorHelper::FromArgb(215, 235, 235, 240)
        : winrt::Windows::UI::ColorHelper::FromArgb(215, 32, 32, 36);
    const auto hoverBgCol = dark
        ? winrt::Windows::UI::ColorHelper::FromArgb(24, 255, 255, 255)
        : winrt::Windows::UI::ColorHelper::FromArgb(18, 0, 0, 0);

    auto selBg = media::SolidColorBrush(selBgCol);
    auto selFg = media::SolidColorBrush(selFgCol);
    auto unselFg = media::SolidColorBrush(unselFgCol);
    auto hoverBg = media::SolidColorBrush(hoverBgCol);
    auto trans = media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent());

    auto applyRd = [&](xaml::ResourceDictionary const& rd) {
        SetOrClearResource(rd, L"TabViewItemHeaderBackgroundSelected", selBg);
        SetOrClearResource(rd, L"TabViewItemHeaderForegroundSelected", selFg);
        SetOrClearResource(rd, L"TabViewItemHeaderCloseButtonForegroundSelected", selFg);
        SetOrClearResource(rd, L"TabViewItemHeaderCloseButtonForegroundPointerOver", selFg);
        SetOrClearResource(rd, L"TabViewItemHeaderBackground", trans);
        SetOrClearResource(rd, L"TabViewItemHeaderBackgroundPointerOver", hoverBg);
        SetOrClearResource(rd, L"TabViewItemHeaderForeground", unselFg);
        SetOrClearResource(rd, L"TabViewItemHeaderForegroundPointerOver", selFg);
        SetOrClearResource(rd, L"TabViewButtonForeground", unselFg);
    };

    applyRd(DocumentTabs().Resources());
    // Nudge RequestedTheme to force WinUI 3 TabView & realized TabViewItems to re-evaluate ThemeResources live!
    const auto flipTheme = dark ? xaml::ElementTheme::Light : xaml::ElementTheme::Dark;
    const auto baseTheme = (theme == xaml::ElementTheme::Default) ? (dark ? xaml::ElementTheme::Dark : xaml::ElementTheme::Light) : theme;
    DocumentTabs().RequestedTheme(flipTheme);
    DocumentTabs().RequestedTheme(baseTheme);

    for (const auto& s : m_sessions)
    {
        if (!s || !s->tabItem) continue;
        const bool isActive = (s->sessionId == m_activeSessionId);
        applyRd(s->tabItem.Resources());
        const auto itemTheme = (isActive && colored) ? xaml::ElementTheme::Dark : baseTheme;
        s->tabItem.RequestedTheme(itemTheme == xaml::ElementTheme::Dark ? xaml::ElementTheme::Light : xaml::ElementTheme::Dark);
        s->tabItem.RequestedTheme(itemTheme);
        if (s->tabTitleBlock) s->tabTitleBlock.Foreground(isActive ? selFg : unselFg);
    }
}

void MainWindow::ApplyThemeAndChromeColors()
{
    const auto theme = EffectiveElementTheme();
    RootGrid().RequestedTheme(theme);
    const bool dark = IsDarkEffectiveTheme();
    const bool colored = (m_barMode != BarMode::Reading);

    const auto plum = winrt::Windows::UI::ColorHelper::FromArgb(255, 0x5B, 0x35, 0x66);
    const auto teal = winrt::Windows::UI::ColorHelper::FromArgb(255, 0x26, 0x59, 0x5E);
    const auto modeCol = (m_barMode == BarMode::Markup) ? plum : teal;

    auto appRes = xaml::Application::Current().Resources();
    if (colored)
    {
        auto modeBrush = media::SolidColorBrush(modeCol);
        auto whiteBrush = media::SolidColorBrush(winrt::Microsoft::UI::Colors::White());
        TopToolbar().Background(modeBrush);
        TopToolbar().BorderBrush(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(45, 255, 255, 255)));

        // Fix SidebarToggleButton contrast bug in Markup/Read Aloud mode: force Dark theme + ModeToolbarToggleButtonStyle!
        LeftControlsGroup().RequestedTheme(xaml::ElementTheme::Dark);
        if (auto st = appRes.TryLookup(winrt::box_value(L"ModeToolbarToggleButtonStyle")).try_as<xaml::Style>())
            SidebarToggleButton().Style(st);
        SidebarToggleButton().Background(media::SolidColorBrush(m_sidebarOpen
            ? winrt::Windows::UI::ColorHelper::FromArgb(62, 255, 255, 255)
            : winrt::Microsoft::UI::Colors::Transparent()));
        SidebarToggleIcon().Foreground(whiteBrush);
        SearchButtonIcon().Foreground(whiteBrush);
        PageCountText().Foreground(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(220, 255, 255, 255)));
        PageJumpBox().Foreground(whiteBrush);
        PageJumpDivider().Background(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(70, 255, 255, 255)));
    }
    else
    {
        // When Vertical Tabs is ON and Left Panel is collapsed, let TopToolbar blend seamlessly into Mica (Windows 11 Photos style)!
        const bool seamlessMica = (m_verticalTabs && !m_sidebarOpen);
        TopToolbar().ClearValue(ctrl::Border::BackgroundProperty());
        TopToolbar().ClearValue(ctrl::Border::BorderBrushProperty());
        if (seamlessMica)
        {
            TopToolbar().Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
            TopToolbar().BorderBrush(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
            CanvasWellGrid().Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        }
        else
        {
            const auto surfCol = dark
                ? winrt::Windows::UI::ColorHelper::FromArgb(255, 0x2A, 0x2A, 0x2C)
                : winrt::Windows::UI::ColorHelper::FromArgb(255, 0xF9, 0xF9, 0xF9);
            TopToolbar().Background(media::SolidColorBrush(surfCol));
            CanvasWellGrid().Background(media::SolidColorBrush(dark
                ? winrt::Windows::UI::ColorHelper::FromArgb(64, 16, 16, 18)
                : winrt::Windows::UI::ColorHelper::FromArgb(40, 225, 228, 234)));
        }

        LeftControlsGroup().RequestedTheme(theme);
        SidebarToggleButton().ClearValue(xaml::FrameworkElement::StyleProperty());
        SidebarToggleButton().ClearValue(ctrl::Control::BackgroundProperty());
        SidebarToggleIcon().ClearValue(ctrl::IconElement::ForegroundProperty());
        SearchButtonIcon().ClearValue(ctrl::IconElement::ForegroundProperty());
        PageCountText().ClearValue(ctrl::TextBlock::ForegroundProperty());
        PageJumpBox().ClearValue(ctrl::Control::ForegroundProperty());
        PageJumpDivider().ClearValue(ctrl::Border::BackgroundProperty());
    }

    SyncTabThemeAndColors();

    // Refresh sidebar panel surface color live when switching Light <-> Dark
    if (m_sidebarLoaded && m_sidebarPanel)
    {
        ApplyThemeToElement(m_sidebarPanel);
        m_sidebarPanel.Background(media::SolidColorBrush(dark
            ? winrt::Windows::UI::ColorHelper::FromArgb(255, 32, 32, 34)
            : winrt::Windows::UI::ColorHelper::FromArgb(255, 246, 246, 248)));
        m_sidebarPanel.BorderBrush(media::SolidColorBrush(dark
            ? winrt::Windows::UI::ColorHelper::FromArgb(30, 255, 255, 255)
            : winrt::Windows::UI::ColorHelper::FromArgb(24, 0, 0, 0)));
    }

    // Sync Windows 11 native title bar caption button colors
    if (auto aw = AppWindow())
    {
        auto tb = aw.TitleBar();
        const bool lightCaption = (!dark && !(m_verticalTabs && colored));
        const auto fg = lightCaption ? winrt::Windows::UI::ColorHelper::FromArgb(255, 26, 26, 28)
                                     : winrt::Windows::UI::ColorHelper::FromArgb(255, 245, 245, 248);
        const auto hov = lightCaption ? winrt::Windows::UI::ColorHelper::FromArgb(22, 0, 0, 0)
                                      : winrt::Windows::UI::ColorHelper::FromArgb(30, 255, 255, 255);
        tb.ButtonForegroundColor(fg);
        tb.ButtonHoverForegroundColor(fg);
        tb.ButtonHoverBackgroundColor(hov);
        tb.ButtonPressedForegroundColor(fg);
        tb.ButtonInactiveForegroundColor(winrt::Windows::UI::ColorHelper::FromArgb(140, fg.R, fg.G, fg.B));
    }

    // Propagate theme to XAML flyouts
    ApplyThemeToFlyout(OptionsFlyout());
    ApplyThemeToFlyout(ZoomMenuFlyout());
    ApplyThemeToFlyout(LayoutMenuFlyout());
    ApplyThemeToFlyout(EraserMenuFlyout());
    if (m_organizerLoaded && m_organizerPanel) ApplyThemeToElement(m_organizerPanel);
    if (m_splitOpen && m_splitRoot) ApplyThemeToElement(m_splitRoot);
    ApplyDarkPaperState();
}

void MainWindow::ApplyVerticalTabsMode(bool enabled, bool openSidebar)
{
    m_verticalTabs = enabled;
    if (enabled)
    {
        // Collapse Bar 1 into Bar 2 (48px tall to vertically center Windows 11 Tall caption buttons!)
        TitleBarRow().Height({ 0, xaml::GridUnitType::Pixel });
        if (!m_fullScreen) ToolbarRow().Height({ 48, xaml::GridUnitType::Pixel });
        TitleBarHost().Visibility(xaml::Visibility::Collapsed);
        MergedToolbarDragStrip().Visibility(xaml::Visibility::Visible);
        const double rightInset = 144.0;
        ReadingRightGroup().Margin({ 0, 0, rightInset, 0 });
        MarkupRightGroup().Margin({ 0, 0, rightInset, 0 });
        ReadAloudRightGroup().Margin({ 0, 0, rightInset, 0 });
        if (auto aw = AppWindow()) aw.TitleBar().PreferredHeightOption(winrt::Microsoft::UI::Windowing::TitleBarHeightOption::Tall);
        SetTitleBar(MergedToolbarDragStrip());
        if (openSidebar) SetSidebarVisible(true, ::brink::SidebarTab::Tabs);
        else { m_sidebarTab = ::brink::SidebarTab::Tabs; SetSidebarVisible(false, ::brink::SidebarTab::Tabs); }
    }
    else
    {
        if (!m_fullScreen) { TitleBarRow().Height({ 38, xaml::GridUnitType::Pixel }); ToolbarRow().Height({ 42, xaml::GridUnitType::Pixel }); }
        TitleBarHost().Visibility(m_fullScreen ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
        MergedToolbarDragStrip().Visibility(xaml::Visibility::Collapsed);
        ReadingRightGroup().Margin({ 0, 0, 0, 0 });
        MarkupRightGroup().Margin({ 0, 0, 0, 0 });
        ReadAloudRightGroup().Margin({ 0, 0, 0, 0 });
        if (auto aw = AppWindow()) aw.TitleBar().PreferredHeightOption(winrt::Microsoft::UI::Windowing::TitleBarHeightOption::Standard);
        SetTitleBar(TitleBarDragRegion());
        if (m_sidebarTab == ::brink::SidebarTab::Tabs) SetSidebarVisible(m_sidebarOpen, ::brink::SidebarTab::Outline);
    }
    if (m_sidebarLoaded) UpdateSidebarTabVisuals();
    ApplyThemeAndChromeColors();
    UpdateCenterToolbarAlignment();
}

void MainWindow::OnToolbarLayoutChanged(winrt::Windows::Foundation::IInspectable const&, xaml::SizeChangedEventArgs const&)
{
    UpdateCenterToolbarAlignment();
}

void MainWindow::UpdateCenterToolbarAlignment()
{
    const double totalW = ToolbarInnerGrid().ActualWidth();
    if (totalW <= 20.0) return;

    const double leftW = LeftControlsGroup().ActualWidth();
    const double rightW = RightControlsHost().ActualWidth();

    double centerW = 0.0;
    if (m_barMode == BarMode::Reading)        centerW = ReadingCenterPanel().ActualWidth();
    else if (m_barMode == BarMode::Markup)    centerW = MarkupCenterPanel().ActualWidth();
    else if (m_barMode == BarMode::ReadAloud) centerW = ReadAloudCenterPanel().ActualWidth();

    constexpr double baseMargin = 6.0;
    const double gapW = std::max(0.0, totalW - leftW - rightW - baseMargin * 2.0);
    const double slack = std::max(0.0, gapW - centerW);
    const double diff = rightW - leftW;

    double ml = baseMargin;
    double mr = baseMargin;
    if (diff > 0.0) ml += std::min(diff, slack);
    else            mr += std::min(-diff, slack);

    const auto cur = CenterToolsScrollViewer().Margin();
    if (std::abs(cur.Left - ml) > 0.5 || std::abs(cur.Right - mr) > 0.5)
        CenterToolsScrollViewer().Margin({ ml, 0.0, mr, 0.0 });
}

void MainWindow::UpdateResponsiveToolbar(double widthDip)
{
    auto s = ActiveSession();
    const bool hasDoc = (s && s->isOpen);
    const bool compact = (widthDip > 10.0 && widthDip < 660.0);
    PageJumpPanel().Visibility((hasDoc && !compact) ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    PageJumpDivider().Visibility((hasDoc && !compact) ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    if (m_splitOpen && widthDip > 10.0)
    {
        const double avail = std::max(200.0, widthDip - (m_sidebarOpen ? m_sidebarWidth : 0.0) - 5.0);
        SplitPaneCol().Width({ std::clamp(avail * (1.0 - m_splitRatio), 180.0, avail - 180.0), xaml::GridUnitType::Pixel });
    }
    UpdateCenterToolbarAlignment();
}

void MainWindow::ApplyDarkPaperState()
{
    if (m_renderer) m_renderer->SetDarkPaperEnabled(m_darkPaperInDarkMode);
    if (m_splitOpen && m_splitRenderer) { m_splitRenderer->SetDarkPaperEnabled(m_darkPaperInDarkMode); RequestSplitRender(); }
    RequestRender();
}

void MainWindow::SetLayoutMode(::brink::ReadingLayoutMode mode)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer || !m_viewport) return;
    const uint32_t curPage = m_renderer->CurrentPageIndex(m_viewport->State());
    s->layoutMode = mode;
    m_appState.defaultLayout = mode;
    m_renderer->SetLayoutMode(mode, s->twoPageCoverOffset);
    if (m_renderer->IsDiscreteMode()) m_renderer->SetDiscreteActivePage(curPage);
    m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());
    m_viewport->SetDiscretePageMode(m_renderer->IsDiscreteMode(), [this](int d) { HandleDiscretePageStep(d); });

    const auto& vp = m_viewport->State();
    const float z = (mode == ::brink::ReadingLayoutMode::Continuous)
        ? m_renderer->FitWidthZoom(vp.viewportWidthDip)
        : m_renderer->FitPageZoom(vp.viewportWidthDip, vp.viewportHeightDip, curPage);
    const float y = (mode == ::brink::ReadingLayoutMode::Continuous)
        ? m_renderer->PageTopYDip(curPage, z)
        : m_renderer->PageCenterYDip(curPage, z, vp.viewportHeightDip);
    m_viewport->SetZoomAndScroll(z, 0.0f, y, false);
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    RequestRender();
    RefreshToolbarUi();
    UpdateStatusText();
}

void MainWindow::ToggleFullScreen()
{
    m_fullScreen = !m_fullScreen;
    if (auto aw = AppWindow())
        aw.SetPresenter(m_fullScreen ? winrt::Microsoft::UI::Windowing::AppWindowPresenterKind::FullScreen
                                     : winrt::Microsoft::UI::Windowing::AppWindowPresenterKind::Overlapped);
    TitleBarRow().Height({ (m_fullScreen || m_verticalTabs) ? 0.0 : 38.0, xaml::GridUnitType::Pixel });
    ToolbarRow().Height({ m_fullScreen ? 0.0 : 42.0, xaml::GridUnitType::Pixel });
    TitleBarHost().Visibility((m_fullScreen || m_verticalTabs) ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
    TopToolbar().Visibility(m_fullScreen ? xaml::Visibility::Collapsed : xaml::Visibility::Visible);
    if (m_fullScreen && m_sidebarOpen) SetSidebarVisible(false, m_sidebarTab);
}

void MainWindow::JumpToPage(uint32_t pageIndex, bool centerInView, bool animate)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer || !m_viewport || m_renderer->PageCount() == 0) return;
    pageIndex = std::min(pageIndex, m_renderer->PageCount() - 1);
    const auto& vp = m_viewport->State();
    if (m_renderer->IsDiscreteMode())
    {
        m_renderer->SetDiscreteActivePage(pageIndex);
        m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());
        const float z = centerInView ? m_renderer->FitPageZoom(vp.viewportWidthDip, vp.viewportHeightDip, pageIndex) : vp.zoom;
        const bool fitsH = (m_renderer->ContentHeightPt() * z <= vp.viewportHeightDip + 2.0f);
        const float targetY = (centerInView || fitsH) ? m_renderer->PageCenterYDip(pageIndex, z, vp.viewportHeightDip) : 0.0f;
        m_viewport->SetZoomAndScroll(z, 0.0f, targetY, false);
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
        RequestRender();
    }
    else
    {
        const float y = centerInView ? m_renderer->PageCenterYDip(pageIndex, vp.zoom, vp.viewportHeightDip)
                                     : m_renderer->PageTopYDip(pageIndex, vp.zoom);
        m_viewport->ScrollToY(y, animate);
    }
    UpdateStatusText();
}

void MainWindow::RefreshToolbarUi()
{
    m_syncingControls = true;
    auto s = ActiveSession();
    const bool hasDoc = (s && s->isOpen);

    SidebarToggleButton().IsChecked(m_sidebarOpen);
    if (m_barMode != BarMode::Reading)
        SidebarToggleButton().Background(media::SolidColorBrush(m_sidebarOpen
            ? winrt::Windows::UI::ColorHelper::FromArgb(62, 255, 255, 255)
            : winrt::Microsoft::UI::Colors::Transparent()));

    ZoomOutButton().IsEnabled(hasDoc); ZoomInButton().IsEnabled(hasDoc); ZoomDropdownButton().IsEnabled(hasDoc);
    LayoutButton().IsEnabled(hasDoc); RotateCwButton().IsEnabled(hasDoc); OcrButton().IsEnabled(hasDoc);
    ReadAloudEnterButton().IsEnabled(hasDoc); MarkupEnterButton().IsEnabled(hasDoc);
    SaveButton().IsEnabled(hasDoc); OrganizePagesButton().IsEnabled(hasDoc); ShareButton().IsEnabled(hasDoc);
    SplitViewMenuItem().IsChecked(m_splitOpen);
    OptionsSaveBtn().IsEnabled(hasDoc); OptionsSaveAsBtn().IsEnabled(hasDoc);
    OptionsPrintBtn().IsEnabled(hasDoc); OptionsPropsBtn().IsEnabled(hasDoc);

    if (s)
    {
        LayoutContinuousItem().IsChecked(s->layoutMode == ::brink::ReadingLayoutMode::Continuous);
        LayoutSingleItem().IsChecked(s->layoutMode == ::brink::ReadingLayoutMode::SinglePageFit);
        LayoutTwoPageItem().IsChecked(s->layoutMode == ::brink::ReadingLayoutMode::TwoPageSpread);
        CoverOffsetItem().IsChecked(s->twoPageCoverOffset);
        CoverOffsetItem().IsEnabled(s->layoutMode == ::brink::ReadingLayoutMode::TwoPageSpread);
    }

    ThemeSystemItem().IsChecked(m_themeMode == ::brink::AppThemeMode::System);
    ThemeLightItem().IsChecked(m_themeMode == ::brink::AppThemeMode::Light);
    ThemeDarkItem().IsChecked(m_themeMode == ::brink::AppThemeMode::Dark);
    InvertPaperItem().IsChecked(m_darkPaperInDarkMode);
    LangSystemItem().IsChecked(m_language == ::brink::AppLanguage::System);
    LangEnglishItem().IsChecked(m_language == ::brink::AppLanguage::English);
    LangTurkishItem().IsChecked(m_language == ::brink::AppLanguage::Turkish);

    // Markup tool buttons + persisted eraser icon/state
    const auto t = m_toolSettings.activeTool;
    PanToolButton().IsChecked(t == ::brink::InkTool::Pan);
    PenToolButton().IsChecked(t == ::brink::InkTool::Pen);
    HighlighterToolButton().IsChecked(t == ::brink::InkTool::Highlighter);
    EraserToolButton().IsChecked(t == ::brink::InkTool::WholeStrokeEraser || t == ::brink::InkTool::PrecisionEraser);
    ShapesToolButton().IsChecked(t == ::brink::InkTool::Shape);
    TextBoxToolButton().IsChecked(t == ::brink::InkTool::TextBox);
    StickyNoteToolButton().IsChecked(t == ::brink::InkTool::StickyNote);
    TouchDrawToggleButton().IsChecked(m_toolSettings.drawWithTouchOrMouse);

    EraserModeIcon().Glyph(m_toolSettings.usePrecisionEraser ? L"\xED61" : L"\xE75C");
    WholeEraserMenuItem().IsChecked(!m_toolSettings.usePrecisionEraser);
    PrecisionEraserMenuItem().IsChecked(m_toolSettings.usePrecisionEraser);

    auto penBrush = media::SolidColorBrush(ToWinUiColor(m_toolSettings.penColor, true));
    PenNibFillPath().Fill(penBrush);
    PenColorBar().Background(penBrush);
    auto hlBrush = media::SolidColorBrush(ToWinUiColor(m_toolSettings.highlighterColor, true));
    HighlighterFillIcon().Foreground(hlBrush);
    HighlighterColorBar().Background(hlBrush);

    UndoButton().IsEnabled(hasDoc && s->annotations && s->annotations->CanUndo());
    RedoButton().IsEnabled(hasDoc && s->annotations && s->annotations->CanRedo());
    m_syncingControls = false;
}

void MainWindow::ShowTitleBarContextMenu(winrt::Windows::Foundation::Point pt)
{
    ctrl::MenuFlyout menu;
    AddMenuItem(menu, T(Str::NewTab), L"\xE710", [this]() { CreateSession(true); });
    AddMenuItem(menu, T(Str::ReopenClosedTab), L"\xE7A7", [this]() { ReopenClosedTab(); }, !m_closedTabPaths.empty());
    menu.Items().Append(ctrl::MenuFlyoutSeparator{});
    AddMenuItem(menu, m_verticalTabs ? T(Str::TurnOffVerticalTabs) : T(Str::TurnOnVerticalTabs), L"\xE8A0",
        [this]() { ApplyVerticalTabsMode(!m_verticalTabs, !m_verticalTabs); });
    AddMenuItem(menu, m_splitOpen ? T(Str::CloseSplitScreen) : T(Str::OpenInSplitScreen), L"\xE89A",
        [this]() { if (m_splitOpen) CloseSplitView(); else OpenSplitView(); });
    if (m_sessions.size() > 1)
        AddMenuItem(menu, T(Str::MoveTabNewWindow), L"\xE8A7", [this]() { TearOutSessionToNewWindow(m_activeSessionId); });
    menu.Items().Append(ctrl::MenuFlyoutSeparator{});
    AddMenuItem(menu, T(Str::CloseTab), L"\xE711", [this]() { RequestCloseSession(m_activeSessionId); });
    ApplyThemeToFlyout(menu);
    ctrl::Primitives::FlyoutShowOptions opts; opts.Position(pt);
    menu.ShowAt(RootGrid(), opts);
}

void MainWindow::ShowCanvasContextMenu(winrt::Windows::Foundation::Point pt, bool hasSelection, std::string linkUri)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    ctrl::MenuFlyout menu;
    if (!linkUri.empty())
    {
        AddMenuItem(menu, T(Str::CopyLink), L"\xE71B", [uri = std::move(linkUri)]() {
            winrt::Windows::ApplicationModel::DataTransfer::DataPackage dp;
            dp.SetText(::brink::Utf8ToWide(uri));
            winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dp);
        });
        menu.Items().Append(ctrl::MenuFlyoutSeparator{});
    }
    if (hasSelection)
    {
        AddMenuItem(menu, T(Str::Copy), L"\xE8C8", [this]() { CopySelectionToClipboard(false); });
        AddMenuItem(menu, T(Str::CopyPlainText), L"\xE8D2", [this]() { CopySelectionToClipboard(true); });
        AddMenuItem(menu, T(Str::Highlight), L"\xE7E6", [this]() { CommitSmartHighlightFromSelection(); });
        AddMenuItem(menu, T(Str::SearchInDocument), L"\xE721", [this, txt = s->selection.text]() {
            SetSidebarVisible(true, ::brink::SidebarTab::Search);
            if (m_searchInputBox) { m_searchInputBox.Text(::brink::Utf8ToWide(txt)); TriggerSearchFromInput(); }
        });
        AddMenuItem(menu, T(Str::ReadAloudFromHere), L"\xE767", [this, p = s->selection.pageIndex, c = s->selection.startChar]() {
            StartReadAloud(p, c);
        });
    }
    else
    {
        uint32_t pi = 0; float px = 0, py = 0;
        const bool hit = m_renderer->HitTestPage(pt.X, pt.Y, m_viewport->State(), pi, px, py);
        AddMenuItem(menu, T(Str::AddTextBox), L"\xF683", [this, pi, px, py]() { OpenFreeTextEditor(pi, px, py, 0); }, hit);
        AddMenuItem(menu, T(Str::AddStickyNote), L"\xE70B", [this, pi, px, py]() { OpenStickyNotePopup(pi, px, py, 0); }, hit);
        menu.Items().Append(ctrl::MenuFlyoutSeparator{});
        AddMenuItem(menu, T(Str::RotateClockwise), L"\xE7AD", [this]() { OnRotateCurrentPageCwClicked(nullptr, nullptr); });
        AddMenuItem(menu, T(Str::ZoomIn), L"\xE710", [this]() { OnZoomInClicked(nullptr, nullptr); });
        AddMenuItem(menu, T(Str::ZoomOut), L"\xE738", [this]() { OnZoomOutClicked(nullptr, nullptr); });
        AddMenuItem(menu, T(Str::FitToPage), L"\xE740", [this]() { OnFitPageClicked(nullptr, nullptr); });
        menu.Items().Append(ctrl::MenuFlyoutSeparator{});
        AddMenuItem(menu, T(Str::Print), L"\xE749", [this]() { TriggerPrintActiveFile(); });
    }
    ApplyThemeToFlyout(menu);
    m_cursorIsHand = false;
    SetElementCursor(DocumentCanvas(), winrt::Microsoft::UI::Input::InputSystemCursorShape::Arrow);
    menu.Closed([this](auto const&, auto const&) {
        m_cursorIsHand = false;
        SetElementCursor(DocumentCanvas(), winrt::Microsoft::UI::Input::InputSystemCursorShape::Arrow);
    });
    ctrl::Primitives::FlyoutShowOptions opts; opts.Position(pt);
    menu.ShowAt(DocumentCanvas(), opts);
}

void MainWindow::TriggerSaveActiveSession(bool saveAsCopy)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || s->saveInProgress) return;
    CloseAllInlineOverlays(true);
    if (!saveAsCopy && s->hasDigitalSignatures) { ShowSignatureSaveDialogAsync(s->sessionId, s->displayTitle); return; }
    if (saveAsCopy) { ShowSaveAsPickerAsync(s->sessionId, s->displayTitle, true); return; }

    s->saveInProgress = true;
    ::brink::SaveRequest req{ s->filePath, false, s->annotations->BuildSavePayload() };
    s->worker->RequestSave(s->docId, std::move(req));
}

// Native Windows Print dialog (PrintDlgExW + GDI StartDoc/StartPage rasterizing PDF via MuPDF).
void MainWindow::TriggerPrintActiveFile()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || s->metadata.pageCount == 0) return;

    const uint32_t pageCount = s->metadata.pageCount;
    PRINTPAGERANGE range{ 1, pageCount };
    PRINTDLGEXW pd{};
    pd.lStructSize = sizeof(pd);
    pd.hwndOwner = GetHwnd();
    pd.Flags = PD_RETURNDC | PD_ALLPAGES | PD_NOSELECTION | PD_NOCURRENTPAGE | PD_USEDEVMODECOPIESANDCOLLATE;
    pd.nPageRanges = 1;
    pd.nMaxPageRanges = 1;
    pd.lpPageRanges = &range;
    pd.nMinPage = 1;
    pd.nMaxPage = pageCount;
    pd.nCopies = 1;
    pd.nStartPage = START_PAGE_GENERAL;

    if (PrintDlgExW(&pd) != S_OK || pd.dwResultAction != PD_RESULT_PRINT || !pd.hDC)
    {
        if (pd.hDevMode) GlobalFree(pd.hDevMode);
        if (pd.hDevNames) GlobalFree(pd.hDevNames);
        if (pd.hDC) DeleteDC(pd.hDC);
        return;
    }

    const uint32_t fromPage = (pd.Flags & PD_PAGENUMS) ? std::clamp<uint32_t>(range.nFromPage, 1, pageCount) : 1;
    const uint32_t toPage   = (pd.Flags & PD_PAGENUMS) ? std::clamp<uint32_t>(range.nToPage, fromPage, pageCount) : pageCount;
    const HDC hdc = pd.hDC;
    const int dpiX = std::max(72, GetDeviceCaps(hdc, LOGPIXELSX));
    const int dpiY = std::max(72, GetDeviceCaps(hdc, LOGPIXELSY));
    const int pageW = GetDeviceCaps(hdc, HORZRES);
    const int pageH = GetDeviceCaps(hdc, VERTRES);
    const float renderScale = std::clamp(std::min(dpiX, dpiY) / 72.0f, 1.5f, 4.1667f); // Cap at 300 DPI for speed & low RAM

    DOCINFOW di{ sizeof(di), s->displayTitle.c_str(), nullptr, nullptr, 0 };
    if (StartDocW(hdc, &di) > 0)
    {
        for (uint32_t p = fromPage; p <= toPage; ++p)
        {
            ::brink::PixelBuffer px;
            s->worker->RequestRenderPageSync(s->docId, p - 1, renderScale, px);
            if (px.Empty()) continue;
            if (StartPage(hdc) <= 0) break;

            BITMAPINFO bmi{};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = static_cast<LONG>(px.width);
            bmi.bmiHeader.biHeight = -static_cast<LONG>(px.height); // Top-down BGRA
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;

            const double sx = double(pageW) / double(px.width), sy = double(pageH) / double(px.height);
            const double fit = std::min(sx, sy);
            const int dw = static_cast<int>(px.width * fit), dh = static_cast<int>(px.height * fit);
            SetStretchBltMode(hdc, HALFTONE);
            StretchDIBits(hdc, (pageW - dw) / 2, (pageH - dh) / 2, dw, dh,
                          0, 0, px.width, px.height, px.bgra.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
            EndPage(hdc);
        }
        EndDoc(hdc);
    }

    DeleteDC(hdc);
    if (pd.hDevMode) GlobalFree(pd.hDevMode);
    if (pd.hDevNames) GlobalFree(pd.hDevNames);
}

void MainWindow::TriggerShareActiveFile()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || s->filePath.empty()) return;
    HWND hwnd = GetHwnd();
    if (!hwnd) return;
    try
    {
        auto interop = winrt::get_activation_factory<winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager, IDataTransferManagerInterop>();
        winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager dtm{ nullptr };
        if (FAILED(interop->GetForWindow(hwnd, winrt::guid_of<winrt::Windows::ApplicationModel::DataTransfer::IDataTransferManager>(), winrt::put_abi(dtm))) || !dtm)
            return;

        if (m_shareManager && m_shareDataRequestedToken.value)
        {
            m_shareManager.DataRequested(m_shareDataRequestedToken);
            m_shareDataRequestedToken = {};
        }
        m_shareManager = dtm;
        const std::wstring path = s->filePath, title = s->displayTitle;
        m_shareDataRequestedToken = dtm.DataRequested([path, title](auto const&, winrt::Windows::ApplicationModel::DataTransfer::DataRequestedEventArgs const& args) {
            auto req = args.Request();
            req.Data().Properties().Title(title);
            req.Data().Properties().Description(L"PDF Document");
            auto deferral = req.GetDeferral();
            [](std::wstring p, auto req, auto def) -> winrt::fire_and_forget {
                try
                {
                    auto sf = co_await winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(p);
                    req.Data().SetStorageItems({ sf });
                }
                catch (...) {}
                def.Complete();
            }(path, req, deferral);
        });
        interop->ShowShareUIForWindow(hwnd);
    }
    catch (...) {}
}

winrt::Windows::Foundation::IAsyncAction MainWindow::ShowSignatureSaveDialogAsync(uint64_t sid, std::wstring defaultName)
{
    ctrl::ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    ApplyThemeToElement(dlg);
    dlg.Title(winrt::box_value(T(Str::SignedPdfTitle)));
    dlg.Content(winrt::box_value(T(Str::SignedPdfMessage)));
    dlg.PrimaryButtonText(T(Str::SaveACopy));
    dlg.CloseButtonText(T(Str::Cancel));
    dlg.DefaultButton(ctrl::ContentDialogButton::Primary);
    if (co_await dlg.ShowAsync() == ctrl::ContentDialogResult::Primary)
        co_await ShowSaveAsPickerAsync(sid, defaultName, true);
}

winrt::Windows::Foundation::IAsyncAction MainWindow::ShowSaveAsPickerAsync(uint64_t sid, std::wstring defaultName, bool saveAsCopy)
{
    winrt::Windows::Storage::Pickers::FileSavePicker picker;
    InitPickerWithHwnd(picker, GetHwnd());
    picker.FileTypeChoices().Insert(L"PDF Document", winrt::single_threaded_vector<winrt::hstring>({ L".pdf" }));
    if (auto dot = defaultName.rfind(L'.'); dot != std::wstring::npos) defaultName.resize(dot);
    picker.SuggestedFileName(saveAsCopy ? (defaultName + L" (annotated)") : defaultName);
    auto sf = co_await picker.PickSaveFileAsync();
    auto s = FindSession(sid);
    if (!sf || !s || !s->worker) co_return;
    s->saveInProgress = true;
    ::brink::SaveRequest req{ sf.Path().c_str(), saveAsCopy, saveAsCopy ? s->annotations->BuildFullCopyPayload() : s->annotations->BuildSavePayload() };
    s->worker->RequestSave(s->docId, std::move(req));
}

winrt::Windows::Foundation::IAsyncAction MainWindow::PickAndOpenFileAsync()
{
    winrt::Windows::Storage::Pickers::FileOpenPicker picker;
    InitPickerWithHwnd(picker, GetHwnd());
    picker.FileTypeFilter().Append(L".pdf");
    auto files = co_await picker.PickMultipleFilesAsync();
    if (!files || files.Size() == 0) co_return;
    for (uint32_t i = 0; i < files.Size(); ++i)
    {
        const std::wstring p = files.GetAt(i).Path().c_str();
        if (i == 0 && !HasOpenDocumentInActiveTab()) OpenFile(p);
        else OpenFileInNewTab(p);
    }
}

winrt::Windows::Foundation::IAsyncAction MainWindow::ShowDocumentPropertiesDialogAsync(uint64_t sid)
{
    auto s = FindSession(sid);
    if (!s || !s->isOpen || !s->worker) co_return;
    winrt::apartment_context ui;
    ::brink::DocumentProperties props{};
    std::mutex mtx; std::condition_variable cv; bool done = false;
    s->worker->RequestDocumentProperties(s->docId, [&](uint64_t, ::brink::DocumentProperties&& p) {
        { std::lock_guard lk(mtx); props = std::move(p); done = true; }
        cv.notify_one();
    });
    co_await winrt::resume_background();
    { std::unique_lock lk(mtx); cv.wait_for(lk, std::chrono::seconds(3), [&] { return done; }); }
    co_await ui;
    if (m_isClosed) co_return;

    ctrl::Grid g; g.ColumnSpacing(16); g.RowSpacing(6);
    SetCols(g, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });
    auto addRow = [&](const wchar_t* k, std::wstring v) {
        if (v.empty()) return;
        const int r = static_cast<int>(g.RowDefinitions().Size());
        ctrl::RowDefinition rd; rd.Height({ 0, xaml::GridUnitType::Auto }); g.RowDefinitions().Append(rd);
        ctrl::TextBlock lk; lk.Text(k); lk.FontSize(12); lk.Opacity(0.65);
        ctrl::TextBlock lv; lv.Text(v); lv.FontSize(12); lv.IsTextSelectionEnabled(true); lv.TextWrapping(xaml::TextWrapping::Wrap);
        ctrl::Grid::SetRow(lk, r); ctrl::Grid::SetColumn(lk, 0);
        ctrl::Grid::SetRow(lv, r); ctrl::Grid::SetColumn(lv, 1);
        g.Children().Append(lk); g.Children().Append(lv);
    };
    addRow(T(Str::PropFile), s->displayTitle);
    addRow(T(Str::PropPath), s->filePath);
    addRow(T(Str::PropPages), std::to_wstring(props.pageCount));
    if (props.fileSizeBytes > 0) addRow(T(Str::PropSize), FormatFileSize(props.fileSizeBytes));
    if (props.firstPageWidthPt > 0)
    {
        wchar_t sz[64]{};
        std::swprintf(sz, std::size(sz), L"%.1f \u00D7 %.1f in", props.firstPageWidthPt / 72.0f, props.firstPageHeightPt / 72.0f);
        addRow(T(Str::PropPageSize), sz);
    }
    addRow(T(Str::PropFormat), ::brink::Utf8ToWide(props.pdfVersion));
    addRow(T(Str::PropTitle), ::brink::Utf8ToWide(props.title));
    addRow(T(Str::PropAuthor), ::brink::Utf8ToWide(props.author));
    addRow(T(Str::PropCreator), ::brink::Utf8ToWide(props.creator));
    addRow(T(Str::PropProducer), ::brink::Utf8ToWide(props.producer));
    if (props.hasDigitalSignatures) addRow(T(Str::PropSignatures), T(Str::DigitallySigned));

    ctrl::ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    ApplyThemeToElement(dlg);
    dlg.Title(winrt::box_value(T(Str::DocumentInfo)));
    dlg.Content(g);
    dlg.CloseButtonText(T(Str::Close));
    co_await dlg.ShowAsync();
}

// --- Toolbar & Menu click handlers ---

void MainWindow::OnOpenClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { OptionsFlyout().Hide(); PickAndOpenFileAsync(); }
void MainWindow::OnSaveClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { OptionsFlyout().Hide(); TriggerSaveActiveSession(false); }
void MainWindow::OnSaveAsClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { OptionsFlyout().Hide(); TriggerSaveActiveSession(true); }
void MainWindow::OnPrintClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { OptionsFlyout().Hide(); TriggerPrintActiveFile(); }
void MainWindow::OnShareClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { TriggerShareActiveFile(); }
void MainWindow::OnDocumentPropertiesClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { OptionsFlyout().Hide(); ShowDocumentPropertiesDialogAsync(m_activeSessionId); }

void MainWindow::OnToolSelected(winrt::Windows::Foundation::IInspectable const& sender, xaml::RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    CloseAllInlineOverlays(true);
    if (sender == PanToolButton()) m_toolSettings.activeTool = ::brink::InkTool::Pan;
    else if (sender == PenToolButton()) { m_toolSettings.activeTool = ::brink::InkTool::Pen; m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Pen; }
    else if (sender == HighlighterToolButton()) { m_toolSettings.activeTool = ::brink::InkTool::Highlighter; m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Highlighter; }
    else if (sender == EraserToolButton()) m_toolSettings.activeTool = m_toolSettings.usePrecisionEraser ? ::brink::InkTool::PrecisionEraser : ::brink::InkTool::WholeStrokeEraser;
    else if (sender == ShapesToolButton()) m_toolSettings.activeTool = ::brink::InkTool::Shape;
    else if (sender == TextBoxToolButton()) m_toolSettings.activeTool = ::brink::InkTool::TextBox;
    else if (sender == StickyNoteToolButton()) m_toolSettings.activeTool = ::brink::InkTool::StickyNote;
    ClearShapeSelection();
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    RefreshToolbarUi();
}

void MainWindow::OnTouchDrawToggled(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    m_toolSettings.drawWithTouchOrMouse = TouchDrawToggleButton().IsChecked().GetBoolean();
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
}

void MainWindow::OnUndoClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    auto s = ActiveSession();
    if (s && s->annotations && s->annotations->Undo()) { UpdateTabHeader(s); RefreshToolbarUi(); RequestRender(); if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList(); }
}

void MainWindow::OnRedoClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    auto s = ActiveSession();
    if (s && s->annotations && s->annotations->Redo()) { UpdateTabHeader(s); RefreshToolbarUi(); RequestRender(); if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList(); }
}

void MainWindow::OnSelectWholeEraserClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    m_toolSettings.usePrecisionEraser = false;
    m_toolSettings.activeTool = ::brink::InkTool::WholeStrokeEraser;
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    RefreshToolbarUi();
}

void MainWindow::OnSelectPrecisionEraserClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    m_toolSettings.usePrecisionEraser = true;
    m_toolSettings.activeTool = ::brink::InkTool::PrecisionEraser;
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    RefreshToolbarUi();
}

void MainWindow::OnClearPageInkClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->annotations || !m_renderer || !m_viewport) return;
    const uint32_t cur = m_renderer->CurrentPageIndex(m_viewport->State());
    if (s->annotations->ClearInk(cur) > 0)
    {
        UpdateTabHeader(s); RefreshToolbarUi(); RequestRender();
        if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
    }
}

void MainWindow::OnClearAllInkClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->annotations) return;
    if (s->annotations->ClearInk(std::nullopt) > 0)
    {
        UpdateTabHeader(s); RefreshToolbarUi(); RequestRender();
        if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
    }
}

void MainWindow::OnEnterMarkupModeClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { SetBarMode(BarMode::Markup); }
void MainWindow::OnExitMarkupModeClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { SetBarMode(BarMode::Reading); }
void MainWindow::OnEnterReadAloudClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (auto s = ActiveSession(); s && s->isOpen) StartReadAloud(m_renderer->CurrentPageIndex(m_viewport->State()), 0);
}
void MainWindow::OnExitReadAloudClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { SetBarMode(BarMode::Reading); }
void MainWindow::OnOpenPenFlyoutClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { ShowInkFlyout(false, PenToolButton()); }
void MainWindow::OnOpenHighlighterFlyoutClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { ShowInkFlyout(true, HighlighterToolButton()); }
void MainWindow::OnOpenShapesFlyoutClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { ShowShapesFlyout(ShapesToolButton()); }

void MainWindow::OnRotateCurrentPageCwClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || !m_renderer || !m_viewport) return;
    const uint32_t cur = m_renderer->CurrentPageIndex(m_viewport->State());
    DispatchPageOp({ ::brink::PageOpKind::Rotate, { cur }, 90, {}, 0, 0, 0 });
}

void MainWindow::OnZoomOutClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (!m_viewport) return;
    const auto& vp = m_viewport->State();
    m_viewport->ZoomAroundPoint(vp.zoom / 1.25f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
}

void MainWindow::OnZoomInClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (!m_viewport) return;
    const auto& vp = m_viewport->State();
    m_viewport->ZoomAroundPoint(vp.zoom * 1.25f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
}

void MainWindow::OnZoomPresetClicked(winrt::Windows::Foundation::IInspectable const& sender, xaml::RoutedEventArgs const&)
{
    if (!m_viewport) return;
    if (auto item = sender.try_as<ctrl::MenuFlyoutItem>())
        if (auto tag = item.Tag().try_as<winrt::hstring>())
        {
            const float factor = static_cast<float>(std::wcstod(tag->c_str(), nullptr));
            const auto& vp = m_viewport->State();
            m_viewport->ZoomAroundPoint(factor * 1.333333f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
        }
}

void MainWindow::OnThemeOptionClicked(winrt::Windows::Foundation::IInspectable const& sender, xaml::RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    if (sender == ThemeSystemItem()) m_themeMode = ::brink::AppThemeMode::System;
    else if (sender == ThemeLightItem()) m_themeMode = ::brink::AppThemeMode::Light;
    else if (sender == ThemeDarkItem()) m_themeMode = ::brink::AppThemeMode::Dark;
    ApplyThemeAndChromeColors();
    RefreshToolbarUi();
}

void MainWindow::OnLanguageOptionClicked(winrt::Windows::Foundation::IInspectable const& sender, xaml::RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    if (sender == LangSystemItem())       m_language = ::brink::AppLanguage::System;
    else if (sender == LangEnglishItem()) m_language = ::brink::AppLanguage::English;
    else if (sender == LangTurkishItem()) m_language = ::brink::AppLanguage::Turkish;
    L10n::SetLanguage(m_language);
    ApplyLocalization();
    RefreshToolbarUi();
    CaptureAndSaveAppState();
}

void MainWindow::ApplyLocalization()
{
    auto tip = [](xaml::DependencyObject const& el, Str s) {
        ctrl::ToolTipService::SetToolTip(el, winrt::box_value(T(s)));
    };

    // Toolbar tooltips
    tip(SidebarToggleButton(),    Str::NavigationPaneTip);
    tip(SearchButton(),           Str::SearchDocumentTip);
    tip(PageJumpBox(),            Str::CurrentPageTip);
    tip(ZoomOutButton(),          Str::ZoomOutTip);
    tip(ZoomDropdownButton(),     Str::ZoomLevelTip);
    tip(ZoomInButton(),           Str::ZoomInTip);
    tip(LayoutButton(),           Str::PageViewTip);
    tip(RotateCwButton(),         Str::RotateCwTip);
    tip(OcrButton(),              Str::OcrTip);
    tip(ReadAloudEnterButton(),   Str::ReadAloudTip);
    tip(MarkupEnterButton(),      Str::DrawAnnotateTip);
    tip(SaveButton(),             Str::SaveTip);
    tip(OrganizePagesButton(),    Str::OrganizePagesTip);
    tip(ShareButton(),            Str::ShareTip);
    tip(OptionsButton(),          Str::MoreOptionsTip);
    SignatureBadgeText().Text(T(Str::SignedBadge));

    // Zoom & Layout menus
    ZoomFitWidthItem().Text(T(Str::FitToWidth));
    ZoomFitPageItem().Text(T(Str::FitToPage));
    ZoomActualSizeItem().Text(T(Str::ActualSize));
    LayoutContinuousItem().Text(T(Str::ContinuousScroll));
    LayoutSingleItem().Text(T(Str::SinglePage));
    LayoutTwoPageItem().Text(T(Str::TwoPageView));
    CoverOffsetItem().Text(T(Str::ShowCoverSeparately));
    SplitViewMenuItem().Text(T(Str::SplitScreen));
    LayoutFitWidthItem().Text(T(Str::FitToWidth));
    LayoutFitPageItem().Text(T(Str::FitToPage));
    LayoutFullScreenItem().Text(T(Str::FullScreen));

    // Options menu (Theme, Language, File)
    ThemeMenuSubItem().Text(T(Str::Theme));
    ThemeSystemItem().Text(T(Str::ThemeSystem));
    ThemeLightItem().Text(T(Str::ThemeLight));
    ThemeDarkItem().Text(T(Str::ThemeDark));
    InvertPaperItem().Text(T(Str::InvertPaper));
    LanguageMenuSubItem().Text(T(Str::Language));
    LangSystemItem().Text(T(Str::LangSystem));
    LangEnglishItem().Text(T(Str::LangEnglish));
    LangTurkishItem().Text(T(Str::LangTurkish));
    OptionsOpenBtn().Text(T(Str::Open));
    OptionsSaveBtn().Text(T(Str::Save));
    OptionsSaveAsBtn().Text(T(Str::SaveAs));
    OptionsPrintBtn().Text(T(Str::Print));
    OptionsPropsBtn().Text(T(Str::DocumentInfo));

    // Markup mode
    tip(PanToolButton(),            Str::SelectPanTip);
    tip(PenToolButton(),            Str::PenTip);
    tip(PenChevronButton(),         Str::PenOptionsTip);
    tip(HighlighterToolButton(),    Str::HighlighterTip);
    tip(HighlighterChevronButton(), Str::HighlighterOptionsTip);
    tip(EraserToolButton(),         Str::EraserTip);
    tip(EraserChevronButton(),      Str::EraserOptionsTip);
    WholeEraserMenuItem().Text(T(Str::StrokeEraser));
    PrecisionEraserMenuItem().Text(T(Str::PrecisionEraser));
    ErasePageInkMenuItem().Text(T(Str::EraseAllInkPage));
    EraseAllInkMenuItem().Text(T(Str::EraseAllInkDoc));
    tip(ShapesToolButton(),         Str::ShapesTip);
    tip(ShapesChevronButton(),      Str::ShapesOptionsTip);
    tip(TextBoxToolButton(),        Str::TextBoxTip);
    tip(StickyNoteToolButton(),     Str::StickyNoteTip);
    tip(UndoButton(),               Str::UndoTip);
    tip(RedoButton(),               Str::RedoTip);
    tip(TouchDrawToggleButton(),    Str::DrawWithTouchTip);
    tip(MarkupSaveButton(),         Str::SaveTip);
    MarkupDoneButton().Content(winrt::box_value(T(Str::Done)));

    // Read Aloud
    tip(ReadAloudPrevButton(),      Str::PrevSentenceTip);
    tip(ReadAloudNextButton(),      Str::NextSentenceTip);
    tip(ReadAloudVoiceButton(),     Str::VoiceSpeedTip);
    ReadAloudPlayText().Text(m_readAloudPlaying ? T(Str::Pause) : T(Str::Play));
    if (!m_readAloudPlaying) ReadAloudStatusText().Text(T(Str::Ready));
    ReadAloudVoiceText().Text(T(Str::Voice));
    ReadAloudCloseButton().Content(winrt::box_value(T(Str::Close)));

    // Empty state
    EmptyStatePromptText().Text(T(Str::DropPdfPrompt));
    EmptyStateOpenButton().Content(winrt::box_value(T(Str::OpenPdf)));
    RecentFilesHeaderText().Text(T(Str::Recent));

    // Update unnamed "New Tab" tabs + sidebar labels if loaded
    for (const auto& s : m_sessions)
    {
        if (s && !s->isOpen && !s->isOpening && s->filePath.empty())
        {
            s->displayTitle = T(Str::NewTab);
            UpdateTabHeader(s);
        }
    }
    if (m_sidebarLoaded)
    {
        auto setTabLbl = [](ctrl::Button const& b, Str st) {
            if (!b) return;
            if (auto sp = b.Content().try_as<ctrl::StackPanel>())
                if (auto tb = sp.Children().GetAt(0).try_as<ctrl::TextBlock>()) tb.Text(T(st));
        };
        setTabLbl(m_tabBtnTabs,    Str::TabTabs);
        setTabLbl(m_tabBtnOutline, Str::TabContents);
        setTabLbl(m_tabBtnThumbs,  Str::TabPages);
        setTabLbl(m_tabBtnSearch,  Str::TabSearch);
        setTabLbl(m_tabBtnNotes,   Str::TabNotes);
        if (m_outlineEmptyText) m_outlineEmptyText.Text(T(Str::NoToc));
        if (m_annotationsEmptyText) m_annotationsEmptyText.Text(T(Str::NoNotesYet));
        if (m_searchInputBox) m_searchInputBox.PlaceholderText(T(Str::SearchPlaceholder));
        if (m_searchCaseToggle) tip(m_searchCaseToggle, Str::MatchCase);
        RefreshVerticalTabsList();
        PopulateAnnotationsList();
        RefreshSearchResultsUi();
    }
    PopulateRecentFilesUi(true);
    UpdateStatusText();
    UpdateCenterToolbarAlignment();
}

void MainWindow::OnDarkPaperToggled(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    m_darkPaperInDarkMode = InvertPaperItem().IsChecked();
    ApplyDarkPaperState();
}

void MainWindow::OnSearchButtonClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    SetSidebarVisible(true, ::brink::SidebarTab::Search);
    if (m_searchInputBox) m_searchInputBox.Focus(xaml::FocusState::Programmatic);
}

void MainWindow::OnPageJumpKeyDown(winrt::Windows::Foundation::IInspectable const&, xaml::Input::KeyRoutedEventArgs const& args)
{
    if (args.Key() == winrt::Windows::System::VirtualKey::Enter)
    {
        const long p = std::wcstol(PageJumpBox().Text().c_str(), nullptr, 10);
        if (p >= 1) JumpToPage(static_cast<uint32_t>(p - 1), m_renderer && m_renderer->IsDiscreteMode(), true);
        args.Handled(true);
    }
}

void MainWindow::OnPageJumpLostFocus(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { UpdateStatusText(); }

void MainWindow::OnTitleBarRightTapped(winrt::Windows::Foundation::IInspectable const&, xaml::Input::RightTappedRoutedEventArgs const& e)
{
    ShowTitleBarContextMenu(e.GetPosition(RootGrid()));
    e.Handled(true);
}

void MainWindow::OnToolbarRightTapped(winrt::Windows::Foundation::IInspectable const&, xaml::Input::RightTappedRoutedEventArgs const& e)
{
    if (m_verticalTabs) { ShowTitleBarContextMenu(e.GetPosition(RootGrid())); e.Handled(true); }
}

void MainWindow::OnSidebarToggleChanged(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    SetSidebarVisible(SidebarToggleButton().IsChecked().GetBoolean(), m_sidebarTab);
}

void MainWindow::OnLayoutContinuousClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { SetLayoutMode(::brink::ReadingLayoutMode::Continuous); }
void MainWindow::OnLayoutSinglePageClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { SetLayoutMode(::brink::ReadingLayoutMode::SinglePageFit); }
void MainWindow::OnLayoutTwoPageClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { SetLayoutMode(::brink::ReadingLayoutMode::TwoPageSpread); }

void MainWindow::OnCoverOffsetToggled(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (auto s = ActiveSession(); s && s->isOpen)
    {
        s->twoPageCoverOffset = !s->twoPageCoverOffset;
        m_appState.defaultTwoPageCoverOffset = s->twoPageCoverOffset;
        SetLayoutMode(s->layoutMode);
    }
}

void MainWindow::OnFitWidthClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (!m_renderer || !m_viewport || !m_renderer->HasDocument()) return;
    const auto& vp = m_viewport->State();
    const float newZ = m_renderer->FitWidthZoom(vp.viewportWidthDip);
    const float oldZ = std::max(0.05f, vp.zoom);
    const float centerYPt = (vp.scrollY + vp.viewportHeightDip * 0.5f) / oldZ;
    const float newY = std::max(0.0f, centerYPt * newZ - vp.viewportHeightDip * 0.5f);
    m_viewport->SetZoomAndScroll(newZ, 0.0f, newY, false);
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    RequestRender();
    UpdateStatusText();
}

void MainWindow::OnFitPageClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&)
{
    if (!m_renderer || !m_viewport || !m_renderer->HasDocument()) return;
    const auto& vp = m_viewport->State();
    const uint32_t cur = m_renderer->CurrentPageIndex(vp);
    const float z = m_renderer->FitPageZoom(vp.viewportWidthDip, vp.viewportHeightDip, cur);
    m_viewport->SetZoomAndScroll(z, 0.0f, m_renderer->PageCenterYDip(cur, z, vp.viewportHeightDip), false);
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    RequestRender();
    UpdateStatusText();
}

void MainWindow::OnFullScreenClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { ToggleFullScreen(); }
void MainWindow::OnOrganizePagesClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { if (m_organizerOpen) ClosePageOrganizer(); else OpenPageOrganizer(); }
void MainWindow::OnOcrPageClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { if (m_ocrActive) CloseOcrOverlay(); else RunOcrOnCurrentPageAsync(); }
void MainWindow::OnToggleSplitViewClicked(winrt::Windows::Foundation::IInspectable const&, xaml::RoutedEventArgs const&) { if (m_splitOpen) CloseSplitView(); else OpenSplitView(); }
void MainWindow::OnRootSizeChanged(winrt::Windows::Foundation::IInspectable const&, xaml::SizeChangedEventArgs const& e) { UpdateResponsiveToolbar(e.NewSize().Width); }
void MainWindow::OnSplitterPointerEntered(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const&) { m_cursorIsSizeWE = true; SetCursor(LoadCursorW(nullptr, IDC_SIZEWE)); }
void MainWindow::OnSplitterPointerExited(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const&) { if (!m_resizingSplit && !m_resizingSidebar) { m_cursorIsSizeWE = false; SetCursor(LoadCursorW(nullptr, IDC_ARROW)); } }

} // namespace winrt::brink::implementation
