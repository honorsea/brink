#include "pch.h"
#include "MainWindow.xaml.h"
#include "App.xaml.h"
#include "MuPdfEngine.h"
#include "UI/UiHelpers.h"

#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <MemoryBuffer.h>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
namespace shapes = winrt::Microsoft::UI::Xaml::Shapes;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

namespace
{

constexpr size_t kActiveDisplayListBudget = 96ull * 1024ull * 1024ull;
constexpr size_t kBackgroundDisplayListBudget = 8ull * 1024ull * 1024ull;

winrt::Windows::Foundation::IAsyncOperation<media::Imaging::SoftwareBitmapSource>
PixelsToBitmapSourceAsync(::brink::PixelBuffer pixels)
{
    if (pixels.Empty()) co_return nullptr;
    winrt::Windows::Graphics::Imaging::SoftwareBitmap sb(
        winrt::Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
        static_cast<int32_t>(pixels.width), static_cast<int32_t>(pixels.height),
        winrt::Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied);
    {
        auto buf = sb.LockBuffer(winrt::Windows::Graphics::Imaging::BitmapBufferAccessMode::Write);
        auto ref = buf.CreateReference();
        uint8_t* dst = nullptr; uint32_t cap = 0;
        ref.as<::Windows::Foundation::IMemoryBufferByteAccess>()->GetBuffer(&dst, &cap);
        const auto plane = buf.GetPlaneDescription(0);
        for (uint32_t y = 0; y < pixels.height; ++y)
            std::memcpy(dst + plane.StartIndex + size_t(y) * plane.Stride, pixels.bgra.data() + size_t(y) * pixels.stride, pixels.stride);
    }
    media::Imaging::SoftwareBitmapSource src;
    co_await src.SetBitmapAsync(sb);
    co_return src;
}

} // namespace

bool MainWindow::HasOpenDocumentInActiveTab() const
{
    auto s = ActiveSession();
    return s && (s->isOpen || s->isOpening);
}

void MainWindow::OpenFile(std::wstring const& filePath)
{
    if (filePath.empty()) return;
    auto s = ActiveSession();
    if (!s) s = CreateSession(true);
    OpenFileInSession(s, filePath);
}

void MainWindow::OpenFileInNewTab(std::wstring const& filePath)
{
    if (filePath.empty()) return;
    auto s = CreateSession(true);
    OpenFileInSession(s, filePath);
}

void MainWindow::AdoptSession(std::shared_ptr<::brink::DocumentSession> s)
{
    if (!s) return;
    // Close default empty initial tab if present
    if (m_sessions.size() == 1 && !m_sessions[0]->isOpen && !m_sessions[0]->isOpening)
    {
        DocumentTabs().TabItems().Clear();
        m_sessions.clear();
    }
    // Create fresh TabViewItem in this window's XAML tree
    ctrl::TabViewItem item;
    ctrl::Grid hdr;
    hdr.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
    hdr.ColumnSpacing(5);
    SetCols(hdr, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });
    ctrl::TextBlock tb; tb.Text(s->displayTitle); tb.FontSize(12);
    tb.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
    tb.VerticalAlignment(xaml::VerticalAlignment::Center);
    shapes::Ellipse dot; dot.Width(6); dot.Height(6);
    dot.Fill(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 245, 158, 11)));
    dot.VerticalAlignment(xaml::VerticalAlignment::Center);
    dot.Visibility(xaml::Visibility::Collapsed);
    ctrl::Grid::SetColumn(tb, 0); ctrl::Grid::SetColumn(dot, 1);
    hdr.Children().Append(tb); hdr.Children().Append(dot);
    item.Header(hdr);
    item.Tag(winrt::box_value(s->sessionId));
    item.RightTapped([this, sid = s->sessionId](auto const&, xaml::Input::RightTappedRoutedEventArgs const& e) {
        SwitchToSession(sid);
        ShowTitleBarContextMenu(e.GetPosition(RootGrid()));
        e.Handled(true);
    });
    s->tabItem = item; s->tabTitleBlock = tb; s->dirtyDot = dot;
    m_sessions.push_back(s);
    if (s->worker) AttachWorkerCallbacks(s);

    m_syncingControls = true;
    DocumentTabs().TabItems().Append(item);
    DocumentTabs().SelectedItem(item);
    m_syncingControls = false;
    UpdateTabHeader(s);
    SwitchToSession(s->sessionId);
}

