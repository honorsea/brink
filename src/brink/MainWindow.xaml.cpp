#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "MuPdfEngine.h"

#include <winrt/Microsoft.UI.Text.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>

using namespace winrt;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace winrt::Microsoft::UI::Xaml::Input;
using namespace winrt::Microsoft::UI::Xaml::Media;
using namespace winrt::Windows::System;

namespace
{

constexpr std::array<::brink::InkColor, 6> kPenColors = {{
    { 0.10f, 0.10f, 0.12f, 1.0f }, // Ink Black
    { 0.11f, 0.36f, 1.00f, 1.0f }, // Cobalt Blue
    { 0.86f, 0.15f, 0.15f, 1.0f }, // Crimson Red
    { 0.09f, 0.64f, 0.29f, 1.0f }, // Forest Green
    { 0.49f, 0.23f, 0.93f, 1.0f }, // Violet
    { 0.92f, 0.35f, 0.05f, 1.0f }  // Burnt Orange
}};

constexpr std::array<::brink::InkColor, 6> kHighlighterColors = {{
    { 1.00f, 0.91f, 0.22f, 0.48f }, // Classic Yellow
    { 0.29f, 0.87f, 0.50f, 0.44f }, // Mint Green
    { 0.22f, 0.74f, 0.97f, 0.44f }, // Sky Blue
    { 0.96f, 0.45f, 0.71f, 0.44f }, // Rose Pink
    { 0.98f, 0.57f, 0.24f, 0.44f }, // Warm Peach
    { 0.75f, 0.52f, 0.99f, 0.44f }  // Soft Lavender
}};

constexpr std::array<float, 4> kPenWidthsPt = { 1.0f, 2.0f, 3.5f, 6.0f };
constexpr std::array<float, 4> kHighlighterWidthsPt = { 10.0f, 16.0f, 24.0f, 32.0f };
constexpr std::array<float, 4> kEraserRadiiPt = { 5.0f, 10.0f, 18.0f, 28.0f };

winrt::Windows::UI::Color ToWinUiColor(const ::brink::InkColor& c, bool forceOpaque = true) noexcept
{
    const auto toByte = [](float v) -> uint8_t
    {
        return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0L, 255L));
    };
    return winrt::Windows::UI::ColorHelper::FromArgb(
        forceOpaque ? 255 : toByte(c.a),
        toByte(c.r),
        toByte(c.g),
        toByte(c.b));
}

std::wstring FileNameFromPath(const std::wstring& path)
{
    const auto slash = path.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? path.substr(slash + 1) : path;
}

std::wstring Utf8ToWide(const std::string& utf8)
{
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}

std::string WideToUtf8(const std::wstring& wide)
{
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), s.data(), n, nullptr, nullptr);
    return s;
}

void AppendUtf8Codepoint(std::string& out, uint32_t cp)
{
    if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FF)
    {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp <= 0xFFFF)
    {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp <= 0x10FFFF)
    {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool IsWordBreakChar(uint32_t cp) noexcept
{
    return cp <= 32 || cp == '.' || cp == ',' || cp == ';' || cp == ':' ||
           cp == '(' || cp == ')' || cp == '[' || cp == ']' || cp == '{' ||
           cp == '}' || cp == '"' || cp == '\'' || cp == '/' || cp == '\\' ||
           cp == '-' || cp == '!' || cp == '?';
}

uint32_t NearestCharIndex(const ::brink::PageTextData& text, float xPt, float yPt) noexcept
{
    if (text.chars.empty()) return 0;
    uint32_t best = 0;
    float bestScore = 1e18f;
    for (uint32_t i = 0; i < text.chars.size(); ++i)
    {
        const auto& b = text.chars[i].bbox;
        const float cx = (b.x0 + b.x1) * 0.5f;
        const float cy = (b.y0 + b.y1) * 0.5f;
        const float dx = xPt - cx;
        const float dy = yPt - cy;
        // Weight vertical distance strongly so dragging selects the intended line first.
        const float score = dx * dx + (dy * 3.0f) * (dy * 3.0f);
        if (score < bestScore)
        {
            bestScore = score;
            best = i;
        }
    }
    return best;
}

::brink::TextSelectionSpan BuildSpanFromRange(
    const ::brink::PageTextData& text,
    uint32_t aIdx,
    uint32_t bIdx)
{
    ::brink::TextSelectionSpan span{};
    if (text.chars.empty()) return span;

    const uint32_t start = std::min(aIdx, bIdx);
    const uint32_t end = std::min(std::max(aIdx, bIdx), static_cast<uint32_t>(text.chars.size() - 1));

    span.valid = true;
    span.pageIndex = text.pageIndex;
    span.startChar = start;
    span.endChar = end;

    uint32_t curLine = UINT32_MAX;
    ::brink::PdfRect curLineRect{};
    bool hasLineRect = false;

    for (uint32_t i = start; i <= end; ++i)
    {
        const auto& ch = text.chars[i];
        if (ch.lineIndex != curLine)
        {
            if (hasLineRect && !curLineRect.Empty())
            {
                span.quads.push_back(::brink::TextQuad::FromRect(curLineRect));
            }
            if (!span.text.empty() && span.text.back() != '\n')
            {
                span.text.push_back(' ');
            }
            curLine = ch.lineIndex;
            curLineRect = ch.bbox;
            hasLineRect = !ch.bbox.Empty();
        }
        else if (!ch.bbox.Empty())
        {
            if (!hasLineRect)
            {
                curLineRect = ch.bbox;
                hasLineRect = true;
            }
            else
            {
                curLineRect.x0 = std::min(curLineRect.x0, ch.bbox.x0);
                curLineRect.y0 = std::min(curLineRect.y0, ch.bbox.y0);
                curLineRect.x1 = std::max(curLineRect.x1, ch.bbox.x1);
                curLineRect.y1 = std::max(curLineRect.y1, ch.bbox.y1);
            }
        }
        AppendUtf8Codepoint(span.text, ch.codepoint);
    }

    if (hasLineRect && !curLineRect.Empty())
    {
        span.quads.push_back(::brink::TextQuad::FromRect(curLineRect));
    }

    return span;
}

std::wstring MarkupKindLabel(::brink::MarkupKind kind)
{
    switch (kind)
    {
    case ::brink::MarkupKind::InkPen: return L"Ink";
    case ::brink::MarkupKind::InkHighlighter: return L"Brush HL";
    case ::brink::MarkupKind::SmartHighlight: return L"Highlight";
    case ::brink::MarkupKind::FreeText: return L"Text Box";
    case ::brink::MarkupKind::StickyNote: return L"Note";
    default: return L"Markup";
    }
}

} // namespace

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

    ConfigureTitleBar();
    ApplyWindowGeometryFromState();

    m_graphics = std::make_unique<::brink::GraphicsDevice>();
    m_renderer = std::make_unique<::brink::TileRenderer>(nullptr);
    m_viewport = std::make_unique<::brink::ViewportController>();
    m_inkInput = std::make_unique<::brink::InkInputController>();

    // Start with one clean tab ready to accept a PDF drop or Ctrl+O.
    CreateSession(L"New Tab");
    PopulateRecentFilesUi();
    RefreshToolbarUi();

    VisibilityChanged([this](IInspectable const&, WindowVisibilityChangedEventArgs const& args)
    {
        if (!m_renderer || !m_renderer->HasDocument()) return;
        if (!args.Visible())
        {
            m_renderer->ReleaseGpuResources();
            if (m_graphics) m_graphics->Trim();
        }
        else if (m_canvasReady)
        {
            m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
            UpdateStatusText();
            RequestRender();
        }
    });

    Closed([this](IInspectable const&, WindowEventArgs const&)
    {
        SaveCurrentSessionViewport();
        CaptureWindowGeometryToState();
        PersistState();

        if (m_inkInput) m_inkInput->Shutdown();
        for (auto& s : m_sessions)
        {
            if (s && s->worker) s->worker->Shutdown();
        }
        m_sessions.clear();
        if (m_renderer) m_renderer->ReleaseGpuResources();
        if (m_graphics) m_graphics->Shutdown();
    });
}

MainWindow::~MainWindow()
{
    if (m_inkInput) m_inkInput->Shutdown();
    for (auto& s : m_sessions)
    {
        if (s && s->worker) s->worker->Shutdown();
    }
    m_sessions.clear();
}

void MainWindow::ConfigureTitleBar()
{
    ExtendsContentIntoTitleBar(true);
    SetTitleBar(TitleBarDragRegion());
}

void MainWindow::ApplyWindowGeometryFromState()
{
    if (!m_appState.window.valid) return;
    try
    {
        auto aw = AppWindow();
        if (!aw) return;
        aw.MoveAndResize(winrt::Windows::Graphics::RectInt32{
            m_appState.window.x,
            m_appState.window.y,
            std::max(640, m_appState.window.width),
            std::max(440, m_appState.window.height)
        });
        if (m_appState.window.maximized)
        {
            if (auto presenter = aw.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>())
            {
                presenter.Maximize();
            }
        }
    }
    catch (...)
    {
    }
}

void MainWindow::CaptureWindowGeometryToState()
{
    try
    {
        auto aw = AppWindow();
        if (!aw) return;
        const auto pos = aw.Position();
        const auto size = aw.Size();
        bool isMax = false;
        if (auto presenter = aw.Presenter().try_as<winrt::Microsoft::UI::Windowing::OverlappedPresenter>())
        {
            isMax = (presenter.State() == winrt::Microsoft::UI::Windowing::OverlappedPresenterState::Maximized);
        }
        m_appState.window.valid = true;
        m_appState.window.maximized = isMax;
        if (!isMax && size.Width >= 480 && size.Height >= 320)
        {
            m_appState.window.x = pos.X;
            m_appState.window.y = pos.Y;
            m_appState.window.width = size.Width;
            m_appState.window.height = size.Height;
        }
    }
    catch (...)
    {
    }
}

void MainWindow::PersistState()
{
    m_appState.toolPresets = m_toolSettings;
    if (auto* s = ActiveSession(); s && s->isOpen && !s->filePath.empty())
    {
        ::brink::FileReadingState rs{};
        rs.lastPage = m_renderer ? m_renderer->CurrentPageIndex(m_viewport->State()) : 0;
        rs.zoom = m_viewport ? m_viewport->State().zoom : 0.0f;
        rs.layout = s->layoutMode;
        rs.twoPageCoverOffset = s->twoPageCoverOffset;
        ::brink::AppStateStore::UpdateFileState(m_appState, s->filePath, rs);
    }
    ::brink::AppStateStore::Save(m_statePath, m_appState);
}

void MainWindow::PopulateRecentFilesUi()
{
    auto panel = RecentFilesPanel();
    panel.Children().Clear();
    if (m_appState.recentFiles.empty()) return;

    TextBlock hdr;
    hdr.Text(L"Recent Files");
    hdr.FontSize(12);
    hdr.Opacity(0.6);
    hdr.HorizontalAlignment(HorizontalAlignment::Center);
    hdr.Margin(ThicknessHelper::FromLengths(0, 6, 0, 2));
    panel.Children().Append(hdr);

    const size_t limit = std::min<size_t>(5, m_appState.recentFiles.size());
    for (size_t i = 0; i < limit; ++i)
    {
        const std::wstring path = m_appState.recentFiles[i];
        HyperlinkButton btn;
        btn.Content(box_value(FileNameFromPath(path)));
        ToolTipService::SetToolTip(btn, box_value(path));
        btn.HorizontalAlignment(HorizontalAlignment::Center);
        btn.Click([weak = get_weak(), path](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->OpenFile(path);
            }
        });
        panel.Children().Append(btn);
    }
}

::brink::DocumentSession* MainWindow::CreateSession(const std::wstring& title)
{
    auto session = std::make_unique<::brink::DocumentSession>();
    session->sessionId = m_nextSessionId++;
    session->displayTitle = title;
    session->layoutMode = m_appState.defaultLayout;
    session->twoPageCoverOffset = m_appState.defaultTwoPageCoverOffset;
    session->worker = std::make_unique<::brink::DocumentWorker>(std::make_unique<::brink::MuPdfEngine>());
    session->annotations = std::make_unique<::brink::AnnotationStore>();

    // Build custom TabViewItem header with title + amber unsaved dot.
    TabViewItem item;
    StackPanel header;
    header.Orientation(Orientation::Horizontal);
    header.Spacing(6);
    header.VerticalAlignment(VerticalAlignment::Center);

    TextBlock titleBlock;
    titleBlock.Text(title);
    titleBlock.FontSize(12);
    titleBlock.MaxWidth(180);
    titleBlock.TextTrimming(TextTrimming::CharacterEllipsis);
    titleBlock.VerticalAlignment(VerticalAlignment::Center);

    winrt::Microsoft::UI::Xaml::Shapes::Ellipse dot;
    dot.Width(6);
    dot.Height(6);
    dot.Fill(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 245, 158, 11)));
    dot.Visibility(Visibility::Collapsed);
    dot.VerticalAlignment(VerticalAlignment::Center);

    header.Children().Append(titleBlock);
    header.Children().Append(dot);
    item.Header(header);
    item.Tag(box_value(session->sessionId));

    // Middle-click closes tab immediately (with dirty check).
    const uint64_t sid = session->sessionId;
    item.PointerPressed([weak = get_weak(), sid](IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (args.GetCurrentPoint(nullptr).Properties().IsMiddleButtonPressed())
        {
            if (auto self = weak.get())
            {
                self->RequestCloseSession(sid);
                args.Handled(true);
            }
        }
    });

    session->tabItem = item;
    session->tabTitleBlock = titleBlock;
    session->dirtyDot = dot;

    AttachWorkerCallbacks(*session);

    ::brink::DocumentSession* raw = session.get();
    m_sessions.push_back(std::move(session));

    m_suppressTabSelectionEvent = true;
    DocumentTabs().TabItems().Append(item);
    DocumentTabs().SelectedItem(item);
    m_suppressTabSelectionEvent = false;

    if (m_activeSessionId == 0)
    {
        m_activeSessionId = raw->sessionId;
    }
    return raw;
}

