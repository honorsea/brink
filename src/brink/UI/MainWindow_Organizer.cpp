#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Windows.Storage.Pickers.h>
#include <set>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

void MainWindow::OpenPageOrganizer()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    CloseAllInlineOverlays(true);
    if (m_barMode != BarMode::Reading) SetBarMode(BarMode::Reading);

    if (!m_organizerLoaded)
    {
        m_organizerLoaded = true;
        ctrl::Grid panel;
        if (auto bg = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"SolidBackgroundFillColorBaseBrush")).try_as<media::Brush>())
            panel.Background(bg);
        SetRows(panel, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });

        // Top action bar (includes Duplicate button!)
        ctrl::Border bar; bar.Padding({ 14, 6, 14, 6 }); bar.BorderThickness({ 0, 0, 0, 1 });
        if (auto surf = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"LayerFillColorDefaultBrush")).try_as<media::Brush>()) bar.Background(surf);
        if (auto br = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"CardStrokeColorDefaultBrush")).try_as<media::Brush>()) bar.BorderBrush(br);

        ctrl::Grid barGrid;
        SetCols(barGrid, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });

        ctrl::StackPanel titleGrp; titleGrp.Orientation(ctrl::Orientation::Horizontal); titleGrp.Spacing(10); titleGrp.VerticalAlignment(xaml::VerticalAlignment::Center);
        ctrl::TextBlock ttl; ttl.Text(T(Str::OrganizePagesTitle)); ttl.FontSize(14); ttl.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        m_organizerStatusText = ctrl::TextBlock{}; m_organizerStatusText.FontSize(12); m_organizerStatusText.Opacity(0.65); m_organizerStatusText.VerticalAlignment(xaml::VerticalAlignment::Center);
        titleGrp.Children().Append(ttl); titleGrp.Children().Append(m_organizerStatusText);

        ctrl::StackPanel actions; actions.Orientation(ctrl::Orientation::Horizontal); actions.Spacing(3); actions.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        auto moveSelected = [this](int dir) {
            auto ses = ActiveSession(); auto sel = GetSelectedOrganizerPages();
            if (!ses || sel.empty()) return;
            const uint32_t n = ses->metadata.pageCount;
            std::vector<uint32_t> order(n);
            for (uint32_t i = 0; i < n; ++i) order[i] = i;
            if (dir < 0) { for (uint32_t p : sel) if (p > 0) std::swap(order[p], order[p - 1]); }
            else { for (auto it = sel.rbegin(); it != sel.rend(); ++it) if (*it + 1 < n) std::swap(order[*it], order[*it + 1]); }
            DispatchPageOp({ ::brink::PageOpKind::Reorder, std::move(order), 0, {}, 0, 0, 0 });
        };

        m_orgMoveLeftBtn  = MakeIconBtn(L"\xE72B", T(Str::MoveLeftTip), [moveSelected]() { moveSelected(-1); });
        m_orgMoveRightBtn = MakeIconBtn(L"\xE72A", T(Str::MoveRightTip), [moveSelected]() { moveSelected(1); });
        m_orgRotCcwBtn    = MakeIconBtn(L"\xE7A7", T(Str::RotateLeft90Tip), [this]() { DispatchPageOp({ ::brink::PageOpKind::Rotate, GetSelectedOrganizerPages(), 270, {}, 0, 0, 0 }); });
        m_orgRotCwBtn     = MakeIconBtn(L"\xE7AD", T(Str::RotateRight90Tip), [this]() { DispatchPageOp({ ::brink::PageOpKind::Rotate, GetSelectedOrganizerPages(), 90, {}, 0, 0, 0 }); });
        m_orgDuplicateBtn = MakeIconBtn(L"\xE8C8", T(Str::DuplicateSelectedTip), [this]() { DispatchPageOp({ ::brink::PageOpKind::Duplicate, GetSelectedOrganizerPages(), 0, {}, 0, 0, 0 }); });
        m_orgDeleteBtn    = MakeIconBtn(L"\xE74D", T(Str::DeleteSelectedTip), [this]() { DispatchPageOp({ ::brink::PageOpKind::Delete, GetSelectedOrganizerPages(), 0, {}, 0, 0, 0 }); });
        auto blankBtn     = MakeLabeledBtn(L"\xE710", T(Str::BlankPage), [this]() {
            auto sel = GetSelectedOrganizerPages();
            auto ses = ActiveSession();
            const uint32_t at = sel.empty() ? (ses ? ses->metadata.pageCount : 0u) : (sel.back() + 1);
            DispatchPageOp({ ::brink::PageOpKind::InsertBlank, {}, 0, {}, at, 595.28f, 841.89f });
        });
        auto mergeBtn     = MakeLabeledBtn(L"\xE8B7", T(Str::MergeEllipsis), [this]() { PickMergePdfAsync(); });
        m_orgExtractBtn   = MakeLabeledBtn(L"\xE8A7", T(Str::ExtractEllipsis), [this]() { if (auto sel = GetSelectedOrganizerPages(); !sel.empty()) PickExtractPdfAsync(std::move(sel)); });

        for (auto const& b : { m_orgMoveLeftBtn, m_orgMoveRightBtn, m_orgRotCcwBtn, m_orgRotCwBtn, m_orgDuplicateBtn, m_orgDeleteBtn, blankBtn, mergeBtn, m_orgExtractBtn })
            actions.Children().Append(b);

        ctrl::StackPanel rightGrp; rightGrp.Orientation(ctrl::Orientation::Horizontal); rightGrp.Spacing(6);
        auto selAll = MakeLabeledBtn(L"\xE8B3", T(Str::SelectAll), [this]() { if (m_organizerGrid) m_organizerGrid.SelectAll(); });
        ctrl::Button doneBtn; doneBtn.Content(winrt::box_value(T(Str::Done))); doneBtn.Height(30); doneBtn.Padding({ 16, 0, 16, 0 });
        if (auto st = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"AccentButtonStyle")).try_as<xaml::Style>()) doneBtn.Style(st);
        doneBtn.Click([this](auto const&, auto const&) { ClosePageOrganizer(); });
        rightGrp.Children().Append(selAll); rightGrp.Children().Append(doneBtn);

        ctrl::Grid::SetColumn(titleGrp, 0); ctrl::Grid::SetColumn(actions, 1); ctrl::Grid::SetColumn(rightGrp, 2);
        barGrid.Children().Append(titleGrp); barGrid.Children().Append(actions); barGrid.Children().Append(rightGrp);
        bar.Child(barGrid);

        // Truly virtualized GridView using OrganizerCardTemplate
        m_organizerGrid = ctrl::GridView{};
        m_organizerGrid.Padding({ 16, 16, 16, 24 });
        m_organizerGrid.SelectionMode(ctrl::ListViewSelectionMode::Extended);
        m_organizerGrid.CanDragItems(true); m_organizerGrid.CanReorderItems(true); m_organizerGrid.AllowDrop(true);
        m_organizerGrid.ItemsPanel(xaml::Markup::XamlReader::Load(
            L"<ItemsPanelTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
            L"<ItemsWrapGrid Orientation='Horizontal' ItemWidth='166' ItemHeight='244' CacheLength='1.0' />"
            L"</ItemsPanelTemplate>").as<ctrl::ItemsPanelTemplate>());
        if (auto dt = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"OrganizerCardTemplate")).try_as<xaml::DataTemplate>())
            m_organizerGrid.ItemTemplate(dt);

        m_organizerGrid.SelectionChanged([this](auto const&, auto const&) { UpdateOrganizerActionButtons(); });
        m_organizerGrid.DragItemsStarting([this](auto const&, auto const&) {
            m_organizerDragOrderBefore.clear();
            for (auto const& it : m_organizerGrid.Items()) m_organizerDragOrderBefore.push_back(winrt::unbox_value<uint32_t>(it));
        });
        m_organizerGrid.DragItemsCompleted([this](auto const&, auto const&) {
            if (m_organizerReordering || m_organizerDragOrderBefore.empty()) return;
            std::vector<uint32_t> n2o;
            for (auto const& it : m_organizerGrid.Items()) n2o.push_back(winrt::unbox_value<uint32_t>(it));
            if (n2o.size() == m_organizerDragOrderBefore.size() && n2o != m_organizerDragOrderBefore)
                DispatchPageOp({ ::brink::PageOpKind::Reorder, std::move(n2o), 0, {}, 0, 0, 0 });
        });

        m_organizerGrid.ContainerContentChanging([this](auto const&, ctrl::ContainerContentChangingEventArgs const& e) {
            if (e.InRecycleQueue() || e.Phase() != 0) return;
            const uint32_t p = winrt::unbox_value<uint32_t>(e.Item());
            if (auto sp = e.ItemContainer().ContentTemplateRoot().try_as<ctrl::StackPanel>())
            {
                if (auto br = sp.Children().GetAt(0).try_as<ctrl::Border>())
                    if (auto img = br.Child().try_as<ctrl::Image>())
                    {
                        m_organizerImages[p] = img;
                        if (auto it = m_thumbSources.find(p); it != m_thumbSources.end()) img.Source(it->second);
                        else { img.Source(nullptr); RequestOrganizerThumbnail(p); }
                    }
                if (auto tb = sp.Children().GetAt(1).try_as<ctrl::TextBlock>()) tb.Text(std::wstring(T(Str::PagePrefix)) + std::to_wstring(p + 1));
                if (auto row = sp.Children().GetAt(2).try_as<ctrl::StackPanel>())
                {
                    for (uint32_t i = 0; i < row.Children().Size(); ++i)
                    {
                        if (auto b = row.Children().GetAt(i).try_as<ctrl::Button>())
                        {
                            // Store page index inside DataContext via Tag lookup once; rewire cleanly via Tag string
                            const auto tag = b.Tag().try_as<winrt::hstring>().value_or(L"");
                            if (b.DataContext() == nullptr)
                            {
                                b.Click([this, b, tag](auto const&, auto const&) {
                                    if (auto dc = b.DataContext().try_as<uint32_t>())
                                    {
                                        if (tag == L"rot") DispatchPageOp({ ::brink::PageOpKind::Rotate, { *dc }, 90, {}, 0, 0, 0 });
                                        else if (tag == L"dup") DispatchPageOp({ ::brink::PageOpKind::Duplicate, { *dc }, 0, {}, 0, 0, 0 });
                                        else if (tag == L"del") DispatchPageOp({ ::brink::PageOpKind::Delete, { *dc }, 0, {}, 0, 0, 0 });
                                    }
                                });
                            }
                            b.DataContext(winrt::box_value(p));
                        }
                    }
                }
            }
        });

        ctrl::Grid::SetRow(bar, 0); ctrl::Grid::SetRow(m_organizerGrid, 1);
        panel.Children().Append(bar); panel.Children().Append(m_organizerGrid);
        m_organizerPanel = panel;
        ApplyThemeToElement(m_organizerPanel);
        PageOrganizerHost().Content(m_organizerPanel);
    }

    m_organizerOpen = true;
    PageOrganizerHost().Visibility(xaml::Visibility::Visible);
    RefreshPageOrganizerGrid();
}