std::shared_ptr<::brink::DocumentSession> MainWindow::CreateSession(bool select)
{
    auto s = std::make_shared<::brink::DocumentSession>();
    s->sessionId = m_nextSessionId++;
    s->displayTitle = T(Str::NewTab);
    s->annotations = std::make_unique<::brink::AnnotationStore>();
    s->layout.pageMode = m_appState.defaultPageMode;
    s->layout.continuousScroll = m_appState.defaultContinuousScroll;
    s->layout.twoPageCoverOffset = m_appState.defaultTwoPageCoverOffset;
    s->layout.multiPageCount = m_appState.defaultMultiPageCount;
    s->layout.fullScreen = m_fullScreen;
    s->zoomFitMode = s->layout.continuousScroll ? ::brink::ZoomFitMode::FitWidth : ::brink::ZoomFitMode::FitPage;

    // Equal-width stretched 2-column Grid header so TabWidthMode="Equal" stays 100% uniform!
    ctrl::TabViewItem item;
    ctrl::Grid hdr;
    hdr.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
    hdr.ColumnSpacing(5);
    SetCols(hdr, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });

    ctrl::TextBlock tb;
    tb.Text(T(Str::NewTab)); tb.FontSize(12);
    tb.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
    tb.VerticalAlignment(xaml::VerticalAlignment::Center);

    shapes::Ellipse dot;
    dot.Width(6); dot.Height(6);
    dot.Fill(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 245, 158, 11)));
    dot.VerticalAlignment(xaml::VerticalAlignment::Center);
    dot.Visibility(xaml::Visibility::Collapsed);

    ctrl::Grid::SetColumn(tb, 0); ctrl::Grid::SetColumn(dot, 1);
    hdr.Children().Append(tb); hdr.Children().Append(dot);

    item.Header(hdr);
    item.Tag(winrt::box_value(s->sessionId));
    item.PointerPressed([this, sid = s->sessionId](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        if (e.GetCurrentPoint(nullptr).Properties().IsMiddleButtonPressed()) { RequestCloseSession(sid); e.Handled(true); }
    });
    item.RightTapped([this, sid = s->sessionId](auto const&, xaml::Input::RightTappedRoutedEventArgs const& e) {
        SwitchToSession(sid);
        ShowTitleBarContextMenu(e.GetPosition(RootGrid()));
        e.Handled(true);
    });

    s->tabItem = item; s->tabTitleBlock = tb; s->dirtyDot = dot;
    m_sessions.push_back(s);

    m_syncingControls = true;
    DocumentTabs().TabItems().Append(item);
    if (select) DocumentTabs().SelectedItem(item);
    m_syncingControls = false;

    if (select) SwitchToSession(s->sessionId);
    else if (m_verticalTabs) RefreshVerticalTabsList();
    return s;
}

void MainWindow::EnsureSessionWorker(const std::shared_ptr<::brink::DocumentSession>& s)
{
    if (!s || s->worker) return;
    s->worker = std::make_unique<::brink::DocumentWorker>(std::make_unique<::brink::MuPdfEngine>(kActiveDisplayListBudget));
    AttachWorkerCallbacks(s);
}

std::shared_ptr<::brink::DocumentSession> MainWindow::ActiveSession() const { return FindSession(m_activeSessionId); }

std::shared_ptr<::brink::DocumentSession> MainWindow::FindSession(uint64_t sid) const
{
    for (const auto& s : m_sessions) if (s->sessionId == sid) return s;
    return nullptr;
}

std::shared_ptr<::brink::DocumentSession> MainWindow::FindSessionByTab(ctrl::TabViewItem const& tab) const
{
    if (!tab) return nullptr;
    for (const auto& s : m_sessions) if (s->tabItem == tab) return s;
    return nullptr;
}

