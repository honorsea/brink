#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

void MainWindow::EnsureSidebarLoaded()
{
    if (m_sidebarLoaded) return;
    m_sidebarLoaded = true;

    ctrl::Border panel;
    panel.Width(m_sidebarWidth);
    panel.BorderThickness({ 0, 0, 1, 0 });
    if (auto bg = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"LayerOnMicaBaseAltFillColorDefaultBrush")).try_as<media::Brush>())
        panel.Background(bg);
    if (auto br = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"CardStrokeColorDefaultBrush")).try_as<media::Brush>())
        panel.BorderBrush(br);
    panel.RightTapped([this](auto const&, xaml::Input::RightTappedRoutedEventArgs const& e) {
        ctrl::MenuFlyout m;
        m.ShouldConstrainToRootBounds(true);
        AddMenuItem(m, m_verticalTabs ? T(Str::TurnOffVerticalTabs) : T(Str::TurnOnVerticalTabs), L"\xE8A0", [this]() { ApplyVerticalTabsMode(!m_verticalTabs); });
        AddMenuItem(m, T(Str::NewTab), L"\xE710", [this]() { CreateSession(true); });
        AddMenuItem(m, T(Str::ClosePane), L"\xE711", [this]() { SetSidebarVisible(false, m_sidebarTab); });
        ApplyThemeToFlyout(m);
        const auto pt = e.GetPosition(RootGrid());
        ctrl::Primitives::FlyoutShowOptions opts;
        opts.Position(pt);
        opts.ExclusionRect(winrt::Windows::Foundation::Rect{ pt.X - 4.0f, pt.Y - 4.0f, 8.0f, 8.0f });
        m.ShowAt(RootGrid(), opts);
        e.Handled(true);
    });

    ctrl::Grid root;
    SetRows(root, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });

    // Sleek Fluent 2 underline-tab header strip (Tabs | Contents | Pages | Search | Notes)
    ctrl::Border hdrBorder;
    hdrBorder.BorderThickness({ 0, 0, 0, 1 });
    hdrBorder.Padding({ 8, 4, 6, 0 });
    if (auto div = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"DividerStrokeColorDefaultBrush")).try_as<media::Brush>())
        hdrBorder.BorderBrush(div);

    ctrl::Grid hdrGrid;
    SetCols(hdrGrid, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });
    ctrl::StackPanel tabStrip;
    tabStrip.Orientation(ctrl::Orientation::Horizontal);
    tabStrip.Spacing(0);

    auto makeTab = [&](const wchar_t* label, ::brink::SidebarTab tab, ctrl::Button& outBtn, ctrl::Border& outInd) {
        ctrl::Button b;
        b.Padding({ 5, 5, 5, 6 }); b.MinWidth(0); b.MinHeight(0);
        b.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        b.BorderThickness({ 0, 0, 0, 0 }); b.CornerRadius({ 4, 4, 0, 0 });

        ctrl::StackPanel sp; sp.Spacing(4);
        ctrl::TextBlock tb; tb.Text(label); tb.FontSize(11.5); tb.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        ctrl::Border ind; ind.Height(2.5); ind.CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
        ind.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
        if (auto acc = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"SystemAccentColor")).try_as<winrt::Windows::UI::Color>())
            ind.Background(media::SolidColorBrush(*acc));
        else if (auto ab = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"AccentFillColorDefaultBrush")).try_as<media::Brush>())
            ind.Background(ab);
        else
            ind.Background(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0x00, 0x78, 0xD4)));
        ind.Opacity(0.0);
        sp.Children().Append(tb); sp.Children().Append(ind);
        b.Content(sp);
        b.Click([this, tab](auto const&, auto const&) { SetSidebarVisible(true, tab); });
        outBtn = b; outInd = ind;
        tabStrip.Children().Append(b);
    };

    makeTab(T(Str::TabTabs),     ::brink::SidebarTab::Tabs,        m_tabBtnTabs,    m_tabIndTabs);
    makeTab(T(Str::TabContents), ::brink::SidebarTab::Outline,     m_tabBtnOutline, m_tabIndOutline);
    makeTab(T(Str::TabPages),    ::brink::SidebarTab::Thumbnails,  m_tabBtnThumbs,  m_tabIndThumbs);
    makeTab(T(Str::TabSearch),   ::brink::SidebarTab::Search,      m_tabBtnSearch,  m_tabIndSearch);
    makeTab(T(Str::TabNotes),    ::brink::SidebarTab::Annotations, m_tabBtnNotes,   m_tabIndNotes);

    auto closeBtn = MakeIconBtn(L"\xE711", T(Str::ClosePane), [this]() { SetSidebarVisible(false, m_sidebarTab); }, 26, 26);
    ctrl::Grid::SetColumn(tabStrip, 0); ctrl::Grid::SetColumn(closeBtn, 1);
    hdrGrid.Children().Append(tabStrip); hdrGrid.Children().Append(closeBtn);
    hdrBorder.Child(hdrGrid);
    ctrl::Grid::SetRow(hdrBorder, 0);
    root.Children().Append(hdrBorder);

    // Body container (5 panels stacked, only active Visible)
    ctrl::Grid body;
    ctrl::Grid::SetRow(body, 1);
    root.Children().Append(body);

    // 1. Vertical Tabs view
    m_verticalTabsContainer = ctrl::Grid{};
    SetRows(m_verticalTabsContainer, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });
    ctrl::ScrollViewer vtScroll;
    m_verticalTabsList = ctrl::StackPanel{}; m_verticalTabsList.Spacing(3); m_verticalTabsList.Padding({ 8, 8, 8, 8 });
    vtScroll.Content(m_verticalTabsList);
    ctrl::Button newTabBtn; newTabBtn.Content(winrt::box_value(T(Str::PlusNewTab)));
    newTabBtn.HorizontalAlignment(xaml::HorizontalAlignment::Stretch); newTabBtn.Margin({ 8, 4, 8, 8 });
    newTabBtn.Click([this](auto const&, auto const&) { CreateSession(true); });
    ctrl::Grid::SetRow(vtScroll, 0); ctrl::Grid::SetRow(newTabBtn, 1);
    m_verticalTabsContainer.Children().Append(vtScroll); m_verticalTabsContainer.Children().Append(newTabBtn);
    body.Children().Append(m_verticalTabsContainer);

    // 2. Contents (Outline) view
    m_outlineHost = ctrl::Grid{};
    m_outlineListView = ctrl::ListView{}; m_outlineListView.Padding({ 4, 4, 4, 8 });
    m_outlineListView.SelectionMode(ctrl::ListViewSelectionMode::Single);
    if (auto st = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"CompactListItemStyle")).try_as<xaml::Style>())
        m_outlineListView.ItemContainerStyle(st);
    m_outlineListView.IsItemClickEnabled(true);
    m_outlineListView.ItemClick([this](auto const&, ctrl::ItemClickEventArgs const& e) {
        if (auto fe = e.ClickedItem().try_as<xaml::FrameworkElement>())
            if (auto tag = fe.Tag().try_as<int32_t>(); tag && *tag >= 0) JumpToPage(static_cast<uint32_t>(*tag), m_renderer && m_renderer->IsDiscreteMode(), true);
    });
    m_outlineEmptyText = ctrl::TextBlock{}; m_outlineEmptyText.Text(T(Str::NoToc));
    m_outlineEmptyText.FontSize(12); m_outlineEmptyText.Opacity(0.55);
    m_outlineEmptyText.HorizontalAlignment(xaml::HorizontalAlignment::Center); m_outlineEmptyText.VerticalAlignment(xaml::VerticalAlignment::Center);
    m_outlineHost.Children().Append(m_outlineListView); m_outlineHost.Children().Append(m_outlineEmptyText);
    body.Children().Append(m_outlineHost);

    // 3. Virtualized Pages Thumbnails GridView (ItemsWrapGrid + DataTemplate -> 500+ pages instant!)
    m_thumbnailsGrid = ctrl::GridView{};
    m_thumbnailsGrid.Padding({ 8, 8, 8, 8 });
    m_thumbnailsGrid.SelectionMode(ctrl::ListViewSelectionMode::Single);
    m_thumbnailsGrid.IsItemClickEnabled(true);
    m_thumbnailsGrid.ItemsPanel(xaml::Markup::XamlReader::Load(
        L"<ItemsPanelTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
        L"<ItemsWrapGrid Orientation='Horizontal' ItemWidth='120' ItemHeight='164' CacheLength='1.0' />"
        L"</ItemsPanelTemplate>").as<ctrl::ItemsPanelTemplate>());
    if (auto dt = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"SidebarThumbTemplate")).try_as<xaml::DataTemplate>())
        m_thumbnailsGrid.ItemTemplate(dt);
    m_thumbnailsGrid.ContainerContentChanging([this](auto const&, ctrl::ContainerContentChangingEventArgs const& e) {
        if (e.InRecycleQueue() || e.Phase() != 0) return;
        const uint32_t p = winrt::unbox_value<uint32_t>(e.Item());
        if (auto sp = e.ItemContainer().ContentTemplateRoot().try_as<ctrl::StackPanel>())
        {
            if (auto br = sp.Children().GetAt(0).try_as<ctrl::Border>())
                if (auto img = br.Child().try_as<ctrl::Image>())
                {
                    m_thumbnailImages[p] = img;
                    if (auto it = m_thumbSources.find(p); it != m_thumbSources.end()) img.Source(it->second);
                    else { img.Source(nullptr); if (auto s = ActiveSession(); s && s->worker && !s->thumbPending.contains(p)) { s->thumbPending.insert(p); s->worker->RequestThumbnail(s->docId, p, 160); } }
                }
            if (auto tb = sp.Children().GetAt(1).try_as<ctrl::TextBlock>()) tb.Text(std::to_wstring(p + 1));
        }
    });
    m_thumbnailsGrid.ItemClick([this](auto const&, ctrl::ItemClickEventArgs const& e) {
        JumpToPage(winrt::unbox_value<uint32_t>(e.ClickedItem()), m_renderer && m_renderer->IsDiscreteMode(), true);
    });
    body.Children().Append(m_thumbnailsGrid);

    // 4. Search panel (with Match Case Aa, Clear x, Prev/Next, bold match snippets)
    m_searchPanel = ctrl::Grid{}; m_searchPanel.Padding({ 8, 8, 8, 8 }); m_searchPanel.RowSpacing(6);
    SetRows(m_searchPanel, { { 0, xaml::GridUnitType::Auto }, { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });

    ctrl::Grid sRow; sRow.ColumnSpacing(4);
    SetCols(sRow, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto }, { 0, xaml::GridUnitType::Auto } });
    m_searchInputBox = ctrl::TextBox{}; m_searchInputBox.PlaceholderText(T(Str::SearchPlaceholder)); m_searchInputBox.FontSize(12);
    m_searchInputBox.KeyDown([this](auto const&, xaml::Input::KeyRoutedEventArgs const& e) {
        if (e.Key() == winrt::Windows::System::VirtualKey::Enter) { TriggerSearchFromInput(); e.Handled(true); }
    });
    m_searchCaseToggle = ctrl::Primitives::ToggleButton{}; m_searchCaseToggle.Content(winrt::box_value(L"Aa"));
    m_searchCaseToggle.Width(32); m_searchCaseToggle.Height(30); m_searchCaseToggle.Padding({ 0, 0, 0, 0 }); m_searchCaseToggle.FontSize(12);
    ctrl::ToolTipService::SetToolTip(m_searchCaseToggle, winrt::box_value(T(Str::MatchCase)));
    m_searchCaseToggle.Click([this](auto const&, auto const&) { TriggerSearchFromInput(); });
    auto clearBtn = MakeIconBtn(L"\xE711", T(Str::ClearSearchTip), [this]() {
        m_searchInputBox.Text(L""); TriggerSearchFromInput();
    }, 28, 30);
    ctrl::Grid::SetColumn(m_searchInputBox, 0); ctrl::Grid::SetColumn(m_searchCaseToggle, 1); ctrl::Grid::SetColumn(clearBtn, 2);
    sRow.Children().Append(m_searchInputBox); sRow.Children().Append(m_searchCaseToggle); sRow.Children().Append(clearBtn);

    ctrl::Grid metaRow;
    SetCols(metaRow, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto }, { 0, xaml::GridUnitType::Auto } });
    m_searchStatusText = ctrl::TextBlock{}; m_searchStatusText.FontSize(11); m_searchStatusText.Opacity(0.65); m_searchStatusText.VerticalAlignment(xaml::VerticalAlignment::Center);
    auto prevM = MakeIconBtn(L"\xE70E", T(Str::PreviousMatchTip), [this]() { if (auto s = ActiveSession(); s && !s->searchMatches.empty()) JumpToSearchMatch((s->activeSearchIndex <= 0) ? static_cast<int32_t>(s->searchMatches.size() - 1) : (s->activeSearchIndex - 1)); }, 26, 26);
    auto nextM = MakeIconBtn(L"\xE70D", T(Str::NextMatchTip), [this]() { if (auto s = ActiveSession(); s && !s->searchMatches.empty()) JumpToSearchMatch((s->activeSearchIndex + 1) % static_cast<int32_t>(s->searchMatches.size())); }, 26, 26);
    ctrl::Grid::SetColumn(m_searchStatusText, 0); ctrl::Grid::SetColumn(prevM, 1); ctrl::Grid::SetColumn(nextM, 2);
    metaRow.Children().Append(m_searchStatusText); metaRow.Children().Append(prevM); metaRow.Children().Append(nextM);

    m_searchResultsList = ctrl::ListView{}; m_searchResultsList.SelectionMode(ctrl::ListViewSelectionMode::Single);
    m_searchResultsList.IsItemClickEnabled(true);
    m_searchResultsList.ItemClick([this](auto const&, ctrl::ItemClickEventArgs const& e) {
        if (auto fe = e.ClickedItem().try_as<xaml::FrameworkElement>())
            if (auto tag = fe.Tag().try_as<int32_t>()) JumpToSearchMatch(*tag);
    });
    ctrl::Grid::SetRow(sRow, 0); ctrl::Grid::SetRow(metaRow, 1); ctrl::Grid::SetRow(m_searchResultsList, 2);
    m_searchPanel.Children().Append(sRow); m_searchPanel.Children().Append(metaRow); m_searchPanel.Children().Append(m_searchResultsList);
    body.Children().Append(m_searchPanel);

    // 5. Notes (Annotations) view
    m_notesHost = ctrl::Grid{};
    m_annotationsListView = ctrl::ListView{}; m_annotationsListView.Padding({ 6, 6, 6, 8 });
    m_annotationsListView.IsItemClickEnabled(true);
    m_annotationsListView.ItemClick([this](auto const&, ctrl::ItemClickEventArgs const& e) {
        if (auto fe = e.ClickedItem().try_as<xaml::FrameworkElement>())
            if (auto tag = fe.Tag().try_as<uint32_t>()) JumpToPage(*tag, m_renderer && m_renderer->IsDiscreteMode(), true);
    });
    m_annotationsEmptyText = ctrl::TextBlock{}; m_annotationsEmptyText.Text(T(Str::NoNotesYet));
    m_annotationsEmptyText.FontSize(12); m_annotationsEmptyText.Opacity(0.55);
    m_annotationsEmptyText.HorizontalAlignment(xaml::HorizontalAlignment::Center); m_annotationsEmptyText.VerticalAlignment(xaml::VerticalAlignment::Center);
    m_notesHost.Children().Append(m_annotationsListView); m_notesHost.Children().Append(m_annotationsEmptyText);
    body.Children().Append(m_notesHost);

    // Wrap sidebar body + 5px right-edge drag handle for smooth live width resizing (240..480px)
    ctrl::Grid outerGrid;
    outerGrid.Children().Append(root);

    ctrl::Border grip;
    grip.Width(5); grip.HorizontalAlignment(xaml::HorizontalAlignment::Right);
    grip.VerticalAlignment(xaml::VerticalAlignment::Stretch);
    grip.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    SetElementCursor(grip, winrt::Microsoft::UI::Input::InputSystemCursorShape::SizeWestEast);
    grip.PointerEntered([this](auto const&, auto const&) { m_cursorIsSizeWE = true; });
    grip.PointerExited([this](auto const&, auto const&) { if (!m_resizingSidebar && !m_resizingSplit) m_cursorIsSizeWE = false; });
    grip.PointerPressed([this, grip](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        m_resizingSidebar = true;
        m_sidebarResizeStartX = e.GetCurrentPoint(RootGrid()).Position().X;
        m_sidebarResizeStartW = m_sidebarWidth;
        grip.CapturePointer(e.Pointer());
        e.Handled(true);
    });
    grip.PointerMoved([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        if (!m_resizingSidebar || !m_sidebarPanel) return;
        const double dx = e.GetCurrentPoint(RootGrid()).Position().X - m_sidebarResizeStartX;
        m_sidebarWidth = std::clamp(m_sidebarResizeStartW + dx, 240.0, 480.0);
        m_sidebarPanel.Width(m_sidebarWidth);
        if (m_viewport) { m_viewport->SetLeftInset(static_cast<float>(m_sidebarWidth), false); RequestRender(); }
        if (m_splitOpen) ApplySplitOrientationLayout();
        EmptyStatePanel().Margin({ m_sidebarWidth, 0, 0, 0 });
        e.Handled(true);
    });
    grip.PointerReleased([this, grip](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        m_resizingSidebar = false; m_cursorIsSizeWE = false;
        grip.ReleasePointerCapture(e.Pointer());
        e.Handled(true);
    });
    outerGrid.Children().Append(grip);

    panel.Child(outerGrid);
    m_sidebarPanel = panel;
    ApplyThemeToElement(m_sidebarPanel);
    SidebarHost().Content(m_sidebarPanel);
}