void MainWindow::ClosePageOrganizer()
{
    m_organizerOpen = false;
    PageOrganizerHost().Visibility(xaml::Visibility::Collapsed);
    m_organizerImages.clear();
}

void MainWindow::RefreshPageOrganizerGrid()
{
    if (!m_organizerGrid) return;
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    m_organizerReordering = true;
    m_organizerGrid.Items().Clear();
    m_organizerImages.clear();
    for (uint32_t i = 0; i < s->metadata.pageCount; ++i) m_organizerGrid.Items().Append(winrt::box_value(i));
    m_organizerReordering = false;
    UpdateOrganizerActionButtons();
}

// Smooth, zero-flicker in-place update preserving cached thumbnails & selection!
void MainWindow::ApplyIncrementalOrganizerOp(const ::brink::PageOpResult& r)
{
    auto s = ActiveSession();
    if (!s || !m_organizerGrid) return;

    auto prevSel = GetSelectedOrganizerPages();
    std::unordered_map<uint32_t, media::Imaging::SoftwareBitmapSource> nextSources;
    std::vector<uint32_t> nextSel;

    if (r.kind == ::brink::PageOpKind::Rotate)
    {
        // Only invalidate and re-render the rotated page(s); untouched cards stay 100% still!
        for (uint32_t p : r.pageIndices)
        {
            m_thumbSources.erase(p);
            s->thumbPending.erase(p); s->thumbLoaded.erase(p);
            RequestOrganizerThumbnail(p);
        }
        UpdateOrganizerActionButtons();
        return;
    }

    if (r.kind == ::brink::PageOpKind::Reorder)
    {
        std::unordered_map<uint32_t, uint32_t> o2n;
        for (uint32_t np = 0; np < r.pageIndices.size(); ++np)
        {
            const uint32_t op = r.pageIndices[np];
            o2n[op] = np;
            if (auto it = m_thumbSources.find(op); it != m_thumbSources.end()) nextSources[np] = it->second;
        }
        for (uint32_t op : prevSel) if (auto it = o2n.find(op); it != o2n.end()) nextSel.push_back(it->second);
    }
    else if (r.kind == ::brink::PageOpKind::Delete)
    {
        std::set<uint32_t> del(r.pageIndices.begin(), r.pageIndices.end());
        uint32_t np = 0;
        for (uint32_t op = 0; op < r.oldPageSizes.size(); ++op)
            if (!del.contains(op)) { if (auto it = m_thumbSources.find(op); it != m_thumbSources.end()) nextSources[np] = it->second; ++np; }
    }
    else if (r.kind == ::brink::PageOpKind::Duplicate)
    {
        std::set<uint32_t> dup(r.pageIndices.begin(), r.pageIndices.end());
        uint32_t np = 0;
        for (uint32_t op = 0; op < r.oldPageSizes.size(); ++op)
        {
            auto it = m_thumbSources.find(op);
            if (it != m_thumbSources.end()) nextSources[np] = it->second;
            ++np;
            if (dup.contains(op)) { if (it != m_thumbSources.end()) nextSources[np] = it->second; nextSel.push_back(np); ++np; }
        }
    }
    else if (r.kind == ::brink::PageOpKind::InsertBlank || r.kind == ::brink::PageOpKind::Merge)
    {
        for (uint32_t op = 0; op < r.oldPageSizes.size(); ++op)
        {
            const uint32_t np = (op >= r.insertAtIndex) ? (op + r.insertedCount) : op;
            if (auto it = m_thumbSources.find(op); it != m_thumbSources.end()) nextSources[np] = it->second;
        }
        if (r.insertedCount > 0) nextSel.push_back(r.insertAtIndex);
    }

    m_thumbSources = std::move(nextSources);
    s->thumbPending.clear(); s->thumbLoaded.clear();
    for (const auto& [p, _] : m_thumbSources) s->thumbLoaded.insert(p);

    // Adjust item count in-place without clearing unchanged containers!
    m_organizerReordering = true;
    const uint32_t targetN = r.newPageCount;
    while (m_organizerGrid.Items().Size() > targetN) m_organizerGrid.Items().RemoveAtEnd();
    while (m_organizerGrid.Items().Size() < targetN) m_organizerGrid.Items().Append(winrt::box_value(m_organizerGrid.Items().Size()));
    m_organizerGrid.SelectedItems().Clear();

    // Update visible containers' images & labels directly in-place (0 flicker, keeps scroll position!)
    for (uint32_t i = 0; i < targetN; ++i)
    {
        if (auto c = m_organizerGrid.ContainerFromIndex(static_cast<int32_t>(i)).try_as<ctrl::GridViewItem>())
            if (auto sp = c.ContentTemplateRoot().try_as<ctrl::StackPanel>())
            {
                if (auto br = sp.Children().GetAt(0).try_as<ctrl::Border>())
                    if (auto img = br.Child().try_as<ctrl::Image>())
                    {
                        m_organizerImages[i] = img;
                        if (auto it = m_thumbSources.find(i); it != m_thumbSources.end()) img.Source(it->second);
                        else { img.Source(nullptr); RequestOrganizerThumbnail(i); }
                    }
                if (auto tb = sp.Children().GetAt(1).try_as<ctrl::TextBlock>()) tb.Text(L"Page " + std::to_wstring(i + 1));
            }
    }
    for (uint32_t idx : nextSel)
        if (idx < targetN) m_organizerGrid.SelectedItems().Append(m_organizerGrid.Items().GetAt(idx));
    m_organizerReordering = false;
    UpdateOrganizerActionButtons();
}