void MainWindow::UpdateTabHeader(const std::shared_ptr<::brink::DocumentSession>& s)
{
    if (!s) return;
    const bool dirty = IsSessionDirty(s);
    if (s->tabTitleBlock) s->tabTitleBlock.Text(s->displayTitle);
    if (s->dirtyDot) s->dirtyDot.Visibility(dirty ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    if (s->sessionId == m_activeSessionId)
    {
        UnsavedDot().Visibility(dirty ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
        SignatureBadgeText().Visibility((s->isOpen && s->hasDigitalSignatures) ? xaml::Visibility::Visible : xaml::Visibility::Collapsed);
    }
    if (m_verticalTabs) RefreshVerticalTabsList();
}

bool MainWindow::IsSessionDirty(const std::shared_ptr<::brink::DocumentSession>& s) const
{
    return s && s->isOpen && ((s->annotations && s->annotations->IsDirty()) || s->hasStructuralOrFormEdits);
}

void MainWindow::AttachWorkerCallbacks(const std::shared_ptr<::brink::DocumentSession>& s)
{
    const uint64_t sid = s->sessionId;
    auto weak = get_weak();
    auto dq = m_dispatcher;
    auto dispatch = [weak, dq, sid](auto&& fn) {
        if (!dq) return;
        dq.TryEnqueue([weak, sid, fn = std::forward<decltype(fn)>(fn)]() mutable {
            if (auto self = weak.get(); self && !self->m_isClosed)
                if (auto ses = self->FindSession(sid)) fn(self.get(), ses);
        });
    };

    s->worker->SetCallbacks(
        [dispatch](uint64_t docId, ::brink::OpenResult&& res) {
            auto r = std::make_shared<::brink::OpenResult>(std::move(res));
            dispatch([docId, r](MainWindow* self, auto& ses) {
                if (ses->docId != docId) return;
                ses->isOpening = false;
                if (!r->success) { ses->isOpen = false; ses->displayTitle = L"Open failed"; self->UpdateTabHeader(ses); return; }
                ses->isOpen = true; ses->metadata = std::move(r->metadata);
                ses->hasDigitalSignatures = ses->metadata.hasDigitalSignatures;
                ses->displayTitle = ExtractFileName(ses->filePath);
                ::brink::AppStateStore::RecordFileOpened(self->m_appState, ses->filePath);
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                const uint64_t fsz = GetFileAttributesExW(ses->filePath.c_str(), GetFileExInfoStandard, &fad)
                    ? ((uint64_t(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow) : 0;
                ::brink::AppStateStore::UpdateRecentMeta(self->m_appState, ses->filePath, ses->metadata.pageCount, fsz);
                self->UpdateTabHeader(ses);
                self->PopulateRecentFilesUi();

                if (ses->sessionId == self->m_activeSessionId)
                {
                    self->EmptyStatePanel().Visibility(xaml::Visibility::Collapsed);
                    self->DocumentCanvas().Visibility(xaml::Visibility::Visible);
                    ses->layout.fullScreen = self->m_fullScreen;
                    const auto& vp0 = self->m_viewport->State();
                    const float effW = self->m_viewport->EffectiveWidthDip();
                    if (effW > 10.0f && vp0.viewportHeightDip > 10.0f)
                        ses->layout.viewportAspect = effW / vp0.viewportHeightDip;
                    self->m_renderer->SetActiveSession(ses->worker.get(), ses->annotations.get(), ses->docId,
                        ses->metadata, ses->layout);
                    self->m_viewport->SetContentSize(self->m_renderer->ContentWidthPt(), self->m_renderer->ContentHeightPt());
                    self->m_viewport->SetDiscretePageMode(self->m_renderer->IsDiscreteMode(),
                        [self](int d) { self->HandleDiscretePageStep(d); });

                    uint32_t page = 0;
                    float z = ses->layout.continuousScroll
                        ? self->m_renderer->FitWidthZoom(effW, 0)
                        : self->m_renderer->FitPageZoom(effW, vp0.viewportHeightDip, 0);
                    if (ses->applyPendingRestoreOnOpen)
                    {
                        ses->applyPendingRestoreOnOpen = false;
                        page = std::min(ses->pendingRestorePage, ses->metadata.pageCount > 0 ? ses->metadata.pageCount - 1 : 0u);
                        if (ses->pendingRestoreZoom > 0.05f)
                        {
                            z = ses->pendingRestoreZoom;
                            ses->zoomFitMode = ::brink::ZoomFitMode::Manual;
                        }
                    }
                    if (self->m_renderer->IsDiscreteMode())
                    {
                        self->m_renderer->SetDiscreteActivePage(page);
                        self->m_viewport->SetContentSize(self->m_renderer->ContentWidthPt(), self->m_renderer->ContentHeightPt());
                    }
                    const float y = ses->layout.continuousScroll
                        ? self->m_renderer->PageTopYDip(page, z)
                        : self->m_renderer->PageCenterYDip(page, z, vp0.viewportHeightDip);
                    self->m_viewport->SetZoomCentered(z, y, false);
                    ses->hasSavedViewport = true;
                    if (self->m_inkInput)
                        self->m_inkInput->SetAutoMarkupOnFirstPen(!ses->hasStylusAutoEnteredMarkup && self->m_barMode == BarMode::Reading);
                    self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
                    self->RequestRender();
                    self->UpdateStatusText();
                    self->RefreshToolbarUi();
                    self->RefreshSidebarForActiveSession();
                    self->RequestVisiblePageFormFields();
                    self->RequestVisiblePageText(page);
                }
            });
        },
        [dispatch](::brink::LowResResult&& res) {
            auto r = std::make_shared<::brink::LowResResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->sessionId != self->m_activeSessionId || ses->docId != r->docId || !self->m_graphics || !self->m_renderer) return;
                self->m_renderer->OnLowResReady(*self->m_graphics, std::move(*r));
                self->RequestRender();
            });
        },
        [dispatch](::brink::TileResult&& res) {
            auto r = std::make_shared<::brink::TileResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->sessionId != self->m_activeSessionId || ses->docId != r->docId || !self->m_graphics || !self->m_renderer) return;
                self->m_renderer->OnTileReady(*self->m_graphics, std::move(*r));
                self->RequestRender();
            });
        },
        [dispatch](uint64_t docId, ::brink::SaveResult&& sr, ::brink::AnnotationSavePayload&& pl) {
            auto r = std::make_shared<::brink::SaveResult>(std::move(sr));
            auto p = std::make_shared<::brink::AnnotationSavePayload>(std::move(pl));
            dispatch([docId, r, p](MainWindow* self, auto& ses) {
                if (ses->docId != docId) return;
                ses->saveInProgress = false;
                if (r->success && !r->savedAsCopy)
                {
                    ses->annotations->MarkSaved(*p);
                    ses->hasStructuralOrFormEdits = false;
                    if (!r->savedPath.empty()) { ses->filePath = r->savedPath; ses->displayTitle = ExtractFileName(ses->filePath); }
                }
                self->UpdateTabHeader(ses);
                self->UpdateStatusText();
                if (r->success && ses->closeAfterSave) { ses->closeAfterSave = false; self->FinalizeCloseSession(ses->sessionId); }
                if (self->m_closeWindowAfterSave)
                {
                    bool anyPending = false;
                    for (const auto& other : self->m_sessions)
                        if (other && (other->saveInProgress || self->IsSessionDirty(other))) { anyPending = true; break; }
                    if (!anyPending)
                    {
                        self->m_closeWindowAfterSave = false;
                        self->m_allowCloseWithoutPrompt = true;
                        self->Close();
                    }
                    else if (!r->success)
                    {
                        self->m_closeWindowAfterSave = false;
                    }
                }
            });
        });

    s->worker->SetAuxiliaryCallbacks(
        [dispatch](::brink::TextExtractResult&& res) {
            auto r = std::make_shared<::brink::TextExtractResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->docId != r->docId) return;
                ses->textPending.erase(r->pageIndex);
                ses->textPages[r->pageIndex] = std::move(r->text);
                if (ses->sessionId == self->m_activeSessionId && self->m_pendingSelectAllPage == r->pageIndex)
                {
                    self->m_pendingSelectAllPage = UINT32_MAX;
                    const auto& chars = ses->textPages[r->pageIndex].chars;
                    if (!chars.empty()) self->UpdateTextSelectionRange(r->pageIndex, 0, static_cast<uint32_t>(chars.size() - 1));
                }
                if (ses->sessionId == self->m_activeSessionId && self->m_barMode == BarMode::ReadAloud &&
                    self->m_readAloudPage == r->pageIndex && self->m_readAloudSentences.empty())
                {
                    self->BuildReadAloudSentencesForPage(r->pageIndex);
                    if (self->m_readAloudPlaying) self->SpeakCurrentReadAloudSentence();
                }
            });
        },
        [dispatch](::brink::OutlineResult&& res) {
            auto r = std::make_shared<::brink::OutlineResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->docId != r->docId) return;
                ses->outlineLoaded = true; ses->outline = std::move(r->items);
                if (ses->sessionId == self->m_activeSessionId && self->m_sidebarOpen && self->m_sidebarTab == ::brink::SidebarTab::Outline)
                    self->PopulateOutlineList();
            });
        },
        [dispatch](::brink::ThumbnailResult&& res) {
            auto r = std::make_shared<::brink::ThumbnailResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) -> winrt::fire_and_forget {
                if (ses->sessionId != self->m_activeSessionId || ses->docId != r->docId) co_return;
                const uint32_t pi = r->pageIndex;
                ses->thumbPending.erase(pi); ses->thumbLoaded.insert(pi);
                auto weakSelf = self->get_weak();
                auto src = co_await PixelsToBitmapSourceAsync(std::move(r->pixels));
                auto strong = weakSelf.get();
                if (!strong || strong->m_isClosed || !src) co_return;
                strong->m_thumbSources[pi] = src;
                if (auto it = strong->m_thumbnailImages.find(pi); it != strong->m_thumbnailImages.end() && it->second) it->second.Source(src);
                if (auto it = strong->m_organizerImages.find(pi); it != strong->m_organizerImages.end() && it->second) it->second.Source(src);
            });
        },
        [dispatch](::brink::SearchProgressResult&& res) {
            auto r = std::make_shared<::brink::SearchProgressResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->docId != r->docId || ses->activeSearchId != r->searchId) return;
                for (auto& m : r->newMatches) ses->searchMatches.push_back(std::move(m));
                ses->searchScannedPages = r->scannedPages;
                ses->searchFinished = r->finished;
                ses->searchInProgress = !r->finished;
                if (ses->sessionId == self->m_activeSessionId)
                {
                    if (ses->activeSearchIndex < 0 && !ses->searchMatches.empty()) ses->activeSearchIndex = 0;
                    self->m_renderer->SetSearchHighlights(ses->searchMatches, ses->activeSearchIndex);
                    self->RequestRender();
                    self->RefreshSearchResultsUi();
                }
            });
        });

    s->worker->SetMilestone4Callbacks(
        [dispatch](::brink::PageOpResult&& res) {
            auto r = std::make_shared<::brink::PageOpResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->docId != r->docId) return;
                if (!r->success)
                {
                    if (self->m_organizerOpen) { self->m_organizerOpPending = false; self->UpdateOrganizerActionButtons(); }
                    return;
                }
                if (r->kind == ::brink::PageOpKind::Extract) return;

                const uint32_t oldCount = ses->metadata.pageCount;
                ses->metadata.pageCount = r->newPageCount;
                ses->metadata.pageSizes = r->newPageSizes;
                ses->hasStructuralOrFormEdits = r->structureDirty;

                // Synchronize live annotations with page op
                if (r->kind == ::brink::PageOpKind::Reorder) ses->annotations->RemapPages(r->pageIndices);
                else if (r->kind == ::brink::PageOpKind::Rotate)
                {
                    for (uint32_t p : r->pageIndices)
                        if (p < r->oldPageSizes.size())
                            ses->annotations->RotatePageAnnotations(p, r->rotateDeltaCW, r->oldPageSizes[p].widthPt, r->oldPageSizes[p].heightPt);
                }
                else if (r->kind == ::brink::PageOpKind::Delete)
                {
                    std::unordered_set<uint32_t> del(r->pageIndices.begin(), r->pageIndices.end());
                    std::vector<uint32_t> n2o;
                    for (uint32_t i = 0; i < oldCount; ++i) if (!del.contains(i)) n2o.push_back(i);
                    ses->annotations->RemapPages(n2o);
                }
                else if (r->kind == ::brink::PageOpKind::Merge || r->kind == ::brink::PageOpKind::InsertBlank)
                {
                    std::vector<uint32_t> n2o;
                    for (uint32_t i = 0; i < r->insertAtIndex && i < oldCount; ++i) n2o.push_back(i);
                    for (uint32_t k = 0; k < r->insertedCount; ++k) n2o.push_back(::brink::kInvalidPageIndex);
                    for (uint32_t i = r->insertAtIndex; i < oldCount; ++i) n2o.push_back(i);
                    ses->annotations->RemapPages(n2o);
                }
                else if (r->kind == ::brink::PageOpKind::Duplicate)
                {
                    std::unordered_set<uint32_t> dup(r->pageIndices.begin(), r->pageIndices.end());
                    std::vector<uint32_t> n2o;
                    for (uint32_t i = 0; i < oldCount; ++i)
                    {
                        n2o.push_back(i);
                        if (dup.contains(i)) n2o.push_back(::brink::kInvalidPageIndex);
                    }
                    ses->annotations->RemapPages(n2o);
                }

                ses->textPages.clear(); ses->textPending.clear();
                ses->formFieldsByPage.clear(); ses->formFieldsPending.clear();
                self->UpdateTabHeader(ses);
                if (ses->sessionId == self->m_activeSessionId)
                {
                    self->m_renderer->InvalidateAllPagesAndSetSizes(ses->metadata.pageSizes);
                    self->m_viewport->SetContentSize(self->m_renderer->ContentWidthPt(), self->m_renderer->ContentHeightPt());
                    self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
                    self->RequestRender();
                    self->UpdateStatusText();
                    if (self->m_organizerOpen) self->ApplyIncrementalOrganizerOp(*r);
                    else if (self->m_sidebarOpen && self->m_sidebarTab == ::brink::SidebarTab::Thumbnails)
                    {
                        ses->thumbPending.clear(); ses->thumbLoaded.clear(); self->m_thumbSources.clear();
                        self->PopulateThumbnailsList();
                    }
                }
            });
        },
        [dispatch](::brink::PageWidgetsResult&& res) {
            auto r = std::make_shared<::brink::PageWidgetsResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->docId != r->docId) return;
                ses->formFieldsPending.erase(r->pageIndex);
                ses->formFieldsByPage[r->pageIndex] = r->fields;
                if (ses->sessionId == self->m_activeSessionId)
                {
                    self->m_renderer->SetPageFormOverlays(r->pageIndex, r->fields);
                    self->RequestRender();
                }
            });
        },
        [dispatch](::brink::FormUpdateResult&& res) {
            auto r = std::make_shared<::brink::FormUpdateResult>(std::move(res));
            dispatch([r](MainWindow* self, auto& ses) {
                if (ses->docId != r->docId || !r->success) return;
                ses->hasStructuralOrFormEdits = r->formsDirty;
                ses->formFieldsByPage[r->pageIndex] = r->refreshedPageFields;
                self->UpdateTabHeader(ses);
                if (ses->sessionId == self->m_activeSessionId)
                {
                    self->m_renderer->SetPageFormOverlays(r->pageIndex, r->refreshedPageFields);
                    for (uint32_t p : r->affectedPages) self->m_renderer->InvalidatePage(p);
                    self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
                    self->RequestRender();
                }
            });
        });
}