::brink::DocumentSession* MainWindow::ActiveSession() noexcept
{
    return FindSession(m_activeSessionId);
}

const ::brink::DocumentSession* MainWindow::ActiveSession() const noexcept
{
    for (const auto& s : m_sessions)
    {
        if (s && s->sessionId == m_activeSessionId) return s.get();
    }
    return nullptr;
}

::brink::DocumentSession* MainWindow::FindSession(uint64_t sessionId) noexcept
{
    for (auto& s : m_sessions)
    {
        if (s && s->sessionId == sessionId) return s.get();
    }
    return nullptr;
}

::brink::DocumentSession* MainWindow::FindSessionByTab(TabViewItem const& tab) noexcept
{
    if (!tab) return nullptr;
    for (auto& s : m_sessions)
    {
        if (s && s->tabItem == tab) return s.get();
    }
    return nullptr;
}

void MainWindow::UpdateTabHeader(::brink::DocumentSession& session)
{
    if (session.tabTitleBlock)
    {
        session.tabTitleBlock.Text(session.displayTitle);
    }
    if (session.dirtyDot && session.annotations)
    {
        session.dirtyDot.Visibility(session.annotations->IsDirty() ? Visibility::Visible : Visibility::Collapsed);
    }
}

void MainWindow::AttachWorkerCallbacks(::brink::DocumentSession& session)
{
    const uint64_t sid = session.sessionId;
    auto weakThis = get_weak();

    session.worker->SetCallbacks(
        // onOpen
        [weakThis, sid](uint64_t docId, ::brink::OpenResult&& result)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::OpenResult>(std::move(result));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, docId, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || docId != s->docId) return;

                s->isOpening = false;
                if (!shared->success)
                {
                    s->displayTitle = L"Error";
                    self->UpdateTabHeader(*s);
                    if (sid == self->m_activeSessionId)
                    {
                        self->StatusText().Text(winrt::to_hstring(shared->error));
                    }
                    return;
                }

                s->isOpen = true;
                s->metadata = shared->metadata;
                s->filePath = shared->metadata.filePath;
                s->displayTitle = FileNameFromPath(s->filePath);
                s->hasDigitalSignatures = shared->metadata.hasDigitalSignatures;
                s->transientStatusSuffix.clear();
                s->textPages.clear();
                s->textPending.clear();
                s->outline.clear();
                s->outlineRequested = false;
                s->outlineLoaded = false;
                s->thumbPending.clear();
                s->thumbLoaded.clear();
                s->searchMatches.clear();
                s->activeSearchIndex = -1;
                s->selection = ::brink::TextSelectionSpan{};
                s->annotations->Clear();

                ::brink::AppStateStore::RecordFileOpened(self->m_appState, s->filePath);
                ::brink::FileReadingState saved{};
                if (::brink::AppStateStore::TryGetFileState(self->m_appState, s->filePath, saved))
                {
                    s->layoutMode = saved.layout;
                    s->twoPageCoverOffset = saved.twoPageCoverOffset;
                    s->pendingRestorePage = std::min(saved.lastPage, s->metadata.pageCount > 0 ? s->metadata.pageCount - 1 : 0u);
                    s->pendingRestoreZoom = saved.zoom;
                    s->applyPendingRestoreOnOpen = true;
                }

                self->UpdateTabHeader(*s);
                self->PersistState();

                if (sid == self->m_activeSessionId)
                {
                    self->SwitchToSession(sid);
                    if (self->m_sidebarOpen)
                    {
                        self->SwitchSidebarTab(self->m_activeSidebarTab);
                    }
                }
            });
        },
        // onLowRes
        [weakThis, sid](::brink::LowResResult&& result)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::LowResResult>(std::move(result));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self || !self->m_canvasReady || sid != self->m_activeSessionId) return;
                self->m_renderer->OnLowResReady(*self->m_graphics, std::move(*shared));
                self->UpdateStatusText();
                self->RequestRender();
            });
        },
        // onTile
        [weakThis, sid](::brink::TileResult&& result)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::TileResult>(std::move(result));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self || !self->m_canvasReady || sid != self->m_activeSessionId) return;
                self->m_renderer->OnTileReady(*self->m_graphics, std::move(*shared));
                self->UpdateStatusText();
                self->RequestRender();
            });
        },
        // onSave
        [weakThis, sid](uint64_t docId, ::brink::SaveResult&& result, ::brink::AnnotationSavePayload&& committed)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto sharedRes = std::make_shared<::brink::SaveResult>(std::move(result));
            auto sharedPay = std::make_shared<::brink::AnnotationSavePayload>(std::move(committed));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, docId, sharedRes, sharedPay]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || docId != s->docId) return;

                s->saveInProgress = false;
                if (sharedRes->success)
                {
                    if (!sharedRes->savedAsCopy)
                    {
                        s->annotations->MarkSaved(*sharedPay);
                        s->transientStatusSuffix = sharedRes->incremental ? L"Saved" : L"Saved (full)";
                    }
                    else
                    {
                        s->transientStatusSuffix = L"Saved copy";
                    }
                }
                else
                {
                    s->transientStatusSuffix = L"Save failed: " + Utf8ToWide(sharedRes->error);
                }

                self->UpdateTabHeader(*s);
                if (sid == self->m_activeSessionId)
                {
                    self->SaveButton().IsEnabled(true);
                    self->RefreshUndoDirtyUi();
                    self->UpdateStatusText();
                }
            });
        });

    session.worker->SetAuxiliaryCallbacks(
        // onText
        [weakThis, sid](::brink::TextExtractResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::TextExtractResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId) return;
                s->textPending.erase(shared->pageIndex);
                s->textPages[shared->pageIndex] = std::move(shared->text);
            });
        },
        // onOutline
        [weakThis, sid](::brink::OutlineResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::OutlineResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId) return;
                s->outlineLoaded = true;
                s->outline = std::move(shared->items);
                if (sid == self->m_activeSessionId && self->m_sidebarOpen && self->m_activeSidebarTab == ::brink::SidebarTab::Outline)
                {
                    self->RefreshOutlineList();
                }
            });
        },
        // onThumbnail
        [weakThis, sid](::brink::ThumbnailResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::ThumbnailResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId) return;
                s->thumbPending.erase(shared->pageIndex);
                if (!shared->pixels.Empty())
                {
                    s->thumbLoaded.insert(shared->pageIndex);
                    if (sid == self->m_activeSessionId && self->m_sidebarOpen && self->m_activeSidebarTab == ::brink::SidebarTab::Thumbnails)
                    {
                        self->ApplyThumbnailPixels(shared->pageIndex, shared->pixels);
                    }
                }
            });
        },
        // onSearch
        [weakThis, sid](::brink::SearchProgressResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::SearchProgressResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId || shared->searchId != s->activeSearchId) return;

                s->searchScannedPages = shared->scannedPages;
                s->searchFinished = shared->finished;
                s->searchInProgress = !shared->finished;

                const bool hadMatches = !s->searchMatches.empty();
                for (auto& m : shared->newMatches)
                {
                    s->searchMatches.push_back(std::move(m));
                }
                if (!hadMatches && !s->searchMatches.empty())
                {
                    s->activeSearchIndex = 0;
                }

                if (sid == self->m_activeSessionId)
                {
                    self->m_renderer->SetSearchHighlights(s->searchMatches, s->activeSearchIndex);
                    if (self->m_sidebarOpen && self->m_activeSidebarTab == ::brink::SidebarTab::Search)
                    {
                        self->RefreshSearchResultsList();
                    }
                    self->RequestRender();
                }
            });
        });
}

void MainWindow::SaveCurrentSessionViewport()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || !m_viewport) return;
    const auto& vp = m_viewport->State();
    s->hasSavedViewport = true;
    s->scrollX = vp.scrollX;
    s->scrollY = vp.scrollY;
    s->zoom = vp.zoom;
}

void MainWindow::SwitchToSession(uint64_t sessionId)
{
    if (sessionId == 0) return;
    if (m_activeSessionId != sessionId)
    {
        SaveCurrentSessionViewport();
        HideFreeTextEditor();
        HideStickyNotePopup();
        m_activeSessionId = sessionId;
    }

    auto* s = ActiveSession();
    if (!s) return;

    m_suppressTabSelectionEvent = true;
    if (s->tabItem) DocumentTabs().SelectedItem(s->tabItem);
    m_suppressTabSelectionEvent = false;

    if (!s->isOpen)
    {
        m_renderer->ClearDocument();
        m_inkInput->SetActiveStore(s->annotations.get());
        EmptyStatePanel().Visibility(Visibility::Visible);
        MarkupToolbar().Visibility(Visibility::Collapsed);
        SaveButton().IsEnabled(false);
        SignatureBadgeText().Visibility(Visibility::Collapsed);
        PopulateRecentFilesUi();
        UpdateStatusText();
        RequestRender();
        return;
    }

    EmptyStatePanel().Visibility(Visibility::Collapsed);
    MarkupToolbar().Visibility(Visibility::Visible);
    SaveButton().IsEnabled(!s->saveInProgress);
    SignatureBadgeText().Visibility(s->hasDigitalSignatures ? Visibility::Visible : Visibility::Collapsed);

    m_renderer->SetActiveSession(
        s->worker.get(),
        s->annotations.get(),
        s->docId,
        s->metadata,
        s->layoutMode,
        s->twoPageCoverOffset);
    m_inkInput->SetActiveStore(s->annotations.get());

    m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());

    if (s->applyPendingRestoreOnOpen)
    {
        s->applyPendingRestoreOnOpen = false;
        const float fitZ = m_renderer->FitWidthZoom(m_viewport->State().viewportWidthDip);
        const float z = (s->pendingRestoreZoom > 0.1f) ? s->pendingRestoreZoom : fitZ;
        const float y = m_renderer->PageTopYDip(s->pendingRestorePage, z);
        m_viewport->SetZoomAndScroll(z, 0.0f, y, false);
        s->hasSavedViewport = true;
        s->zoom = z;
        s->scrollY = y;
    }
    else if (s->hasSavedViewport)
    {
        m_viewport->SetZoomAndScroll(s->zoom, s->scrollX, s->scrollY, false);
    }
    else
    {
        const float fitZoom = m_renderer->FitWidthZoom(m_viewport->State().viewportWidthDip);
        m_viewport->SetZoomAndScroll(fitZoom, 0.0f, 0.0f, false);
    }

    m_renderer->SetTextSelection(s->selection);
    m_renderer->SetSearchHighlights(s->searchMatches, s->activeSearchIndex);

    m_syncingControls = true;
    CoverOffsetItem().IsChecked(s->twoPageCoverOffset);
    m_syncingControls = false;

    m_inkInput->UpdateViewportState(m_viewport->State());
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    RefreshUndoDirtyUi();
    UpdateStatusText();
    RequestRender();

    if (m_sidebarOpen)
    {
        SwitchSidebarTab(m_activeSidebarTab);
    }
}

void MainWindow::OpenFile(const std::wstring& filePath)
{
    if (filePath.empty()) return;
    if (!m_canvasReady)
    {
        m_pendingOpenPath = filePath;
        return;
    }

    auto* active = ActiveSession();
    if (!active || active->isOpen || active->isOpening)
    {
        active = CreateSession(FileNameFromPath(filePath));
        m_activeSessionId = active->sessionId;
    }

    active->isOpening = true;
    active->filePath = filePath;
    active->displayTitle = L"Opening...";
    UpdateTabHeader(*active);
    active->docId = active->worker->RequestOpen(filePath);
}

void MainWindow::OpenFileInNewTab(const std::wstring& filePath)
{
    if (filePath.empty()) return;
    auto* s = CreateSession(FileNameFromPath(filePath));
    m_activeSessionId = s->sessionId;
    if (!m_canvasReady)
    {
        m_pendingOpenPath = filePath;
        return;
    }
    s->isOpening = true;
    s->filePath = filePath;
    s->docId = s->worker->RequestOpen(filePath);
}

void MainWindow::RequestCloseSession(uint64_t sessionId)
{
    auto* s = FindSession(sessionId);
    if (!s) return;
    if (s->isOpen && s->annotations && s->annotations->IsDirty())
    {
        ConfirmCloseDirtySessionAsync(sessionId);
        return;
    }
    FinalizeCloseSession(sessionId);
}

winrt::fire_and_forget MainWindow::ConfirmCloseDirtySessionAsync(uint64_t sessionId)
{
    auto weakThis = get_weak();
    auto* s = FindSession(sessionId);
    if (!s) co_return;

    ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    dlg.Title(box_value(L"Unsaved Changes"));
    dlg.Content(box_value(L"Save changes to \"" + s->displayTitle + L"\" before closing?"));
    dlg.PrimaryButtonText(L"Save");
    dlg.SecondaryButtonText(L"Don't Save");
    dlg.CloseButtonText(L"Cancel");
    dlg.DefaultButton(ContentDialogButton::Primary);

    const auto result = co_await dlg.ShowAsync();
    auto self = weakThis.get();
    if (!self) co_return;
    auto* target = self->FindSession(sessionId);
    if (!target) co_return;

    if (result == ContentDialogResult::Primary)
    {
        if (target->hasDigitalSignatures)
        {
            self->ShowSignatureSaveDialogAsync(sessionId);
            co_return;
        }
        self->BeginSaveToPath(*target, target->filePath, false);
        self->FinalizeCloseSession(sessionId);
    }
    else if (result == ContentDialogResult::Secondary)
    {
        self->FinalizeCloseSession(sessionId);
    }
}