void MainWindow::RequestOrganizerThumbnail(uint32_t pageIndex)
{
    auto s = ActiveSession();
    if (!s || !s->worker || s->thumbPending.contains(pageIndex)) return;
    s->thumbPending.insert(pageIndex);
    s->worker->RequestThumbnail(s->docId, pageIndex, 220);
}

std::vector<uint32_t> MainWindow::GetSelectedOrganizerPages() const
{
    std::vector<uint32_t> out;
    if (!m_organizerGrid) return out;
    for (auto const& it : m_organizerGrid.SelectedItems()) out.push_back(winrt::unbox_value<uint32_t>(it));
    std::sort(out.begin(), out.end());
    return out;
}

void MainWindow::UpdateOrganizerActionButtons()
{
    auto s = ActiveSession();
    const uint32_t total = s ? s->metadata.pageCount : 0;
    const auto sel = GetSelectedOrganizerPages();
    const bool hasSel = !sel.empty();
    if (m_organizerStatusText)
    {
        std::wstring st = std::to_wstring(total) + (total == 1 ? T(Str::PageSingularSuffix) : T(Str::PagesPluralSuffix));
        if (hasSel) st += L" \u2022 " + std::to_wstring(sel.size()) + T(Str::SelectedSuffix);
        m_organizerStatusText.Text(st);
    }
    if (m_orgMoveLeftBtn)  m_orgMoveLeftBtn.IsEnabled(hasSel && sel.front() > 0);
    if (m_orgMoveRightBtn) m_orgMoveRightBtn.IsEnabled(hasSel && sel.back() + 1 < total);
    if (m_orgRotCcwBtn)    m_orgRotCcwBtn.IsEnabled(hasSel);
    if (m_orgRotCwBtn)     m_orgRotCwBtn.IsEnabled(hasSel);
    if (m_orgDuplicateBtn) m_orgDuplicateBtn.IsEnabled(hasSel);
    if (m_orgDeleteBtn)    m_orgDeleteBtn.IsEnabled(hasSel && sel.size() < total);
    if (m_orgExtractBtn)   m_orgExtractBtn.IsEnabled(hasSel);
}