void MainWindow::SwitchToSession(uint64_t sessionId)
{
    if (sessionId == m_activeSessionId) return;
    CloseAllInlineOverlays(true);
    ClearShapeSelection();
    ClearStrokeSelection();
    SetSplitFocused(false);
    if (m_organizerOpen) ClosePageOrganizer();
    if (m_barMode == BarMode::ReadAloud) SetBarMode(BarMode::Reading);

    if (auto prev = ActiveSession())
    {
        SaveActiveSessionReadingState();
        if (prev->worker) prev->worker->RequestTrimCache(kBackgroundDisplayListBudget);
    }

    m_activeSessionId = sessionId;
    m_thumbSources.clear(); m_thumbnailImages.clear(); m_organizerImages.clear();

    auto s = ActiveSession();
    if (!s) return;
    if (m_inkInput)
    {
        m_inkInput->SetActiveStore(s->annotations.get());
        m_inkInput->SetAutoMarkupOnFirstPen(s->isOpen && !s->hasStylusAutoEnteredMarkup && m_barMode == BarMode::Reading);
    }

    if (s->isOpen)
    {
        EmptyStatePanel().Visibility(xaml::Visibility::Collapsed);
        DocumentCanvas().Visibility(xaml::Visibility::Visible);
        if (s->worker) s->worker->RequestTrimCache(kActiveDisplayListBudget);
        s->layout.fullScreen = m_fullScreen;
        m_renderer->SetActiveSession(s->worker.get(), s->annotations.get(), s->docId, s->metadata, s->layout);
        m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());
        m_viewport->SetDiscretePageMode(m_renderer->IsDiscreteMode(), [this](int d) { HandleDiscretePageStep(d); });
        if (s->hasSavedViewport) m_viewport->SetZoomAndScroll(s->zoom, s->scrollX, s->scrollY, false);
        m_renderer->SetSearchHighlights(s->searchMatches, s->activeSearchIndex);
        if (s->selection.valid) m_renderer->SetTextSelection(s->selection);
        for (const auto& [p, f] : s->formFieldsByPage) m_renderer->SetPageFormOverlays(p, f);
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
        RequestRender();
    }
    else
    {
        // Collapse SwapChainPanel on New Tab so switching between New Tabs never flashes or VSync-stalls!
        DocumentCanvas().Visibility(xaml::Visibility::Collapsed);
        EmptyStatePanel().Visibility(xaml::Visibility::Visible);
        if (m_renderer) m_renderer->ClearDocument();
        PopulateRecentFilesUi();
    }

    UpdateTabHeader(s);
    SyncTabThemeAndColors();
    UpdateStatusText();
    RefreshToolbarUi();
    if (m_sidebarOpen) RefreshSidebarForActiveSession();
    if (m_verticalTabs) RefreshVerticalTabsList();
}