void MainWindow::FinalizeCloseSession(uint64_t sessionId)
{
    if (m_sessions.size() <= 1)
    {
        // Always keep at least one tab open (reset to clean empty tab).
        auto* s = ActiveSession();
        if (s && s->sessionId == sessionId)
        {
            if (s->worker) s->worker->CancelSearch();
            s->isOpen = false;
            s->isOpening = false;
            s->filePath.clear();
            s->displayTitle = L"New Tab";
            s->annotations->Clear();
            s->textPages.clear();
            s->outline.clear();
            s->searchMatches.clear();
            s->selection = ::brink::TextSelectionSpan{};
            UpdateTabHeader(*s);
            SwitchToSession(s->sessionId);
        }
        return;
    }

    size_t idx = 0;
    for (; idx < m_sessions.size(); ++idx)
    {
        if (m_sessions[idx]->sessionId == sessionId) break;
    }
    if (idx >= m_sessions.size()) return;

    auto doomed = std::move(m_sessions[idx]);
    m_sessions.erase(m_sessions.begin() + static_cast<ptrdiff_t>(idx));

    if (m_activeSessionId == sessionId)
    {
        m_inkInput->SetActiveStore(nullptr);
        m_renderer->ClearDocument();
    }

    m_suppressTabSelectionEvent = true;
    uint32_t tabIdx = 0;
    if (DocumentTabs().TabItems().IndexOf(doomed->tabItem, tabIdx))
    {
        DocumentTabs().TabItems().RemoveAt(tabIdx);
    }
    m_suppressTabSelectionEvent = false;

    if (doomed->worker) doomed->worker->Shutdown();

    if (m_activeSessionId == sessionId && !m_sessions.empty())
    {
        const size_t nextIdx = std::min(idx, m_sessions.size() - 1);
        SwitchToSession(m_sessions[nextIdx]->sessionId);
    }
}

void MainWindow::TearOutSessionToNewWindow(uint64_t sessionId)
{
    auto* s = FindSession(sessionId);
    if (!s || m_sessions.size() <= 1 || s->filePath.empty()) return;

    const std::wstring path = s->filePath;
    auto newWin = winrt::make<MainWindow>();
    newWin.Activate();
    winrt::get_self<MainWindow>(newWin)->OpenFile(path);

    FinalizeCloseSession(sessionId);
}

void MainWindow::OnTabSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
{
    if (m_suppressTabSelectionEvent) return;
    auto sel = DocumentTabs().SelectedItem().try_as<TabViewItem>();
    if (!sel) return;
    if (auto* s = FindSessionByTab(sel))
    {
        if (s->sessionId != m_activeSessionId)
        {
            SwitchToSession(s->sessionId);
        }
    }
}

void MainWindow::OnAddTabClicked(TabView const&, IInspectable const&)
{
    auto* s = CreateSession(L"New Tab");
    SwitchToSession(s->sessionId);
}

void MainWindow::OnTabCloseRequested(TabView const&, TabViewTabCloseRequestedEventArgs const& args)
{
    if (auto* s = FindSessionByTab(args.Tab()))
    {
        RequestCloseSession(s->sessionId);
    }
}

void MainWindow::OnTabDroppedOutside(TabView const&, TabViewTabDroppedOutsideEventArgs const& args)
{
    if (auto* s = FindSessionByTab(args.Tab()))
    {
        TearOutSessionToNewWindow(s->sessionId);
    }
}

void MainWindow::OnTabTearOutWindowRequested(TabView const&, TabViewTabTearOutWindowRequestedEventArgs const& args)
{
    if (m_sessions.size() <= 1) return;
    auto newWin = winrt::make<MainWindow>();
    newWin.Activate();
    args.NewWindowId(newWin.AppWindow().Id());
}

void MainWindow::OnTabTearOutRequested(TabView const&, TabViewTabTearOutRequestedEventArgs const& args)
{
    if (m_sessions.size() <= 1) return;
    auto targetWin = args.NewWindowId();
    (void)targetWin;
    auto items = args.Items();
    if (items.size() == 0) return;
    if (auto tab = items[0].try_as<TabViewItem>())
    {
        if (auto* s = FindSessionByTab(tab))
        {
            TearOutSessionToNewWindow(s->sessionId);
        }
    }
}

void MainWindow::OnCanvasLoaded(IInspectable const&, RoutedEventArgs const&)
{
    if (m_canvasReady) return;

    auto canvas = DocumentCanvas();
    if (!m_graphics->Initialize(canvas))
    {
        GpuBadgeText().Text(L"Failed to initialize Direct2D/D3D11 device.");
        return;
    }

    GpuBadgeText().Text(L"GPU: " + m_graphics->AdapterDescription());

    m_viewport->Initialize(canvas, [this](const ::brink::ViewportState& state, bool settled)
    {
        if (m_inkInput) m_inkInput->UpdateViewportState(state);
        const size_t freedBytes = m_renderer->ScheduleVisibleTiles(state, settled);
        if (freedBytes >= 16ull * 1024ull * 1024ull && m_graphics)
        {
            m_graphics->Trim();
        }
        UpdateStatusText();
        RequestRender();
    });

    auto weakThis = get_weak();
    ::brink::InkInputController::Callbacks inkCallbacks{};
    inkCallbacks.onStrokeStarted = [weakThis]()
    {
        if (auto strong = weakThis.get())
        {
            strong->m_dispatcher.TryEnqueue(
                Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
                [weakThis]()
                {
                    if (auto self = weakThis.get()) self->m_viewport->CancelInertia();
                });
        }
    };
    inkCallbacks.onAnnotationsChanged = [weakThis]()
    {
        if (auto strong = weakThis.get())
        {
            strong->m_dispatcher.TryEnqueue([weakThis]()
            {
                if (auto self = weakThis.get())
                {
                    if (auto* s = self->ActiveSession())
                    {
                        s->transientStatusSuffix.clear();
                        self->UpdateTabHeader(*s);
                    }
                    self->RefreshUndoDirtyUi();
                    self->UpdateStatusText();
                    if (self->m_sidebarOpen && self->m_activeSidebarTab == ::brink::SidebarTab::Annotations)
                    {
                        self->RefreshAnnotationsList();
                    }
                }
            });
        }
    };

    m_inkInput->UpdateToolSettings(m_toolSettings);
    auto* active = ActiveSession();
    m_inkInput->Initialize(
        canvas, *m_graphics, *m_renderer, *active->annotations, std::move(inkCallbacks));

    m_canvasReady = true;
    UpdateCanvasSize();
    RequestRender();

    if (!m_pendingOpenPath.empty())
    {
        auto path = std::move(m_pendingOpenPath);
        m_pendingOpenPath.clear();
        OpenFile(path);
    }
}

void MainWindow::OnCanvasSizeChanged(IInspectable const&, SizeChangedEventArgs const&)
{
    UpdateCanvasSize();
}

void MainWindow::OnCanvasCompositionScaleChanged(SwapChainPanel const&, IInspectable const&)
{
    UpdateCanvasSize();
}

void MainWindow::UpdateCanvasSize()
{
    if (!m_canvasReady) return;
    auto canvas = DocumentCanvas();
    const float widthDip = static_cast<float>(canvas.ActualWidth());
    const float heightDip = static_cast<float>(canvas.ActualHeight());
    const float dpiScale = std::max(1.0f, canvas.CompositionScaleX());
    if (widthDip <= 0.0f || heightDip <= 0.0f) return;

    const uint32_t widthPx = std::max(1u, static_cast<uint32_t>(std::ceil(widthDip * dpiScale)));
    const uint32_t heightPx = std::max(1u, static_cast<uint32_t>(std::ceil(heightDip * dpiScale)));

    m_graphics->Resize(widthPx, heightPx, dpiScale);
    m_viewport->SetViewportSize(widthDip, heightDip, dpiScale);
    if (m_inkInput) m_inkInput->UpdateViewportState(m_viewport->State());
    if (m_renderer->HasDocument())
    {
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    }
    RequestRender();
}

void MainWindow::EnsureTextExtracted(uint32_t pageIndex)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    if (s->textPages.find(pageIndex) != s->textPages.end() ||
        s->textPending.find(pageIndex) != s->textPending.end())
    {
        return;
    }
    s->textPending.insert(pageIndex);
    s->worker->RequestTextExtract(s->docId, pageIndex);
}

bool MainWindow::UpdateSelectionFromDrag(uint32_t pageIndex, float ax, float ay, float bx, float by, bool smartHighlightPreview)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return false;
    auto it = s->textPages.find(pageIndex);
    if (it == s->textPages.end() || it->second.Empty()) return false;

    const uint32_t i0 = NearestCharIndex(it->second, ax, ay);
    const uint32_t i1 = NearestCharIndex(it->second, bx, by);
    ::brink::TextSelectionSpan span = BuildSpanFromRange(it->second, i0, i1);
    if (!span.valid || span.quads.empty()) return false;

    if (smartHighlightPreview)
    {
        m_smartHighlightPending = span;
        m_renderer->SetPreviewHighlightQuads(pageIndex, span.quads, m_toolSettings.highlighterColor);
    }
    else
    {
        s->selection = span;
        m_renderer->SetTextSelection(span);
    }
    RequestRender();
    return true;
}

bool MainWindow::SelectWordOrLineAt(uint32_t pageIndex, float xPt, float yPt, bool wholeLine)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return false;
    auto it = s->textPages.find(pageIndex);
    if (it == s->textPages.end() || it->second.Empty()) return false;

    const auto& text = it->second;
    const uint32_t idx = NearestCharIndex(text, xPt, yPt);
    uint32_t start = idx;
    uint32_t end = idx;

    if (wholeLine)
    {
        const uint32_t lineIdx = text.chars[idx].lineIndex;
        if (lineIdx < text.lines.size())
        {
            start = text.lines[lineIdx].firstChar;
            end = start + text.lines[lineIdx].charCount - 1;
        }
    }
    else
    {
        while (start > 0 && text.chars[start - 1].lineIndex == text.chars[idx].lineIndex &&
               !IsWordBreakChar(text.chars[start - 1].codepoint))
        {
            --start;
        }
        while (end + 1 < text.chars.size() && text.chars[end + 1].lineIndex == text.chars[idx].lineIndex &&
               !IsWordBreakChar(text.chars[end + 1].codepoint))
        {
            ++end;
        }
    }

    s->selection = BuildSpanFromRange(text, start, end);
    m_renderer->SetTextSelection(s->selection);
    RequestRender();
    return s->selection.valid;
}

void MainWindow::CopySelectionToClipboard()
{
    auto* s = ActiveSession();
    if (!s || !s->selection.valid || s->selection.text.empty()) return;

    Windows::ApplicationModel::DataTransfer::DataPackage pkg;
    pkg.SetText(Utf8ToWide(s->selection.text));
    Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(pkg);
    Windows::ApplicationModel::DataTransfer::Clipboard::Flush();

    s->transientStatusSuffix = L"Copied";
    UpdateStatusText();
}

void MainWindow::HighlightCurrentSelection()
{
    auto* s = ActiveSession();
    if (!s || !s->selection.valid || s->selection.quads.empty()) return;

    ::brink::HighlightAnnot hl{};
    hl.pageIndex = s->selection.pageIndex;
    hl.color = m_toolSettings.highlighterColor;
    hl.quads = s->selection.quads;
    hl.selectedText = s->selection.text;
    hl.RecomputeBounds();
    s->annotations->AddHighlight(std::move(hl));

    s->selection = ::brink::TextSelectionSpan{};
    m_renderer->ClearTextSelection();
    UpdateTabHeader(*s);
    RefreshUndoDirtyUi();
    RequestRender();
}

void MainWindow::OnCanvasPointerPressed(IInspectable const&, PointerRoutedEventArgs const& args)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    if (m_inkInput && m_inkInput->HandleUiPointerPressed(DocumentCanvas(), args))
    {
        if (m_viewport) m_viewport->CancelInertia();
        return;
    }

    const auto deviceType = args.Pointer().PointerDeviceType();
    auto pt = args.GetCurrentPoint(DocumentCanvas());
    const auto pos = pt.Position();

    // Commit any active inline text editor if clicking outside on the canvas.
    if (m_freeTextEditing) CommitFreeTextEditor();
    if (m_stickyPopupOpen) HideStickyNotePopup();

    uint32_t pageIdx = 0;
    float pageXPt = 0.0f;
    float pageYPt = 0.0f;
    const bool hitPage = m_renderer->HitTestPage(pos.X, pos.Y, m_viewport->State(), pageIdx, pageXPt, pageYPt);

    if (hitPage && deviceType == Microsoft::UI::Input::PointerDeviceType::Mouse &&
        pt.Properties().IsLeftButtonPressed())
    {
        if (m_toolSettings.activeTool == ::brink::InkTool::TextBox)
        {
            const auto existing = s->annotations->HitTestFreeText(pageIdx, pageXPt, pageYPt);
            OpenFreeTextEditor(pageIdx, existing.value_or(0), pageXPt, pageYPt);
            args.Handled(true);
            return;
        }
        if (m_toolSettings.activeTool == ::brink::InkTool::StickyNote)
        {
            const auto existing = s->annotations->HitTestStickyNote(pageIdx, pageXPt, pageYPt);
            OpenStickyNotePopup(pageIdx, existing.value_or(0), pageXPt, pageYPt);
            args.Handled(true);
            return;
        }
        if (m_toolSettings.activeTool == ::brink::InkTool::Pan)
        {
            // Click an existing sticky note or text box to edit it directly in reading mode.
            if (auto noteId = s->annotations->HitTestStickyNote(pageIdx, pageXPt, pageYPt))
            {
                OpenStickyNotePopup(pageIdx, *noteId, pageXPt, pageYPt);
                args.Handled(true);
                return;
            }
            if (auto ftId = s->annotations->HitTestFreeText(pageIdx, pageXPt, pageYPt))
            {
                OpenFreeTextEditor(pageIdx, *ftId, pageXPt, pageYPt);
                args.Handled(true);
                return;
            }
        }
        if (m_toolSettings.activeTool == ::brink::InkTool::Pan ||
            (m_toolSettings.activeTool == ::brink::InkTool::Highlighter &&
             m_toolSettings.highlighterMode == ::brink::HighlighterMode::SmartText))
        {
            EnsureTextExtracted(pageIdx);
            const auto now = std::chrono::steady_clock::now();
            const bool isDouble = (m_lastClickTime.time_since_epoch().count() > 0) &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastClickTime).count() < 420 &&
                std::abs(pos.X - m_lastClickX) < 6.0f && std::abs(pos.Y - m_lastClickY) < 6.0f;
            m_clickStreak = isDouble ? (m_clickStreak + 1) : 1;
            m_lastClickTime = now;
            m_lastClickX = pos.X;
            m_lastClickY = pos.Y;

            const bool smartHl = (m_toolSettings.activeTool == ::brink::InkTool::Highlighter);
            if (!smartHl && m_clickStreak >= 2)
            {
                SelectWordOrLineAt(pageIdx, pageXPt, pageYPt, m_clickStreak >= 3);
                args.Handled(true);
                return;
            }

            m_textDragActive = true;
            m_textDragIsSmartHighlight = smartHl;
            m_textDragPointerId = pt.PointerId();
            m_textDragPage = pageIdx;
            m_textDragStartXPt = pageXPt;
            m_textDragStartYPt = pageYPt;
            m_smartHighlightPending = ::brink::TextSelectionSpan{};
            DocumentCanvas().CapturePointer(args.Pointer());
            if (!smartHl)
            {
                s->selection = ::brink::TextSelectionSpan{};
                m_renderer->ClearTextSelection();
                RequestRender();
            }
            args.Handled(true);
            return;
        }
    }

    if (m_viewport)
    {
        m_viewport->OnPointerPressed(args);
    }
}