void MainWindow::SetSidebarVisible(bool visible, ::brink::SidebarTab tab)
{
    const bool wasClosed = !m_sidebarOpen;
    m_sidebarOpen = visible;
    if (visible) { EnsureSidebarLoaded(); m_sidebarTab = tab; }
    SidebarHost().Visibility(visible ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    EmptyStatePanel().Margin({ visible ? m_sidebarWidth : 0.0, 0, 0, 0 });
    if (m_viewport) m_viewport->SetLeftInset(visible ? static_cast<float>(m_sidebarWidth) : 0.0f, !m_fullScreen);
    if (m_splitOpen) ApplySplitOrientationLayout();
    if (visible)
    {
        UpdateSidebarTabVisuals();
        RefreshSidebarForActiveSession();
        // Native Windows 11 Fluent 2 Compositor slide-in (100% Thread 2 GPU, zero timers, 0% idle CPU)
        if (wasClosed && m_sidebarPanel)
        {
            try
            {
                xaml::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(m_sidebarPanel, true);
                auto visual = xaml::Hosting::ElementCompositionPreview::GetElementVisual(m_sidebarPanel);
                auto comp = visual.Compositor();
                auto ease = comp.CreateCubicBezierEasingFunction({ 0.1f, 0.9f }, { 0.2f, 1.0f });

                auto slideAnim = comp.CreateVector3KeyFrameAnimation();
                slideAnim.InsertKeyFrame(0.0f, { -56.0f, 0.0f, 0.0f });
                slideAnim.InsertKeyFrame(1.0f, { 0.0f, 0.0f, 0.0f }, ease);
                slideAnim.Duration(std::chrono::milliseconds(160));
                visual.StartAnimation(L"Translation", slideAnim);

                auto fadeAnim = comp.CreateScalarKeyFrameAnimation();
                fadeAnim.InsertKeyFrame(0.0f, 0.0f);
                fadeAnim.InsertKeyFrame(1.0f, 1.0f, ease);
                fadeAnim.Duration(std::chrono::milliseconds(130));
                visual.StartAnimation(L"Opacity", fadeAnim);
            }
            catch (...) {}
        }
    }
    ApplyThemeAndChromeColors(); // Updates seamless Mica topbar blend in Vertical Tabs mode!
    RefreshToolbarUi();
}

void MainWindow::UpdateSidebarTabVisuals()
{
    if (!m_sidebarLoaded) return;
    m_tabBtnTabs.Visibility(m_verticalTabs ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    auto setActive = [&](::brink::SidebarTab t, ctrl::Button const& btn, ctrl::Border const& ind) {
        const bool on = (m_sidebarTab == t);
        ind.Opacity(on ? 1.0 : 0.0);
        if (auto sp = btn.Content().try_as<ctrl::StackPanel>())
            if (auto tb = sp.Children().GetAt(0).try_as<ctrl::TextBlock>())
            {
                tb.FontWeight(on ? winrt::Microsoft::UI::Text::FontWeights::SemiBold() : winrt::Microsoft::UI::Text::FontWeights::Normal());
                tb.Opacity(on ? 1.0 : 0.72);
            }
    };
    setActive(::brink::SidebarTab::Tabs,        m_tabBtnTabs,    m_tabIndTabs);
    setActive(::brink::SidebarTab::Outline,     m_tabBtnOutline, m_tabIndOutline);
    setActive(::brink::SidebarTab::Thumbnails,  m_tabBtnThumbs,  m_tabIndThumbs);
    setActive(::brink::SidebarTab::Search,      m_tabBtnSearch,  m_tabIndSearch);
    setActive(::brink::SidebarTab::Annotations, m_tabBtnNotes,   m_tabIndNotes);

    m_verticalTabsContainer.Visibility(m_sidebarTab == ::brink::SidebarTab::Tabs ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    if (m_outlineHost) m_outlineHost.Visibility(m_sidebarTab == ::brink::SidebarTab::Outline ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    m_thumbnailsGrid.Visibility(m_sidebarTab == ::brink::SidebarTab::Thumbnails ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    m_searchPanel.Visibility(m_sidebarTab == ::brink::SidebarTab::Search ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    if (m_notesHost) m_notesHost.Visibility(m_sidebarTab == ::brink::SidebarTab::Annotations ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
}

void MainWindow::RefreshSidebarForActiveSession()
{
    if (!m_sidebarLoaded || !m_sidebarOpen) return;
    auto s = ActiveSession();
    if (m_sidebarTab == ::brink::SidebarTab::Tabs) RefreshVerticalTabsList();
    else if (m_sidebarTab == ::brink::SidebarTab::Outline)
    {
        if (s && s->isOpen && !s->outlineLoaded && !s->outlineRequested && s->worker)
        { s->outlineRequested = true; s->worker->RequestOutline(s->docId); }
        PopulateOutlineList();
    }
    else if (m_sidebarTab == ::brink::SidebarTab::Thumbnails) PopulateThumbnailsList();
    else if (m_sidebarTab == ::brink::SidebarTab::Search)
    {
        if (s && m_searchInputBox) m_searchInputBox.Text(::brink::Utf8ToWide(s->searchQuery));
        RefreshSearchResultsUi();
    }
    else if (m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
}

void MainWindow::PopulateOutlineList()
{
    if (!m_outlineListView) return;
    m_outlineListView.Items().Clear();
    auto s = ActiveSession();
    if (!s || !s->isOpen || s->outline.empty()) { m_outlineEmptyText.Visibility(xaml::Visibility::Visible); return; }
    m_outlineEmptyText.Visibility(xaml::Visibility::Collapsed);

    // Tight, hierarchical 2-column Grid (* + Auto) so titles & page numbers NEVER overlap!
    for (const auto& it : s->outline)
    {
        ctrl::Grid row; row.ColumnSpacing(8);
        row.Padding({ std::min(it.depth, 5u) * 12.0, 2, 4, 2 });
        SetCols(row, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });

        ctrl::TextBlock title; title.Text(::brink::Utf8ToWide(it.title));
        title.FontSize(it.depth == 0 ? 12.5 : 12.0);
        if (it.depth == 0) title.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        else title.Opacity(0.84);
        title.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        title.VerticalAlignment(xaml::VerticalAlignment::Center);

        ctrl::TextBlock pg;
        pg.Text(it.pageIndex >= 0 ? std::to_wstring(it.pageIndex + 1) : L"");
        pg.FontSize(11); pg.Opacity(0.5); pg.VerticalAlignment(xaml::VerticalAlignment::Center);

        ctrl::Grid::SetColumn(title, 0); ctrl::Grid::SetColumn(pg, 1);
        row.Children().Append(title); row.Children().Append(pg);
        row.Tag(winrt::box_value(it.pageIndex));
        m_outlineListView.Items().Append(row);
    }
}

void MainWindow::PopulateThumbnailsList()
{
    if (!m_thumbnailsGrid) return;
    m_thumbnailsGrid.Items().Clear();
    m_thumbnailImages.clear();
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    for (uint32_t i = 0; i < s->metadata.pageCount; ++i) m_thumbnailsGrid.Items().Append(winrt::box_value(i));
}

void MainWindow::ScheduleVisibleThumbnails() {}

void MainWindow::TriggerSearchFromInput()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || !m_searchInputBox) return;
    const std::string q = ::brink::WideToUtf8(MakeCleanSearchWord(m_searchInputBox.Text().c_str()));
    s->searchQuery = q;
    s->searchMatchCase = m_searchCaseToggle && m_searchCaseToggle.IsChecked().GetBoolean();
    s->searchMatches.clear(); s->activeSearchIndex = -1; s->searchScannedPages = 0;
    s->searchFinished = q.empty(); s->searchInProgress = !q.empty();
    s->worker->CancelSearch();
    m_renderer->ClearSearchHighlights();
    RequestRender();
    if (!q.empty()) s->activeSearchId = s->worker->RequestSearch(s->docId, q, s->searchMatchCase);
    RefreshSearchResultsUi();
}

void MainWindow::RefreshSearchResultsUi()
{
    if (!m_searchResultsList || !m_searchStatusText) return;
    auto s = ActiveSession();
    if (!s || !s->isOpen || s->searchQuery.empty()) { m_searchResultsList.Items().Clear(); m_searchStatusText.Text(L""); return; }

    const size_t total = s->searchMatches.size();
    if (s->searchInProgress) m_searchStatusText.Text(std::to_wstring(total) + T(Str::MatchesScanningSuffix));
    else if (total == 0) m_searchStatusText.Text(T(Str::NoMatches));
    else m_searchStatusText.Text(std::to_wstring(std::max(0, s->activeSearchIndex) + 1) + L" " + T(Str::OfTotalFormat) + std::to_wstring(total));

    // Append only newly discovered results incrementally (zero flicker during streaming search!)
    const uint32_t existing = m_searchResultsList.Items().Size();
    if (existing > total) m_searchResultsList.Items().Clear();
    const size_t start = (existing <= total) ? existing : 0;
    for (size_t i = start; i < total; ++i)
    {
        const auto& m = s->searchMatches[i];
        ctrl::StackPanel card; card.Spacing(2); card.Padding({ 4, 4, 4, 4 });
        ctrl::TextBlock pg; pg.Text(std::wstring(T(Str::PagePrefix)) + std::to_wstring(m.pageIndex + 1));
        pg.FontSize(11); pg.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        auto snip = MakeBoldSearchSnippet(m.snippet, s->searchQuery, s->searchMatchCase);
        card.Children().Append(pg); card.Children().Append(snip);
        card.Tag(winrt::box_value(static_cast<int32_t>(i)));
        m_searchResultsList.Items().Append(card);
    }
}

void MainWindow::JumpToSearchMatch(int32_t index)
{
    auto s = ActiveSession();
    if (!s || index < 0 || static_cast<size_t>(index) >= s->searchMatches.size() || !m_renderer || !m_viewport) return;
    s->activeSearchIndex = index;
    const auto& m = s->searchMatches[static_cast<size_t>(index)];
    m_renderer->SetSearchHighlights(s->searchMatches, index);

    const auto& vp = m_viewport->State();
    const float midYPt = !m.focusRect.Empty()
        ? (m.focusRect.y0 + m.focusRect.y1) * 0.5f
        : (!m.quads.empty() ? (m.quads[0].Bounds().y0 + m.quads[0].Bounds().y1) * 0.5f : 0.0f);

    if (m_renderer->IsDiscreteMode())
    {
        m_renderer->SetDiscreteActivePage(m.pageIndex);
        m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());
        const float targetY = m_renderer->MatchFocusYDip(m.pageIndex, midYPt, vp.zoom, vp.viewportHeightDip);
        m_viewport->SetZoomAndScroll(vp.zoom, vp.scrollX, targetY, false);
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    }
    else
    {
        const float targetY = m_renderer->MatchFocusYDip(m.pageIndex, midYPt, vp.zoom, vp.viewportHeightDip);
        m_viewport->ScrollToY(targetY, true);
    }
    UpdateStatusText();
    RequestRender();
    RefreshSearchResultsUi();
    if (m_searchResultsList && static_cast<uint32_t>(index) < m_searchResultsList.Items().Size())
        m_searchResultsList.SelectedIndex(index);
}

void MainWindow::PopulateAnnotationsList()
{
    if (!m_annotationsListView) return;
    m_annotationsListView.Items().Clear();
    auto s = ActiveSession();
    const auto items = (s && s->isOpen && s->annotations) ? s->annotations->GetAllMarkupSummaries() : std::vector<::brink::MarkupSummary>{};
    m_annotationsEmptyText.Visibility(items.empty() ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);

    for (const auto& it : items)
    {
        ctrl::Grid row; row.ColumnSpacing(8); row.Padding({ 4, 5, 4, 5 });
        SetCols(row, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });

        ctrl::Border bar; bar.Width(3); bar.CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
        bar.Background(media::SolidColorBrush(ToWinUiColor(it.color, true)));

        ctrl::StackPanel txt; txt.Spacing(1);
        ctrl::TextBlock pg; pg.Text(std::wstring(T(Str::PagePrefix)) + std::to_wstring(it.pageIndex + 1)); pg.FontSize(10.5); pg.Opacity(0.58);
        ctrl::TextBlock body; body.Text(::brink::Utf8ToWide(it.previewText)); body.FontSize(12);
        body.TextTrimming(xaml::TextTrimming::CharacterEllipsis); body.MaxLines(2);
        txt.Children().Append(pg); txt.Children().Append(body);

        auto del = MakeIconBtn(L"\xE74D", T(Str::DeleteTip), [this, kind = it.kind, id = it.id]() {
            if (auto act = ActiveSession(); act && act->annotations && act->annotations->RemoveMarkup(kind, id))
            { UpdateTabHeader(act); RefreshToolbarUi(); RequestRender(); PopulateAnnotationsList(); }
        }, 26, 26);

        ctrl::Grid::SetColumn(bar, 0); ctrl::Grid::SetColumn(txt, 1); ctrl::Grid::SetColumn(del, 2);
        row.Children().Append(bar); row.Children().Append(txt); row.Children().Append(del);
        row.Tag(winrt::box_value(it.pageIndex));
        m_annotationsListView.Items().Append(row);
    }
}

} // namespace winrt::brink::implementation