void MainWindow::OpenFileInSession(const std::shared_ptr<::brink::DocumentSession>& s, std::wstring const& path)
{
    if (!s || path.empty()) return;
    CloseAllInlineOverlays(true);
    ClearShapeSelection();
    ClearStrokeSelection();
    EnsureSessionWorker(s);
    s->ResetDocumentCaches();
    s->filePath = path;
    s->displayTitle = ExtractFileName(path);
    s->isOpening = true;

    ::brink::FileReadingState saved{};
    if (::brink::AppStateStore::TryGetFileState(m_appState, path, saved))
    {
        s->layout.pageMode = saved.pageMode;
        s->layout.continuousScroll = saved.continuousScroll;
        s->layout.twoPageCoverOffset = saved.twoPageCoverOffset;
        s->layout.multiPageCount = saved.multiPageCount;
        s->pendingRestorePage = saved.lastPage;
        s->pendingRestoreZoom = saved.zoom;
        s->applyPendingRestoreOnOpen = true;
    }

    s->docId = s->worker->RequestOpen(path);
    UpdateTabHeader(s);
}

void MainWindow::RequestCloseSession(uint64_t sid)
{
    auto s = FindSession(sid);
    if (!s) return;
    if (IsSessionDirty(s)) { ConfirmCloseDirtySessionAsync(sid); return; }
    FinalizeCloseSession(sid);
}