void MainWindow::OnCanvasPointerMoved(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput && m_inkInput->HandleUiPointerMoved(DocumentCanvas(), args))
    {
        return;
    }

    if (!m_textDragActive || args.Pointer().PointerId() != m_textDragPointerId) return;
    auto pt = args.GetCurrentPoint(DocumentCanvas());
    if (!pt.IsInContact()) return;

    const auto pos = pt.Position();
    float curXPt = 0.0f;
    float curYPt = 0.0f;
    if (m_renderer->CanvasDipToPagePt(m_textDragPage, pos.X, pos.Y, m_viewport->State(), curXPt, curYPt))
    {
        UpdateSelectionFromDrag(
            m_textDragPage, m_textDragStartXPt, m_textDragStartYPt, curXPt, curYPt, m_textDragIsSmartHighlight);
        args.Handled(true);
    }
}

void MainWindow::OnCanvasPointerReleased(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput && m_inkInput->HandleUiPointerReleased(DocumentCanvas(), args))
    {
        return;
    }

    if (!m_textDragActive || args.Pointer().PointerId() != m_textDragPointerId) return;
    const bool isSmartHl = m_textDragIsSmartHighlight;
    m_textDragActive = false;
    m_textDragIsSmartHighlight = false;
    DocumentCanvas().ReleasePointerCapture(args.Pointer());

    if (isSmartHl)
    {
        m_renderer->ClearPreviewHighlightQuads();
        if (m_smartHighlightPending.valid && !m_smartHighlightPending.quads.empty())
        {
            if (auto* s = ActiveSession())
            {
                ::brink::HighlightAnnot hl{};
                hl.pageIndex = m_smartHighlightPending.pageIndex;
                hl.color = m_toolSettings.highlighterColor;
                hl.quads = std::move(m_smartHighlightPending.quads);
                hl.selectedText = std::move(m_smartHighlightPending.text);
                hl.RecomputeBounds();
                s->annotations->AddHighlight(std::move(hl));
                UpdateTabHeader(*s);
                RefreshUndoDirtyUi();
            }
        }
        m_smartHighlightPending = ::brink::TextSelectionSpan{};
        RequestRender();
    }
    args.Handled(true);
}

void MainWindow::OnCanvasPointerCaptureLost(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_inkInput) m_inkInput->HandleUiPointerCaptureLost(args);
    if (m_textDragActive && args.Pointer().PointerId() == m_textDragPointerId)
    {
        m_textDragActive = false;
        m_textDragIsSmartHighlight = false;
        m_renderer->ClearPreviewHighlightQuads();
        m_smartHighlightPending = ::brink::TextSelectionSpan{};
        RequestRender();
    }
}

void MainWindow::OnCanvasPointerWheelChanged(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (m_viewport)
    {
        m_viewport->OnPointerWheelChanged(args, DocumentCanvas());
    }
}

void MainWindow::OpenFreeTextEditor(uint32_t pageIndex, uint64_t existingId, float clickXPt, float clickYPt)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    if (!m_freeTextLoaded)
    {
        auto weak = get_weak();
        Border border;
        border.CornerRadius(CornerRadiusHelper::FromUniformRadius(4));
        border.BorderThickness(ThicknessHelper::FromUniformLength(1));
        border.Padding(ThicknessHelper::FromUniformLength(4));
        border.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 253, 245)));
        border.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 37, 99, 235)));

        StackPanel stack;
        stack.Spacing(4);

        TextBox input;
        input.AcceptsReturn(true);
        input.TextWrapping(TextWrapping::Wrap);
        input.MinWidth(180);
        input.MinHeight(48);
        input.MaxWidth(360);
        input.FontSize(12);
        input.KeyDown([weak](IInspectable const& s, KeyRoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnFreeTextKeyDown(s, a);
        });

        StackPanel btns;
        btns.Orientation(Orientation::Horizontal);
        btns.HorizontalAlignment(HorizontalAlignment::Right);
        btns.Spacing(4);

        Button delBtn;
        delBtn.Content(box_value(L"Delete"));
        delBtn.Height(24);
        delBtn.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        delBtn.FontSize(11);
        delBtn.Click([weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnFreeTextDeleteClicked(s, a);
        });

        Button doneBtn;
        doneBtn.Content(box_value(L"Done"));
        doneBtn.Height(24);
        doneBtn.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        doneBtn.FontSize(11);
        doneBtn.Click([weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnFreeTextCommitClicked(s, a);
        });

        btns.Children().Append(delBtn);
        btns.Children().Append(doneBtn);
        stack.Children().Append(input);
        stack.Children().Append(btns);
        border.Child(stack);

        m_freeTextBorder = border;
        m_freeTextInputBox = input;
        InlineOverlayCanvas().Children().Append(border);
        m_freeTextLoaded = true;
    }

    m_freeTextEditing = true;
    m_freeTextPage = pageIndex;

    if (existingId != 0)
    {
        ::brink::FreeTextAnnot existing{};
        if (s->annotations->TryGetFreeText(existingId, existing))
        {
            m_freeTextIsNew = false;
            m_freeTextId = existing.id;
            m_freeTextRect = existing.rect;
            FreeTextInputBox().Text(Utf8ToWide(existing.text));
        }
    }
    else
    {
        m_freeTextIsNew = true;
        m_freeTextId = 0;
        m_freeTextRect = ::brink::PdfRect{ clickXPt, clickYPt, clickXPt + 180.0f, clickYPt + 54.0f };
        FreeTextInputBox().Text(L"");
    }

    float pl = 0, pt = 0, pw = 0, ph = 0;
    if (m_renderer->PageRectDip(pageIndex, m_viewport->State(), pl, pt, pw, ph))
    {
        const float zoom = m_viewport->State().zoom;
        const float x = std::max(8.0f, pl + m_freeTextRect.x0 * zoom);
        const float y = std::max(8.0f, pt + m_freeTextRect.y0 * zoom);
        Canvas::SetLeft(FreeTextEditorBorder(), x);
        Canvas::SetTop(FreeTextEditorBorder(), y);
    }

    m_renderer->SetEditingFreeTextId(m_freeTextId);
    m_freeTextBorder.Visibility(Visibility::Visible);
    InlineOverlayCanvas().Visibility(Visibility::Visible);
    FreeTextInputBox().Focus(FocusState::Programmatic);
    RequestRender();
}

void MainWindow::CommitFreeTextEditor()
{
    if (!m_freeTextEditing) return;
    auto* s = ActiveSession();
    const std::string textUtf8 = WideToUtf8(std::wstring(FreeTextInputBox().Text().c_str()));

    if (s && s->isOpen)
    {
        if (m_freeTextIsNew)
        {
            if (!textUtf8.empty())
            {
                ::brink::FreeTextAnnot ft{};
                ft.pageIndex = m_freeTextPage;
                ft.rect = m_freeTextRect;
                ft.text = textUtf8;
                ft.textColor = m_toolSettings.penColor;
                ft.fontSizePt = 12.0f;
                s->annotations->AddFreeText(std::move(ft));
            }
        }
        else
        {
            if (textUtf8.empty())
            {
                s->annotations->RemoveFreeText(m_freeTextId);
            }
            else
            {
                s->annotations->UpdateFreeText(m_freeTextId, textUtf8, m_freeTextRect);
            }
        }
        UpdateTabHeader(*s);
        RefreshUndoDirtyUi();
    }

    HideFreeTextEditor();
    if (m_sidebarOpen && m_activeSidebarTab == ::brink::SidebarTab::Annotations) RefreshAnnotationsList();
    RequestRender();
}

void MainWindow::HideFreeTextEditor()
{
    m_freeTextEditing = false;
    m_freeTextId = 0;
    m_renderer->SetEditingFreeTextId(0);
    if (m_freeTextLoaded && m_freeTextBorder)
    {
        m_freeTextBorder.Visibility(Visibility::Collapsed);
        if (!m_stickyPopupOpen) InlineOverlayCanvas().Visibility(Visibility::Collapsed);
    }
}

void MainWindow::OnFreeTextKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
{
    const auto ctrlState = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control);
    const bool ctrlDown = (ctrlState & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                          Windows::UI::Core::CoreVirtualKeyStates::Down;
    if (args.Key() == VirtualKey::Escape)
    {
        HideFreeTextEditor();
        RequestRender();
        args.Handled(true);
    }
    else if (ctrlDown && args.Key() == VirtualKey::Enter)
    {
        CommitFreeTextEditor();
        args.Handled(true);
    }
}

void MainWindow::OnFreeTextCommitClicked(IInspectable const&, RoutedEventArgs const&)
{
    CommitFreeTextEditor();
}

void MainWindow::OnFreeTextDeleteClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_freeTextIsNew && m_freeTextId != 0)
    {
        if (auto* s = ActiveSession())
        {
            s->annotations->RemoveFreeText(m_freeTextId);
            UpdateTabHeader(*s);
            RefreshUndoDirtyUi();
        }
    }
    HideFreeTextEditor();
    RequestRender();
}

void MainWindow::OpenStickyNotePopup(uint32_t pageIndex, uint64_t existingId, float clickXPt, float clickYPt)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    if (!m_stickyPopupLoaded)
    {
        auto weak = get_weak();
        Border border;
        border.Width(248);
        border.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
        border.BorderThickness(ThicknessHelper::FromUniformLength(1));
        border.Padding(ThicknessHelper::FromUniformLength(10));
        border.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(245, 42, 42, 46)));
        border.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(80, 255, 255, 255)));

        StackPanel stack;
        stack.Spacing(8);

        TextBlock title;
        title.Text(L"Sticky Note");
        title.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        title.FontSize(12);

        TextBox input;
        input.PlaceholderText(L"Add a comment...");
        input.AcceptsReturn(true);
        input.TextWrapping(TextWrapping::Wrap);
        input.MinHeight(72);
        input.FontSize(12);

        StackPanel btns;
        btns.Orientation(Orientation::Horizontal);
        btns.HorizontalAlignment(HorizontalAlignment::Right);
        btns.Spacing(4);

        Button delBtn;
        delBtn.Content(box_value(L"Delete"));
        delBtn.Height(26);
        delBtn.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        delBtn.FontSize(11);
        delBtn.Click([weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnStickyNoteDeleteClicked(s, a);
        });

        Button closeBtn;
        closeBtn.Content(box_value(L"Close"));
        closeBtn.Height(26);
        closeBtn.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        closeBtn.FontSize(11);
        closeBtn.Click([weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnStickyNoteCloseClicked(s, a);
        });

        Button saveBtn;
        saveBtn.Content(box_value(L"Save"));
        saveBtn.Height(26);
        saveBtn.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        saveBtn.FontSize(11);
        saveBtn.Click([weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnStickyNoteSaveClicked(s, a);
        });

        btns.Children().Append(delBtn);
        btns.Children().Append(closeBtn);
        btns.Children().Append(saveBtn);
        stack.Children().Append(title);
        stack.Children().Append(input);
        stack.Children().Append(btns);
        border.Child(stack);

        m_stickyPopupBorder = border;
        m_stickyNoteInputBox = input;
        InlineOverlayCanvas().Children().Append(border);
        m_stickyPopupLoaded = true;
    }

    m_stickyPopupOpen = true;
    m_stickyPage = pageIndex;

    if (existingId != 0)
    {
        ::brink::StickyNoteAnnot n{};
        if (s->annotations->TryGetStickyNote(existingId, n))
        {
            m_stickyIsNew = false;
            m_stickyId = n.id;
            m_stickyXPt = n.xPt;
            m_stickyYPt = n.yPt;
            StickyNoteInputBox().Text(Utf8ToWide(n.text));
        }
    }
    else
    {
        m_stickyIsNew = true;
        m_stickyId = 0;
        m_stickyXPt = std::max(0.0f, clickXPt - 10.0f);
        m_stickyYPt = std::max(0.0f, clickYPt - 10.0f);
        StickyNoteInputBox().Text(L"");
    }

    float pl = 0, pt = 0, pw = 0, ph = 0;
    if (m_renderer->PageRectDip(pageIndex, m_viewport->State(), pl, pt, pw, ph))
    {
        const float zoom = m_viewport->State().zoom;
        const float viewW = std::max(300.0f, m_viewport->State().viewportWidthDip);
        const float x = std::clamp(pl + m_stickyXPt * zoom + 22.0f, 8.0f, viewW - 260.0f);
        const float y = std::max(8.0f, pt + m_stickyYPt * zoom);
        Canvas::SetLeft(StickyNotePopupBorder(), x);
        Canvas::SetTop(StickyNotePopupBorder(), y);
    }

    m_stickyPopupBorder.Visibility(Visibility::Visible);
    InlineOverlayCanvas().Visibility(Visibility::Visible);
    StickyNoteInputBox().Focus(FocusState::Programmatic);
}