void MainWindow::DispatchPageOp(::brink::PageOpRequest req)
{
    auto s = ActiveSession();
    if (s && s->isOpen && s->worker) s->worker->RequestPageOp(s->docId, std::move(req));
}

winrt::Windows::Foundation::IAsyncAction MainWindow::PickMergePdfAsync()
{
    winrt::Windows::Storage::Pickers::FileOpenPicker picker;
    InitPickerWithHwnd(picker, GetHwnd());
    picker.FileTypeFilter().Append(L".pdf");
    auto sf = co_await picker.PickSingleFileAsync();
    auto s = ActiveSession();
    if (!sf || !s || !s->isOpen) co_return;
    const auto sel = GetSelectedOrganizerPages();
    const uint32_t at = sel.empty() ? s->metadata.pageCount : (sel.back() + 1);
    DispatchPageOp({ ::brink::PageOpKind::Merge, {}, 0, sf.Path().c_str(), at, 0, 0 });
}

winrt::Windows::Foundation::IAsyncAction MainWindow::PickExtractPdfAsync(std::vector<uint32_t> pages)
{
    winrt::Windows::Storage::Pickers::FileSavePicker picker;
    InitPickerWithHwnd(picker, GetHwnd());
    picker.FileTypeChoices().Insert(L"PDF Document", winrt::single_threaded_vector<winrt::hstring>({ L".pdf" }));
    picker.SuggestedFileName(L"extracted_pages");
    auto sf = co_await picker.PickSaveFileAsync();
    if (sf) DispatchPageOp({ ::brink::PageOpKind::Extract, std::move(pages), 0, sf.Path().c_str(), 0, 0, 0 });
}

} // namespace winrt::brink::implementation