void MainWindow::FinalizeCloseSession(uint64_t sid)
{
    auto s = FindSession(sid);
    if (!s) return;
    if (s->isOpen && !s->filePath.empty())
    {
        m_closedTabPaths.push_back(s->filePath);
        if (m_closedTabPaths.size() > 16) m_closedTabPaths.pop_front();
    }

    // Last remaining tab: cleanly close MuPDF document and reset to New Tab (zero leaked RAM!)
    if (m_sessions.size() <= 1)
    {
        CloseAllInlineOverlays(false);
        if (m_organizerOpen) ClosePageOrganizer();
        if (m_barMode != BarMode::Reading) SetBarMode(BarMode::Reading);
        if (s->worker) s->worker->RequestClose();
        s->ResetDocumentCaches();
        s->filePath.clear(); s->displayTitle = T(Str::NewTab);
        m_thumbSources.clear(); m_thumbnailImages.clear(); m_organizerImages.clear();
        if (m_renderer) m_renderer->ClearDocument();
        DocumentCanvas().Visibility(xaml::Visibility::Collapsed);
        EmptyStatePanel().Visibility(xaml::Visibility::Visible);
        UpdateTabHeader(s); UpdateStatusText(); RefreshToolbarUi(); PopulateRecentFilesUi();
        if (m_sidebarOpen) RefreshSidebarForActiveSession();
        return;
    }

    size_t idx = 0;
    for (size_t i = 0; i < m_sessions.size(); ++i) if (m_sessions[i]->sessionId == sid) { idx = i; break; }
    const bool wasActive = (sid == m_activeSessionId);
    const size_t nextIdx = (idx + 1 < m_sessions.size()) ? (idx + 1) : (idx - 1);
    const uint64_t nextSid = m_sessions[nextIdx]->sessionId;

    if (wasActive) SwitchToSession(nextSid);
    if (s->worker) { s->worker->Shutdown(); s->worker.reset(); }
    m_syncingControls = true;
    uint32_t tabIdx = 0;
    if (DocumentTabs().TabItems().IndexOf(s->tabItem, tabIdx)) DocumentTabs().TabItems().RemoveAt(tabIdx);
    m_syncingControls = false;
    std::erase_if(m_sessions, [sid](const auto& x) { return x->sessionId == sid; });
    if (auto act = ActiveSession())
    {
        m_syncingControls = true; DocumentTabs().SelectedItem(act->tabItem); m_syncingControls = false;
    }
    if (m_verticalTabs) RefreshVerticalTabsList();
}

winrt::Windows::Foundation::IAsyncAction MainWindow::ConfirmCloseDirtySessionAsync(uint64_t sid)
{
    auto s = FindSession(sid);
    if (!s) co_return;
    ctrl::ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    ApplyThemeToElement(dlg);
    dlg.Title(winrt::box_value(T(Str::SaveChangesTitle)));
    dlg.Content(winrt::box_value(std::wstring(T(Str::SaveChangesSinglePrefix)) + s->displayTitle + T(Str::SaveChangesSingleSuffix)));
    dlg.PrimaryButtonText(T(Str::Save));
    dlg.SecondaryButtonText(T(Str::DontSave));
    dlg.CloseButtonText(T(Str::Cancel));
    dlg.DefaultButton(ctrl::ContentDialogButton::Primary);
    const auto res = co_await dlg.ShowAsync();
    if (res == ctrl::ContentDialogResult::Primary) { s->closeAfterSave = true; SwitchToSession(sid); TriggerSaveActiveSession(false); }
    else if (res == ctrl::ContentDialogResult::Secondary) FinalizeCloseSession(sid);
}