void MainWindow::HideStickyNotePopup()
{
    m_stickyPopupOpen = false;
    m_stickyId = 0;
    if (m_stickyPopupLoaded && m_stickyPopupBorder)
    {
        m_stickyPopupBorder.Visibility(Visibility::Collapsed);
        if (!m_freeTextEditing) InlineOverlayCanvas().Visibility(Visibility::Collapsed);
    }
}

void MainWindow::OnStickyNoteSaveClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (auto* s = ActiveSession(); s && s->isOpen)
    {
        const std::string textUtf8 = WideToUtf8(std::wstring(StickyNoteInputBox().Text().c_str()));
        if (m_stickyIsNew)
        {
            ::brink::StickyNoteAnnot n{};
            n.pageIndex = m_stickyPage;
            n.xPt = m_stickyXPt;
            n.yPt = m_stickyYPt;
            n.text = textUtf8;
            s->annotations->AddStickyNote(std::move(n));
        }
        else
        {
            s->annotations->UpdateStickyNote(m_stickyId, textUtf8);
        }
        UpdateTabHeader(*s);
        RefreshUndoDirtyUi();
        if (m_sidebarOpen && m_activeSidebarTab == ::brink::SidebarTab::Annotations) RefreshAnnotationsList();
    }
    HideStickyNotePopup();
    RequestRender();
}

void MainWindow::OnStickyNoteDeleteClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_stickyIsNew && m_stickyId != 0)
    {
        if (auto* s = ActiveSession())
        {
            s->annotations->RemoveStickyNote(m_stickyId);
            UpdateTabHeader(*s);
            RefreshUndoDirtyUi();
            if (m_sidebarOpen && m_activeSidebarTab == ::brink::SidebarTab::Annotations) RefreshAnnotationsList();
        }
    }
    HideStickyNotePopup();
    RequestRender();
}

void MainWindow::OnStickyNoteCloseClicked(IInspectable const&, RoutedEventArgs const&)
{
    HideStickyNotePopup();
}

// =========================================================================
// Lazy-Loaded Sidebar (x:Load="False")
// =========================================================================

bool MainWindow::EnsureSidebarLoaded()
{
    if (m_sidebarLoaded && m_sidebarPanel) return true;

    auto weak = get_weak();
    using AutomationProperties = winrt::Microsoft::UI::Xaml::Automation::AutomationProperties;

    Border panel;
    panel.Width(276);
    panel.BorderThickness(ThicknessHelper::FromLengths(0, 0, 1, 0));
    if (auto res = Application::Current().Resources().TryLookup(box_value(L"LayerFillColorDefaultBrush")))
    {
        panel.Background(res.try_as<Brush>());
    }
    if (auto res = Application::Current().Resources().TryLookup(box_value(L"CardStrokeColorDefaultBrush")))
    {
        panel.BorderBrush(res.try_as<Brush>());
    }
    AutomationProperties::SetAutomationId(panel, L"SidebarPanel");

    Grid root;
    RowDefinition r0, r1;
    r0.Height(GridLengthHelper::FromPixels(38));
    r1.Height(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    root.RowDefinitions().Append(r0);
    root.RowDefinitions().Append(r1);

    // Header switcher row
    Grid hdr;
    hdr.Padding(ThicknessHelper::FromLengths(6, 0, 6, 0));
    hdr.BorderThickness(ThicknessHelper::FromLengths(0, 0, 0, 1));
    if (auto res = Application::Current().Resources().TryLookup(box_value(L"CardStrokeColorDefaultBrush")))
    {
        hdr.BorderBrush(res.try_as<Brush>());
    }

    auto makeTabBtn = [&](const wchar_t* label, const wchar_t* autoId, const wchar_t* tip, ::brink::SidebarTab tab)
    {
        Primitives::ToggleButton btn;
        btn.Content(box_value(label));
        btn.Height(28);
        btn.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        btn.FontSize(11);
        AutomationProperties::SetAutomationId(btn, autoId);
        ToolTipService::SetToolTip(btn, box_value(tip));
        btn.Click([weak, tab](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get()) self->SwitchSidebarTab(tab);
        });
        return btn;
    };

    StackPanel tabs;
    tabs.Orientation(Orientation::Horizontal);
    tabs.Spacing(2);
    tabs.VerticalAlignment(VerticalAlignment::Center);
    m_sideOutlineBtn = makeTabBtn(L"TOC", L"SideOutlineBtn", L"Table of Contents", ::brink::SidebarTab::Outline);
    m_sideThumbsBtn = makeTabBtn(L"Pages", L"SideThumbsBtn", L"Page Thumbnails", ::brink::SidebarTab::Thumbnails);
    m_sideSearchBtn = makeTabBtn(L"Find", L"SideSearchBtn", L"Search (Ctrl+F)", ::brink::SidebarTab::Search);
    m_sideMarksBtn = makeTabBtn(L"Notes", L"SideMarksBtn", L"Annotations", ::brink::SidebarTab::Annotations);
    tabs.Children().Append(m_sideOutlineBtn);
    tabs.Children().Append(m_sideThumbsBtn);
    tabs.Children().Append(m_sideSearchBtn);
    tabs.Children().Append(m_sideMarksBtn);
    hdr.Children().Append(tabs);

    Button closeBtn;
    closeBtn.HorizontalAlignment(HorizontalAlignment::Right);
    closeBtn.VerticalAlignment(VerticalAlignment::Center);
    closeBtn.Width(26);
    closeBtn.Height(26);
    closeBtn.Padding(ThicknessHelper::FromUniformLength(0));
    FontIcon closeIcon;
    closeIcon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
    closeIcon.Glyph(L"\xE711");
    closeIcon.FontSize(11);
    closeBtn.Content(closeIcon);
    ToolTipService::SetToolTip(closeBtn, box_value(L"Close Sidebar (Ctrl+B)"));
    closeBtn.Click([weak](IInspectable const& s, RoutedEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnSidebarCloseClicked(s, a);
    });
    hdr.Children().Append(closeBtn);
    Grid::SetRow(hdr, 0);
    root.Children().Append(hdr);

    // Panel 1: Outline (TOC)
    Grid outlineGrid;
    TextBlock outlineEmpty;
    outlineEmpty.Text(L"No outline available");
    outlineEmpty.FontSize(12);
    outlineEmpty.Opacity(0.55);
    outlineEmpty.HorizontalAlignment(HorizontalAlignment::Center);
    outlineEmpty.VerticalAlignment(VerticalAlignment::Center);
    outlineEmpty.Visibility(Visibility::Collapsed);
    ListView outlineList;
    outlineList.SelectionMode(ListViewSelectionMode::None);
    outlineList.IsItemClickEnabled(true);
    outlineList.Padding(ThicknessHelper::FromUniformLength(4));
    AutomationProperties::SetAutomationId(outlineList, L"OutlineListView");
    outlineList.ItemClick([weak](IInspectable const& s, ItemClickEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnOutlineItemClicked(s, a);
    });
    outlineGrid.Children().Append(outlineEmpty);
    outlineGrid.Children().Append(outlineList);
    Grid::SetRow(outlineGrid, 1);
    root.Children().Append(outlineGrid);
    m_outlinePanel = outlineGrid;
    m_outlineEmptyText = outlineEmpty;
    m_outlineListView = outlineList;

    // Panel 2: Virtualized Page Thumbnails
    GridView thumbGrid;
    thumbGrid.Visibility(Visibility::Collapsed);
    thumbGrid.SelectionMode(ListViewSelectionMode::Single);
    thumbGrid.IsItemClickEnabled(true);
    thumbGrid.Padding(ThicknessHelper::FromUniformLength(8));
    AutomationProperties::SetAutomationId(thumbGrid, L"ThumbnailsGridView");
    thumbGrid.ItemClick([weak](IInspectable const& s, ItemClickEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnThumbnailItemClicked(s, a);
    });
    thumbGrid.ContainerContentChanging([weak](ListViewBase const& s, ContainerContentChangingEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnThumbnailContainerChanging(s, a);
    });
    Grid::SetRow(thumbGrid, 1);
    root.Children().Append(thumbGrid);
    m_thumbnailsGridView = thumbGrid;

    // Panel 3: Full-Text Search
    Grid searchGrid;
    searchGrid.Visibility(Visibility::Collapsed);
    searchGrid.Padding(ThicknessHelper::FromUniformLength(8));
    searchGrid.RowSpacing(8);
    RowDefinition sr0, sr1, sr2;
    sr0.Height(GridLengthHelper::Auto());
    sr1.Height(GridLengthHelper::Auto());
    sr2.Height(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    searchGrid.RowDefinitions().Append(sr0);
    searchGrid.RowDefinitions().Append(sr1);
    searchGrid.RowDefinitions().Append(sr2);

    TextBox searchBox;
    searchBox.PlaceholderText(L"Search text...");
    AutomationProperties::SetAutomationId(searchBox, L"SearchInputBox");
    searchBox.KeyDown([weak](IInspectable const& s, KeyRoutedEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnSearchBoxKeyDown(s, a);
    });
    searchBox.TextChanged([weak](IInspectable const& s, TextChangedEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnSearchTextChanged(s, a);
    });
    Grid::SetRow(searchBox, 0);
    searchGrid.Children().Append(searchBox);

    Grid searchBar;
    TextBlock searchStatus;
    searchStatus.FontSize(11);
    searchStatus.Opacity(0.7);
    searchStatus.VerticalAlignment(VerticalAlignment::Center);
    AutomationProperties::SetAutomationId(searchStatus, L"SearchStatusText");
    StackPanel searchNav;
    searchNav.Orientation(Orientation::Horizontal);
    searchNav.HorizontalAlignment(HorizontalAlignment::Right);
    searchNav.Spacing(4);
    auto makeNavBtn = [&](const wchar_t* glyph, const wchar_t* tip, int delta)
    {
        Button b;
        b.Width(28);
        b.Height(26);
        b.Padding(ThicknessHelper::FromUniformLength(0));
        FontIcon fi;
        fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        fi.Glyph(glyph);
        fi.FontSize(11);
        b.Content(fi);
        ToolTipService::SetToolTip(b, box_value(tip));
        b.Click([weak, delta](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get()) self->NavigateSearch(delta);
        });
        return b;
    };
    searchNav.Children().Append(makeNavBtn(L"\xE70E", L"Previous (Shift+Enter)", -1));
    searchNav.Children().Append(makeNavBtn(L"\xE70D", L"Next (Enter)", 1));
    searchBar.Children().Append(searchStatus);
    searchBar.Children().Append(searchNav);
    Grid::SetRow(searchBar, 1);
    searchGrid.Children().Append(searchBar);

    ListView searchList;
    searchList.SelectionMode(ListViewSelectionMode::Single);
    AutomationProperties::SetAutomationId(searchList, L"SearchResultsListView");
    searchList.SelectionChanged([weak](IInspectable const& s, SelectionChangedEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnSearchResultSelected(s, a);
    });
    Grid::SetRow(searchList, 2);
    searchGrid.Children().Append(searchList);
    Grid::SetRow(searchGrid, 1);
    root.Children().Append(searchGrid);
    m_searchPanel = searchGrid;
    m_searchInputBox = searchBox;
    m_searchStatusText = searchStatus;
    m_searchResultsListView = searchList;

    // Panel 4: Annotations List
    Grid marksGrid;
    marksGrid.Visibility(Visibility::Collapsed);
    TextBlock marksEmpty;
    marksEmpty.Text(L"No annotations yet");
    marksEmpty.FontSize(12);
    marksEmpty.Opacity(0.55);
    marksEmpty.HorizontalAlignment(HorizontalAlignment::Center);
    marksEmpty.VerticalAlignment(VerticalAlignment::Center);
    marksEmpty.Visibility(Visibility::Collapsed);
    ListView marksList;
    marksList.SelectionMode(ListViewSelectionMode::None);
    marksList.IsItemClickEnabled(true);
    marksList.Padding(ThicknessHelper::FromUniformLength(4));
    AutomationProperties::SetAutomationId(marksList, L"AnnotationsListView");
    marksList.ItemClick([weak](IInspectable const& s, ItemClickEventArgs const& a)
    {
        if (auto self = weak.get()) self->OnAnnotationItemClicked(s, a);
    });
    marksGrid.Children().Append(marksEmpty);
    marksGrid.Children().Append(marksList);
    Grid::SetRow(marksGrid, 1);
    root.Children().Append(marksGrid);
    m_annotationsPanel = marksGrid;
    m_annotationsEmptyText = marksEmpty;
    m_annotationsListView = marksList;

    panel.Child(root);
    m_sidebarPanel = panel;
    SidebarHost().Content(panel);
    m_sidebarLoaded = true;
    return true;
}

void MainWindow::OpenSidebar(::brink::SidebarTab tab)
{
    if (!EnsureSidebarLoaded()) return;
    m_sidebarOpen = true;
    SidebarHost().Visibility(Visibility::Visible);
    m_syncingControls = true;
    SidebarToggleButton().IsChecked(true);
    m_syncingControls = false;
    SwitchSidebarTab(tab);
    UpdateCanvasSize();
}

void MainWindow::CloseSidebar()
{
    if (!m_sidebarLoaded) return;
    m_sidebarOpen = false;
    SidebarHost().Visibility(Visibility::Collapsed);
    m_syncingControls = true;
    SidebarToggleButton().IsChecked(false);
    m_syncingControls = false;
    UpdateCanvasSize();
}

void MainWindow::SwitchSidebarTab(::brink::SidebarTab tab)
{
    if (!m_sidebarLoaded) return;
    m_activeSidebarTab = tab;

    SideOutlineBtn().IsChecked(tab == ::brink::SidebarTab::Outline);
    SideThumbsBtn().IsChecked(tab == ::brink::SidebarTab::Thumbnails);
    SideSearchBtn().IsChecked(tab == ::brink::SidebarTab::Search);
    SideMarksBtn().IsChecked(tab == ::brink::SidebarTab::Annotations);

    OutlinePanel().Visibility(tab == ::brink::SidebarTab::Outline ? Visibility::Visible : Visibility::Collapsed);
    ThumbnailsGridView().Visibility(tab == ::brink::SidebarTab::Thumbnails ? Visibility::Visible : Visibility::Collapsed);
    SearchPanel().Visibility(tab == ::brink::SidebarTab::Search ? Visibility::Visible : Visibility::Collapsed);
    AnnotationsPanel().Visibility(tab == ::brink::SidebarTab::Annotations ? Visibility::Visible : Visibility::Collapsed);

    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    if (tab == ::brink::SidebarTab::Outline)
    {
        if (!s->outlineRequested)
        {
            s->outlineRequested = true;
            s->worker->RequestOutline(s->docId);
        }
        RefreshOutlineList();
    }
    else if (tab == ::brink::SidebarTab::Thumbnails)
    {
        RefreshThumbnailsGrid();
    }
    else if (tab == ::brink::SidebarTab::Search)
    {
        RefreshSearchResultsList();
        SearchInputBox().Focus(FocusState::Programmatic);
    }
    else if (tab == ::brink::SidebarTab::Annotations)
    {
        RefreshAnnotationsList();
    }
}

void MainWindow::OnSidebarToggleClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_sidebarOpen) CloseSidebar();
    else OpenSidebar(m_activeSidebarTab);
}

void MainWindow::OnSidebarToggleChanged(IInspectable const&, RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    const auto checked = SidebarToggleButton().IsChecked();
    const bool wantOpen = checked && checked.GetBoolean();
    if (wantOpen && !m_sidebarOpen) OpenSidebar(m_activeSidebarTab);
    else if (!wantOpen && m_sidebarOpen) CloseSidebar();
}

void MainWindow::OnSearchButtonClicked(IInspectable const&, RoutedEventArgs const&)
{
    OpenSidebar(::brink::SidebarTab::Search);
}

void MainWindow::OnSidebarTabClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    if (sender == SideOutlineBtn()) SwitchSidebarTab(::brink::SidebarTab::Outline);
    else if (sender == SideThumbsBtn()) SwitchSidebarTab(::brink::SidebarTab::Thumbnails);
    else if (sender == SideSearchBtn()) SwitchSidebarTab(::brink::SidebarTab::Search);
    else if (sender == SideMarksBtn()) SwitchSidebarTab(::brink::SidebarTab::Annotations);
}

void MainWindow::OnSidebarCloseClicked(IInspectable const&, RoutedEventArgs const&)
{
    CloseSidebar();
}

void MainWindow::RefreshOutlineList()
{
    if (!m_sidebarLoaded) return;
    auto list = OutlineListView();
    list.Items().Clear();
    m_displayedOutline.clear();

    auto* s = ActiveSession();
    if (!s || !s->isOpen || !s->outlineLoaded)
    {
        OutlineEmptyText().Text(L"Loading outline...");
        OutlineEmptyText().Visibility(Visibility::Visible);
        return;
    }
    if (s->outline.empty())
    {
        OutlineEmptyText().Text(L"No outline available");
        OutlineEmptyText().Visibility(Visibility::Visible);
        return;
    }

    OutlineEmptyText().Visibility(Visibility::Collapsed);
    m_displayedOutline = s->outline;
    for (size_t i = 0; i < m_displayedOutline.size(); ++i)
    {
        const auto& item = m_displayedOutline[i];
        Grid row;
        row.Padding(ThicknessHelper::FromLengths(static_cast<double>(std::min<uint32_t>(item.depth, 6) * 14 + 4), 4, 4, 4));
        row.Tag(box_value(static_cast<uint32_t>(i)));

        TextBlock tb;
        tb.Text(Utf8ToWide(item.title));
        tb.FontSize(12);
        tb.TextTrimming(TextTrimming::CharacterEllipsis);
        row.Children().Append(tb);

        if (item.pageIndex >= 0)
        {
            TextBlock pg;
            pg.Text(winrt::to_hstring(item.pageIndex + 1));
            pg.FontSize(11);
            pg.Opacity(0.5);
            pg.HorizontalAlignment(HorizontalAlignment::Right);
            row.Children().Append(pg);
        }
        list.Items().Append(row);
    }
}

void MainWindow::OnOutlineItemClicked(IInspectable const&, ItemClickEventArgs const& args)
{
    if (auto row = args.ClickedItem().try_as<Grid>())
    {
        const uint32_t idx = unbox_value<uint32_t>(row.Tag());
        if (idx < m_displayedOutline.size() && m_displayedOutline[idx].pageIndex >= 0)
        {
            JumpToPage(static_cast<uint32_t>(m_displayedOutline[idx].pageIndex), m_displayedOutline[idx].destYPt, true);
        }
    }
}

void MainWindow::RefreshThumbnailsGrid()
{
    if (!m_sidebarLoaded) return;
    auto grid = ThumbnailsGridView();
    grid.Items().Clear();
    m_thumbnailImages.clear();

    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    s->thumbPending.clear();
    s->thumbLoaded.clear();

    const uint32_t count = s->metadata.pageCount;
    for (uint32_t i = 0; i < count; ++i)
    {
        StackPanel card;
        card.Width(112);
        card.Spacing(3);
        card.Padding(ThicknessHelper::FromUniformLength(4));
        card.Tag(box_value(i));

        Border frame;
        frame.Width(104);
        frame.Height(134);
        frame.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
        frame.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 248, 248, 250)));
        frame.BorderThickness(ThicknessHelper::FromUniformLength(1));
        frame.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(40, 0, 0, 0)));

        Image img;
        img.Stretch(Stretch::Uniform);
        frame.Child(img);

        TextBlock num;
        num.Text(winrt::to_hstring(i + 1));
        num.FontSize(11);
        num.Opacity(0.7);
        num.HorizontalAlignment(HorizontalAlignment::Center);

        card.Children().Append(frame);
        card.Children().Append(num);
        m_thumbnailImages[i] = img;
        grid.Items().Append(card);
    }
}

void MainWindow::OnThumbnailContainerChanging(ListViewBase const&, ContainerContentChangingEventArgs const& args)
{
    if (args.InRecycleQueue()) return;
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    if (auto card = args.Item().try_as<StackPanel>())
    {
        const uint32_t pageIdx = unbox_value<uint32_t>(card.Tag());
        if (s->thumbLoaded.find(pageIdx) == s->thumbLoaded.end() &&
            s->thumbPending.find(pageIdx) == s->thumbPending.end())
        {
            s->thumbPending.insert(pageIdx);
            s->worker->RequestThumbnail(s->docId, pageIdx, 144);
        }
    }
}

void MainWindow::ApplyThumbnailPixels(uint32_t pageIndex, const ::brink::PixelBuffer& pixels)
{
    auto it = m_thumbnailImages.find(pageIndex);
    if (it == m_thumbnailImages.end() || !it->second || pixels.Empty()) return;

    try
    {
        winrt::Windows::Storage::Streams::DataWriter writer;
        writer.WriteBytes(winrt::array_view<const uint8_t>(pixels.bgra.data(), pixels.bgra.data() + pixels.bgra.size()));
        auto buf = writer.DetachBuffer();
        auto sb = winrt::Windows::Graphics::Imaging::SoftwareBitmap::CreateCopyFromBuffer(
            buf,
            winrt::Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
            static_cast<int32_t>(pixels.width),
            static_cast<int32_t>(pixels.height),
            winrt::Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied);
        winrt::Microsoft::UI::Xaml::Media::Imaging::SoftwareBitmapSource src;
        src.SetBitmapAsync(sb);
        it->second.Source(src);
    }
    catch (...)
    {
    }
}

void MainWindow::OnThumbnailItemClicked(IInspectable const&, ItemClickEventArgs const& args)
{
    if (auto card = args.ClickedItem().try_as<StackPanel>())
    {
        const uint32_t pageIdx = unbox_value<uint32_t>(card.Tag());
        JumpToPage(pageIdx, 0.0f, true);
    }
}

void MainWindow::OnSearchTextChanged(IInspectable const&, TextChangedEventArgs const&)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || !m_sidebarLoaded) return;

    const std::string query = WideToUtf8(std::wstring(SearchInputBox().Text().c_str()));
    s->searchQuery = query;
    s->searchMatches.clear();
    s->activeSearchIndex = -1;
    s->searchScannedPages = 0;
    s->searchFinished = false;
    m_renderer->ClearSearchHighlights();

    if (query.empty())
    {
        s->worker->CancelSearch();
        s->searchInProgress = false;
        RefreshSearchResultsList();
        RequestRender();
        return;
    }

    s->searchInProgress = true;
    s->activeSearchId = s->worker->RequestSearch(s->docId, query);
    RefreshSearchResultsList();
    RequestRender();
}

void MainWindow::OnSearchBoxKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
{
    if (args.Key() == VirtualKey::Enter)
    {
        const auto shiftState = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift);
        const bool shiftDown = (shiftState & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                               Windows::UI::Core::CoreVirtualKeyStates::Down;
        NavigateSearch(shiftDown ? -1 : 1);
        args.Handled(true);
    }
    else if (args.Key() == VirtualKey::Escape)
    {
        CloseSidebar();
        args.Handled(true);
    }
}

void MainWindow::OnSearchPrevClicked(IInspectable const&, RoutedEventArgs const&) { NavigateSearch(-1); }
void MainWindow::OnSearchNextClicked(IInspectable const&, RoutedEventArgs const&) { NavigateSearch(1); }

void MainWindow::NavigateSearch(int delta)
{
    auto* s = ActiveSession();
    if (!s || s->searchMatches.empty()) return;
    const int32_t count = static_cast<int32_t>(s->searchMatches.size());
    s->activeSearchIndex = (s->activeSearchIndex + delta + count) % count;

    const auto& m = s->searchMatches[static_cast<size_t>(s->activeSearchIndex)];
    m_renderer->SetSearchHighlights(s->searchMatches, s->activeSearchIndex);
    JumpToPage(m.pageIndex, m.focusRect.y0, true);
    if (m_sidebarLoaded)
    {
        SearchResultsListView().SelectedIndex(s->activeSearchIndex);
        SearchResultsListView().ScrollIntoView(SearchResultsListView().SelectedItem());
        wchar_t buf[64]{};
        swprintf_s(buf, L"%d / %d matches", s->activeSearchIndex + 1, count);
        SearchStatusText().Text(buf);
    }
    RequestRender();
}

void MainWindow::RefreshSearchResultsList()
{
    if (!m_sidebarLoaded) return;
    auto list = SearchResultsListView();
    list.Items().Clear();

    auto* s = ActiveSession();
    if (!s || s->searchQuery.empty())
    {
        SearchStatusText().Text(L"");
        return;
    }

    wchar_t status[96]{};
    if (s->searchMatches.empty())
    {
        swprintf_s(status, s->searchFinished ? L"No matches" : L"Searching (%u/%u)...", s->searchScannedPages, s->metadata.pageCount);
    }
    else
    {
        swprintf_s(status, L"%d / %zu matches%s", s->activeSearchIndex + 1, s->searchMatches.size(), s->searchFinished ? L"" : L"...");
    }
    SearchStatusText().Text(status);

    for (const auto& m : s->searchMatches)
    {
        StackPanel item;
        item.Spacing(2);
        item.Padding(ThicknessHelper::FromLengths(2, 4, 2, 4));
        TextBlock pg;
        pg.Text(L"Page " + winrt::to_hstring(m.pageIndex + 1));
        pg.FontSize(11);
        pg.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        TextBlock snip;
        snip.Text(Utf8ToWide(m.snippet));
        snip.FontSize(11);
        snip.Opacity(0.8);
        snip.TextWrapping(TextWrapping::Wrap);
        snip.MaxLines(2);
        item.Children().Append(pg);
        item.Children().Append(snip);
        list.Items().Append(item);
    }
    if (s->activeSearchIndex >= 0 && s->activeSearchIndex < static_cast<int32_t>(s->searchMatches.size()))
    {
        list.SelectedIndex(s->activeSearchIndex);
    }
}

void MainWindow::OnSearchResultSelected(IInspectable const&, SelectionChangedEventArgs const&)
{
    if (!m_sidebarLoaded) return;
    auto* s = ActiveSession();
    if (!s) return;
    const int32_t idx = SearchResultsListView().SelectedIndex();
    if (idx < 0 || idx >= static_cast<int32_t>(s->searchMatches.size()) || idx == s->activeSearchIndex) return;
    s->activeSearchIndex = idx;
    const auto& m = s->searchMatches[static_cast<size_t>(idx)];
    m_renderer->SetSearchHighlights(s->searchMatches, s->activeSearchIndex);
    JumpToPage(m.pageIndex, m.focusRect.y0, true);
    RequestRender();
}