winrt::Windows::Foundation::IAsyncAction MainWindow::ConfirmCloseWindowAsync()
{
    m_closePromptOpen = true;
    std::vector<std::shared_ptr<::brink::DocumentSession>> dirty;
    for (const auto& s : m_sessions)
        if (IsSessionDirty(s)) dirty.push_back(s);

    if (dirty.empty())
    {
        m_closePromptOpen = false;
        m_allowCloseWithoutPrompt = true;
        Close();
        co_return;
    }

    ctrl::ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    ApplyThemeToElement(dlg);
    dlg.Title(winrt::box_value(T(Str::SaveChangesTitle)));
    if (dirty.size() == 1)
    {
        dlg.Content(winrt::box_value(std::wstring(T(Str::SaveChangesSinglePrefix)) + dirty[0]->displayTitle + T(Str::SaveChangesSingleSuffix)));
        dlg.PrimaryButtonText(T(Str::Save));
    }
    else
    {
        dlg.Content(winrt::box_value(std::wstring(T(Str::SaveChangesMultiPrefix)) + std::to_wstring(dirty.size()) + T(Str::SaveChangesMultiSuffix)));
        dlg.PrimaryButtonText(T(Str::SaveAll));
    }
    dlg.SecondaryButtonText(T(Str::DontSave));
    dlg.CloseButtonText(T(Str::Cancel));
    dlg.DefaultButton(ctrl::ContentDialogButton::Primary);

    const auto res = co_await dlg.ShowAsync();
    m_closePromptOpen = false;

    if (res == ctrl::ContentDialogResult::Secondary)
    {
        m_allowCloseWithoutPrompt = true;
        Close();
    }
    else if (res == ctrl::ContentDialogResult::Primary)
    {
        bool anySigned = false;
        for (const auto& s : dirty)
        {
            if (s->hasDigitalSignatures)
            {
                anySigned = true;
                SwitchToSession(s->sessionId);
                TriggerSaveActiveSession(false);
                break;
            }
        }
        if (!anySigned)
        {
            m_closeWindowAfterSave = true;
            for (const auto& s : dirty)
            {
                if (!s->isOpen || !s->worker || s->saveInProgress) continue;
                s->saveInProgress = true;
                ::brink::SaveRequest req{ s->filePath, false, s->annotations->BuildSavePayload() };
                s->worker->RequestSave(s->docId, std::move(req));
            }
        }
    }
}

void MainWindow::ReopenClosedTab()
{
    if (m_closedTabPaths.empty()) return;
    std::wstring path = m_closedTabPaths.back();
    m_closedTabPaths.pop_back();
    OpenFileInNewTab(path);
}

void MainWindow::TearOutSessionToNewWindow(uint64_t sid)
{
    if (m_sessions.size() <= 1) return;
    auto s = FindSession(sid);
    if (!s) return;
    if (sid == m_activeSessionId)
    {
        for (const auto& other : m_sessions) if (other->sessionId != sid) { SwitchToSession(other->sessionId); break; }
    }
    m_syncingControls = true;
    uint32_t ti = 0;
    if (DocumentTabs().TabItems().IndexOf(s->tabItem, ti)) DocumentTabs().TabItems().RemoveAt(ti);
    m_syncingControls = false;
    std::erase_if(m_sessions, [sid](const auto& x) { return x->sessionId == sid; });

    auto newWin = winrt::make<MainWindow>();
    App::RegisterWindow(newWin);
    newWin.Activate();
    winrt::get_self<MainWindow>(newWin)->AdoptSession(s);
    if (m_verticalTabs) RefreshVerticalTabsList();
}

void MainWindow::OnTabSelectionChanged(winrt::Windows::Foundation::IInspectable const&, ctrl::SelectionChangedEventArgs const&)
{
    if (m_syncingControls) return;
    if (auto tab = DocumentTabs().SelectedItem().try_as<ctrl::TabViewItem>())
        if (auto s = FindSessionByTab(tab)) SwitchToSession(s->sessionId);
}

void MainWindow::OnAddTabClicked(ctrl::TabView const&, winrt::Windows::Foundation::IInspectable const&) { CreateSession(true); }

void MainWindow::OnTabCloseRequested(ctrl::TabView const&, ctrl::TabViewTabCloseRequestedEventArgs const& args)
{
    if (auto s = FindSessionByTab(args.Tab())) RequestCloseSession(s->sessionId);
}

void MainWindow::OnTabDroppedOutside(ctrl::TabView const&, ctrl::TabViewTabDroppedOutsideEventArgs const& args)
{
    if (auto s = FindSessionByTab(args.Tab())) TearOutSessionToNewWindow(s->sessionId);
}