void MainWindow::RefreshAnnotationsList()
{
    if (!m_sidebarLoaded) return;
    auto list = AnnotationsListView();
    list.Items().Clear();
    m_displayedMarkups.clear();

    auto* s = ActiveSession();
    if (!s || !s->isOpen)
    {
        AnnotationsEmptyText().Visibility(Visibility::Visible);
        return;
    }

    m_displayedMarkups = s->annotations->GetAllMarkupSummaries();
    m_lastAnnotationsSidebarRev = s->annotations->Revision();
    if (m_displayedMarkups.empty())
    {
        AnnotationsEmptyText().Visibility(Visibility::Visible);
        return;
    }
    AnnotationsEmptyText().Visibility(Visibility::Collapsed);

    for (size_t i = 0; i < m_displayedMarkups.size(); ++i)
    {
        const auto& m = m_displayedMarkups[i];
        Grid row;
        row.Padding(ThicknessHelper::FromLengths(6, 5, 4, 5));
        row.ColumnSpacing(6);
        row.Tag(box_value(static_cast<uint32_t>(i)));
        ColumnDefinition c0, c1, c2;
        c0.Width(GridLengthHelper::Auto());
        c1.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        c2.Width(GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(c0);
        row.ColumnDefinitions().Append(c1);
        row.ColumnDefinitions().Append(c2);

        winrt::Microsoft::UI::Xaml::Shapes::Ellipse dot;
        dot.Width(10);
        dot.Height(10);
        dot.Fill(SolidColorBrush(ToWinUiColor(m.color)));
        dot.VerticalAlignment(VerticalAlignment::Center);
        Grid::SetColumn(dot, 0);

        StackPanel info;
        TextBlock title;
        title.Text(MarkupKindLabel(m.kind) + L"  •  p." + winrt::to_hstring(m.pageIndex + 1));
        title.FontSize(11);
        title.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        TextBlock preview;
        preview.Text(Utf8ToWide(m.previewText));
        preview.FontSize(11);
        preview.Opacity(0.75);
        preview.TextTrimming(TextTrimming::CharacterEllipsis);
        info.Children().Append(title);
        info.Children().Append(preview);
        Grid::SetColumn(info, 1);

        Button delBtn;
        delBtn.Width(24);
        delBtn.Height(24);
        delBtn.Padding(ThicknessHelper::FromUniformLength(0));
        FontIcon icon;
        icon.Glyph(L"\xE74D");
        icon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        icon.FontSize(11);
        delBtn.Content(icon);
        const auto kind = m.kind;
        const uint64_t id = m.id;
        delBtn.Click([weak = get_weak(), kind, id](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                if (auto* sess = self->ActiveSession())
                {
                    sess->annotations->RemoveMarkup(kind, id);
                    self->UpdateTabHeader(*sess);
                    self->RefreshUndoDirtyUi();
                    self->RefreshAnnotationsList();
                    self->RequestRender();
                }
            }
        });
        Grid::SetColumn(delBtn, 2);

        row.Children().Append(dot);
        row.Children().Append(info);
        row.Children().Append(delBtn);
        list.Items().Append(row);
    }
}

void MainWindow::OnAnnotationItemClicked(IInspectable const&, ItemClickEventArgs const& args)
{
    if (auto row = args.ClickedItem().try_as<Grid>())
    {
        const uint32_t idx = unbox_value<uint32_t>(row.Tag());
        if (idx < m_displayedMarkups.size())
        {
            JumpToPage(m_displayedMarkups[idx].pageIndex, m_displayedMarkups[idx].anchorYPt, true);
        }
    }
}

// =========================================================================
// Toolbar, Layout & Full-Screen
// =========================================================================

void MainWindow::OnOpenClicked(IInspectable const&, RoutedEventArgs const&) { OpenFilePickerAsync(); }
void MainWindow::OnSaveClicked(IInspectable const&, RoutedEventArgs const&) { TriggerSave(false); }

void MainWindow::SelectTool(::brink::InkTool tool)
{
    m_toolSettings.activeTool = tool;
    if (tool == ::brink::InkTool::Pen) m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Pen;
    else if (tool == ::brink::InkTool::Highlighter) m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Highlighter;

    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    RefreshToolbarUi();
}

void MainWindow::OnToolSelected(IInspectable const& sender, RoutedEventArgs const&)
{
    if (sender == PanToolButton()) SelectTool(::brink::InkTool::Pan);
    else if (sender == PenToolButton()) SelectTool(::brink::InkTool::Pen);
    else if (sender == HighlighterToolButton()) SelectTool(::brink::InkTool::Highlighter);
    else if (sender == StrokeEraserToolButton()) SelectTool(::brink::InkTool::WholeStrokeEraser);
    else if (sender == PrecisionEraserToolButton()) SelectTool(::brink::InkTool::PrecisionEraser);
    else if (sender == TextBoxToolButton()) SelectTool(::brink::InkTool::TextBox);
    else if (sender == StickyNoteToolButton()) SelectTool(::brink::InkTool::StickyNote);
}

void MainWindow::OnColorSwatchClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    int idx = -1;
    if (sender == Swatch0()) idx = 0;
    else if (sender == Swatch1()) idx = 1;
    else if (sender == Swatch2()) idx = 2;
    else if (sender == Swatch3()) idx = 3;
    else if (sender == Swatch4()) idx = 4;
    else if (sender == Swatch5()) idx = 5;
    if (idx < 0 || idx >= 6) return;

    const bool isHighlighter =
        (m_toolSettings.activeTool == ::brink::InkTool::Highlighter) ||
        (m_toolSettings.activeTool == ::brink::InkTool::Pan &&
         m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter);

    if (isHighlighter) m_toolSettings.highlighterColor = kHighlighterColors[static_cast<size_t>(idx)];
    else m_toolSettings.penColor = kPenColors[static_cast<size_t>(idx)];

    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    PersistState();
    RefreshStylePreview();
    StyleFlyout().Hide();
}

void MainWindow::OnWidthPresetClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    int idx = -1;
    if (sender == WidthPreset0()) idx = 0;
    else if (sender == WidthPreset1()) idx = 1;
    else if (sender == WidthPreset2()) idx = 2;
    else if (sender == WidthPreset3()) idx = 3;
    if (idx < 0 || idx >= 4) return;

    if (m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser ||
        m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser)
    {
        m_toolSettings.eraserRadiusPt = kEraserRadiiPt[static_cast<size_t>(idx)];
    }
    else if (m_toolSettings.activeTool == ::brink::InkTool::Highlighter ||
             (m_toolSettings.activeTool == ::brink::InkTool::Pan &&
              m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter))
    {
        m_toolSettings.highlighterWidthPt = kHighlighterWidthsPt[static_cast<size_t>(idx)];
    }
    else
    {
        m_toolSettings.penWidthPt = kPenWidthsPt[static_cast<size_t>(idx)];
    }

    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    PersistState();
    RefreshStylePreview();
    StyleFlyout().Hide();
}

void MainWindow::OnSmartHighlightToggled(IInspectable const&, RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    m_toolSettings.highlighterMode = SmartHighlightSwitch().IsOn()
        ? ::brink::HighlighterMode::SmartText
        : ::brink::HighlighterMode::Freehand;
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    PersistState();
}

void MainWindow::OnPressureToggled(IInspectable const&, RoutedEventArgs const&)
{
    const auto checked = PressureToggleButton().IsChecked();
    m_toolSettings.pressureSensitive = checked && checked.GetBoolean();
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    PersistState();
}

void MainWindow::OnTouchDrawToggled(IInspectable const&, RoutedEventArgs const&)
{
    const auto checked = TouchDrawToggleButton().IsChecked();
    m_toolSettings.drawWithTouchOrMouse = checked && checked.GetBoolean();
    if (m_toolSettings.drawWithTouchOrMouse && m_toolSettings.activeTool == ::brink::InkTool::Pan)
    {
        m_toolSettings.activeTool = (m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter)
            ? ::brink::InkTool::Highlighter
            : ::brink::InkTool::Pen;
    }
    if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    PersistState();
    RefreshToolbarUi();
}

void MainWindow::OnUndoClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (auto* s = ActiveSession(); s && s->annotations && s->annotations->Undo())
    {
        s->transientStatusSuffix.clear();
        UpdateTabHeader(*s);
        RefreshUndoDirtyUi();
        UpdateStatusText();
        if (m_sidebarOpen && m_activeSidebarTab == ::brink::SidebarTab::Annotations) RefreshAnnotationsList();
        RequestRender();
    }
}

void MainWindow::OnRedoClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (auto* s = ActiveSession(); s && s->annotations && s->annotations->Redo())
    {
        s->transientStatusSuffix.clear();
        UpdateTabHeader(*s);
        RefreshUndoDirtyUi();
        UpdateStatusText();
        if (m_sidebarOpen && m_activeSidebarTab == ::brink::SidebarTab::Annotations) RefreshAnnotationsList();
        RequestRender();
    }
}

void MainWindow::SetLayoutMode(::brink::ReadingLayoutMode mode, bool coverOffset)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    const uint32_t anchorPage = m_renderer->CurrentPageIndex(m_viewport->State());
    s->layoutMode = mode;
    s->twoPageCoverOffset = coverOffset;
    m_appState.defaultLayout = mode;
    m_appState.defaultTwoPageCoverOffset = coverOffset;

    m_renderer->SetLayoutMode(mode, coverOffset);
    m_viewport->SetContentSize(m_renderer->ContentWidthPt(), m_renderer->ContentHeightPt());

    const auto& vp = m_viewport->State();
    const float newZoom = (mode == ::brink::ReadingLayoutMode::SinglePageFit)
        ? m_renderer->FitPageZoom(vp.viewportWidthDip, vp.viewportHeightDip, anchorPage)
        : m_renderer->FitWidthZoom(vp.viewportWidthDip);
    const float newY = m_renderer->PageTopYDip(anchorPage, newZoom);
    m_viewport->SetZoomAndScroll(newZoom, 0.0f, newY, false);
    m_inkInput->UpdateViewportState(m_viewport->State());
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    PersistState();
    UpdateStatusText();
    RequestRender();
}

void MainWindow::OnLayoutContinuousClicked(IInspectable const&, RoutedEventArgs const&)
{
    SetLayoutMode(::brink::ReadingLayoutMode::Continuous, CoverOffsetItem().IsChecked());
}

void MainWindow::OnLayoutSinglePageClicked(IInspectable const&, RoutedEventArgs const&)
{
    SetLayoutMode(::brink::ReadingLayoutMode::SinglePageFit, CoverOffsetItem().IsChecked());
}

void MainWindow::OnLayoutTwoPageClicked(IInspectable const&, RoutedEventArgs const&)
{
    SetLayoutMode(::brink::ReadingLayoutMode::TwoPageSpread, CoverOffsetItem().IsChecked());
}

void MainWindow::OnCoverOffsetToggled(IInspectable const&, RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    if (auto* s = ActiveSession(); s && s->isOpen)
    {
        SetLayoutMode(s->layoutMode, CoverOffsetItem().IsChecked());
    }
}

void MainWindow::OnFitWidthClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_renderer->HasDocument()) return;
    const auto& vp = m_viewport->State();
    const float fitZoom = m_renderer->FitWidthZoom(vp.viewportWidthDip);
    m_viewport->ZoomAroundPoint(fitZoom, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
}

void MainWindow::OnFitPageClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_renderer->HasDocument()) return;
    const auto& vp = m_viewport->State();
    const uint32_t cur = m_renderer->CurrentPageIndex(vp);
    const float z = m_renderer->FitPageZoom(vp.viewportWidthDip, vp.viewportHeightDip, cur);
    m_viewport->SetZoomAndScroll(z, 0.0f, m_renderer->PageTopYDip(cur, z), false);
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    RequestRender();
}

void MainWindow::ToggleFullScreen()
{
    m_isFullScreen = !m_isFullScreen;
    try
    {
        auto aw = AppWindow();
        if (aw)
        {
            aw.SetPresenter(m_isFullScreen
                ? winrt::Microsoft::UI::Windowing::AppWindowPresenterKind::FullScreen
                : winrt::Microsoft::UI::Windowing::AppWindowPresenterKind::Default);
        }
    }
    catch (...)
    {
    }
    TitleBarRow().Height(GridLengthHelper::FromPixels(m_isFullScreen ? 0.0 : 40.0));
    TopToolbar().Visibility(m_isFullScreen ? Visibility::Collapsed : Visibility::Visible);
    if (m_isFullScreen && m_sidebarOpen) CloseSidebar();
    UpdateCanvasSize();
}

void MainWindow::OnFullScreenClicked(IInspectable const&, RoutedEventArgs const&)
{
    ToggleFullScreen();
}

void MainWindow::JumpToPage(uint32_t pageIndex, float destYPt, bool animate)
{
    if (!m_renderer->HasDocument()) return;
    const float zoom = m_viewport->State().zoom;
    const float targetY = m_renderer->PageTopYDip(pageIndex, zoom) + destYPt * zoom;
    m_viewport->ScrollToY(targetY, animate);
    if (!animate)
    {
        m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    }
    UpdateStatusText();
    RequestRender();
}

void MainWindow::RefreshToolbarUi()
{
    m_syncingControls = true;
    PanToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Pan);
    PenToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Pen);
    HighlighterToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Highlighter);
    StrokeEraserToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser);
    PrecisionEraserToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser);
    TextBoxToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::TextBox);
    StickyNoteToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::StickyNote);
    PressureToggleButton().IsChecked(m_toolSettings.pressureSensitive);
    TouchDrawToggleButton().IsChecked(m_toolSettings.drawWithTouchOrMouse);
    SmartHighlightSwitch().IsOn(m_toolSettings.highlighterMode == ::brink::HighlighterMode::SmartText);
    m_syncingControls = false;

    RefreshStylePreview();
    RefreshUndoDirtyUi();
}

void MainWindow::RefreshStylePreview()
{
    const bool isEraser =
        m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser ||
        m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser;
    const bool isHighlighter =
        (m_toolSettings.activeTool == ::brink::InkTool::Highlighter) ||
        (m_toolSettings.activeTool == ::brink::InkTool::Pan &&
         m_toolSettings.lastInkKind == ::brink::InkStrokeKind::Highlighter);

    const auto& palette = isHighlighter ? kHighlighterColors : kPenColors;
    SwatchDot0().Fill(SolidColorBrush(ToWinUiColor(palette[0])));
    SwatchDot1().Fill(SolidColorBrush(ToWinUiColor(palette[1])));
    SwatchDot2().Fill(SolidColorBrush(ToWinUiColor(palette[2])));
    SwatchDot3().Fill(SolidColorBrush(ToWinUiColor(palette[3])));
    SwatchDot4().Fill(SolidColorBrush(ToWinUiColor(palette[4])));
    SwatchDot5().Fill(SolidColorBrush(ToWinUiColor(palette[5])));

    wchar_t widthBuf[32]{};
    if (isEraser)
    {
        FlyoutHeaderText().Text(L"Eraser Size");
        StyleColorDot().Fill(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 140, 140, 150)));
        swprintf_s(widthBuf, L"%.0f pt", m_toolSettings.eraserRadiusPt * 2.0f);
    }
    else if (isHighlighter)
    {
        FlyoutHeaderText().Text(L"Highlighter Color");
        StyleColorDot().Fill(SolidColorBrush(ToWinUiColor(m_toolSettings.highlighterColor)));
        swprintf_s(widthBuf, L"%.0f pt", m_toolSettings.highlighterWidthPt);
    }
    else
    {
        FlyoutHeaderText().Text(L"Pen Color");
        StyleColorDot().Fill(SolidColorBrush(ToWinUiColor(m_toolSettings.penColor)));
        swprintf_s(widthBuf, L"%.1f pt", m_toolSettings.penWidthPt);
    }
    StyleWidthText().Text(widthBuf);
}

void MainWindow::RefreshUndoDirtyUi()
{
    auto* s = ActiveSession();
    if (!s || !s->annotations)
    {
        UndoButton().IsEnabled(false);
        RedoButton().IsEnabled(false);
        UnsavedDot().Visibility(Visibility::Collapsed);
        return;
    }
    UndoButton().IsEnabled(s->annotations->CanUndo());
    RedoButton().IsEnabled(s->annotations->CanRedo());
    UnsavedDot().Visibility(s->annotations->IsDirty() ? Visibility::Visible : Visibility::Collapsed);
}

// =========================================================================
// Saving
// =========================================================================

void MainWindow::TriggerSave(bool forceSaveAsCopy)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || s->saveInProgress) return;
    if (forceSaveAsCopy)
    {
        SaveCopyPickerAsync();
        return;
    }
    if (s->hasDigitalSignatures)
    {
        ShowSignatureSaveDialogAsync(s->sessionId);
        return;
    }
    BeginSaveToPath(*s, s->filePath, false);
}

void MainWindow::BeginSaveToPath(::brink::DocumentSession& session, const std::wstring& targetPath, bool saveAsCopy)
{
    if (!session.worker || !session.annotations || targetPath.empty() || session.saveInProgress) return;
    session.saveInProgress = true;
    session.transientStatusSuffix = L"Saving...";
    if (session.sessionId == m_activeSessionId)
    {
        SaveButton().IsEnabled(false);
        UpdateStatusText();
    }

    ::brink::SaveRequest req{};
    req.targetPath = targetPath;
    req.saveAsCopy = saveAsCopy;
    req.payload = saveAsCopy
        ? session.annotations->BuildFullCopyPayload()
        : session.annotations->BuildSavePayload();
    session.worker->RequestSave(session.docId, std::move(req));
}

winrt::fire_and_forget MainWindow::ShowSignatureSaveDialogAsync(uint64_t sessionId)
{
    auto weakThis = get_weak();
    ContentDialog dlg;
    dlg.XamlRoot(RootGrid().XamlRoot());
    dlg.Title(box_value(L"Digitally Signed PDF"));
    dlg.Content(box_value(
        L"This PDF contains a digital signature (/Sig). Saving edits directly into this file "
        L"may invalidate existing signatures. Would you like to save a copy instead?"));
    dlg.PrimaryButtonText(L"Save a Copy");
    dlg.SecondaryButtonText(L"Save Anyway");
    dlg.CloseButtonText(L"Cancel");
    dlg.DefaultButton(ContentDialogButton::Primary);

    const auto result = co_await dlg.ShowAsync();
    auto self = weakThis.get();
    if (!self) co_return;
    auto* s = self->FindSession(sessionId);
    if (!s) co_return;

    if (result == ContentDialogResult::Primary) self->SaveCopyPickerAsync();
    else if (result == ContentDialogResult::Secondary) self->BeginSaveToPath(*s, s->filePath, false);
}

winrt::fire_and_forget MainWindow::SaveCopyPickerAsync()
{
    auto* s = ActiveSession();
    if (!s || s->filePath.empty()) co_return;
    const uint64_t sid = s->sessionId;
    auto weakThis = get_weak();

    Windows::Storage::Pickers::FileSavePicker picker;
    picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::DocumentsLibrary);
    auto pdfExts = single_threaded_vector<hstring>({ L".pdf" });
    picker.FileTypeChoices().Insert(L"PDF Document", pdfExts);

    std::filesystem::path orig(s->filePath);
    picker.SuggestedFileName(orig.stem().wstring() + L" - Annotated");

    HWND hwnd = nullptr;
    if (auto wn = this->try_as<IWindowNative>()) wn->get_WindowHandle(&hwnd);
    if (hwnd) picker.as<IInitializeWithWindow>()->Initialize(hwnd);

    auto file = co_await picker.PickSaveFileAsync();
    if (file)
    {
        if (auto strong = weakThis.get())
        {
            if (auto* target = strong->FindSession(sid))
            {
                strong->BeginSaveToPath(*target, file.Path().c_str(), true);
            }
        }
    }
}

winrt::fire_and_forget MainWindow::OpenFilePickerAsync()
{
    auto weakThis = get_weak();
    Windows::Storage::Pickers::FileOpenPicker picker;
    picker.FileTypeFilter().Append(L".pdf");
    picker.SuggestedStartLocation(Windows::Storage::Pickers::PickerLocationId::DocumentsLibrary);

    HWND hwnd = nullptr;
    if (auto wn = this->try_as<IWindowNative>()) wn->get_WindowHandle(&hwnd);
    if (hwnd) picker.as<IInitializeWithWindow>()->Initialize(hwnd);

    auto file = co_await picker.PickSingleFileAsync();
    if (file)
    {
        if (auto strong = weakThis.get()) strong->OpenFile(file.Path().c_str());
    }
}

void MainWindow::OnRootDragOver(IInspectable const&, DragEventArgs const& args)
{
    args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
}

void MainWindow::OnRootDrop(IInspectable const&, DragEventArgs const& args)
{
    auto weakThis = get_weak();
    auto dataView = args.DataView();
    if (!dataView.Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems())) return;

    [](winrt::weak_ref<MainWindow> weak, Windows::ApplicationModel::DataTransfer::DataPackageView view) -> winrt::fire_and_forget
    {
        auto items = co_await view.GetStorageItemsAsync();
        for (auto const& item : items)
        {
            if (auto file = item.try_as<Windows::Storage::StorageFile>())
            {
                std::wstring path = file.Path().c_str();
                if (path.size() >= 4)
                {
                    if (auto strong = weak.get()) strong->OpenFile(path);
                }
            }
        }
    }(weakThis, dataView);
}

void MainWindow::OnRootKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
{
    // Don't steal single-key shortcuts while typing inside a TextBox.
    auto focused = FocusManager::GetFocusedElement(RootGrid().XamlRoot());
    const bool inTextBox = (focused && focused.try_as<TextBox>() != nullptr);

    const auto ctrlState = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control);
    const bool ctrlDown = (ctrlState & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                          Windows::UI::Core::CoreVirtualKeyStates::Down;
    const auto shiftState = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift);
    const bool shiftDown = (shiftState & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                           Windows::UI::Core::CoreVirtualKeyStates::Down;

    const auto key = args.Key();

    if (key == VirtualKey::F11)
    {
        ToggleFullScreen();
        args.Handled(true);
        return;
    }
    if (key == VirtualKey::Escape && m_isFullScreen)
    {
        ToggleFullScreen();
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::O)
    {
        OpenFilePickerAsync();
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::T)
    {
        OnAddTabClicked(DocumentTabs(), nullptr);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::W)
    {
        RequestCloseSession(m_activeSessionId);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::Tab && m_sessions.size() > 1)
    {
        size_t idx = 0;
        for (; idx < m_sessions.size(); ++idx)
        {
            if (m_sessions[idx]->sessionId == m_activeSessionId) break;
        }
        const size_t next = shiftDown
            ? ((idx + m_sessions.size() - 1) % m_sessions.size())
            : ((idx + 1) % m_sessions.size());
        SwitchToSession(m_sessions[next]->sessionId);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::B)
    {
        OnSidebarToggleClicked(nullptr, nullptr);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::F)
    {
        OpenSidebar(::brink::SidebarTab::Search);
        args.Handled(true);
        return;
    }

    if (inTextBox || !m_renderer->HasDocument()) return;

    if (ctrlDown && key == VirtualKey::C)
    {
        CopySelectionToClipboard();
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::S)
    {
        TriggerSave(shiftDown);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::Z)
    {
        if (shiftDown) OnRedoClicked(nullptr, nullptr);
        else OnUndoClicked(nullptr, nullptr);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::Y)
    {
        OnRedoClicked(nullptr, nullptr);
        args.Handled(true);
        return;
    }

    if (!ctrlDown)
    {
        if (key == VirtualKey::Escape) { SelectTool(::brink::InkTool::Pan); args.Handled(true); return; }
        if (key == VirtualKey::P) { SelectTool(::brink::InkTool::Pen); args.Handled(true); return; }
        if (key == VirtualKey::H)
        {
            if (auto* s = ActiveSession(); s && s->selection.valid)
            {
                HighlightCurrentSelection();
            }
            else
            {
                SelectTool(::brink::InkTool::Highlighter);
            }
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::E)
        {
            SelectTool(shiftDown ? ::brink::InkTool::PrecisionEraser : ::brink::InkTool::WholeStrokeEraser);
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::T) { SelectTool(::brink::InkTool::TextBox); args.Handled(true); return; }
        if (key == VirtualKey::N) { SelectTool(::brink::InkTool::StickyNote); args.Handled(true); return; }
    }

    const auto& vp = m_viewport->State();
    const float centerX = vp.viewportWidthDip * 0.5f;
    const float centerY = vp.viewportHeightDip * 0.5f;

    if (ctrlDown && (key == VirtualKey::Add || static_cast<int>(key) == 187))
    {
        m_viewport->ZoomAroundPoint(vp.zoom * 1.2f, centerX, centerY);
        args.Handled(true);
    }
    else if (ctrlDown && (key == VirtualKey::Subtract || static_cast<int>(key) == 189))
    {
        m_viewport->ZoomAroundPoint(vp.zoom / 1.2f, centerX, centerY);
        args.Handled(true);
    }
    else if (ctrlDown && (key == VirtualKey::Number0 || key == VirtualKey::NumberPad0))
    {
        OnFitWidthClicked(nullptr, nullptr);
        args.Handled(true);
    }
    else if (key == VirtualKey::PageDown || key == VirtualKey::Space)
    {
        m_viewport->ScrollBy(0.0f, vp.viewportHeightDip * 0.85f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::PageUp)
    {
        m_viewport->ScrollBy(0.0f, -vp.viewportHeightDip * 0.85f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::Home)
    {
        m_viewport->ScrollToY(0.0f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::End)
    {
        const float maxY = std::max(0.0f, m_renderer->ContentHeightPt() * vp.zoom - vp.viewportHeightDip);
        m_viewport->ScrollToY(maxY, true);
        args.Handled(true);
    }
}

void MainWindow::RequestRender()
{
    if (!m_canvasReady) return;
    bool expected = false;
    if (!m_renderScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;

    auto weakThis = get_weak();
    m_dispatcher.TryEnqueue(
        Microsoft::UI::Dispatching::DispatcherQueuePriority::High,
        [weakThis]()
        {
            if (auto strong = weakThis.get())
            {
                strong->m_renderScheduled.store(false, std::memory_order_release);
                strong->RenderFrame();
            }
        });
}

void MainWindow::RenderFrame()
{
    if (!m_canvasReady || !m_graphics->IsReady()) return;
    m_renderer->Render(*m_graphics, m_viewport->State());
}

void MainWindow::UpdateStatusText()
{
    if (!m_renderer || !m_renderer->HasDocument())
    {
        if (m_lastStatusTotal != 0)
        {
            m_lastStatusPage = 0;
            m_lastStatusTotal = 0;
            m_lastStatusZoomPct = -1;
            m_lastStatusCacheTenthsMb = -1;
            m_lastStatusSuffix.clear();
            StatusText().Text(L"");
        }
        return;
    }

    const auto* s = ActiveSession();
    const std::wstring suffix = s ? s->transientStatusSuffix : std::wstring{};

    const auto& vp = m_viewport->State();
    const uint32_t curPage = m_renderer->CurrentPageIndex(vp) + 1;
    const uint32_t totalPages = m_renderer->PageCount();
    const int zoomPct = static_cast<int>(std::lround((vp.zoom / 1.333333f) * 100.0f));
    const int cacheTenthsMb = static_cast<int>(std::lround(
        (static_cast<double>(m_renderer->GpuCacheBytes()) / (1024.0 * 1024.0)) * 10.0));

    if (curPage == m_lastStatusPage &&
        totalPages == m_lastStatusTotal &&
        zoomPct == m_lastStatusZoomPct &&
        cacheTenthsMb == m_lastStatusCacheTenthsMb &&
        suffix == m_lastStatusSuffix)
    {
        return;
    }

    m_lastStatusPage = curPage;
    m_lastStatusTotal = totalPages;
    m_lastStatusZoomPct = zoomPct;
    m_lastStatusCacheTenthsMb = cacheTenthsMb;
    m_lastStatusSuffix = suffix;

    wchar_t buf[256]{};
    if (suffix.empty())
    {
        swprintf_s(buf, L"Page %u/%u • %d%% • %.1f MB",
            curPage, totalPages, zoomPct, static_cast<double>(cacheTenthsMb) / 10.0);
    }
    else
    {
        swprintf_s(buf, L"%s • Page %u/%u • %d%%",
            suffix.c_str(), curPage, totalPages, zoomPct);
    }
    StatusText().Text(buf);
}

} // namespace winrt::brink::implementation