void MainWindow::PopulateRecentFilesUi(bool force)
{
    std::wstring sig;
    for (const auto& p : m_appState.recentFiles)
    {
        sig += p; sig += L"|";
        ::brink::RecentFileMeta m{};
        if (::brink::AppStateStore::TryGetRecentMeta(m_appState, p, m)) sig += std::to_wstring(m.pageCount) + L":" + std::to_wstring(m.lastOpenedUnixSec) + L";";
    }
    if (!force && sig == m_lastRecentSignature) return;
    m_lastRecentSignature = std::move(sig);

    RecentFilesGrid().Children().Clear();
    if (m_appState.recentFiles.empty()) { RecentFilesSection().Visibility(xaml::Visibility::Collapsed); return; }
    RecentFilesSection().Visibility(xaml::Visibility::Visible);

    const size_t limit = std::min<size_t>(m_appState.recentFiles.size(), 9);
    for (size_t i = 0; i < limit; ++i)
    {
        const std::wstring path = m_appState.recentFiles[i];
        ::brink::RecentFileMeta meta{};
        ::brink::AppStateStore::TryGetRecentMeta(m_appState, path, meta);

        ctrl::Button card;
        card.Width(244); card.Height(72); card.Margin({ 0, 0, 12, 12 });
        card.Padding({ 12, 8, 12, 8 });
        card.HorizontalContentAlignment(xaml::HorizontalAlignment::Stretch);
        card.VerticalContentAlignment(xaml::VerticalAlignment::Center);
        card.CornerRadius({ 6, 6, 6, 6 });

        ctrl::Grid g; g.ColumnSpacing(10);
        SetCols(g, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star } });

        ctrl::Border badge; badge.Width(32); badge.Height(38); badge.CornerRadius({ 4, 4, 4, 4 });
        badge.Background(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(30, 209, 52, 56)));
        auto ic = MakeIcon(L"\xEA90", 16);
        ic.Foreground(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 209, 52, 56)));
        badge.Child(ic);

        ctrl::StackPanel txt; txt.Spacing(2); txt.VerticalAlignment(xaml::VerticalAlignment::Center);
        ctrl::TextBlock name; name.Text(ExtractFileName(path)); name.FontSize(12); name.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        name.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        std::wstring sub;
        if (meta.pageCount > 0) sub += std::to_wstring(meta.pageCount) + (meta.pageCount == 1 ? T(Str::PageSingularSuffix) : T(Str::PagesPluralSuffix));
        if (meta.fileSizeBytes > 0) { if (!sub.empty()) sub += L" \u2022 "; sub += FormatFileSize(meta.fileSizeBytes); }
        if (auto rel = FormatRelativeTime(meta.lastOpenedUnixSec); !rel.empty()) { if (!sub.empty()) sub += L" \u2022 "; sub += rel; }
        ctrl::TextBlock metaTb; metaTb.Text(sub.empty() ? T(Str::PdfDocument) : sub); metaTb.FontSize(11); metaTb.Opacity(0.62);
        metaTb.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        txt.Children().Append(name); txt.Children().Append(metaTb);

        ctrl::Grid::SetColumn(badge, 0); ctrl::Grid::SetColumn(txt, 1);
        g.Children().Append(badge); g.Children().Append(txt);
        card.Content(g);
        card.Click([this, path](auto const&, auto const&) { OpenFile(path); });
        RecentFilesGrid().Children().Append(card);
    }
}

void MainWindow::RefreshVerticalTabsList()
{
    if (!m_sidebarLoaded || !m_verticalTabsList) return;
    m_verticalTabsList.Children().Clear();
    const bool dark = IsDarkEffectiveTheme();
    const bool coloredMode = (m_barMode != BarMode::Reading);
    const auto modeBg = (m_barMode == BarMode::Markup)
        ? winrt::Windows::UI::ColorHelper::FromArgb(255, 0x5B, 0x35, 0x66)
        : winrt::Windows::UI::ColorHelper::FromArgb(255, 0x26, 0x59, 0x5E);

    for (const auto& s : m_sessions)
    {
        const bool active = (s->sessionId == m_activeSessionId);
        ctrl::Button card;
        card.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
        card.HorizontalContentAlignment(xaml::HorizontalAlignment::Stretch);
        card.Padding({ 10, 7, 6, 7 }); card.CornerRadius({ 6, 6, 6, 6 });
        card.BorderThickness({ 0, 0, 0, 0 });
        if (active && coloredMode) card.Background(media::SolidColorBrush(modeBg));
        else if (active) card.Background(media::SolidColorBrush(dark ? winrt::Windows::UI::ColorHelper::FromArgb(36, 255, 255, 255) : winrt::Windows::UI::ColorHelper::FromArgb(26, 0, 95, 184)));
        else card.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));

        ctrl::Grid g; g.ColumnSpacing(8);
        SetCols(g, { { 0, xaml::GridUnitType::Auto }, { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });

        auto ic = MakeIcon(s->isOpen ? L"\xEA90" : L"\xE7C3", 14);
        ctrl::StackPanel info; info.Spacing(1);
        ctrl::TextBlock t; t.Text(s->displayTitle); t.FontSize(12);
        if (active) t.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        t.TextTrimming(xaml::TextTrimming::CharacterEllipsis);
        ctrl::TextBlock sub;
        sub.Text(s->isOpen ? (std::to_wstring(s->metadata.pageCount) + (s->metadata.pageCount == 1 ? T(Str::PageSingularSuffix) : T(Str::PagesPluralSuffix))) : T(Str::EmptyTab));
        sub.FontSize(10.5); sub.Opacity(active && coloredMode ? 0.85 : 0.6);
        if (active && coloredMode) { auto wb = media::SolidColorBrush(winrt::Microsoft::UI::Colors::White()); ic.Foreground(wb); t.Foreground(wb); sub.Foreground(wb); }
        info.Children().Append(t); info.Children().Append(sub);

        auto closeBtn = MakeIconBtn(L"\xE711", T(Str::CloseTab), [this, sid = s->sessionId]() { RequestCloseSession(sid); }, 24, 24);
        if (active && coloredMode) closeBtn.Foreground(media::SolidColorBrush(winrt::Microsoft::UI::Colors::White()));

        ctrl::Grid::SetColumn(ic, 0); ctrl::Grid::SetColumn(info, 1); ctrl::Grid::SetColumn(closeBtn, 2);
        g.Children().Append(ic); g.Children().Append(info); g.Children().Append(closeBtn);
        card.Content(g);
        card.Click([this, sid = s->sessionId](auto const&, auto const&) { SwitchToSession(sid); });
        m_verticalTabsList.Children().Append(card);
    }
}

} // namespace winrt::brink::implementation
