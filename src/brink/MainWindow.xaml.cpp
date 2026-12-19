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
#include <shobjidl.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")

// IDataTransferManagerInterop (not always exposed in minimal Windows SDK headers)
#ifndef __IDataTransferManagerInterop_INTERFACE_DEFINED__
#define __IDataTransferManagerInterop_INTERFACE_DEFINED__
MIDL_INTERFACE("3A3DCD6C-3EAB-43DC-BCDE-45671CE800C8")
IDataTransferManagerInterop : public IUnknown
{
public:
    virtual HRESULT STDMETHODCALLTYPE GetForWindow(HWND appWindow, REFIID riid, void** dataTransferManager) = 0;
    virtual HRESULT STDMETHODCALLTYPE ShowShareUIForWindow(HWND appWindow) = 0;
};
#endif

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
    case ::brink::MarkupKind::Shape: return L"Shape";
    default: return L"Markup";
    }
}

std::wstring FormatFileSizeCompact(uint64_t bytes)
{
    if (bytes == 0) return L"";
    wchar_t buf[32]{};
    if (bytes < 1024ull) swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
    else if (bytes < 1024ull * 1024ull) swprintf_s(buf, L"%.0f KB", static_cast<double>(bytes) / 1024.0);
    else swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return buf;
}

std::wstring FormatRelativeTime(int64_t unixSec)
{
    if (unixSec <= 0) return L"";
    const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t diff = std::max<int64_t>(0, now - unixSec);
    if (diff < 60) return L"Just now";
    if (diff < 3600) return std::to_wstring(diff / 60) + L"m ago";
    if (diff < 86400) return std::to_wstring(diff / 3600) + L"h ago";
    return std::to_wstring(diff / 86400) + L"d ago";
}

// Rich palette covering grayscale, reds/oranges/yellows, greens/blues/purples, earth & pastels.
constexpr std::array<::brink::InkColor, 20> kRichInkPalette = {{
    { 0.10f, 0.10f, 0.12f, 1.0f }, // Ink Black
    { 0.42f, 0.45f, 0.50f, 1.0f }, // Slate Gray
    { 0.72f, 0.75f, 0.80f, 1.0f }, // Cool Silver
    { 0.96f, 0.96f, 0.98f, 1.0f }, // Paper White
    { 0.86f, 0.15f, 0.15f, 1.0f }, // Crimson
    { 0.92f, 0.35f, 0.05f, 1.0f }, // Burnt Orange
    { 0.96f, 0.62f, 0.04f, 1.0f }, // Amber
    { 0.98f, 0.84f, 0.14f, 1.0f }, // Sunflower
    { 0.09f, 0.64f, 0.29f, 1.0f }, // Forest Green
    { 0.05f, 0.58f, 0.53f, 1.0f }, // Teal
    { 0.02f, 0.52f, 0.78f, 1.0f }, // Ocean Blue
    { 0.11f, 0.36f, 1.00f, 1.0f }, // Cobalt Blue
    { 0.49f, 0.23f, 0.93f, 1.0f }, // Violet
    { 0.86f, 0.15f, 0.47f, 1.0f }, // Magenta
    { 0.57f, 0.25f, 0.05f, 1.0f }, // Umber
    { 0.70f, 0.53f, 0.35f, 1.0f }, // Sand
    { 0.99f, 0.65f, 0.65f, 1.0f }, // Pastel Rose
    { 0.99f, 0.91f, 0.54f, 1.0f }, // Pastel Lemon
    { 0.53f, 0.94f, 0.67f, 1.0f }, // Pastel Mint
    { 0.58f, 0.77f, 0.99f, 1.0f }  // Pastel Sky
}};

constexpr std::array<::brink::InkColor, 10> kRichHighlighterPalette = {{
    { 1.00f, 0.91f, 0.22f, 0.48f }, // Classic Yellow
    { 0.29f, 0.87f, 0.50f, 0.44f }, // Mint Green
    { 0.22f, 0.74f, 0.97f, 0.44f }, // Sky Blue
    { 0.96f, 0.45f, 0.71f, 0.44f }, // Rose Pink
    { 0.98f, 0.57f, 0.24f, 0.44f }, // Peach Orange
    { 0.75f, 0.52f, 0.99f, 0.44f }, // Lavender
    { 0.99f, 0.42f, 0.42f, 0.42f }, // Coral Red
    { 0.37f, 0.92f, 0.83f, 0.42f }, // Aqua
    { 0.85f, 0.97f, 0.34f, 0.44f }, // Lime
    { 0.70f, 0.73f, 0.78f, 0.40f }  // Soft Gray
}};

constexpr uint8_t kPlumR = 91, kPlumG = 53, kPlumB = 102;      // #5B3566
constexpr uint8_t kTealR = 38, kTealG = 89, kTealB = 94;       // #26595E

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

    m_verticalTabs = m_appState.verticalTabs;
    m_renderer->SetDarkPaperEnabled(m_appState.darkPaperInDarkMode);
    ApplyThemeAndChromeColors();

    // Start with one clean tab ready to accept a PDF drop or Ctrl+O.
    CreateSession(L"New Tab");
    if (m_verticalTabs)
    {
        ApplyVerticalTabsMode(true, true);
    }
    PopulateRecentFilesUi();
    RefreshToolbarUi();

    VisibilityChanged([this](IInspectable const&, WindowVisibilityChangedEventArgs const& args)
    {
        if (!m_renderer || !m_renderer->HasDocument()) return;
        if (!args.Visible())
        {
            m_renderer->ReleaseGpuResources();
            if (m_graphics) m_graphics->Trim();
            for (auto& s : m_sessions)
            {
                if (s && s->worker) s->worker->RequestTrimCache(0);
            }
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
        StopReadAloudSpeech();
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

    // Apply crisp custom icon generated from brink.svg to window, taskbar, and Alt+Tab.
    try
    {
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0)
        {
            std::filesystem::path iconPath = std::filesystem::path(exePath).parent_path() / L"Assets" / L"brink.ico";
            if (std::filesystem::exists(iconPath))
            {
                if (auto aw = AppWindow())
                {
                    aw.SetIcon(iconPath.wstring());
                }
            }
        }
    }
    catch (...)
    {
    }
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
    auto grid = RecentFilesGrid();
    grid.Children().Clear();
    if (m_appState.recentFiles.empty())
    {
        RecentFilesSection().Visibility(Visibility::Collapsed);
        return;
    }
    RecentFilesSection().Visibility(Visibility::Visible);

    const size_t limit = std::min<size_t>(12, m_appState.recentFiles.size());
    for (size_t i = 0; i < limit; ++i)
    {
        const std::wstring path = m_appState.recentFiles[i];
        ::brink::RecentFileMeta meta{};
        ::brink::AppStateStore::TryGetRecentMeta(m_appState, path, meta);

        Button cardBtn;
        cardBtn.HorizontalAlignment(HorizontalAlignment::Stretch);
        cardBtn.VerticalAlignment(VerticalAlignment::Stretch);
        cardBtn.HorizontalContentAlignment(HorizontalAlignment::Stretch);
        cardBtn.VerticalContentAlignment(VerticalAlignment::Center);
        cardBtn.Margin(ThicknessHelper::FromLengths(0, 0, 10, 10));
        cardBtn.Padding(ThicknessHelper::FromLengths(12, 10, 12, 10));
        cardBtn.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
        ToolTipService::SetToolTip(cardBtn, box_value(path));

        Grid inner;
        inner.ColumnSpacing(10);
        ColumnDefinition c0, c1;
        c0.Width(GridLengthHelper::Auto());
        c1.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        inner.ColumnDefinitions().Append(c0);
        inner.ColumnDefinitions().Append(c1);

        Border docBadge;
        docBadge.Width(32);
        docBadge.Height(42);
        docBadge.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
        docBadge.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(26, 220, 38, 38)));
        FontIcon docIcon;
        docIcon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        docIcon.Glyph(L"\xEA90");
        docIcon.FontSize(15);
        docIcon.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 220, 38, 38)));
        docBadge.Child(docIcon);
        Grid::SetColumn(docBadge, 0);

        StackPanel info;
        info.Spacing(2);
        info.VerticalAlignment(VerticalAlignment::Center);

        TextBlock nameBlock;
        nameBlock.Text(FileNameFromPath(path));
        nameBlock.FontSize(12);
        nameBlock.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        nameBlock.TextTrimming(TextTrimming::CharacterEllipsis);

        std::wstring metaLine;
        if (meta.pageCount > 0) metaLine += std::to_wstring(meta.pageCount) + (meta.pageCount == 1 ? L" page" : L" pages");
        if (meta.fileSizeBytes > 0)
        {
            if (!metaLine.empty()) metaLine += L" • ";
            metaLine += FormatFileSizeCompact(meta.fileSizeBytes);
        }
        const std::wstring when = FormatRelativeTime(meta.lastOpenedUnixSec);
        if (!when.empty())
        {
            if (!metaLine.empty()) metaLine += L" • ";
            metaLine += when;
        }
        TextBlock subBlock;
        subBlock.Text(metaLine.empty() ? L"PDF Document" : metaLine);
        subBlock.FontSize(11);
        subBlock.Opacity(0.62);
        subBlock.TextTrimming(TextTrimming::CharacterEllipsis);

        info.Children().Append(nameBlock);
        info.Children().Append(subBlock);
        Grid::SetColumn(info, 1);

        inner.Children().Append(docBadge);
        inner.Children().Append(info);
        cardBtn.Content(inner);

        cardBtn.Click([weak = get_weak(), path](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->OpenFile(path);
            }
        });
        grid.Children().Append(cardBtn);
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
    if (session.dirtyDot)
    {
        session.dirtyDot.Visibility(IsSessionDirty(session) ? Visibility::Visible : Visibility::Collapsed);
    }
}

bool MainWindow::IsSessionDirty(const ::brink::DocumentSession& s) const noexcept
{
    return s.isOpen && ((s.annotations && s.annotations->IsDirty()) || s.hasStructuralOrFormEdits);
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
                        self->UpdateStatusText();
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
                s->hasStructuralOrFormEdits = false;
                s->formFieldsByPage.clear();
                s->formFieldsPending.clear();
                s->annotations->Clear();

                ::brink::AppStateStore::RecordFileOpened(self->m_appState, s->filePath);
                {
                    WIN32_FILE_ATTRIBUTE_DATA fad{};
                    uint64_t fsize = 0;
                    if (GetFileAttributesExW(s->filePath.c_str(), GetFileExInfoStandard, &fad))
                    {
                        fsize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
                    }
                    ::brink::AppStateStore::UpdateRecentMeta(self->m_appState, s->filePath, s->metadata.pageCount, fsize);
                }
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
                        s->hasStructuralOrFormEdits = false;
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
                    self->RefreshUndoDirtyUi();
                    self->UpdateStatusText();
                }

                if (s->closeAfterSave)
                {
                    s->closeAfterSave = false;
                    if (sharedRes->success)
                    {
                        self->FinalizeCloseSession(sid);
                    }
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
                if (sid == self->m_activeSessionId && self->m_barMode == BarMode::ReadAloud &&
                    !self->m_readAloudPlaying && self->m_readAloudSentences.empty() &&
                    shared->pageIndex == self->m_readAloudPage)
                {
                    self->StartReadAloudFrom(shared->pageIndex, 0);
                }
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
                    if (sid == self->m_activeSessionId &&
                        ((self->m_sidebarOpen && self->m_activeSidebarTab == ::brink::SidebarTab::Thumbnails) ||
                         self->m_organizerOpen))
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

    session.worker->SetMilestone4Callbacks(
        // onPageOp
        [weakThis, sid](::brink::PageOpResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::PageOpResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId) return;

                if (!shared->success)
                {
                    s->transientStatusSuffix = L"Page op failed: " + Utf8ToWide(shared->error);
                    if (sid == self->m_activeSessionId) self->UpdateStatusText();
                    return;
                }

                if (shared->kind == ::brink::PageOpKind::Extract)
                {
                    s->transientStatusSuffix = L"Extracted " + std::to_wstring(shared->pageIndices.size()) + L" page(s)";
                    if (sid == self->m_activeSessionId) self->UpdateStatusText();
                    return;
                }

                // Sync AnnotationStore coordinates/page indices with the structural edit.
                if (shared->kind == ::brink::PageOpKind::Reorder)
                {
                    s->annotations->RemapPages(shared->pageIndices);
                }
                else if (shared->kind == ::brink::PageOpKind::Delete)
                {
                    std::unordered_set<uint32_t> delSet(shared->pageIndices.begin(), shared->pageIndices.end());
                    std::vector<uint32_t> newToOld;
                    for (uint32_t i = 0; i < s->metadata.pageCount; ++i)
                    {
                        if (delSet.find(i) == delSet.end()) newToOld.push_back(i);
                    }
                    s->annotations->RemapPages(newToOld);
                }
                else if (shared->kind == ::brink::PageOpKind::Rotate)
                {
                    for (uint32_t p : shared->pageIndices)
                    {
                        if (p < shared->oldPageSizes.size())
                        {
                            s->annotations->RotatePageAnnotations(
                                p, shared->rotateDeltaCW,
                                shared->oldPageSizes[p].widthPt,
                                shared->oldPageSizes[p].heightPt);
                        }
                    }
                }
                else if (shared->kind == ::brink::PageOpKind::Merge && shared->insertedCount > 0)
                {
                    const uint32_t oldCount = s->metadata.pageCount;
                    const uint32_t insAt = std::min(shared->insertAtIndex, oldCount);
                    std::vector<uint32_t> newToOld;
                    newToOld.reserve(oldCount + shared->insertedCount);
                    for (uint32_t i = 0; i < insAt; ++i) newToOld.push_back(i);
                    for (uint32_t k = 0; k < shared->insertedCount; ++k) newToOld.push_back(::brink::kInvalidPageIndex);
                    for (uint32_t i = insAt; i < oldCount; ++i) newToOld.push_back(i);
                    s->annotations->RemapPages(newToOld);
                }
                else if (shared->kind == ::brink::PageOpKind::Duplicate)
                {
                    std::vector<uint32_t> sorted = shared->pageIndices;
                    std::sort(sorted.begin(), sorted.end());
                    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
                    std::unordered_set<uint32_t> dupSet(sorted.begin(), sorted.end());
                    std::vector<uint32_t> newToOld;
                    for (uint32_t i = 0; i < s->metadata.pageCount; ++i)
                    {
                        newToOld.push_back(i);
                        if (dupSet.count(i)) newToOld.push_back(::brink::kInvalidPageIndex);
                    }
                    s->annotations->RemapPages(newToOld);
                }
                else if (shared->kind == ::brink::PageOpKind::InsertBlank)
                {
                    const uint32_t oldCount = s->metadata.pageCount;
                    const uint32_t insAt = std::min(shared->insertAtIndex, oldCount);
                    std::vector<uint32_t> newToOld;
                    newToOld.reserve(oldCount + 1);
                    for (uint32_t i = 0; i < insAt; ++i) newToOld.push_back(i);
                    newToOld.push_back(::brink::kInvalidPageIndex);
                    for (uint32_t i = insAt; i < oldCount; ++i) newToOld.push_back(i);
                    s->annotations->RemapPages(newToOld);
                }

                s->metadata.pageCount = shared->newPageCount;
                s->metadata.pageSizes = shared->newPageSizes;
                s->hasStructuralOrFormEdits = shared->structureDirty;
                s->textPages.clear();
                s->textPending.clear();
                s->thumbPending.clear();
                s->thumbLoaded.clear();
                s->formFieldsByPage.clear();
                s->formFieldsPending.clear();
                s->searchMatches.clear();
                s->activeSearchIndex = -1;
                s->selection = ::brink::TextSelectionSpan{};
                s->transientStatusSuffix = L"Pages updated";

                self->HideFreeTextEditor();
                self->HideStickyNotePopup();
                self->HideFormFieldEditor();
                self->UpdateTabHeader(*s);

                if (sid == self->m_activeSessionId)
                {
                    self->m_renderer->InvalidateAllPagesAndSetSizes(s->metadata.pageSizes);
                    self->m_viewport->SetContentSize(self->m_renderer->ContentWidthPt(), self->m_renderer->ContentHeightPt());
                    self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
                    self->EnsureFormFieldsForVisiblePages();
                    self->RefreshUndoDirtyUi();
                    self->UpdateStatusText();
                    self->RequestRender();

                    if (self->m_sidebarOpen)
                    {
                        self->SwitchSidebarTab(self->m_activeSidebarTab);
                    }
                    if (self->m_organizerOpen)
                    {
                        self->RefreshPageOrganizerGrid();
                    }
                }
            });
        },
        // onPageWidgets
        [weakThis, sid](::brink::PageWidgetsResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::PageWidgetsResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId) return;

                s->formFieldsPending.erase(shared->pageIndex);
                const bool hasAny = !shared->fields.empty();
                s->formFieldsByPage[shared->pageIndex] = std::move(shared->fields);
                if (sid == self->m_activeSessionId)
                {
                    self->m_renderer->SetPageFormOverlays(shared->pageIndex, s->formFieldsByPage[shared->pageIndex]);
                    if (hasAny) self->RequestRender();
                }
            });
        },
        // onFormUpdate
        [weakThis, sid](::brink::FormUpdateResult&& res)
        {
            auto strong = weakThis.get();
            if (!strong) return;
            auto shared = std::make_shared<::brink::FormUpdateResult>(std::move(res));
            strong->m_dispatcher.TryEnqueue([weakThis, sid, shared]()
            {
                auto self = weakThis.get();
                if (!self) return;
                auto* s = self->FindSession(sid);
                if (!s || shared->docId != s->docId) return;

                if (!shared->success)
                {
                    s->transientStatusSuffix = L"Form error: " + Utf8ToWide(shared->error);
                    if (sid == self->m_activeSessionId) self->UpdateStatusText();
                    return;
                }

                s->hasStructuralOrFormEdits = shared->formsDirty;
                s->formFieldsByPage[shared->pageIndex] = std::move(shared->refreshedPageFields);
                for (uint32_t ap : shared->affectedPages)
                {
                    if (ap != shared->pageIndex)
                    {
                        s->formFieldsByPage.erase(ap);
                        s->formFieldsPending.erase(ap);
                    }
                    if (sid == self->m_activeSessionId)
                    {
                        self->m_renderer->InvalidatePage(ap);
                    }
                }
                if (sid == self->m_activeSessionId)
                {
                    self->m_renderer->SetPageFormOverlays(shared->pageIndex, s->formFieldsByPage[shared->pageIndex]);
                    self->m_renderer->ScheduleVisibleTiles(self->m_viewport->State(), true);
                    self->UpdateTabHeader(*s);
                    self->RefreshUndoDirtyUi();
                    self->UpdateStatusText();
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
        if (auto* prev = ActiveSession(); prev && prev->worker)
        {
            // Keep background tab memory lean while preserving fast switch-back.
            prev->worker->RequestTrimCache(8ull * 1024ull * 1024ull);
        }
        SaveCurrentSessionViewport();
        HideFreeTextEditor();
        HideStickyNotePopup();
        HideFormFieldEditor();
        if (m_organizerOpen) ClosePageOrganizer();
        if (m_barMode == BarMode::ReadAloud) OnExitReadAloudClicked(nullptr, nullptr);
        m_activeSessionId = sessionId;
    }

    auto* s = ActiveSession();
    if (!s) return;

    m_suppressTabSelectionEvent = true;
    if (s->tabItem) DocumentTabs().SelectedItem(s->tabItem);
    m_suppressTabSelectionEvent = false;

    if (!s->isOpen)
    {
        if (m_barMode != BarMode::Reading) SetBarMode(BarMode::Reading);
        m_renderer->ClearDocument();
        m_inkInput->SetActiveStore(s->annotations.get());
        EmptyStatePanel().Visibility(Visibility::Visible);
        PageJumpPanel().Visibility(Visibility::Collapsed);
        SignatureBadgeText().Visibility(Visibility::Collapsed);
        UnsavedDot().Visibility(Visibility::Collapsed);
        PopulateRecentFilesUi();
        RefreshDocumentActionStates();
        UpdateStatusText();
        if (m_verticalTabs) RefreshVerticalTabsList();
        RequestRender();
        return;
    }

    EmptyStatePanel().Visibility(Visibility::Collapsed);
    PageJumpPanel().Visibility(Visibility::Visible);
    SignatureBadgeText().Visibility(s->hasDigitalSignatures ? Visibility::Visible : Visibility::Collapsed);
    RefreshDocumentActionStates();
    if (m_verticalTabs) RefreshVerticalTabsList();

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
    m_renderer->ClearFormOverlays();
    for (const auto& [pg, fields] : s->formFieldsByPage)
    {
        if (!fields.empty()) m_renderer->SetPageFormOverlays(pg, fields);
    }

    m_syncingControls = true;
    LayoutContinuousItem().IsChecked(s->layoutMode == ::brink::ReadingLayoutMode::Continuous);
    LayoutSingleItem().IsChecked(s->layoutMode == ::brink::ReadingLayoutMode::SinglePageFit);
    LayoutTwoPageItem().IsChecked(s->layoutMode == ::brink::ReadingLayoutMode::TwoPageSpread);
    CoverOffsetItem().IsChecked(s->twoPageCoverOffset);
    m_syncingControls = false;

    m_inkInput->UpdateViewportState(m_viewport->State());
    m_renderer->ScheduleVisibleTiles(m_viewport->State(), true);
    EnsureFormFieldsForVisiblePages();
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
    if (s->isOpen && IsSessionDirty(*s))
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
        target->closeAfterSave = true;
        self->BeginSaveToPath(*target, target->filePath, false);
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
            if (s->isOpen && !s->filePath.empty())
            {
                m_closedTabPaths.push_back(s->filePath);
            }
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
    if (doomed && doomed->isOpen && !doomed->filePath.empty())
    {
        m_closedTabPaths.push_back(doomed->filePath);
    }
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
    const auto winId = newWin.AppWindow().Id();
    m_pendingTearOutWindows[winId.Value] = newWin;
    args.NewWindowId(winId);
}

void MainWindow::OnTabTearOutRequested(TabView const&, TabViewTabTearOutRequestedEventArgs const& args)
{
    if (m_sessions.size() <= 1) return;
    auto items = args.Items();
    if (items.size() == 0) return;
    if (auto tab = items[0].try_as<TabViewItem>())
    {
        if (auto* s = FindSessionByTab(tab))
        {
            const uint64_t targetId = args.NewWindowId().Value;
            auto it = m_pendingTearOutWindows.find(targetId);
            if (it != m_pendingTearOutWindows.end())
            {
                auto targetWin = it->second;
                m_pendingTearOutWindows.erase(it);
                if (!s->filePath.empty())
                {
                    winrt::get_self<MainWindow>(targetWin)->OpenFile(s->filePath);
                }
                FinalizeCloseSession(s->sessionId);
            }
            else
            {
                TearOutSessionToNewWindow(s->sessionId);
            }
        }
    }
}

void MainWindow::OnCanvasLoaded(IInspectable const&, RoutedEventArgs const&)
{
    if (m_canvasReady) return;

    auto canvas = DocumentCanvas();
    if (!m_graphics->Initialize(canvas))
    {
        return;
    }

    m_viewport->Initialize(canvas, [this](const ::brink::ViewportState& state, bool settled)
    {
        if (m_inkInput) m_inkInput->UpdateViewportState(state);
        const size_t freedBytes = m_renderer->ScheduleVisibleTiles(state, settled);
        if (freedBytes >= 16ull * 1024ull * 1024ull && m_graphics)
        {
            m_graphics->Trim();
        }
        if (settled)
        {
            EnsureFormFieldsForVisiblePages();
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

    // Middle-mouse drag panning (design.md §4).
    if (deviceType == Microsoft::UI::Input::PointerDeviceType::Mouse &&
        pt.Properties().IsMiddleButtonPressed())
    {
        if (m_viewport) m_viewport->CancelInertia();
        m_midPanActive = true;
        m_midPanPointerId = pt.PointerId();
        m_midPanLastX = pos.X;
        m_midPanLastY = pos.Y;
        DocumentCanvas().CapturePointer(args.Pointer());
        args.Handled(true);
        return;
    }

    // Commit any active inline text editor or form field if clicking outside on the canvas.
    if (m_freeTextEditing) CommitFreeTextEditor();
    if (m_stickyPopupOpen) HideStickyNotePopup();
    if (m_formEditorActive) CommitFormFieldEditor();

    uint32_t pageIdx = 0;
    float pageXPt = 0.0f;
    float pageYPt = 0.0f;
    const bool hitPage = m_renderer->HitTestPage(pos.X, pos.Y, m_viewport->State(), pageIdx, pageXPt, pageYPt);

    if (hitPage && deviceType == Microsoft::UI::Input::PointerDeviceType::Mouse &&
        pt.Properties().IsLeftButtonPressed())
    {
        if (m_toolSettings.activeTool == ::brink::InkTool::Shape)
        {
            m_shapeDragActive = true;
            m_shapeDragPointerId = pt.PointerId();
            m_shapeDragCurrent = ::brink::ShapeAnnot{};
            m_shapeDragCurrent.pageIndex = pageIdx;
            m_shapeDragCurrent.kind = m_toolSettings.shapeKind;
            m_shapeDragCurrent.x0 = m_shapeDragCurrent.x1 = pageXPt;
            m_shapeDragCurrent.y0 = m_shapeDragCurrent.y1 = pageYPt;
            m_shapeDragCurrent.strokeColor = m_toolSettings.shapeColor;
            m_shapeDragCurrent.strokeWidthPt = m_toolSettings.shapeWidthPt;
            m_renderer->SetPreviewShape(true, m_shapeDragCurrent);
            DocumentCanvas().CapturePointer(args.Pointer());
            args.Handled(true);
            return;
        }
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
            // Lightweight AcroForm click hit-test (zero XAML elements until clicked).
            ::brink::FormFieldInfo hitField{};
            if (TryHitTestEditableFormField(pageIdx, pageXPt, pageYPt, hitField))
            {
                if (hitField.kind == ::brink::FormFieldKind::Checkbox ||
                    hitField.kind == ::brink::FormFieldKind::RadioButton)
                {
                    s->worker->RequestSetWidgetValue(s->docId, pageIdx, hitField.widgetIndex, "", true);
                }
                else
                {
                    OpenFormFieldEditor(hitField);
                }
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

    if (m_midPanActive && args.Pointer().PointerId() == m_midPanPointerId)
    {
        const auto pos = args.GetCurrentPoint(DocumentCanvas()).Position();
        const float dx = m_midPanLastX - pos.X;
        const float dy = m_midPanLastY - pos.Y;
        m_midPanLastX = pos.X;
        m_midPanLastY = pos.Y;
        if (m_viewport) m_viewport->ScrollBy(dx, dy, false);
        args.Handled(true);
        return;
    }

    if (m_shapeDragActive && args.Pointer().PointerId() == m_shapeDragPointerId)
    {
        const auto pos = args.GetCurrentPoint(DocumentCanvas()).Position();
        float curX = 0.0f, curY = 0.0f;
        if (m_renderer->CanvasDipToPagePt(m_shapeDragCurrent.pageIndex, pos.X, pos.Y, m_viewport->State(), curX, curY))
        {
            m_shapeDragCurrent.x1 = curX;
            m_shapeDragCurrent.y1 = curY;
            m_renderer->SetPreviewShape(true, m_shapeDragCurrent);
            RequestRender();
        }
        args.Handled(true);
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

    if (m_midPanActive && args.Pointer().PointerId() == m_midPanPointerId)
    {
        m_midPanActive = false;
        DocumentCanvas().ReleasePointerCapture(args.Pointer());
        args.Handled(true);
        return;
    }

    if (m_shapeDragActive && args.Pointer().PointerId() == m_shapeDragPointerId)
    {
        m_shapeDragActive = false;
        DocumentCanvas().ReleasePointerCapture(args.Pointer());
        m_renderer->SetPreviewShape(false, ::brink::ShapeAnnot{});
        const float dist = std::hypot(m_shapeDragCurrent.x1 - m_shapeDragCurrent.x0, m_shapeDragCurrent.y1 - m_shapeDragCurrent.y0);
        if (dist >= 4.0f)
        {
            if (auto* s = ActiveSession(); s && s->isOpen)
            {
                s->annotations->AddShape(m_shapeDragCurrent);
                UpdateTabHeader(*s);
                RefreshUndoDirtyUi();
                if (m_sidebarOpen && m_activeSidebarTab == ::brink::SidebarTab::Annotations) RefreshAnnotationsList();
            }
        }
        RequestRender();
        args.Handled(true);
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
    const uint32_t pid = args.Pointer().PointerId();
    if (m_midPanActive && pid == m_midPanPointerId)
    {
        m_midPanActive = false;
    }
    if (m_shapeDragActive && pid == m_shapeDragPointerId)
    {
        m_shapeDragActive = false;
        m_renderer->SetPreviewShape(false, ::brink::ShapeAnnot{});
        RequestRender();
    }
    if (m_textDragActive && pid == m_textDragPointerId)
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

        Grid wrapper;
        RowDefinition wr0, wr1;
        wr0.Height(GridLengthHelper::Auto());
        wr1.Height(GridLengthHelper::Auto());
        wrapper.RowDefinitions().Append(wr0);
        wrapper.RowDefinitions().Append(wr1);
        wrapper.RowSpacing(4);

        // Floating micro format strip anchored above the box (3 colors, A-/A+, Bold, Italic, Delete)
        Border strip;
        strip.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
        strip.Padding(ThicknessHelper::FromLengths(6, 3, 6, 3));
        strip.BorderThickness(ThicknessHelper::FromUniformLength(1));
        strip.Background(Application::Current().Resources().Lookup(box_value(L"AcrylicBackgroundFillColorDefaultBrush")).try_as<Brush>());
        strip.BorderBrush(Application::Current().Resources().Lookup(box_value(L"CardStrokeColorDefaultBrush")).try_as<Brush>());
        strip.HorizontalAlignment(HorizontalAlignment::Left);

        StackPanel stripRow;
        stripRow.Orientation(Orientation::Horizontal);
        stripRow.Spacing(3);
        stripRow.VerticalAlignment(VerticalAlignment::Center);

        const std::array<::brink::InkColor, 3> quickColors = {{
            { 0.10f, 0.10f, 0.12f, 1.0f },
            { 0.86f, 0.15f, 0.15f, 1.0f },
            { 0.11f, 0.36f, 1.00f, 1.0f }
        }};
        for (const auto& col : quickColors)
        {
            Button cb;
            cb.Width(22);
            cb.Height(22);
            cb.Padding(ThicknessHelper::FromUniformLength(0));
            cb.CornerRadius(CornerRadiusHelper::FromUniformRadius(11));
            cb.Background(SolidColorBrush(ToWinUiColor(col)));
            cb.BorderThickness(ThicknessHelper::FromUniformLength(1));
            cb.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(100, 128, 128, 128)));
            cb.Click([weak, col](IInspectable const&, RoutedEventArgs const&)
            {
                if (auto self = weak.get())
                {
                    self->m_freeTextStyle.textColor = col;
                    if (self->m_freeTextInputBox) self->m_freeTextInputBox.Foreground(SolidColorBrush(ToWinUiColor(col)));
                }
            });
            stripRow.Children().Append(cb);
        }

        auto makeMiniBtn = [](wchar_t const* label, auto&& onClick) -> Button
        {
            Button b;
            b.Content(box_value(label));
            b.Height(24);
            b.MinWidth(24);
            b.Padding(ThicknessHelper::FromLengths(5, 0, 5, 0));
            b.FontSize(11);
            b.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
            b.BorderThickness(ThicknessHelper::FromUniformLength(0));
            b.Click(std::forward<decltype(onClick)>(onClick));
            return b;
        };

        stripRow.Children().Append(makeMiniBtn(L"A-", [weak](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_freeTextStyle.fontSizePt = std::max(7.0f, self->m_freeTextStyle.fontSizePt - 2.0f);
                if (self->m_freeTextInputBox) self->m_freeTextInputBox.FontSize(self->m_freeTextStyle.fontSizePt * self->m_viewport->State().zoom);
            }
        }));
        stripRow.Children().Append(makeMiniBtn(L"A+", [weak](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_freeTextStyle.fontSizePt = std::min(48.0f, self->m_freeTextStyle.fontSizePt + 2.0f);
                if (self->m_freeTextInputBox) self->m_freeTextInputBox.FontSize(self->m_freeTextStyle.fontSizePt * self->m_viewport->State().zoom);
            }
        }));

        Button boldBtn = makeMiniBtn(L"B", [weak](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_freeTextStyle.bold = !self->m_freeTextStyle.bold;
                if (self->m_freeTextInputBox)
                {
                    self->m_freeTextInputBox.FontWeight(self->m_freeTextStyle.bold
                        ? winrt::Microsoft::UI::Text::FontWeights::Bold()
                        : winrt::Microsoft::UI::Text::FontWeights::Normal());
                }
            }
        });
        boldBtn.FontWeight(winrt::Microsoft::UI::Text::FontWeights::Bold());
        stripRow.Children().Append(boldBtn);

        Button italicBtn = makeMiniBtn(L"I", [weak](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_freeTextStyle.italic = !self->m_freeTextStyle.italic;
                if (self->m_freeTextInputBox)
                {
                    self->m_freeTextInputBox.FontStyle(self->m_freeTextStyle.italic
                        ? winrt::Windows::UI::Text::FontStyle::Italic
                        : winrt::Windows::UI::Text::FontStyle::Normal);
                }
            }
        });
        italicBtn.FontStyle(winrt::Windows::UI::Text::FontStyle::Italic);
        stripRow.Children().Append(italicBtn);

        stripRow.Children().Append(makeMiniBtn(L"Delete", [weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnFreeTextDeleteClicked(s, a);
        }));
        stripRow.Children().Append(makeMiniBtn(L"Done", [weak](IInspectable const& s, RoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnFreeTextCommitClicked(s, a);
        }));
        strip.Child(stripRow);
        Grid::SetRow(strip, 0);

        // Transparent editing box with accent border + top-left Move handle
        Grid boxHost;
        Border border;
        border.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
        border.BorderThickness(ThicknessHelper::FromUniformLength(1.5));
        border.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(220, 0, 120, 212)));
        border.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(18, 0, 120, 212)));

        TextBox input;
        input.AcceptsReturn(true);
        input.TextWrapping(TextWrapping::Wrap);
        input.MinWidth(180);
        input.MinHeight(42);
        input.MaxWidth(420);
        input.BorderThickness(ThicknessHelper::FromUniformLength(0));
        input.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        input.FontSize(14);
        input.KeyDown([weak](IInspectable const& s, KeyRoutedEventArgs const& a)
        {
            if (auto self = weak.get()) self->OnFreeTextKeyDown(s, a);
        });
        border.Child(input);

        Border moveHandle;
        moveHandle.Width(20);
        moveHandle.Height(20);
        moveHandle.CornerRadius(CornerRadiusHelper::FromUniformRadius(10));
        moveHandle.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212)));
        moveHandle.HorizontalAlignment(HorizontalAlignment::Left);
        moveHandle.VerticalAlignment(VerticalAlignment::Top);
        moveHandle.Margin(ThicknessHelper::FromLengths(-10, -10, 0, 0));
        FontIcon moveIcon;
        moveIcon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        moveIcon.Glyph(L"\xE7C2");
        moveIcon.FontSize(10);
        moveIcon.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)));
        moveHandle.Child(moveIcon);
        ToolTipService::SetToolTip(moveHandle, box_value(L"Drag to move"));
        moveHandle.PointerPressed([weak, moveHandle](IInspectable const&, PointerRoutedEventArgs const& e)
        {
            auto self = weak.get();
            if (!self) return;
            self->m_freeTextDraggingMove = true;
            const auto p = e.GetCurrentPoint(self->InlineOverlayCanvas()).Position();
            self->m_freeTextMoveStartX = p.X;
            self->m_freeTextMoveStartY = p.Y;
            self->m_freeTextMoveOrigRect = self->m_freeTextRect;
            moveHandle.CapturePointer(e.Pointer());
            e.Handled(true);
        });
        moveHandle.PointerMoved([weak](IInspectable const&, PointerRoutedEventArgs const& e)
        {
            auto self = weak.get();
            if (!self || !self->m_freeTextDraggingMove) return;
            const auto p = e.GetCurrentPoint(self->InlineOverlayCanvas()).Position();
            const float dxDip = p.X - self->m_freeTextMoveStartX;
            const float dyDip = p.Y - self->m_freeTextMoveStartY;
            const float z = std::max(0.1f, self->m_viewport->State().zoom);
            self->m_freeTextRect.x0 = self->m_freeTextMoveOrigRect.x0 + dxDip / z;
            self->m_freeTextRect.y0 = self->m_freeTextMoveOrigRect.y0 + dyDip / z;
            self->m_freeTextRect.x1 = self->m_freeTextMoveOrigRect.x1 + dxDip / z;
            self->m_freeTextRect.y1 = self->m_freeTextMoveOrigRect.y1 + dyDip / z;
            float pl = 0, pt = 0, pw = 0, ph = 0;
            if (self->m_renderer->PageRectDip(self->m_freeTextPage, self->m_viewport->State(), pl, pt, pw, ph))
            {
                Canvas::SetLeft(self->m_freeTextWrapper, std::max(4.0f, pl + self->m_freeTextRect.x0 * z));
                Canvas::SetTop(self->m_freeTextWrapper, std::max(4.0f, pt + self->m_freeTextRect.y0 * z - 36.0f));
            }
            e.Handled(true);
        });
        moveHandle.PointerReleased([weak, moveHandle](IInspectable const&, PointerRoutedEventArgs const& e)
        {
            if (auto self = weak.get()) self->m_freeTextDraggingMove = false;
            moveHandle.ReleasePointerCapture(e.Pointer());
            e.Handled(true);
        });

        boxHost.Children().Append(border);
        boxHost.Children().Append(moveHandle);
        Grid::SetRow(boxHost, 1);

        wrapper.Children().Append(strip);
        wrapper.Children().Append(boxHost);

        m_freeTextWrapper = wrapper;
        m_freeTextBorder = border;
        m_freeTextInputBox = input;
        InlineOverlayCanvas().Children().Append(wrapper);
        m_freeTextLoaded = true;
    }

    m_freeTextEditing = true;
    m_freeTextPage = pageIndex;
    m_freeTextStyle = ::brink::FreeTextAnnot{};
    m_freeTextStyle.textColor = m_toolSettings.penColor;
    m_freeTextStyle.hasBackground = false;
    m_freeTextStyle.fontSizePt = 12.0f;

    if (existingId != 0)
    {
        ::brink::FreeTextAnnot existing{};
        if (s->annotations->TryGetFreeText(existingId, existing))
        {
            m_freeTextIsNew = false;
            m_freeTextId = existing.id;
            m_freeTextRect = existing.rect;
            m_freeTextStyle = existing;
            FreeTextInputBox().Text(Utf8ToWide(existing.text));
        }
    }
    else
    {
        m_freeTextIsNew = true;
        m_freeTextId = 0;
        m_freeTextRect = ::brink::PdfRect{ clickXPt, clickYPt, clickXPt + 200.0f, clickYPt + 54.0f };
        FreeTextInputBox().Text(L"");
    }

    const float zoom = m_viewport->State().zoom;
    m_freeTextInputBox.Foreground(SolidColorBrush(ToWinUiColor(m_freeTextStyle.textColor)));
    m_freeTextInputBox.FontSize(std::clamp(m_freeTextStyle.fontSizePt * zoom, 10.0f, 48.0f));
    m_freeTextInputBox.FontWeight(m_freeTextStyle.bold
        ? winrt::Microsoft::UI::Text::FontWeights::Bold()
        : winrt::Microsoft::UI::Text::FontWeights::Normal());
    m_freeTextInputBox.FontStyle(m_freeTextStyle.italic
        ? winrt::Windows::UI::Text::FontStyle::Italic
        : winrt::Windows::UI::Text::FontStyle::Normal);

    float pl = 0, pt = 0, pw = 0, ph = 0;
    if (m_renderer->PageRectDip(pageIndex, m_viewport->State(), pl, pt, pw, ph))
    {
        Canvas::SetLeft(m_freeTextWrapper, std::max(4.0f, pl + m_freeTextRect.x0 * zoom));
        Canvas::SetTop(m_freeTextWrapper, std::max(4.0f, pt + m_freeTextRect.y0 * zoom - 36.0f));
    }

    m_renderer->SetEditingFreeTextId(m_freeTextId);
    m_freeTextWrapper.Visibility(Visibility::Visible);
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
                ::brink::FreeTextAnnot ft = m_freeTextStyle;
                ft.pageIndex = m_freeTextPage;
                ft.rect = m_freeTextRect;
                ft.text = textUtf8;
                ft.hasBackground = false;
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
                ::brink::FreeTextAnnot ft = m_freeTextStyle;
                ft.rect = m_freeTextRect;
                ft.text = textUtf8;
                s->annotations->UpdateFreeTextFull(m_freeTextId, ft);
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
    m_freeTextDraggingMove = false;
    m_renderer->SetEditingFreeTextId(0);
    if (m_freeTextLoaded && m_freeTextWrapper)
    {
        m_freeTextWrapper.Visibility(Visibility::Collapsed);
        if (!m_stickyPopupOpen && !m_formEditorActive) InlineOverlayCanvas().Visibility(Visibility::Collapsed);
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
        border.Width(256);
        border.CornerRadius(CornerRadiusHelper::FromUniformRadius(8));
        border.BorderThickness(ThicknessHelper::FromUniformLength(1));
        border.Padding(ThicknessHelper::FromUniformLength(12));
        if (auto bg = Application::Current().Resources().TryLookup(box_value(L"AcrylicBackgroundFillColorDefaultBrush")).try_as<Brush>())
            border.Background(bg);
        if (auto br = Application::Current().Resources().TryLookup(box_value(L"CardStrokeColorDefaultBrush")).try_as<Brush>())
            border.BorderBrush(br);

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
        saveBtn.Padding(ThicknessHelper::FromLengths(10, 0, 10, 0));
        saveBtn.FontSize(11);
        if (auto accentStyle = Application::Current().Resources().TryLookup(box_value(L"AccentButtonStyle")).try_as<Style>())
            saveBtn.Style(accentStyle);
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
        if (!m_freeTextEditing && !m_formEditorActive) InlineOverlayCanvas().Visibility(Visibility::Collapsed);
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

    Border panel = Markup::XamlReader::Load(
        L"<Border xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'"
        L" Width='276' BorderThickness='0,0,1,0'"
        L" Background='{ThemeResource LayerFillColorDefaultBrush}'"
        L" BorderBrush='{ThemeResource CardStrokeColorDefaultBrush}' />").as<Border>();
    AutomationProperties::SetAutomationId(panel, L"SidebarPanel");

    Grid root;
    RowDefinition r0, r1;
    r0.Height(GridLengthHelper::FromPixels(38));
    r1.Height(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    root.RowDefinitions().Append(r0);
    root.RowDefinitions().Append(r1);

    // Header switcher row (theme-reactive border brush)
    Grid hdr = Markup::XamlReader::Load(
        L"<Grid xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'"
        L" Padding='6,0,6,0' BorderThickness='0,0,0,1'"
        L" BorderBrush='{ThemeResource CardStrokeColorDefaultBrush}' />").as<Grid>();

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
    m_sideTabsBtn = makeTabBtn(L"Tabs", L"SideTabsBtn", L"Vertical Tabs", ::brink::SidebarTab::Tabs);
    m_sideTabsBtn.Visibility(m_verticalTabs ? Visibility::Visible : Visibility::Collapsed);
    m_sideOutlineBtn = makeTabBtn(L"TOC", L"SideOutlineBtn", L"Table of Contents", ::brink::SidebarTab::Outline);
    m_sideThumbsBtn = makeTabBtn(L"Pages", L"SideThumbsBtn", L"Page Thumbnails", ::brink::SidebarTab::Thumbnails);
    m_sideSearchBtn = makeTabBtn(L"Find", L"SideSearchBtn", L"Search (Ctrl+F)", ::brink::SidebarTab::Search);
    m_sideMarksBtn = makeTabBtn(L"Notes", L"SideMarksBtn", L"Annotations", ::brink::SidebarTab::Annotations);
    tabs.Children().Append(m_sideTabsBtn);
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

    // Panel 0: Vertical Tabs (Arc-style cards + dashed "+ New tab" button)
    Grid tabsPanel;
    tabsPanel.Visibility(Visibility::Collapsed);
    tabsPanel.Padding(ThicknessHelper::FromUniformLength(8));
    RowDefinition tr0, tr1;
    tr0.Height(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    tr1.Height(GridLengthHelper::Auto());
    tabsPanel.RowDefinitions().Append(tr0);
    tabsPanel.RowDefinitions().Append(tr1);

    ScrollViewer tabsScroll;
    StackPanel vTabsList;
    vTabsList.Spacing(6);
    tabsScroll.Content(vTabsList);
    Grid::SetRow(tabsScroll, 0);

    Button newTabBtn;
    newTabBtn.HorizontalAlignment(HorizontalAlignment::Stretch);
    newTabBtn.Height(34);
    newTabBtn.Margin(ThicknessHelper::FromLengths(0, 8, 0, 0));
    newTabBtn.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
    newTabBtn.BorderThickness(ThicknessHelper::FromUniformLength(1));
    newTabBtn.Content(box_value(L"+ New tab"));
    newTabBtn.Click([weak](IInspectable const&, RoutedEventArgs const&)
    {
        if (auto self = weak.get())
        {
            auto* ns = self->CreateSession(L"New Tab");
            self->SwitchToSession(ns->sessionId);
        }
    });
    Grid::SetRow(newTabBtn, 1);

    tabsPanel.Children().Append(tabsScroll);
    tabsPanel.Children().Append(newTabBtn);
    Grid::SetRow(tabsPanel, 1);
    root.Children().Append(tabsPanel);
    m_tabsPanel = tabsPanel;
    m_verticalTabsList = vTabsList;

    // Right-click context menu on Left Panel (design.md §6.3 — consistent Fluent outline icons)
    panel.RightTapped([weak](IInspectable const& sender, RightTappedRoutedEventArgs const& e)
    {
        auto self = weak.get();
        if (!self) return;
        MenuFlyout menu;
        auto addMenuItem = [&](wchar_t const* text, wchar_t const* glyph, auto&& fn)
        {
            MenuFlyoutItem it;
            it.Text(text);
            FontIcon fi;
            fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
            fi.Glyph(glyph);
            it.Icon(fi);
            it.Click(std::forward<decltype(fn)>(fn));
            menu.Items().Append(it);
        };
        addMenuItem(self->m_verticalTabs ? L"Turn off vertical tabs" : L"Turn on vertical tabs", L"\xE8A0",
            [weak](IInspectable const&, RoutedEventArgs const&) {
                if (auto s = weak.get()) s->ApplyVerticalTabsMode(!s->m_verticalTabs, true);
            });
        addMenuItem(L"New tab", L"\xE710",
            [weak](IInspectable const&, RoutedEventArgs const&) {
                if (auto s = weak.get()) { auto* ns = s->CreateSession(L"New Tab"); s->SwitchToSession(ns->sessionId); }
            });
        menu.Items().Append(MenuFlyoutSeparator{});
        addMenuItem(L"Collapse panel", L"\xE76B",
            [weak](IInspectable const&, RoutedEventArgs const&) {
                if (auto s = weak.get()) s->CloseSidebar();
            });
        menu.ShowAt(sender.as<FrameworkElement>(), e.GetPosition(sender.as<UIElement>()));
        e.Handled(true);
    });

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

    // Panel 2: Truly Virtualized Page Thumbnails (explicit ItemsWrapGrid + DataTemplate -> O(1) realized items)
    GridView thumbGrid;
    thumbGrid.Visibility(Visibility::Collapsed);
    thumbGrid.SelectionMode(ListViewSelectionMode::Single);
    thumbGrid.IsItemClickEnabled(true);
    thumbGrid.Padding(ThicknessHelper::FromUniformLength(8));
    thumbGrid.ItemsPanel(Markup::XamlReader::Load(
        L"<ItemsPanelTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
        L"<ItemsWrapGrid Orientation='Horizontal' ItemWidth='120' ItemHeight='166' CacheLength='1.0' />"
        L"</ItemsPanelTemplate>").as<ItemsPanelTemplate>());
    thumbGrid.ItemTemplate(Markup::XamlReader::Load(
        L"<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
        L"<StackPanel Width='112' Spacing='4' Padding='4'>"
        L"<Border Width='104' Height='134' CornerRadius='4' Background='#FFF8F8FA' BorderThickness='1.5' BorderBrush='#28808080'>"
        L"<Image Stretch='Uniform' />"
        L"</Border>"
        L"<TextBlock FontSize='11' Opacity='0.75' HorizontalAlignment='Center' />"
        L"</StackPanel>"
        L"</DataTemplate>").as<DataTemplate>());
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

    Grid searchInputRow;
    searchInputRow.ColumnSpacing(4);
    ColumnDefinition sic0, sic1, sic2;
    sic0.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    sic1.Width(GridLengthHelper::Auto());
    sic2.Width(GridLengthHelper::Auto());
    searchInputRow.ColumnDefinitions().Append(sic0);
    searchInputRow.ColumnDefinitions().Append(sic1);
    searchInputRow.ColumnDefinitions().Append(sic2);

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
    Grid::SetColumn(searchBox, 0);

    Primitives::ToggleButton matchCaseBtn;
    matchCaseBtn.Content(box_value(L"Aa"));
    matchCaseBtn.Width(30);
    matchCaseBtn.Height(30);
    matchCaseBtn.Padding(ThicknessHelper::FromUniformLength(0));
    matchCaseBtn.FontSize(11);
    ToolTipService::SetToolTip(matchCaseBtn, box_value(L"Match case"));
    matchCaseBtn.Click([weak](IInspectable const&, RoutedEventArgs const&)
    {
        if (auto self = weak.get())
        {
            if (auto* sess = self->ActiveSession(); sess && sess->isOpen)
            {
                const auto chk = self->m_searchMatchCaseBtn.IsChecked();
                sess->searchMatchCase = chk && chk.GetBoolean();
                self->OnSearchTextChanged(nullptr, nullptr);
            }
        }
    });
    Grid::SetColumn(matchCaseBtn, 1);

    Button clearSearchBtn;
    clearSearchBtn.Width(28);
    clearSearchBtn.Height(30);
    clearSearchBtn.Padding(ThicknessHelper::FromUniformLength(0));
    FontIcon clrIcon;
    clrIcon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
    clrIcon.Glyph(L"\xE711");
    clrIcon.FontSize(10);
    clearSearchBtn.Content(clrIcon);
    ToolTipService::SetToolTip(clearSearchBtn, box_value(L"Clear search"));
    clearSearchBtn.Click([weak](IInspectable const&, RoutedEventArgs const&)
    {
        if (auto self = weak.get(); self && self->m_searchInputBox) self->m_searchInputBox.Text(L"");
    });
    Grid::SetColumn(clearSearchBtn, 2);

    searchInputRow.Children().Append(searchBox);
    searchInputRow.Children().Append(matchCaseBtn);
    searchInputRow.Children().Append(clearSearchBtn);
    Grid::SetRow(searchInputRow, 0);
    searchGrid.Children().Append(searchInputRow);
    m_searchMatchCaseBtn = matchCaseBtn;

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
    const bool wasOpen = m_sidebarOpen;
    m_sidebarOpen = true;
    SidebarHost().Visibility(Visibility::Visible);
    m_syncingControls = true;
    SidebarToggleButton().IsChecked(true);
    m_syncingControls = false;
    SwitchSidebarTab(tab);
    if (!wasOpen && m_sidebarPanel)
    {
        AnimateElementEntrance(m_sidebarPanel, -24.0f, 0.0f, 180);
    }
    UpdateCanvasSize();
}

void MainWindow::CloseSidebar()
{
    if (!m_sidebarLoaded) return;
    m_sidebarOpen = false;
    SidebarHost().Visibility(Visibility::Collapsed);
    if (m_thumbnailsGridView)
    {
        m_thumbnailsGridView.Items().Clear();
    }
    m_thumbnailImages.clear();
    m_syncingControls = true;
    SidebarToggleButton().IsChecked(false);
    m_syncingControls = false;
    UpdateCanvasSize();
}

void MainWindow::SwitchSidebarTab(::brink::SidebarTab tab)
{
    if (!m_sidebarLoaded) return;
    m_activeSidebarTab = tab;

    if (m_sideTabsBtn) m_sideTabsBtn.IsChecked(tab == ::brink::SidebarTab::Tabs);
    SideOutlineBtn().IsChecked(tab == ::brink::SidebarTab::Outline);
    SideThumbsBtn().IsChecked(tab == ::brink::SidebarTab::Thumbnails);
    SideSearchBtn().IsChecked(tab == ::brink::SidebarTab::Search);
    SideMarksBtn().IsChecked(tab == ::brink::SidebarTab::Annotations);

    if (m_tabsPanel) m_tabsPanel.Visibility(tab == ::brink::SidebarTab::Tabs ? Visibility::Visible : Visibility::Collapsed);
    OutlinePanel().Visibility(tab == ::brink::SidebarTab::Outline ? Visibility::Visible : Visibility::Collapsed);
    ThumbnailsGridView().Visibility(tab == ::brink::SidebarTab::Thumbnails ? Visibility::Visible : Visibility::Collapsed);
    SearchPanel().Visibility(tab == ::brink::SidebarTab::Search ? Visibility::Visible : Visibility::Collapsed);
    AnnotationsPanel().Visibility(tab == ::brink::SidebarTab::Annotations ? Visibility::Visible : Visibility::Collapsed);

    if (tab == ::brink::SidebarTab::Tabs)
    {
        RefreshVerticalTabsList();
        return;
    }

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
    if (sender == m_sideTabsBtn) SwitchSidebarTab(::brink::SidebarTab::Tabs);
    else if (sender == SideOutlineBtn()) SwitchSidebarTab(::brink::SidebarTab::Outline);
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

    // True UI virtualization: store lightweight boxed page indices instead of N eager XAML trees!
    const uint32_t count = s->metadata.pageCount;
    for (uint32_t i = 0; i < count; ++i)
    {
        grid.Items().Append(box_value(i));
    }
}

void MainWindow::OnThumbnailContainerChanging(ListViewBase const&, ContainerContentChangingEventArgs const& args)
{
    auto container = args.ItemContainer().try_as<GridViewItem>();
    if (!container) return;

    auto card = container.ContentTemplateRoot().try_as<StackPanel>();
    if (!card || card.Children().Size() < 2) return;

    auto frame = card.Children().GetAt(0).try_as<Border>();
    auto img = frame ? frame.Child().try_as<Image>() : Image{ nullptr };
    auto num = card.Children().GetAt(1).try_as<TextBlock>();

    if (args.InRecycleQueue())
    {
        if (auto tag = card.Tag())
        {
            m_thumbnailImages.erase(unbox_value<uint32_t>(tag));
        }
        if (img) img.Source(nullptr);
        return;
    }

    if (args.Phase() != 0) return;

    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    uint32_t pageIdx = 0;
    if (auto boxed = args.Item().try_as<winrt::Windows::Foundation::IPropertyValue>())
    {
        pageIdx = boxed.GetUInt32();
    }
    else
    {
        return;
    }

    if (auto oldTag = card.Tag())
    {
        m_thumbnailImages.erase(unbox_value<uint32_t>(oldTag));
    }

    card.Tag(box_value(pageIdx));
    if (num) num.Text(winrt::to_hstring(pageIdx + 1));
    if (frame)
    {
        const uint32_t curPage = (m_renderer && m_viewport) ? m_renderer->CurrentPageIndex(m_viewport->State()) : 0;
        frame.BorderBrush(pageIdx == curPage
            ? SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212))
            : SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(40, 128, 128, 128)));
    }
    if (img)
    {
        img.Source(nullptr);
        m_thumbnailImages[pageIdx] = img;
    }

    s->thumbLoaded.erase(pageIdx);
    if (s->thumbPending.find(pageIdx) == s->thumbPending.end())
    {
        s->thumbPending.insert(pageIdx);
        s->worker->RequestThumbnail(s->docId, pageIdx, 144);
    }
}

void MainWindow::ApplyThumbnailPixels(uint32_t pageIndex, const ::brink::PixelBuffer& pixels)
{
    if (pixels.Empty()) return;

    auto sideIt = m_thumbnailImages.find(pageIndex);
    auto orgIt = m_organizerImages.find(pageIndex);
    const bool hasSide = (sideIt != m_thumbnailImages.end() && sideIt->second);
    const bool hasOrg = (orgIt != m_organizerImages.end() && orgIt->second);
    if (!hasSide && !hasOrg) return;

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
        if (hasSide) sideIt->second.Source(src);
        if (hasOrg) orgIt->second.Source(src);
    }
    catch (...)
    {
    }
}

void MainWindow::OnThumbnailItemClicked(IInspectable const&, ItemClickEventArgs const& args)
{
    if (auto boxed = args.ClickedItem().try_as<winrt::Windows::Foundation::IPropertyValue>())
    {
        JumpToPage(boxed.GetUInt32(), 0.0f, true);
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
    s->activeSearchId = s->worker->RequestSearch(s->docId, query, s->searchMatchCase);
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
        row.Padding(ThicknessHelper::FromLengths(0, 4, 4, 4));
        row.ColumnSpacing(8);
        row.Tag(box_value(static_cast<uint32_t>(i)));
        ColumnDefinition c0, c1, c2;
        c0.Width(GridLengthHelper::Auto());
        c1.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        c2.Width(GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(c0);
        row.ColumnDefinitions().Append(c1);
        row.ColumnDefinitions().Append(c2);

        // Color-coded left accent bar (design.md §3 Notes feed)
        Border accentBar;
        accentBar.Width(4);
        accentBar.CornerRadius(CornerRadiusHelper::FromUniformRadius(2));
        accentBar.VerticalAlignment(VerticalAlignment::Stretch);
        accentBar.Background(SolidColorBrush(ToWinUiColor(m.color)));
        Grid::SetColumn(accentBar, 0);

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

        row.Children().Append(accentBar);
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
    else if (sender == EraserToolButton())
    {
        if (m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser)
            SelectTool(::brink::InkTool::PrecisionEraser);
        else
            SelectTool(::brink::InkTool::WholeStrokeEraser);
    }
    else if (sender == ShapesToolButton()) SelectTool(::brink::InkTool::Shape);
    else if (sender == TextBoxToolButton()) SelectTool(::brink::InkTool::TextBox);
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

    m_syncingControls = true;
    LayoutContinuousItem().IsChecked(mode == ::brink::ReadingLayoutMode::Continuous);
    LayoutSingleItem().IsChecked(mode == ::brink::ReadingLayoutMode::SinglePageFit);
    LayoutTwoPageItem().IsChecked(mode == ::brink::ReadingLayoutMode::TwoPageSpread);
    CoverOffsetItem().IsChecked(coverOffset);
    m_syncingControls = false;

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
    TitleBarRow().Height(GridLengthHelper::FromPixels(m_isFullScreen ? 0.0 : 38.0));
    ToolbarRow().Height(GridLengthHelper::FromPixels(m_isFullScreen ? 0.0 : 42.0));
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
    EraserToolButton().IsChecked(
        m_toolSettings.activeTool == ::brink::InkTool::WholeStrokeEraser ||
        m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser);
    ShapesToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::Shape);
    TextBoxToolButton().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::TextBox);
    TouchDrawToggleButton().IsChecked(m_toolSettings.drawWithTouchOrMouse);

    EraserModeIcon().Glyph(
        m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser ? L"\xED60" : L"\xE75C");
    WholeEraserMenuItem().IsChecked(m_toolSettings.activeTool != ::brink::InkTool::PrecisionEraser);
    PrecisionEraserMenuItem().IsChecked(m_toolSettings.activeTool == ::brink::InkTool::PrecisionEraser);

    ThemeSystemBtn().IsChecked(m_appState.themeMode == ::brink::AppThemeMode::System);
    ThemeLightBtn().IsChecked(m_appState.themeMode == ::brink::AppThemeMode::Light);
    ThemeDarkBtn().IsChecked(m_appState.themeMode == ::brink::AppThemeMode::Dark);
    DarkPaperSwitch().IsOn(m_appState.darkPaperInDarkMode);
    m_syncingControls = false;

    RefreshDocumentActionStates();
    RefreshStylePreview();
    RefreshUndoDirtyUi();
}

void MainWindow::RefreshStylePreview()
{
    PenNibFillPath().Fill(SolidColorBrush(ToWinUiColor(m_toolSettings.penColor)));
    HighlighterChiselFillPath().Fill(SolidColorBrush(ToWinUiColor(m_toolSettings.highlighterColor)));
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
    UnsavedDot().Visibility(IsSessionDirty(*s) ? Visibility::Visible : Visibility::Collapsed);
    if (m_verticalTabs) RefreshVerticalTabsList();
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
    const bool inTextBox = (focused && (focused.try_as<TextBox>() != nullptr || focused.try_as<PasswordBox>() != nullptr));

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
    if (ctrlDown && shiftDown && key == VirtualKey::O)
    {
        OnOrganizePagesClicked(nullptr, nullptr);
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::O)
    {
        OpenFilePickerAsync();
        args.Handled(true);
        return;
    }
    if (ctrlDown && shiftDown && key == VirtualKey::T)
    {
        ReopenLastClosedTab();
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
        if (m_renderer && m_renderer->HasDocument())
        {
            OpenSidebar(::brink::SidebarTab::Search);
        }
        args.Handled(true);
        return;
    }
    if (ctrlDown && key == VirtualKey::G)
    {
        if (m_renderer && m_renderer->HasDocument() && PageJumpPanel().Visibility() == Visibility::Visible)
        {
            PageJumpBox().Focus(FocusState::Programmatic);
            PageJumpBox().SelectAll();
        }
        args.Handled(true);
        return;
    }
    if (key == VirtualKey::Escape && m_organizerOpen)
    {
        ClosePageOrganizer();
        args.Handled(true);
        return;
    }
    if (key == VirtualKey::Escape && m_formEditorActive)
    {
        HideFormFieldEditor();
        args.Handled(true);
        return;
    }

    if (inTextBox || !m_renderer->HasDocument() || m_organizerOpen) return;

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
    if (ctrlDown && key == VirtualKey::P)
    {
        TriggerPrintActiveFile();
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
        if (key == VirtualKey::Escape)
        {
            if (m_barMode == BarMode::ReadAloud)
            {
                OnExitReadAloudClicked(nullptr, nullptr);
            }
            else if (m_barMode == BarMode::Markup)
            {
                OnExitMarkupModeClicked(nullptr, nullptr);
            }
            else if (auto* s = ActiveSession(); s && s->selection.valid)
            {
                s->selection = ::brink::TextSelectionSpan{};
                m_renderer->ClearTextSelection();
                RequestRender();
            }
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::P) { SetBarMode(BarMode::Markup); SelectTool(::brink::InkTool::Pen); args.Handled(true); return; }
        if (key == VirtualKey::S) { SetBarMode(BarMode::Markup); SelectTool(::brink::InkTool::Shape); args.Handled(true); return; }
        if (key == VirtualKey::H)
        {
            if (auto* s = ActiveSession(); s && s->selection.valid)
            {
                HighlightCurrentSelection();
            }
            else
            {
                SetBarMode(BarMode::Markup);
                SelectTool(::brink::InkTool::Highlighter);
            }
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::E)
        {
            SetBarMode(BarMode::Markup);
            SelectTool(shiftDown ? ::brink::InkTool::PrecisionEraser : ::brink::InkTool::WholeStrokeEraser);
            args.Handled(true);
            return;
        }
        if (key == VirtualKey::T) { SetBarMode(BarMode::Markup); SelectTool(::brink::InkTool::TextBox); args.Handled(true); return; }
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
    else if (key == VirtualKey::PageDown || (key == VirtualKey::Space && !shiftDown))
    {
        m_viewport->ScrollBy(0.0f, vp.viewportHeightDip * 0.85f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::PageUp || (key == VirtualKey::Space && shiftDown))
    {
        m_viewport->ScrollBy(0.0f, -vp.viewportHeightDip * 0.85f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::Down)
    {
        m_viewport->ScrollBy(0.0f, 120.0f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::Up)
    {
        m_viewport->ScrollBy(0.0f, -120.0f, true);
        args.Handled(true);
    }
    else if (key == VirtualKey::Right)
    {
        if (m_renderer->LayoutMode() == ::brink::ReadingLayoutMode::SinglePageFit)
        {
            const uint32_t cur = m_renderer->CurrentPageIndex(vp);
            if (cur + 1 < m_renderer->PageCount()) JumpToPage(cur + 1, 0.0f, true);
        }
        else
        {
            m_viewport->ScrollBy(100.0f, 0.0f, true);
        }
        args.Handled(true);
    }
    else if (key == VirtualKey::Left)
    {
        if (m_renderer->LayoutMode() == ::brink::ReadingLayoutMode::SinglePageFit)
        {
            const uint32_t cur = m_renderer->CurrentPageIndex(vp);
            if (cur > 0) JumpToPage(cur - 1, 0.0f, true);
        }
        else
        {
            m_viewport->ScrollBy(-100.0f, 0.0f, true);
        }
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
        PageJumpPanel().Visibility(Visibility::Collapsed);
        m_lastStatusPage = 0;
        m_lastStatusTotal = 0;
        m_lastStatusZoomPct = -1;
        return;
    }

    const auto& vp = m_viewport->State();
    const uint32_t curPage = m_renderer->CurrentPageIndex(vp) + 1;
    const uint32_t totalPages = m_renderer->PageCount();
    const int zoomPct = static_cast<int>(std::lround((vp.zoom / 1.333333f) * 100.0f));

    if (curPage == m_lastStatusPage && totalPages == m_lastStatusTotal && zoomPct == m_lastStatusZoomPct)
    {
        return;
    }

    m_lastStatusPage = curPage;
    m_lastStatusTotal = totalPages;
    m_lastStatusZoomPct = zoomPct;

    PageJumpPanel().Visibility(Visibility::Visible);
    if (auto focused = Input::FocusManager::GetFocusedElement(RootGrid().XamlRoot()); focused != PageJumpBox())
    {
        PageJumpBox().Text(winrt::to_hstring(curPage));
    }
    PageCountText().Text(L"of " + winrt::to_hstring(totalPages));
    ZoomPercentText().Text(winrt::to_hstring(zoomPct) + L"%");
}

// =========================================================================
// Milestone 4: Deferred Virtualized Page Organizer (0 elements until opened)
// =========================================================================

void MainWindow::OnOrganizePagesClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_organizerOpen)
    {
        ClosePageOrganizer();
    }
    else
    {
        OpenPageOrganizer();
    }
}

void MainWindow::OpenPageOrganizer()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    if (m_freeTextEditing) CommitFreeTextEditor();
    if (m_stickyPopupOpen) HideStickyNotePopup();
    if (m_formEditorActive) CommitFormFieldEditor();
    if (m_activeToolFlyout) { m_activeToolFlyout.Hide(); m_activeToolFlyout = nullptr; }
    try { OptionsFlyout().Hide(); } catch (...) {}

    if (!m_organizerRoot)
    {
        auto weak = get_weak();

        Grid root = Markup::XamlReader::Load(
            L"<Grid xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'"
            L" Background='{ThemeResource SolidBackgroundFillColorBaseBrush}' />").as<Grid>();
        RowDefinition r0, r1;
        r0.Height(GridLengthHelper::Auto());
        r1.Height(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        root.RowDefinitions().Append(r0);
        root.RowDefinitions().Append(r1);

        // Header toolbar (live theme-reactive brushes + transparent disabled toolbar buttons)
        Border hdrBar = Markup::XamlReader::Load(
            L"<Border xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'"
            L" Padding='12,8,12,8' BorderThickness='0,0,0,1'"
            L" Background='{ThemeResource LayerFillColorDefaultBrush}'"
            L" BorderBrush='{ThemeResource CardStrokeColorDefaultBrush}' />").as<Border>();
        hdrBar.Resources().Insert(box_value(L"ButtonBackgroundDisabled"),
            SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        hdrBar.Resources().Insert(box_value(L"ButtonBorderBrushDisabled"),
            SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));

        Grid hdrGrid;
        hdrGrid.ColumnSpacing(10);
        ColumnDefinition hc0, hc1, hc2;
        hc0.Width(GridLengthHelper::Auto());
        hc1.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        hc2.Width(GridLengthHelper::Auto());
        hdrGrid.ColumnDefinitions().Append(hc0);
        hdrGrid.ColumnDefinitions().Append(hc1);
        hdrGrid.ColumnDefinitions().Append(hc2);

        StackPanel leftPanel;
        leftPanel.Orientation(Orientation::Horizontal);
        leftPanel.Spacing(10);
        leftPanel.VerticalAlignment(VerticalAlignment::Center);

        TextBlock title;
        title.Text(L"Organize Pages");
        title.FontSize(14);
        title.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        title.VerticalAlignment(VerticalAlignment::Center);

        TextBlock countText;
        countText.FontSize(12);
        countText.Opacity(0.7);
        countText.VerticalAlignment(VerticalAlignment::Center);

        TextBlock selText;
        selText.FontSize(12);
        selText.Opacity(0.7);
        selText.VerticalAlignment(VerticalAlignment::Center);

        TextBlock signedText;
        signedText.Text(L"[Signed PDF — modifying invalidates signatures]");
        signedText.FontSize(11);
        signedText.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
        signedText.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 217, 119, 6)));
        signedText.VerticalAlignment(VerticalAlignment::Center);

        leftPanel.Children().Append(title);
        leftPanel.Children().Append(countText);
        leftPanel.Children().Append(selText);
        leftPanel.Children().Append(signedText);
        Grid::SetColumn(leftPanel, 0);

        StackPanel actionPanel;
        actionPanel.Orientation(Orientation::Horizontal);
        actionPanel.Spacing(4);
        actionPanel.HorizontalAlignment(HorizontalAlignment::Center);
        actionPanel.VerticalAlignment(VerticalAlignment::Center);

        auto makeBtn = [](wchar_t const* glyph, wchar_t const* label, auto&& onClick) -> Button
        {
            Button b;
            b.Height(28);
            b.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
            b.FontSize(11);
            b.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
            b.BorderThickness(ThicknessHelper::FromUniformLength(0));
            if (glyph && glyph[0])
            {
                StackPanel sp;
                sp.Orientation(Orientation::Horizontal);
                sp.Spacing(5);
                FontIcon fi;
                fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
                fi.Glyph(glyph);
                fi.FontSize(12);
                TextBlock tb;
                tb.Text(label);
                tb.VerticalAlignment(VerticalAlignment::Center);
                sp.Children().Append(fi);
                sp.Children().Append(tb);
                b.Content(sp);
            }
            else
            {
                b.Content(box_value(label));
            }
            b.Click(std::forward<decltype(onClick)>(onClick));
            return b;
        };

        auto makeIconBtn = [](wchar_t const* glyph, wchar_t const* tip, auto&& onClick) -> Button
        {
            Button b;
            b.Width(32);
            b.Height(28);
            b.Padding(ThicknessHelper::FromUniformLength(0));
            b.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
            b.BorderThickness(ThicknessHelper::FromUniformLength(0));
            FontIcon fi;
            fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
            fi.Glyph(glyph);
            fi.FontSize(13);
            b.Content(fi);
            ToolTipService::SetToolTip(b, box_value(tip));
            winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(b, tip);
            b.Click(std::forward<decltype(onClick)>(onClick));
            return b;
        };

        m_orgMoveLeftBtn = makeIconBtn(L"\xE72B", L"Move left", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerMoveSelected(-1);
        });
        m_orgMoveRightBtn = makeIconBtn(L"\xE72A", L"Move right", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerMoveSelected(1);
        });
        m_orgRotCcwBtn = makeIconBtn(L"\xE7A7", L"Rotate left", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerRotateSelected(-90);
        });
        m_orgRotCwBtn = makeIconBtn(L"\xE7AD", L"Rotate right", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerRotateSelected(90);
        });
        m_orgDeleteBtn = makeIconBtn(L"\xE74D", L"Delete selected", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerDeleteSelected();
        });
        Button blankBtn = makeBtn(L"\xE710", L"Blank", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get())
            {
                auto* sess = self->ActiveSession();
                if (!sess || !sess->isOpen) return;
                const auto sel = self->GetOrganizerSelectedPages();
                const uint32_t insertAt = sel.empty() ? sess->metadata.pageCount : (sel.back() + 1);
                ::brink::PageOpRequest req{};
                req.kind = ::brink::PageOpKind::InsertBlank;
                req.insertAtIndex = insertAt;
                sess->worker->RequestPageOp(sess->docId, std::move(req));
            }
        });
        ToolTipService::SetToolTip(blankBtn, box_value(L"Insert blank page"));
        Button mergeBtn = makeBtn(L"\xE8F4", L"Merge…", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerMergePickerAsync();
        });
        m_orgExtractBtn = makeBtn(L"\xE8A7", L"Extract…", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnOrganizerExtractPickerAsync();
        });

        actionPanel.Children().Append(m_orgMoveLeftBtn);
        actionPanel.Children().Append(m_orgMoveRightBtn);
        actionPanel.Children().Append(m_orgRotCcwBtn);
        actionPanel.Children().Append(m_orgRotCwBtn);
        actionPanel.Children().Append(m_orgDeleteBtn);
        Border sep = Markup::XamlReader::Load(
            L"<Border xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'"
            L" Width='1' Height='16' Margin='4,0,4,0'"
            L" Background='{ThemeResource DividerStrokeColorDefaultBrush}' />").as<Border>();
        actionPanel.Children().Append(sep);
        actionPanel.Children().Append(blankBtn);
        actionPanel.Children().Append(mergeBtn);
        actionPanel.Children().Append(m_orgExtractBtn);
        Grid::SetColumn(actionPanel, 1);

        StackPanel rightPanel;
        rightPanel.Orientation(Orientation::Horizontal);
        rightPanel.Spacing(6);
        rightPanel.VerticalAlignment(VerticalAlignment::Center);

        rightPanel.Children().Append(makeBtn(L"\xE8B3", L"Select all", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get(); self && self->m_organizerGrid) self->m_organizerGrid.SelectAll();
        }));

        Button doneBtn;
        doneBtn.Content(box_value(L"Done"));
        doneBtn.Height(28);
        doneBtn.Padding(ThicknessHelper::FromLengths(16, 0, 16, 0));
        doneBtn.FontSize(12);
        if (auto accentStyle = Application::Current().Resources().TryLookup(box_value(L"AccentButtonStyle")).try_as<Style>())
        {
            doneBtn.Style(accentStyle);
        }
        doneBtn.Click([weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->ClosePageOrganizer();
        });
        rightPanel.Children().Append(doneBtn);
        Grid::SetColumn(rightPanel, 2);

        hdrGrid.Children().Append(leftPanel);
        hdrGrid.Children().Append(actionPanel);
        hdrGrid.Children().Append(rightPanel);
        hdrBar.Child(hdrGrid);
        Grid::SetRow(hdrBar, 0);

        // Truly virtualized drag-and-drop GridView: explicit ItemsWrapGrid + DataTemplate -> O(1) realized cards!
        GridView grid;
        grid.Padding(ThicknessHelper::FromUniformLength(16));
        grid.SelectionMode(ListViewSelectionMode::Extended);
        grid.CanDragItems(true);
        grid.CanReorderItems(true);
        grid.AllowDrop(true);
        grid.IsItemClickEnabled(false);
        grid.ItemsPanel(Markup::XamlReader::Load(
            L"<ItemsPanelTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
            L"<ItemsWrapGrid Orientation='Horizontal' ItemWidth='164' ItemHeight='244' CacheLength='1.0' />"
            L"</ItemsPanelTemplate>").as<ItemsPanelTemplate>());
        grid.ItemTemplate(Markup::XamlReader::Load(
            L"<DataTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
            L"<StackPanel Width='152' Spacing='6' Padding='8'>"
            L"<Border Width='136' Height='170' CornerRadius='6' Background='#FFFAFAFC' BorderThickness='1' BorderBrush='#2D808080'>"
            L"<Image Stretch='Uniform' />"
            L"</Border>"
            L"<TextBlock FontSize='11' FontWeight='SemiBold' Opacity='0.85' HorizontalAlignment='Center' />"
            L"<StackPanel Orientation='Horizontal' HorizontalAlignment='Center' Spacing='4' />"
            L"</StackPanel>"
            L"</DataTemplate>").as<DataTemplate>());
        grid.ContainerContentChanging([weak](ListViewBase const&, ContainerContentChangingEventArgs const& args)
        {
            auto self = weak.get();
            if (!self) return;
            auto container = args.ItemContainer().try_as<GridViewItem>();
            if (!container) return;

            auto card = container.ContentTemplateRoot().try_as<StackPanel>();
            if (!card || card.Children().Size() < 3) return;

            auto frame = card.Children().GetAt(0).try_as<Border>();
            auto img = frame ? frame.Child().try_as<Image>() : Image{ nullptr };
            auto num = card.Children().GetAt(1).try_as<TextBlock>();
            auto cardBtns = card.Children().GetAt(2).try_as<StackPanel>();

            if (args.InRecycleQueue())
            {
                if (auto tag = card.Tag())
                {
                    self->m_organizerImages.erase(unbox_value<uint32_t>(tag));
                }
                if (img) img.Source(nullptr);
                return;
            }

            if (args.Phase() != 0) return;

            auto* sess = self->ActiveSession();
            if (!sess || !sess->isOpen) return;

            uint32_t pageIdx = 0;
            if (auto boxed = args.Item().try_as<winrt::Windows::Foundation::IPropertyValue>())
            {
                pageIdx = boxed.GetUInt32();
            }
            else
            {
                return;
            }

            if (auto oldTag = card.Tag())
            {
                self->m_organizerImages.erase(unbox_value<uint32_t>(oldTag));
            }

            if (cardBtns && cardBtns.Children().Size() == 0)
            {
                auto makeMini = [](wchar_t const* glyph, wchar_t const* tip, auto&& onClick) -> Button
                {
                    Button b;
                    b.Width(28);
                    b.Height(24);
                    b.Padding(ThicknessHelper::FromUniformLength(0));
                    b.CornerRadius(CornerRadiusHelper::FromUniformRadius(4));
                    b.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(20, 128, 128, 128)));
                    b.BorderThickness(ThicknessHelper::FromUniformLength(0));
                    FontIcon fi;
                    fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
                    fi.Glyph(glyph);
                    fi.FontSize(11);
                    b.Content(fi);
                    ToolTipService::SetToolTip(b, box_value(tip));
                    b.Click(std::forward<decltype(onClick)>(onClick));
                    return b;
                };
                cardBtns.Children().Append(makeMini(L"\xE7AD", L"Rotate 90° CW", [weak, card](IInspectable const&, RoutedEventArgs const&) {
                    auto s2 = weak.get();
                    if (!s2 || !card.Tag()) return;
                    if (auto* ss = s2->ActiveSession(); ss && ss->isOpen) {
                        const uint32_t pi = unbox_value<uint32_t>(card.Tag());
                        ::brink::PageOpRequest req{}; req.kind = ::brink::PageOpKind::Rotate; req.pageIndices = { pi }; req.rotateDeltaCW = 90;
                        ss->worker->RequestPageOp(ss->docId, std::move(req));
                    }
                }));
                cardBtns.Children().Append(makeMini(L"\xE8C8", L"Duplicate page", [weak, card](IInspectable const&, RoutedEventArgs const&) {
                    auto s2 = weak.get();
                    if (!s2 || !card.Tag()) return;
                    if (auto* ss = s2->ActiveSession(); ss && ss->isOpen) {
                        const uint32_t pi = unbox_value<uint32_t>(card.Tag());
                        ::brink::PageOpRequest req{}; req.kind = ::brink::PageOpKind::Duplicate; req.pageIndices = { pi };
                        ss->worker->RequestPageOp(ss->docId, std::move(req));
                    }
                }));
                cardBtns.Children().Append(makeMini(L"\xE74D", L"Delete page", [weak, card](IInspectable const&, RoutedEventArgs const&) {
                    auto s2 = weak.get();
                    if (!s2 || !card.Tag()) return;
                    if (auto* ss = s2->ActiveSession(); ss && ss->isOpen && ss->metadata.pageCount > 1) {
                        const uint32_t pi = unbox_value<uint32_t>(card.Tag());
                        ::brink::PageOpRequest req{}; req.kind = ::brink::PageOpKind::Delete; req.pageIndices = { pi };
                        ss->worker->RequestPageOp(ss->docId, std::move(req));
                    }
                }));
            }

            card.Tag(box_value(pageIdx));
            if (num) num.Text(L"Page " + winrt::to_hstring(pageIdx + 1));
            if (frame && pageIdx < sess->metadata.pageSizes.size())
            {
                const auto& ps = sess->metadata.pageSizes[pageIdx];
                wchar_t tipBuf[64]{};
                swprintf_s(tipBuf, L"Page %u • %.1f × %.1f in", pageIdx + 1, ps.widthPt / 72.0f, ps.heightPt / 72.0f);
                ToolTipService::SetToolTip(frame, box_value(tipBuf));
            }
            if (img)
            {
                img.Source(nullptr);
                self->m_organizerImages[pageIdx] = img;
            }

            sess->thumbLoaded.erase(pageIdx);
            if (sess->thumbPending.find(pageIdx) == sess->thumbPending.end())
            {
                sess->thumbPending.insert(pageIdx);
                sess->worker->RequestThumbnail(sess->docId, pageIdx, 180);
            }
        });
        grid.SelectionChanged([weak](IInspectable const&, SelectionChangedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->UpdateOrganizerActionButtons();
            }
        });
        grid.DragItemsCompleted([weak](ListViewBase const&, DragItemsCompletedEventArgs const&)
        {
            if (auto self = weak.get()) self->OnOrganizerDragCompleted();
        });
        Grid::SetRow(grid, 1);

        root.Children().Append(hdrBar);
        root.Children().Append(grid);

        m_organizerRoot = root;
        m_organizerCountText = countText;
        m_organizerSelText = selText;
        m_organizerSignedText = signedText;
        m_organizerGrid = grid;
    }

    PageOrganizerHost().Content(m_organizerRoot);
    PageOrganizerHost().Visibility(Visibility::Visible);
    m_organizerOpen = true;
    RefreshDocumentActionStates();
    RefreshPageOrganizerGrid();
    AnimateElementEntrance(m_organizerRoot, 0.0f, 10.0f, 160);
}

void MainWindow::ClosePageOrganizer()
{
    m_organizerOpen = false;
    if (m_organizerGrid)
    {
        m_organizerGrid.Items().Clear();
    }
    m_organizerImages.clear();
    PageOrganizerHost().Content(nullptr);
    PageOrganizerHost().Visibility(Visibility::Collapsed);
    m_organizerRoot = nullptr;
    m_organizerCountText = nullptr;
    m_organizerSelText = nullptr;
    m_organizerSignedText = nullptr;
    m_organizerGrid = nullptr;
    m_orgMoveLeftBtn = nullptr;
    m_orgMoveRightBtn = nullptr;
    m_orgRotCcwBtn = nullptr;
    m_orgRotCwBtn = nullptr;
    m_orgDeleteBtn = nullptr;
    m_orgExtractBtn = nullptr;
    if (auto* s = ActiveSession(); s && s->isOpen && s->worker)
    {
        s->thumbPending.clear();
        s->thumbLoaded.clear();
        s->worker->RequestTrimCache(16ull * 1024ull * 1024ull);
    }
    RefreshDocumentActionStates();
}

void MainWindow::UpdateOrganizerActionButtons()
{
    if (!m_organizerGrid) return;
    const uint32_t n = m_organizerGrid.SelectedItems().Size();
    if (m_organizerSelText)
    {
        m_organizerSelText.Text(n > 0 ? (std::to_wstring(n) + L" selected") : L"");
    }
    auto* s = ActiveSession();
    const uint32_t total = (s && s->isOpen) ? s->metadata.pageCount : 0;
    const bool hasSel = (n > 0);
    if (m_orgMoveLeftBtn) m_orgMoveLeftBtn.IsEnabled(hasSel && total > 1);
    if (m_orgMoveRightBtn) m_orgMoveRightBtn.IsEnabled(hasSel && total > 1);
    if (m_orgRotCcwBtn) m_orgRotCcwBtn.IsEnabled(hasSel);
    if (m_orgRotCwBtn) m_orgRotCwBtn.IsEnabled(hasSel);
    if (m_orgDeleteBtn) m_orgDeleteBtn.IsEnabled(hasSel && n < total);
    if (m_orgExtractBtn) m_orgExtractBtn.IsEnabled(hasSel);
}

void MainWindow::RefreshPageOrganizerGrid()
{
    if (!m_organizerOpen || !m_organizerGrid) return;
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    m_organizerGrid.Items().Clear();
    m_organizerImages.clear();
    s->thumbPending.clear();
    s->thumbLoaded.clear();

    const uint32_t count = s->metadata.pageCount;
    m_organizerCountText.Text(std::to_wstring(count) + (count == 1 ? L" page" : L" pages"));
    m_organizerSignedText.Visibility(s->hasDigitalSignatures ? Visibility::Visible : Visibility::Collapsed);

    // Lightweight boxed page indices only -> 0 eager XAML cards allocated offscreen!
    for (uint32_t i = 0; i < count; ++i)
    {
        m_organizerGrid.Items().Append(box_value(i));
    }
    UpdateOrganizerActionButtons();
}

std::vector<uint32_t> MainWindow::GetOrganizerSelectedPages() const
{
    std::vector<uint32_t> sel;
    if (!m_organizerGrid) return sel;
    const auto items = m_organizerGrid.SelectedItems();
    for (uint32_t k = 0; k < items.Size(); ++k)
    {
        if (auto boxed = items.GetAt(k).try_as<winrt::Windows::Foundation::IPropertyValue>())
        {
            sel.push_back(boxed.GetUInt32());
        }
    }
    std::sort(sel.begin(), sel.end());
    sel.erase(std::unique(sel.begin(), sel.end()), sel.end());
    return sel;
}

void MainWindow::OnOrganizerRotateSelected(int deltaCW)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    auto sel = GetOrganizerSelectedPages();
    if (sel.empty())
    {
        s->transientStatusSuffix = L"Select page(s) to rotate";
        UpdateStatusText();
        return;
    }
    ::brink::PageOpRequest req{};
    req.kind = ::brink::PageOpKind::Rotate;
    req.pageIndices = std::move(sel);
    req.rotateDeltaCW = deltaCW;
    s->worker->RequestPageOp(s->docId, std::move(req));
}

void MainWindow::OnOrganizerDeleteSelected()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    auto sel = GetOrganizerSelectedPages();
    if (sel.empty()) return;
    if (sel.size() >= s->metadata.pageCount)
    {
        s->transientStatusSuffix = L"Cannot delete all pages";
        UpdateStatusText();
        return;
    }
    ::brink::PageOpRequest req{};
    req.kind = ::brink::PageOpKind::Delete;
    req.pageIndices = std::move(sel);
    s->worker->RequestPageOp(s->docId, std::move(req));
}

void MainWindow::OnOrganizerMoveSelected(int delta)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || s->metadata.pageCount < 2) return;
    auto sel = GetOrganizerSelectedPages();
    if (sel.empty()) return;

    const uint32_t count = s->metadata.pageCount;
    std::vector<uint32_t> order(count);
    for (uint32_t i = 0; i < count; ++i) order[i] = i;

    std::unordered_set<uint32_t> selSet(sel.begin(), sel.end());
    bool moved = false;
    if (delta < 0)
    {
        for (uint32_t i = 1; i < count; ++i)
        {
            if (selSet.count(order[i]) && !selSet.count(order[i - 1]))
            {
                std::swap(order[i], order[i - 1]);
                moved = true;
            }
        }
    }
    else
    {
        for (int i = static_cast<int>(count) - 2; i >= 0; --i)
        {
            if (selSet.count(order[i]) && !selSet.count(order[i + 1]))
            {
                std::swap(order[i], order[i + 1]);
                moved = true;
            }
        }
    }
    if (!moved) return;

    ::brink::PageOpRequest req{};
    req.kind = ::brink::PageOpKind::Reorder;
    req.pageIndices = std::move(order);
    s->worker->RequestPageOp(s->docId, std::move(req));
}

void MainWindow::OnOrganizerDragCompleted()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || !m_organizerGrid) return;

    const uint32_t n = m_organizerGrid.Items().Size();
    if (n != s->metadata.pageCount) return;

    std::vector<uint32_t> newToOld;
    newToOld.reserve(n);
    bool changed = false;
    for (uint32_t i = 0; i < n; ++i)
    {
        if (auto boxed = m_organizerGrid.Items().GetAt(i).try_as<winrt::Windows::Foundation::IPropertyValue>())
        {
            const uint32_t oldIdx = boxed.GetUInt32();
            newToOld.push_back(oldIdx);
            if (oldIdx != i) changed = true;
        }
    }
    if (!changed || newToOld.size() != n) return;

    ::brink::PageOpRequest req{};
    req.kind = ::brink::PageOpKind::Reorder;
    req.pageIndices = std::move(newToOld);
    s->worker->RequestPageOp(s->docId, std::move(req));
}

winrt::fire_and_forget MainWindow::OnOrganizerMergePickerAsync()
{
    auto weak = get_weak();
    auto* s = ActiveSession();
    if (!s || !s->isOpen) co_return;
    const uint64_t sid = s->sessionId;
    const uint64_t docId = s->docId;
    const auto sel = GetOrganizerSelectedPages();
    const uint32_t insertAt = sel.empty() ? s->metadata.pageCount : (sel.back() + 1);

    try
    {
        winrt::Windows::Storage::Pickers::FileOpenPicker picker;
        HWND hwnd = nullptr;
        if (auto native = try_as<IWindowNative>()) native->get_WindowHandle(&hwnd);
        if (hwnd)
        {
            if (auto init = picker.try_as<IInitializeWithWindow>()) init->Initialize(hwnd);
        }
        picker.FileTypeFilter().Append(L".pdf");
        auto file = co_await picker.PickSingleFileAsync();
        auto self = weak.get();
        if (!self || !file) co_return;
        auto* target = self->FindSession(sid);
        if (!target || target->docId != docId) co_return;

        ::brink::PageOpRequest req{};
        req.kind = ::brink::PageOpKind::Merge;
        req.path = file.Path().c_str();
        req.insertAtIndex = insertAt;
        target->worker->RequestPageOp(docId, std::move(req));
    }
    catch (...)
    {
    }
}

winrt::fire_and_forget MainWindow::OnOrganizerExtractPickerAsync()
{
    auto weak = get_weak();
    auto* s = ActiveSession();
    if (!s || !s->isOpen) co_return;
    const uint64_t sid = s->sessionId;
    const uint64_t docId = s->docId;
    auto sel = GetOrganizerSelectedPages();
    if (sel.empty())
    {
        s->transientStatusSuffix = L"Select page(s) to extract";
        UpdateStatusText();
        co_return;
    }

    try
    {
        winrt::Windows::Storage::Pickers::FileSavePicker picker;
        HWND hwnd = nullptr;
        if (auto native = try_as<IWindowNative>()) native->get_WindowHandle(&hwnd);
        if (hwnd)
        {
            if (auto init = picker.try_as<IInitializeWithWindow>()) init->Initialize(hwnd);
        }
        picker.SuggestedFileName(L"extracted");
        winrt::Windows::Foundation::Collections::IVector<winrt::hstring> exts{ winrt::single_threaded_vector<winrt::hstring>() };
        exts.Append(L".pdf");
        picker.FileTypeChoices().Insert(L"PDF Document", exts);
        auto file = co_await picker.PickSaveFileAsync();
        auto self = weak.get();
        if (!self || !file) co_return;
        auto* target = self->FindSession(sid);
        if (!target || target->docId != docId) co_return;

        ::brink::PageOpRequest req{};
        req.kind = ::brink::PageOpKind::Extract;
        req.pageIndices = std::move(sel);
        req.path = file.Path().c_str();
        target->worker->RequestPageOp(docId, std::move(req));
    }
    catch (...)
    {
    }
}

// =========================================================================
// Milestone 4: Lazy AcroForms (no JS/XFA; zero XAML elements until clicked)
// =========================================================================

void MainWindow::EnsureFormFieldsForVisiblePages()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer || !m_viewport) return;

    const auto& vp = m_viewport->State();
    const uint32_t cur = m_renderer->CurrentPageIndex(vp);
    const uint32_t count = s->metadata.pageCount;
    if (count == 0) return;

    const uint32_t start = (cur > 0) ? (cur - 1) : 0;
    const uint32_t end = std::min(cur + 1, count - 1);
    for (uint32_t p = start; p <= end; ++p)
    {
        if (s->formFieldsByPage.find(p) == s->formFieldsByPage.end() &&
            s->formFieldsPending.find(p) == s->formFieldsPending.end())
        {
            s->formFieldsPending.insert(p);
            s->worker->RequestPageWidgets(s->docId, p);
        }
    }
}

bool MainWindow::TryHitTestEditableFormField(
    uint32_t pageIndex,
    float xPt,
    float yPt,
    ::brink::FormFieldInfo& outField) const
{
    const auto* s = ActiveSession();
    if (!s || !s->isOpen) return false;
    auto it = s->formFieldsByPage.find(pageIndex);
    if (it == s->formFieldsByPage.end()) return false;

    for (const auto& f : it->second)
    {
        if (f.IsEditable() && f.rect.Contains(xPt, yPt, 2.0f))
        {
            outField = f;
            return true;
        }
    }
    return false;
}

void MainWindow::OpenFormFieldEditor(const ::brink::FormFieldInfo& field)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    if (!m_formEditorBorder)
    {
        auto weak = get_weak();

        Border border;
        border.CornerRadius(CornerRadiusHelper::FromUniformRadius(3));
        border.BorderThickness(ThicknessHelper::FromUniformLength(1.5));
        border.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212)));
        border.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)));

        TextBox tb;
        tb.BorderThickness(ThicknessHelper::FromUniformLength(0));
        tb.Padding(ThicknessHelper::FromLengths(4, 2, 4, 2));
        tb.FontSize(12);
        tb.KeyDown([weak](IInspectable const&, KeyRoutedEventArgs const& args)
        {
            auto self = weak.get();
            if (!self) return;
            const auto ctrl = Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control);
            const bool ctrlDown = (ctrl & Windows::UI::Core::CoreVirtualKeyStates::Down) ==
                                  Windows::UI::Core::CoreVirtualKeyStates::Down;
            if (args.Key() == VirtualKey::Escape)
            {
                self->HideFormFieldEditor();
                args.Handled(true);
            }
            else if (args.Key() == VirtualKey::Enter && (!self->m_formTextBox.AcceptsReturn() || ctrlDown))
            {
                self->CommitFormFieldEditor();
                args.Handled(true);
            }
        });
        tb.LostFocus([weak](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get(); self && self->m_formEditorActive && !self->m_formEditorIsPassword &&
                self->m_formEditorKind == ::brink::FormFieldKind::Text)
            {
                self->CommitFormFieldEditor();
            }
        });

        PasswordBox pb;
        pb.BorderThickness(ThicknessHelper::FromUniformLength(0));
        pb.Padding(ThicknessHelper::FromLengths(4, 2, 4, 2));
        pb.FontSize(12);
        pb.KeyDown([weak](IInspectable const&, KeyRoutedEventArgs const& args)
        {
            auto self = weak.get();
            if (!self) return;
            if (args.Key() == VirtualKey::Escape)
            {
                self->HideFormFieldEditor();
                args.Handled(true);
            }
            else if (args.Key() == VirtualKey::Enter)
            {
                self->CommitFormFieldEditor();
                args.Handled(true);
            }
        });

        ComboBox cb;
        cb.BorderThickness(ThicknessHelper::FromUniformLength(0));
        cb.HorizontalAlignment(HorizontalAlignment::Stretch);
        cb.VerticalAlignment(VerticalAlignment::Stretch);
        cb.SelectionChanged([weak](IInspectable const&, SelectionChangedEventArgs const&)
        {
            if (auto self = weak.get(); self && self->m_formEditorActive && !self->m_formEditorSyncing)
            {
                self->CommitFormFieldEditor();
            }
        });

        m_formEditorBorder = border;
        m_formTextBox = tb;
        m_formPasswordBox = pb;
        m_formComboBox = cb;
        InlineOverlayCanvas().Children().Append(border);
    }

    m_formEditorActive = true;
    m_formEditorSyncing = true;
    m_formEditorPage = field.pageIndex;
    m_formEditorWidget = field.widgetIndex;
    m_formEditorKind = field.kind;
    m_formEditorIsPassword = field.password;
    m_formEditorExportOptions = field.exportOptions;

    float pl = 0, pt = 0, pw = 0, ph = 0;
    const float zoom = m_viewport->State().zoom;
    const float w = std::max(36.0f, field.rect.Width() * zoom);
    const float h = std::max(22.0f, field.rect.Height() * zoom);
    m_formEditorBorder.Width(w);
    m_formEditorBorder.Height(h);
    if (m_renderer->PageRectDip(field.pageIndex, m_viewport->State(), pl, pt, pw, ph))
    {
        Canvas::SetLeft(m_formEditorBorder, pl + field.rect.x0 * zoom);
        Canvas::SetTop(m_formEditorBorder, pt + field.rect.y0 * zoom);
    }

    if (field.kind == ::brink::FormFieldKind::Text)
    {
        if (field.password)
        {
            m_formPasswordBox.Password(Utf8ToWide(field.value));
            m_formPasswordBox.MaxLength(field.maxLength > 0 ? field.maxLength : 0);
            m_formEditorBorder.Child(m_formPasswordBox);
        }
        else
        {
            m_formTextBox.AcceptsReturn(field.multiline);
            m_formTextBox.TextWrapping(field.multiline ? TextWrapping::Wrap : TextWrapping::NoWrap);
            m_formTextBox.MaxLength(field.maxLength > 0 ? field.maxLength : 0);
            m_formTextBox.Text(Utf8ToWide(field.value));
            m_formTextBox.SelectAll();
            m_formEditorBorder.Child(m_formTextBox);
        }
    }
    else if (field.kind == ::brink::FormFieldKind::ComboBox || field.kind == ::brink::FormFieldKind::ListBox)
    {
        m_formComboBox.Items().Clear();
        int selIdx = -1;
        for (size_t i = 0; i < field.options.size(); ++i)
        {
            m_formComboBox.Items().Append(box_value(Utf8ToWide(field.options[i])));
            const std::string& expVal = (i < field.exportOptions.size()) ? field.exportOptions[i] : field.options[i];
            if (field.value == expVal || field.value == field.options[i]) selIdx = static_cast<int>(i);
        }
        m_formComboBox.SelectedIndex(selIdx);
        m_formEditorBorder.Child(m_formComboBox);
    }

    m_formEditorSyncing = false;
    m_renderer->SetEditingFormWidget(field.pageIndex, field.widgetIndex, true);
    m_formEditorBorder.Visibility(Visibility::Visible);
    InlineOverlayCanvas().Visibility(Visibility::Visible);
    RequestRender();

    if (field.kind == ::brink::FormFieldKind::Text)
    {
        if (field.password) m_formPasswordBox.Focus(FocusState::Programmatic);
        else m_formTextBox.Focus(FocusState::Programmatic);
    }
    else
    {
        m_formComboBox.Focus(FocusState::Programmatic);
    }
}

void MainWindow::CommitFormFieldEditor()
{
    if (!m_formEditorActive) return;
    auto* s = ActiveSession();
    std::string newVal;
    bool valid = true;

    if (m_formEditorKind == ::brink::FormFieldKind::Text)
    {
        newVal = m_formEditorIsPassword
            ? WideToUtf8(std::wstring(m_formPasswordBox.Password().c_str()))
            : WideToUtf8(std::wstring(m_formTextBox.Text().c_str()));
    }
    else if (m_formEditorKind == ::brink::FormFieldKind::ComboBox || m_formEditorKind == ::brink::FormFieldKind::ListBox)
    {
        const int idx = m_formComboBox.SelectedIndex();
        if (idx >= 0)
        {
            if (static_cast<size_t>(idx) < m_formEditorExportOptions.size())
            {
                newVal = m_formEditorExportOptions[static_cast<size_t>(idx)];
            }
            else if (auto str = m_formComboBox.SelectedItem().try_as<winrt::Windows::Foundation::IReference<winrt::hstring>>())
            {
                newVal = WideToUtf8(std::wstring(str.Value().c_str()));
            }
        }
        else
        {
            valid = false;
        }
    }

    const uint32_t pageIdx = m_formEditorPage;
    const uint32_t widgetIdx = m_formEditorWidget;
    HideFormFieldEditor();

    if (valid && s && s->isOpen)
    {
        s->worker->RequestSetWidgetValue(s->docId, pageIdx, widgetIdx, std::move(newVal), false);
    }
}

void MainWindow::HideFormFieldEditor()
{
    m_formEditorActive = false;
    if (m_renderer) m_renderer->SetEditingFormWidget(0, 0, false);
    if (m_formEditorBorder)
    {
        m_formEditorBorder.Visibility(Visibility::Collapsed);
    }
    if (!m_freeTextEditing && !m_stickyPopupOpen)
    {
        InlineOverlayCanvas().Visibility(Visibility::Collapsed);
    }
    RequestRender();
}

// =========================================================================
// Milestone 5: Mode-Swapping Chrome, Theme/Dark Paper, Vertical Tabs,
//              Rich Flyouts, Read Aloud, Context Menus, Share, Print & Props
// =========================================================================

void MainWindow::AnimateElementEntrance(UIElement const& el, float fromX, float fromY, int durationMs)
{
    try
    {
        auto visual = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(el);
        auto comp = visual.Compositor();
        auto ease = comp.CreateCubicBezierEasingFunction({ 0.10f, 0.90f }, { 0.20f, 1.00f });
        const auto dur = std::chrono::milliseconds(durationMs);

        auto opAnim = comp.CreateScalarKeyFrameAnimation();
        opAnim.InsertKeyFrame(0.0f, 0.0f);
        opAnim.InsertKeyFrame(1.0f, 1.0f, ease);
        opAnim.Duration(dur);
        visual.StartAnimation(L"Opacity", opAnim);

        if (std::abs(fromX) > 0.1f || std::abs(fromY) > 0.1f)
        {
            winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(el, true);
            auto trAnim = comp.CreateVector3KeyFrameAnimation();
            trAnim.InsertKeyFrame(0.0f, { fromX, fromY, 0.0f });
            trAnim.InsertKeyFrame(1.0f, { 0.0f, 0.0f, 0.0f }, ease);
            trAnim.Duration(dur);
            visual.StartAnimation(L"Translation", trAnim);
        }
    }
    catch (...) {}
}

void MainWindow::RefreshDocumentActionStates()
{
    auto* s = ActiveSession();
    const bool hasDoc = (s && s->isOpen);
    const bool canvasActive = hasDoc && !m_organizerOpen;

    PageJumpDivider().Visibility(hasDoc ? Visibility::Visible : Visibility::Collapsed);
    if (!hasDoc)
    {
        ZoomPercentText().Text(L"100%");
    }

    SearchButton().IsEnabled(canvasActive);
    ZoomOutButton().IsEnabled(canvasActive);
    ZoomDropdownButton().IsEnabled(canvasActive);
    ZoomInButton().IsEnabled(canvasActive);
    LayoutButton().IsEnabled(canvasActive);
    RotateCwButton().IsEnabled(canvasActive);
    ReadAloudEnterButton().IsEnabled(canvasActive);
    MarkupEnterButton().IsEnabled(canvasActive);
    OrganizePagesButton().IsEnabled(hasDoc);
    ShareButton().IsEnabled(hasDoc);
    OptionsSaveBtn().IsEnabled(hasDoc);
    OptionsSaveAsBtn().IsEnabled(hasDoc);
    OptionsPrintBtn().IsEnabled(hasDoc);
    OptionsPropsBtn().IsEnabled(hasDoc);
}

void MainWindow::SetBarMode(BarMode mode)
{
    const bool changed = (m_barMode != mode);
    if (changed)
    {
        if (m_activeToolFlyout)
        {
            m_activeToolFlyout.Hide();
            m_activeToolFlyout = nullptr;
        }
        try { OptionsFlyout().Hide(); } catch (...) {}
    }
    m_barMode = mode;
    ReadingBarPanel().Visibility(mode == BarMode::Reading ? Visibility::Visible : Visibility::Collapsed);
    MarkupBarPanel().Visibility(mode == BarMode::Markup ? Visibility::Visible : Visibility::Collapsed);
    ReadAloudBarPanel().Visibility(mode == BarMode::ReadAloud ? Visibility::Visible : Visibility::Collapsed);
    ApplyThemeAndChromeColors();
    if (changed)
    {
        if (mode == BarMode::Reading) AnimateElementEntrance(ReadingBarPanel(), 0.0f, 3.0f, 150);
        else if (mode == BarMode::Markup) AnimateElementEntrance(MarkupBarPanel(), 0.0f, 3.0f, 150);
        else if (mode == BarMode::ReadAloud) AnimateElementEntrance(ReadAloudBarPanel(), 0.0f, 3.0f, 150);
    }
    if (m_verticalTabs) RefreshVerticalTabsList();
}

void MainWindow::ApplyThemeAndChromeColors()
{
    ElementTheme targetTheme = ElementTheme::Default;
    if (m_appState.themeMode == ::brink::AppThemeMode::Light) targetTheme = ElementTheme::Light;
    else if (m_appState.themeMode == ::brink::AppThemeMode::Dark) targetTheme = ElementTheme::Dark;
    RootGrid().RequestedTheme(targetTheme);

    const bool isLight = (RootGrid().ActualTheme() == ElementTheme::Light);

    // Sync native Windows 11 title bar caption buttons (Minimize/Maximize/Close) with active theme.
    try
    {
        if (auto aw = AppWindow())
        {
            auto tb = aw.TitleBar();
            const auto fg = isLight
                ? winrt::Windows::UI::ColorHelper::FromArgb(255, 24, 24, 24)
                : winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255);
            const auto inactiveFg = isLight
                ? winrt::Windows::UI::ColorHelper::FromArgb(160, 24, 24, 24)
                : winrt::Windows::UI::ColorHelper::FromArgb(160, 255, 255, 255);
            const auto hoverBg = isLight
                ? winrt::Windows::UI::ColorHelper::FromArgb(20, 0, 0, 0)
                : winrt::Windows::UI::ColorHelper::FromArgb(24, 255, 255, 255);
            const auto pressBg = isLight
                ? winrt::Windows::UI::ColorHelper::FromArgb(34, 0, 0, 0)
                : winrt::Windows::UI::ColorHelper::FromArgb(38, 255, 255, 255);
            tb.ButtonForegroundColor(fg);
            tb.ButtonHoverForegroundColor(fg);
            tb.ButtonPressedForegroundColor(fg);
            tb.ButtonInactiveForegroundColor(inactiveFg);
            tb.ButtonHoverBackgroundColor(hoverBg);
            tb.ButtonPressedBackgroundColor(pressBg);
        }
    }
    catch (...) {}
    if (m_barMode == BarMode::Markup || m_barMode == BarMode::ReadAloud)
    {
        const auto tint = (m_barMode == BarMode::Markup)
            ? winrt::Windows::UI::ColorHelper::FromArgb(255, kPlumR, kPlumG, kPlumB)
            : winrt::Windows::UI::ColorHelper::FromArgb(255, kTealR, kTealG, kTealB);
        const auto white = winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255);
        SolidColorBrush tintBrush(tint);
        SolidColorBrush whiteBrush(white);
        TopToolbar().Background(tintBrush);
        TopToolbar().BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(45, 255, 255, 255)));

        // Seamless active tab + concave fillets + close button tinting
        auto tabRes = DocumentTabs().Resources();
        tabRes.Insert(box_value(L"TabViewItemHeaderBackgroundSelected"), tintBrush);
        tabRes.Insert(box_value(L"TabViewItemHeaderBackgroundSelectedPointerOver"), tintBrush);
        tabRes.Insert(box_value(L"TabViewItemHeaderBackgroundSelectedPressed"), tintBrush);
        tabRes.Insert(box_value(L"TabViewItemHeaderForegroundSelected"), whiteBrush);
        tabRes.Insert(box_value(L"TabViewItemHeaderForegroundSelectedPointerOver"), whiteBrush);
        tabRes.Insert(box_value(L"TabViewItemHeaderCloseButtonForegroundSelected"), whiteBrush);
        tabRes.Insert(box_value(L"TabViewBorderBrush"), tintBrush);

        // Style locked left group cleanly for dark colored surfaces (no sky-blue toggle clashes!)
        SidebarToggleButton().Resources().Insert(box_value(L"ToggleButtonBackgroundChecked"), SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(60, 255, 255, 255)));
        SidebarToggleButton().Resources().Insert(box_value(L"ToggleButtonBackgroundCheckedPointerOver"), SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(74, 255, 255, 255)));
        SidebarToggleButton().Resources().Insert(box_value(L"ToggleButtonBackgroundPointerOver"), SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(36, 255, 255, 255)));
        SearchButton().Resources().Insert(box_value(L"ButtonBackgroundPointerOver"), SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(36, 255, 255, 255)));
        SidebarToggleIcon().Foreground(whiteBrush);
        SearchButtonIcon().Foreground(whiteBrush);
        PageJumpDivider().Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(68, 255, 255, 255)));
        PageJumpBox().Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(38, 255, 255, 255)));
        PageJumpBox().BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(85, 255, 255, 255)));
        PageJumpBox().Foreground(whiteBrush);
        PageCountText().Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(225, 255, 255, 255)));
    }
    else
    {
        // Clear local overrides so XAML {ThemeResource} brushes automatically evaluate in Light OR Dark theme!
        TopToolbar().ClearValue(Border::BackgroundProperty());
        TopToolbar().ClearValue(Border::BorderBrushProperty());
        auto removeIf = [](ResourceDictionary const& rd, wchar_t const* key) {
            auto k = box_value(key);
            if (rd.HasKey(k)) rd.Remove(k);
        };
        auto tabRes = DocumentTabs().Resources();
        removeIf(tabRes, L"TabViewItemHeaderBackgroundSelected");
        removeIf(tabRes, L"TabViewItemHeaderBackgroundSelectedPointerOver");
        removeIf(tabRes, L"TabViewItemHeaderBackgroundSelectedPressed");
        removeIf(tabRes, L"TabViewItemHeaderForegroundSelected");
        removeIf(tabRes, L"TabViewItemHeaderForegroundSelectedPointerOver");
        removeIf(tabRes, L"TabViewItemHeaderCloseButtonForegroundSelected");
        removeIf(tabRes, L"TabViewBorderBrush");

        auto sbRes = SidebarToggleButton().Resources();
        removeIf(sbRes, L"ToggleButtonBackgroundChecked");
        removeIf(sbRes, L"ToggleButtonBackgroundCheckedPointerOver");
        removeIf(sbRes, L"ToggleButtonBackgroundPointerOver");
        removeIf(SearchButton().Resources(), L"ButtonBackgroundPointerOver");
        PageJumpBox().ClearValue(Control::BackgroundProperty());
        PageJumpBox().ClearValue(Control::BorderBrushProperty());
        PageJumpBox().ClearValue(Control::ForegroundProperty());
        PageJumpDivider().ClearValue(Border::BackgroundProperty());
        SidebarToggleIcon().ClearValue(IconElement::ForegroundProperty());
        SearchButtonIcon().ClearValue(IconElement::ForegroundProperty());
        PageCountText().ClearValue(TextBlock::ForegroundProperty());
    }

    // Apply dark paper GPU effect only when toggled on (and dark theme or explicit dark paper).
    if (m_renderer)
    {
        const bool effectiveDarkPaper = m_appState.darkPaperInDarkMode &&
            (m_appState.themeMode == ::brink::AppThemeMode::Dark ||
             (m_appState.themeMode == ::brink::AppThemeMode::System && !isLight));
        m_renderer->SetDarkPaperEnabled(effectiveDarkPaper);
        RequestRender();
    }

    // Refresh active tab visual header selection brush cleanly across all tabs
    for (const auto& sess : m_sessions)
    {
        if (!sess || !sess->tabItem) continue;
        if (sess->sessionId == m_activeSessionId && m_barMode != BarMode::Reading)
        {
            const auto c = (m_barMode == BarMode::Markup)
                ? winrt::Windows::UI::ColorHelper::FromArgb(255, kPlumR, kPlumG, kPlumB)
                : winrt::Windows::UI::ColorHelper::FromArgb(255, kTealR, kTealG, kTealB);
            sess->tabItem.RequestedTheme(ElementTheme::Dark);
            sess->tabItem.Background(SolidColorBrush(c));
            if (sess->tabTitleBlock) sess->tabTitleBlock.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)));
        }
        else
        {
            sess->tabItem.RequestedTheme(ElementTheme::Default);
            sess->tabItem.ClearValue(Control::BackgroundProperty());
            if (sess->tabTitleBlock) sess->tabTitleBlock.ClearValue(TextBlock::ForegroundProperty());
        }
    }
}

void MainWindow::OnThemeOptionClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    if (sender == ThemeSystemBtn()) m_appState.themeMode = ::brink::AppThemeMode::System;
    else if (sender == ThemeLightBtn()) m_appState.themeMode = ::brink::AppThemeMode::Light;
    else if (sender == ThemeDarkBtn()) m_appState.themeMode = ::brink::AppThemeMode::Dark;
    PersistState();
    RefreshToolbarUi();
    ApplyThemeAndChromeColors();
}

void MainWindow::OnDarkPaperToggled(IInspectable const&, RoutedEventArgs const&)
{
    if (m_syncingControls) return;
    m_appState.darkPaperInDarkMode = DarkPaperSwitch().IsOn();
    PersistState();
    ApplyThemeAndChromeColors();
}

void MainWindow::OnPageJumpKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
{
    if (args.Key() == VirtualKey::Enter)
    {
        CommitPageJump();
        args.Handled(true);
    }
}

void MainWindow::OnPageJumpLostFocus(IInspectable const&, RoutedEventArgs const&)
{
    CommitPageJump();
}

void MainWindow::CommitPageJump()
{
    if (!m_renderer || !m_renderer->HasDocument()) return;
    const uint32_t total = m_renderer->PageCount();
    const int parsed = _wtoi(PageJumpBox().Text().c_str());
    if (parsed >= 1 && static_cast<uint32_t>(parsed) <= total)
    {
        JumpToPage(static_cast<uint32_t>(parsed - 1), 0.0f, true);
    }
    else
    {
        PageJumpBox().Text(winrt::to_hstring(m_renderer->CurrentPageIndex(m_viewport->State()) + 1));
    }
}

void MainWindow::OnZoomOutClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_renderer->HasDocument()) return;
    const auto& vp = m_viewport->State();
    m_viewport->ZoomAroundPoint(vp.zoom / 1.2f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
}

void MainWindow::OnZoomInClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_renderer->HasDocument()) return;
    const auto& vp = m_viewport->State();
    m_viewport->ZoomAroundPoint(vp.zoom * 1.2f, vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
}

void MainWindow::OnZoomPresetClicked(IInspectable const& sender, RoutedEventArgs const&)
{
    if (!m_renderer->HasDocument()) return;
    if (auto item = sender.try_as<MenuFlyoutItem>())
    {
        const double factor = _wtof(winrt::unbox_value<winrt::hstring>(item.Tag()).c_str());
        if (factor >= 0.2 && factor <= 5.0)
        {
            const auto& vp = m_viewport->State();
            m_viewport->ZoomAroundPoint(static_cast<float>(factor * 1.333333), vp.viewportWidthDip * 0.5f, vp.viewportHeightDip * 0.5f);
        }
    }
}

void MainWindow::OnRotateCurrentPageCwClicked(IInspectable const&, RoutedEventArgs const&)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer->HasDocument()) return;
    const uint32_t cur = m_renderer->CurrentPageIndex(m_viewport->State());
    ::brink::PageOpRequest req{};
    req.kind = ::brink::PageOpKind::Rotate;
    req.pageIndices = { cur };
    req.rotateDeltaCW = 90;
    s->worker->RequestPageOp(s->docId, std::move(req));
}

void MainWindow::OnEnterMarkupModeClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_barMode == BarMode::ReadAloud) OnExitReadAloudClicked(nullptr, nullptr);
    SetBarMode(BarMode::Markup);
    if (m_toolSettings.activeTool == ::brink::InkTool::Pan)
    {
        SelectTool(::brink::InkTool::Pen);
    }
}

void MainWindow::OnExitMarkupModeClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_freeTextEditing) CommitFreeTextEditor();
    SelectTool(::brink::InkTool::Pan);
    SetBarMode(BarMode::Reading);
}

void MainWindow::OnSelectWholeEraserClicked(IInspectable const&, RoutedEventArgs const&)
{
    SelectTool(::brink::InkTool::WholeStrokeEraser);
}

void MainWindow::OnSelectPrecisionEraserClicked(IInspectable const&, RoutedEventArgs const&)
{
    SelectTool(::brink::InkTool::PrecisionEraser);
}

void MainWindow::OnOpenPenFlyoutClicked(IInspectable const&, RoutedEventArgs const&)
{
    ShowInkFlyout(false, PenChevronButton());
}

void MainWindow::OnOpenHighlighterFlyoutClicked(IInspectable const&, RoutedEventArgs const&)
{
    ShowInkFlyout(true, HighlighterChevronButton());
}

void MainWindow::ShowInkFlyout(bool isHighlighter, FrameworkElement const& anchor)
{
    auto weak = get_weak();
    Flyout flyout;
    flyout.Placement(Primitives::FlyoutPlacementMode::Bottom);

    StackPanel root;
    root.Spacing(12);
    root.Width(268);

    TextBlock hdr;
    hdr.Text(isHighlighter ? L"Highlighter" : L"Pen");
    hdr.FontSize(13);
    hdr.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
    root.Children().Append(hdr);

    // Live vector wave preview centered symmetrically inside light paper frame
    Border previewFrame;
    previewFrame.Height(48);
    previewFrame.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
    previewFrame.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 246, 246, 249)));
    previewFrame.BorderThickness(ThicknessHelper::FromUniformLength(1));
    previewFrame.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(35, 0, 0, 0)));
    Canvas waveCanvas;
    waveCanvas.Width(240);
    waveCanvas.Height(40);
    waveCanvas.HorizontalAlignment(HorizontalAlignment::Center);
    waveCanvas.VerticalAlignment(VerticalAlignment::Center);
    winrt::Microsoft::UI::Xaml::Shapes::Path wave;
    wave.StrokeStartLineCap(PenLineCap::Round);
    wave.StrokeEndLineCap(PenLineCap::Round);
    wave.StrokeLineJoin(PenLineJoin::Round);
    const auto geomObj = Markup::XamlReader::Load(
        L"<PathGeometry xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation'>"
        L"<PathFigure StartPoint='14,20'>"
        L"<BezierSegment Point1='52,4' Point2='84,36' Point3='120,20'/>"
        L"<BezierSegment Point1='156,4' Point2='188,36' Point3='226,20'/>"
        L"</PathFigure></PathGeometry>");
    wave.Data(geomObj.try_as<Geometry>());
    const auto curColor = isHighlighter ? m_toolSettings.highlighterColor : m_toolSettings.penColor;
    const float curWidth = isHighlighter ? m_toolSettings.highlighterWidthPt : m_toolSettings.penWidthPt;
    wave.Stroke(SolidColorBrush(ToWinUiColor(curColor)));
    wave.StrokeThickness(std::clamp(curWidth, 1.0f, 24.0f));
    waveCanvas.Children().Append(wave);
    previewFrame.Child(waveCanvas);
    root.Children().Append(previewFrame);

    // Rich circular color swatch grid with concentric active ring (symmetrical 5-column layout)
    VariableSizedWrapGrid swatchGrid;
    swatchGrid.Orientation(Orientation::Horizontal);
    swatchGrid.ItemWidth(44);
    swatchGrid.ItemHeight(38);
    swatchGrid.MaximumRowsOrColumns(5);
    swatchGrid.HorizontalAlignment(HorizontalAlignment::Center);

    auto sameColor = [](const ::brink::InkColor& a, const ::brink::InkColor& b) noexcept
    {
        return std::abs(a.r - b.r) < 0.03f && std::abs(a.g - b.g) < 0.03f && std::abs(a.b - b.b) < 0.03f;
    };

    auto rings = std::make_shared<std::vector<Border>>();
    auto addSwatch = [&](const ::brink::InkColor& col)
    {
        Button btn;
        btn.Width(34);
        btn.Height(34);
        btn.Padding(ThicknessHelper::FromUniformLength(0));
        btn.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        btn.BorderThickness(ThicknessHelper::FromUniformLength(0));
        btn.CornerRadius(CornerRadiusHelper::FromUniformRadius(17));

        Border ring;
        ring.Width(30);
        ring.Height(30);
        ring.CornerRadius(CornerRadiusHelper::FromUniformRadius(15));
        ring.BorderThickness(ThicknessHelper::FromUniformLength(2));
        ring.BorderBrush(sameColor(col, curColor)
            ? SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212))
            : SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        ring.Padding(ThicknessHelper::FromUniformLength(2));

        winrt::Microsoft::UI::Xaml::Shapes::Ellipse dot;
        dot.Fill(SolidColorBrush(ToWinUiColor(col)));
        dot.Stroke(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(55, 0, 0, 0)));
        dot.StrokeThickness(1);
        ring.Child(dot);
        btn.Content(ring);
        const size_t ringIdx = rings->size();
        rings->push_back(ring);

        btn.Click([weak, isHighlighter, col, wave, rings, ringIdx](IInspectable const&, RoutedEventArgs const&)
        {
            auto self = weak.get();
            if (!self) return;
            if (isHighlighter) self->m_toolSettings.highlighterColor = col;
            else self->m_toolSettings.penColor = col;
            wave.Stroke(SolidColorBrush(ToWinUiColor(col)));
            for (size_t k = 0; k < rings->size(); ++k)
            {
                (*rings)[k].BorderBrush(k == ringIdx
                    ? SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212))
                    : SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
            }
            if (self->m_inkInput) self->m_inkInput->UpdateToolSettings(self->m_toolSettings);
            self->RefreshStylePreview();
            self->PersistState();
        });
        swatchGrid.Children().Append(btn);
    };

    if (isHighlighter)
    {
        for (const auto& c : kRichHighlighterPalette) addSwatch(c);
    }
    else
    {
        for (const auto& c : kRichInkPalette) addSwatch(c);
    }
    root.Children().Append(swatchGrid);

    // Real-time thickness slider
    StackPanel sizeRow;
    sizeRow.Spacing(4);
    Grid sizeHdr;
    TextBlock sizeLbl;
    sizeLbl.Text(L"Size");
    sizeLbl.FontSize(12);
    sizeLbl.Opacity(0.8);
    TextBlock sizeVal;
    wchar_t vbuf[24]{};
    swprintf_s(vbuf, L"%.1f pt", curWidth);
    sizeVal.Text(vbuf);
    sizeVal.FontSize(12);
    sizeVal.HorizontalAlignment(HorizontalAlignment::Right);
    sizeHdr.Children().Append(sizeLbl);
    sizeHdr.Children().Append(sizeVal);

    Slider slider;
    slider.Minimum(isHighlighter ? 4.0 : 0.8);
    slider.Maximum(isHighlighter ? 36.0 : 16.0);
    slider.StepFrequency(isHighlighter ? 1.0 : 0.2);
    slider.Value(curWidth);
    slider.ValueChanged([weak, isHighlighter, wave, sizeVal](IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const& e)
    {
        auto self = weak.get();
        if (!self) return;
        const float w = static_cast<float>(e.NewValue());
        if (isHighlighter) self->m_toolSettings.highlighterWidthPt = w;
        else self->m_toolSettings.penWidthPt = w;
        wave.StrokeThickness(std::clamp(w, 1.0f, 28.0f));
        wchar_t b[24]{};
        swprintf_s(b, L"%.1f pt", w);
        sizeVal.Text(b);
        if (self->m_inkInput) self->m_inkInput->UpdateToolSettings(self->m_toolSettings);
        self->PersistState();
    });
    sizeRow.Children().Append(sizeHdr);
    sizeRow.Children().Append(slider);
    root.Children().Append(sizeRow);

    if (!isHighlighter)
    {
        Grid pressureRow;
        TextBlock pLbl;
        pLbl.Text(L"Pressure sensitivity");
        pLbl.FontSize(12);
        pLbl.VerticalAlignment(VerticalAlignment::Center);
        ToggleSwitch pressureSw;
        pressureSw.HorizontalAlignment(HorizontalAlignment::Right);
        pressureSw.MinWidth(0);
        pressureSw.OnContent(box_value(L""));
        pressureSw.OffContent(box_value(L""));
        pressureSw.IsOn(m_toolSettings.pressureSensitive);
        pressureSw.Toggled([weak, pressureSw](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_toolSettings.pressureSensitive = pressureSw.IsOn();
                if (self->m_inkInput) self->m_inkInput->UpdateToolSettings(self->m_toolSettings);
                self->PersistState();
            }
        });
        pressureRow.Children().Append(pLbl);
        pressureRow.Children().Append(pressureSw);
        root.Children().Append(pressureRow);
    }
    else
    {
        Grid smartRow;
        TextBlock sLbl;
        sLbl.Text(L"Smart text highlight");
        sLbl.FontSize(12);
        sLbl.VerticalAlignment(VerticalAlignment::Center);
        ToggleSwitch smartSw;
        smartSw.HorizontalAlignment(HorizontalAlignment::Right);
        smartSw.MinWidth(0);
        smartSw.OnContent(box_value(L""));
        smartSw.OffContent(box_value(L""));
        smartSw.IsOn(m_toolSettings.highlighterMode == ::brink::HighlighterMode::SmartText);
        smartSw.Toggled([weak, smartSw](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_toolSettings.highlighterMode = smartSw.IsOn()
                    ? ::brink::HighlighterMode::SmartText
                    : ::brink::HighlighterMode::Freehand;
                if (self->m_inkInput) self->m_inkInput->UpdateToolSettings(self->m_toolSettings);
                self->PersistState();
            }
        });
        smartRow.Children().Append(sLbl);
        smartRow.Children().Append(smartSw);
        root.Children().Append(smartRow);
    }

    if (m_activeToolFlyout) m_activeToolFlyout.Hide();
    m_activeToolFlyout = flyout;
    flyout.Content(root);
    flyout.ShowAt(anchor);
}

void MainWindow::OnOpenShapesFlyoutClicked(IInspectable const&, RoutedEventArgs const&)
{
    ShowShapesFlyout(ShapesChevronButton());
}

void MainWindow::ShowShapesFlyout(FrameworkElement const& anchor)
{
    auto weak = get_weak();
    Flyout flyout;
    flyout.Placement(Primitives::FlyoutPlacementMode::Bottom);

    StackPanel root;
    root.Spacing(12);
    root.Width(252);

    TextBlock hdr;
    hdr.Text(L"Shapes");
    hdr.FontSize(13);
    hdr.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold());
    root.Children().Append(hdr);

    StackPanel kindsRow;
    kindsRow.Orientation(Orientation::Horizontal);
    kindsRow.HorizontalAlignment(HorizontalAlignment::Center);
    kindsRow.Spacing(4);
    auto addKind = [&](wchar_t const* label, ::brink::ShapeKind kind)
    {
        Primitives::ToggleButton b;
        b.Content(box_value(label));
        b.FontSize(11);
        b.Height(30);
        b.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
        b.IsChecked(m_toolSettings.shapeKind == kind);
        b.Click([weak, kind, flyout](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_toolSettings.shapeKind = kind;
                self->SelectTool(::brink::InkTool::Shape);
                self->PersistState();
                flyout.Hide();
            }
        });
        kindsRow.Children().Append(b);
    };
    addKind(L"Rect", ::brink::ShapeKind::Rectangle);
    addKind(L"Round", ::brink::ShapeKind::RoundedRect);
    addKind(L"Oval", ::brink::ShapeKind::Ellipse);
    addKind(L"Line", ::brink::ShapeKind::Line);
    addKind(L"Arrow", ::brink::ShapeKind::Arrow);
    root.Children().Append(kindsRow);

    // Live stroke preview strip
    Border shPrevFrame;
    shPrevFrame.Height(30);
    shPrevFrame.CornerRadius(CornerRadiusHelper::FromUniformRadius(6));
    shPrevFrame.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 246, 246, 249)));
    shPrevFrame.BorderThickness(ThicknessHelper::FromUniformLength(1));
    shPrevFrame.BorderBrush(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(35, 0, 0, 0)));
    winrt::Microsoft::UI::Xaml::Shapes::Line shLine;
    shLine.X1(16); shLine.Y1(15); shLine.X2(228); shLine.Y2(15);
    shLine.StrokeStartLineCap(PenLineCap::Round);
    shLine.StrokeEndLineCap(PenLineCap::Round);
    shLine.Stroke(SolidColorBrush(ToWinUiColor(m_toolSettings.shapeColor)));
    shLine.StrokeThickness(std::clamp(m_toolSettings.shapeWidthPt, 1.0f, 12.0f));
    shPrevFrame.Child(shLine);
    root.Children().Append(shPrevFrame);

    auto sameCol = [](const ::brink::InkColor& a, const ::brink::InkColor& b) noexcept
    {
        return std::abs(a.r - b.r) < 0.03f && std::abs(a.g - b.g) < 0.03f && std::abs(a.b - b.b) < 0.03f;
    };
    auto shRings = std::make_shared<std::vector<Border>>();
    StackPanel colorsRow;
    colorsRow.Orientation(Orientation::Horizontal);
    colorsRow.HorizontalAlignment(HorizontalAlignment::Center);
    colorsRow.Spacing(6);
    for (const auto& c : kPenColors)
    {
        Button b;
        b.Width(32); b.Height(32);
        b.CornerRadius(CornerRadiusHelper::FromUniformRadius(16));
        b.Padding(ThicknessHelper::FromUniformLength(0));
        b.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        b.BorderThickness(ThicknessHelper::FromUniformLength(0));

        Border ring;
        ring.Width(28); ring.Height(28);
        ring.CornerRadius(CornerRadiusHelper::FromUniformRadius(14));
        ring.BorderThickness(ThicknessHelper::FromUniformLength(2));
        ring.BorderBrush(sameCol(c, m_toolSettings.shapeColor)
            ? SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212))
            : SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        ring.Padding(ThicknessHelper::FromUniformLength(2));

        winrt::Microsoft::UI::Xaml::Shapes::Ellipse dot;
        dot.Fill(SolidColorBrush(ToWinUiColor(c)));
        ring.Child(dot);
        b.Content(ring);
        const size_t idx = shRings->size();
        shRings->push_back(ring);

        b.Click([weak, c, shLine, shRings, idx](IInspectable const&, RoutedEventArgs const&)
        {
            if (auto self = weak.get())
            {
                self->m_toolSettings.shapeColor = c;
                shLine.Stroke(SolidColorBrush(ToWinUiColor(c)));
                for (size_t k = 0; k < shRings->size(); ++k)
                {
                    (*shRings)[k].BorderBrush(k == idx
                        ? SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 0, 120, 212))
                        : SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
                }
                self->PersistState();
            }
        });
        colorsRow.Children().Append(b);
    }
    root.Children().Append(colorsRow);

    StackPanel wRow;
    wRow.Spacing(4);
    Grid wHdr;
    TextBlock wLbl; wLbl.Text(L"Stroke width"); wLbl.FontSize(12); wLbl.Opacity(0.8);
    TextBlock wVal;
    wchar_t wb[24]{};
    swprintf_s(wb, L"%.1f pt", m_toolSettings.shapeWidthPt);
    wVal.Text(wb); wVal.FontSize(12); wVal.HorizontalAlignment(HorizontalAlignment::Right);
    wHdr.Children().Append(wLbl);
    wHdr.Children().Append(wVal);

    Slider wSlider;
    wSlider.Minimum(0.5);
    wSlider.Maximum(12.0);
    wSlider.StepFrequency(0.5);
    wSlider.Value(m_toolSettings.shapeWidthPt);
    wSlider.ValueChanged([weak, shLine, wVal](IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const& e)
    {
        if (auto self = weak.get())
        {
            const float w = static_cast<float>(e.NewValue());
            self->m_toolSettings.shapeWidthPt = w;
            shLine.StrokeThickness(std::clamp(w, 1.0f, 12.0f));
            wchar_t b[24]{};
            swprintf_s(b, L"%.1f pt", w);
            wVal.Text(b);
            self->PersistState();
        }
    });
    wRow.Children().Append(wHdr);
    wRow.Children().Append(wSlider);
    root.Children().Append(wRow);

    if (m_activeToolFlyout) m_activeToolFlyout.Hide();
    m_activeToolFlyout = flyout;
    flyout.Content(root);
    flyout.ShowAt(anchor);
}

// =========================================================================
// Vertical Tabs Mode (Arc-style cards inside Left Panel)
// =========================================================================

void MainWindow::ApplyVerticalTabsMode(bool enabled, bool openPanel)
{
    m_verticalTabs = enabled;
    m_appState.verticalTabs = enabled;
    DocumentTabs().Visibility(enabled ? Visibility::Collapsed : Visibility::Visible);
    VerticalTabsDragStrip().Visibility(enabled ? Visibility::Visible : Visibility::Collapsed);
    SetTitleBar(enabled ? VerticalTabsDragStrip() : TitleBarDragRegion());

    if (m_sideTabsBtn)
    {
        m_sideTabsBtn.Visibility(enabled ? Visibility::Visible : Visibility::Collapsed);
    }
    if (enabled && openPanel)
    {
        OpenSidebar(::brink::SidebarTab::Tabs);
    }
    else if (!enabled && m_sidebarLoaded && m_activeSidebarTab == ::brink::SidebarTab::Tabs)
    {
        SwitchSidebarTab(::brink::SidebarTab::Outline);
    }
    PersistState();
    UpdateCanvasSize();
}

void MainWindow::RefreshVerticalTabsList()
{
    if (!m_sidebarLoaded || !m_verticalTabsList) return;
    m_verticalTabsList.Children().Clear();
    auto weak = get_weak();

    for (const auto& s : m_sessions)
    {
        if (!s) continue;
        const bool isActive = (s->sessionId == m_activeSessionId);
        const uint64_t sid = s->sessionId;

        Border card;
        card.CornerRadius(CornerRadiusHelper::FromUniformRadius(7));
        card.Padding(ThicknessHelper::FromLengths(10, 8, 6, 8));
        if (isActive && m_barMode == BarMode::Markup)
        {
            card.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, kPlumR, kPlumG, kPlumB)));
        }
        else if (isActive && m_barMode == BarMode::ReadAloud)
        {
            card.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, kTealR, kTealG, kTealB)));
        }
        else if (isActive)
        {
            card.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(40, 0, 120, 212)));
        }
        else
        {
            card.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(14, 128, 128, 128)));
        }

        Grid row;
        row.ColumnSpacing(8);
        ColumnDefinition c0, c1, c2;
        c0.Width(GridLengthHelper::Auto());
        c1.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        c2.Width(GridLengthHelper::Auto());
        row.ColumnDefinitions().Append(c0);
        row.ColumnDefinitions().Append(c1);
        row.ColumnDefinitions().Append(c2);

        const bool lightFg = isActive && (m_barMode != BarMode::Reading);
        FontIcon docIcon;
        docIcon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        docIcon.Glyph(s->isOpen ? L"\xEA90" : L"\xE8A5");
        docIcon.FontSize(14);
        if (lightFg) docIcon.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)));
        docIcon.VerticalAlignment(VerticalAlignment::Center);
        Grid::SetColumn(docIcon, 0);

        StackPanel meta;
        TextBlock title;
        title.Text(s->displayTitle);
        title.FontSize(12);
        title.FontWeight(isActive ? winrt::Microsoft::UI::Text::FontWeights::SemiBold() : winrt::Microsoft::UI::Text::FontWeights::Normal());
        title.TextTrimming(TextTrimming::CharacterEllipsis);
        if (lightFg) title.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)));
        TextBlock sub;
        sub.Text(s->isOpen ? (std::to_wstring(s->metadata.pageCount) + (s->metadata.pageCount == 1 ? L" page" : L" pages")) : L"Empty tab");
        sub.FontSize(10);
        sub.Opacity(lightFg ? 0.85 : 0.6);
        if (lightFg) sub.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(230, 255, 255, 255)));
        meta.Children().Append(title);
        meta.Children().Append(sub);
        Grid::SetColumn(meta, 1);

        Button closeBtn;
        closeBtn.Width(24);
        closeBtn.Height(24);
        closeBtn.Padding(ThicknessHelper::FromUniformLength(0));
        closeBtn.Background(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(0, 0, 0, 0)));
        closeBtn.BorderThickness(ThicknessHelper::FromUniformLength(0));
        FontIcon xIcon;
        xIcon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        xIcon.Glyph(L"\xE711");
        xIcon.FontSize(10);
        if (lightFg) xIcon.Foreground(SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)));
        closeBtn.Content(xIcon);
        closeBtn.Click([weak, sid](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->RequestCloseSession(sid);
        });
        Grid::SetColumn(closeBtn, 2);

        row.Children().Append(docIcon);
        row.Children().Append(meta);
        row.Children().Append(closeBtn);
        card.Child(row);
        card.Tapped([weak, sid](IInspectable const&, TappedRoutedEventArgs const&) {
            if (auto self = weak.get()) self->SwitchToSession(sid);
        });
        m_verticalTabsList.Children().Append(card);
    }
}

void MainWindow::ReopenLastClosedTab()
{
    if (m_closedTabPaths.empty()) return;
    std::wstring path = std::move(m_closedTabPaths.back());
    m_closedTabPaths.pop_back();
    OpenFileInNewTab(path);
}

// =========================================================================
// Read Aloud (OS-native WinRT SpeechSynthesizer + MediaPlayer)
// =========================================================================

void MainWindow::OnEnterReadAloudClicked(IInspectable const&, RoutedEventArgs const&)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    if (m_barMode == BarMode::Markup) OnExitMarkupModeClicked(nullptr, nullptr);
    SetBarMode(BarMode::ReadAloud);
    const uint32_t cur = m_renderer->CurrentPageIndex(m_viewport->State());
    StartReadAloudFrom(cur, 0);
}

void MainWindow::OnExitReadAloudClicked(IInspectable const&, RoutedEventArgs const&)
{
    StopReadAloudSpeech();
    m_renderer->ClearReadAloudHighlight();
    SetBarMode(BarMode::Reading);
    RequestRender();
}

void MainWindow::BuildReadAloudSentences(uint32_t pageIndex, const ::brink::PageTextData& data, uint32_t startChar)
{
    m_readAloudSentences.clear();
    m_readAloudPage = pageIndex;
    m_readAloudIndex = 0;

    if (data.chars.empty()) return;
    ReadAloudSentence cur{};
    cur.pageIndex = pageIndex;
    uint32_t curLine = UINT32_MAX;
    ::brink::PdfRect lineRect{};
    bool hasRect = false;

    auto flush = [&]()
    {
        if (hasRect && !lineRect.Empty()) cur.quads.push_back(::brink::TextQuad::FromRect(lineRect));
        while (!cur.text.empty() && (cur.text.front() == L' ' || cur.text.front() == L'\n')) cur.text.erase(cur.text.begin());
        while (!cur.text.empty() && (cur.text.back() == L' ' || cur.text.back() == L'\n')) cur.text.pop_back();
        if (!cur.text.empty()) m_readAloudSentences.push_back(std::move(cur));
        cur = ReadAloudSentence{};
        cur.pageIndex = pageIndex;
        curLine = UINT32_MAX;
        hasRect = false;
    };

    for (uint32_t i = startChar; i < data.chars.size(); ++i)
    {
        const auto& ch = data.chars[i];
        if (ch.lineIndex != curLine)
        {
            if (hasRect && !lineRect.Empty()) cur.quads.push_back(::brink::TextQuad::FromRect(lineRect));
            if (!cur.text.empty() && cur.text.back() != L' ') cur.text.push_back(L' ');
            curLine = ch.lineIndex;
            lineRect = ch.bbox;
            hasRect = !ch.bbox.Empty();
        }
        else if (!ch.bbox.Empty())
        {
            if (!hasRect) { lineRect = ch.bbox; hasRect = true; }
            else
            {
                lineRect.x0 = std::min(lineRect.x0, ch.bbox.x0);
                lineRect.y0 = std::min(lineRect.y0, ch.bbox.y0);
                lineRect.x1 = std::max(lineRect.x1, ch.bbox.x1);
                lineRect.y1 = std::max(lineRect.y1, ch.bbox.y1);
            }
        }
        cur.text.push_back(static_cast<wchar_t>(ch.codepoint <= 0xFFFF ? ch.codepoint : L' '));
        if (ch.codepoint == '.' || ch.codepoint == '!' || ch.codepoint == '?')
        {
            if (cur.text.size() >= 6) flush();
        }
    }
    flush();
}

void MainWindow::StartReadAloudFrom(uint32_t pageIndex, uint32_t startChar)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;
    StopReadAloudSpeech();

    auto it = s->textPages.find(pageIndex);
    if (it == s->textPages.end())
    {
        m_readAloudPage = pageIndex;
        EnsureTextExtracted(pageIndex);
        ReadAloudStatusText().Text(L"Extracting page " + std::to_wstring(pageIndex + 1) + L"...");
        return;
    }
    BuildReadAloudSentences(pageIndex, it->second, startChar);
    if (m_readAloudSentences.empty())
    {
        ReadAloudStatusText().Text(L"No readable text on page");
        return;
    }
    m_readAloudPlaying = true;
    m_readAloudPaused = false;
    ReadAloudPlayIcon().Glyph(L"\xE769");
    ReadAloudPlayText().Text(L"Pause");
    SpeakCurrentSentenceAsync(++m_readAloudGeneration);
}

winrt::fire_and_forget MainWindow::SpeakCurrentSentenceAsync(uint64_t gen)
{
    auto weak = get_weak();
    if (m_readAloudIndex >= m_readAloudSentences.size())
    {
        // Auto-advance seamlessly to the next page when finishing the last sentence of a page.
        if (auto* s = ActiveSession(); s && s->isOpen && (m_readAloudPage + 1) < s->metadata.pageCount)
        {
            const uint32_t nextPage = m_readAloudPage + 1;
            JumpToPage(nextPage, 0.0f, true);
            StartReadAloudFrom(nextPage, 0);
            co_return;
        }
        ReadAloudStatusText().Text(L"Done");
        m_readAloudPlaying = false;
        ReadAloudPlayIcon().Glyph(L"\xE768");
        ReadAloudPlayText().Text(L"Play");
        m_renderer->ClearReadAloudHighlight();
        RequestRender();
        co_return;
    }

    const auto sent = m_readAloudSentences[m_readAloudIndex];
    m_renderer->SetReadAloudHighlight(sent.pageIndex, sent.quads);
    ReadAloudStatusText().Text(L"Page " + std::to_wstring(sent.pageIndex + 1) + L" • " +
                               std::to_wstring(m_readAloudIndex + 1) + L"/" + std::to_wstring(m_readAloudSentences.size()));
    RequestRender();

    try
    {
        if (!m_synthesizer)
        {
            m_synthesizer = winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer();
        }
        m_synthesizer.Options().SpeakingRate(m_readAloudRate);
        if (!m_readAloudVoiceId.empty())
        {
            for (const auto& v : winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer::AllVoices())
            {
                if (v.Id() == m_readAloudVoiceId) { m_synthesizer.Voice(v); break; }
            }
        }
        auto stream = co_await m_synthesizer.SynthesizeTextToStreamAsync(sent.text);
        auto self = weak.get();
        if (!self || gen != self->m_readAloudGeneration || !self->m_readAloudPlaying) co_return;

        if (!self->m_mediaPlayer)
        {
            self->m_mediaPlayer = winrt::Windows::Media::Playback::MediaPlayer();
            self->m_mediaEndedToken = self->m_mediaPlayer.MediaEnded([weak](winrt::Windows::Media::Playback::MediaPlayer const&, IInspectable const&)
            {
                if (auto strong = weak.get())
                {
                    strong->m_dispatcher.TryEnqueue([weak]()
                    {
                        if (auto s2 = weak.get(); s2 && s2->m_readAloudPlaying && !s2->m_readAloudPaused)
                        {
                            ++s2->m_readAloudIndex;
                            s2->SpeakCurrentSentenceAsync(++s2->m_readAloudGeneration);
                        }
                    });
                }
            });
        }
        self->m_mediaPlayer.Source(winrt::Windows::Media::Core::MediaSource::CreateFromStream(stream, stream.ContentType()));
        self->m_mediaPlayer.Play();
    }
    catch (...)
    {
        if (auto self = weak.get()) self->ReadAloudStatusText().Text(L"Speech unavailable");
    }
}

void MainWindow::StopReadAloudSpeech()
{
    ++m_readAloudGeneration;
    m_readAloudPlaying = false;
    m_readAloudPaused = false;
    try
    {
        if (m_mediaPlayer) m_mediaPlayer.Pause();
    }
    catch (...) {}
}

void MainWindow::OnReadAloudPrevClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_readAloudSentences.empty()) return;
    if (m_readAloudIndex > 0) --m_readAloudIndex;
    m_readAloudPlaying = true;
    m_readAloudPaused = false;
    ReadAloudPlayIcon().Glyph(L"\xE769");
    ReadAloudPlayText().Text(L"Pause");
    SpeakCurrentSentenceAsync(++m_readAloudGeneration);
}

void MainWindow::OnReadAloudNextClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (m_readAloudSentences.empty()) return;
    if (m_readAloudIndex + 1 < m_readAloudSentences.size()) ++m_readAloudIndex;
    m_readAloudPlaying = true;
    m_readAloudPaused = false;
    ReadAloudPlayIcon().Glyph(L"\xE769");
    ReadAloudPlayText().Text(L"Pause");
    SpeakCurrentSentenceAsync(++m_readAloudGeneration);
}

void MainWindow::OnReadAloudPlayPauseClicked(IInspectable const&, RoutedEventArgs const&)
{
    if (!m_readAloudPlaying || m_readAloudPaused)
    {
        if (m_readAloudSentences.empty())
        {
            StartReadAloudFrom(m_renderer->CurrentPageIndex(m_viewport->State()), 0);
            return;
        }
        m_readAloudPlaying = true;
        m_readAloudPaused = false;
        ReadAloudPlayIcon().Glyph(L"\xE769");
        ReadAloudPlayText().Text(L"Pause");
        if (m_mediaPlayer) m_mediaPlayer.Play();
        else SpeakCurrentSentenceAsync(++m_readAloudGeneration);
    }
    else
    {
        m_readAloudPaused = true;
        ReadAloudPlayIcon().Glyph(L"\xE768");
        ReadAloudPlayText().Text(L"Play");
        if (m_mediaPlayer) m_mediaPlayer.Pause();
    }
}

void MainWindow::OnOpenVoiceOptionsClicked(IInspectable const&, RoutedEventArgs const&)
{
    auto weak = get_weak();
    Flyout flyout;
    flyout.Placement(Primitives::FlyoutPlacementMode::Bottom);
    StackPanel root;
    root.Spacing(10);
    root.Width(240);

    ComboBox voiceBox;
    voiceBox.Header(box_value(L"Voice"));
    voiceBox.HorizontalAlignment(HorizontalAlignment::Stretch);
    std::vector<std::wstring> voiceIds;
    int selIdx = 0;
    try
    {
        int k = 0;
        for (const auto& v : winrt::Windows::Media::SpeechSynthesis::SpeechSynthesizer::AllVoices())
        {
            voiceBox.Items().Append(box_value(v.DisplayName()));
            voiceIds.emplace_back(v.Id().c_str());
            if (m_readAloudVoiceId == voiceIds.back()) selIdx = k;
            ++k;
        }
    }
    catch (...) {}
    if (voiceBox.Items().Size() > 0) voiceBox.SelectedIndex(selIdx);
    voiceBox.SelectionChanged([weak, voiceBox, voiceIds](IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (auto self = weak.get())
        {
            const int idx = voiceBox.SelectedIndex();
            if (idx >= 0 && static_cast<size_t>(idx) < voiceIds.size())
            {
                self->m_readAloudVoiceId = voiceIds[static_cast<size_t>(idx)];
            }
        }
    });

    Slider rateSlider;
    rateSlider.Header(box_value(L"Speed"));
    rateSlider.Minimum(0.5);
    rateSlider.Maximum(2.0);
    rateSlider.StepFrequency(0.25);
    rateSlider.Value(m_readAloudRate);
    rateSlider.ValueChanged([weak](IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const& e)
    {
        if (auto self = weak.get())
        {
            self->m_readAloudRate = e.NewValue();
            if (self->m_synthesizer) self->m_synthesizer.Options().SpeakingRate(e.NewValue());
        }
    });

    root.Children().Append(voiceBox);
    root.Children().Append(rateSlider);
    flyout.Content(root);
    flyout.ShowAt(ReadAloudVoiceButton());
}

// =========================================================================
// Context Menus, Share, Print & Document Properties
// =========================================================================

void MainWindow::OnTitleBarRightTapped(IInspectable const& sender, RightTappedRoutedEventArgs const& e)
{
    auto weak = get_weak();
    MenuFlyout menu;
    auto addItem = [&](wchar_t const* text, wchar_t const* glyph, bool enabled, auto&& fn)
    {
        MenuFlyoutItem it;
        it.Text(text);
        it.IsEnabled(enabled);
        FontIcon fi;
        fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        fi.Glyph(glyph);
        it.Icon(fi);
        it.Click(std::forward<decltype(fn)>(fn));
        menu.Items().Append(it);
    };

    addItem(L"New tab", L"\xE710", true, [weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto self = weak.get()) { auto* ns = self->CreateSession(L"New Tab"); self->SwitchToSession(ns->sessionId); }
    });
    addItem(L"Reopen closed tab", L"\xE7A7", !m_closedTabPaths.empty(), [weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto self = weak.get()) self->ReopenLastClosedTab();
    });
    addItem(m_verticalTabs ? L"Turn off vertical tabs" : L"Turn on vertical tabs", L"\xE8A0", true,
        [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->ApplyVerticalTabsMode(!self->m_verticalTabs, true);
        });
    menu.Items().Append(MenuFlyoutSeparator{});
    addItem(L"Close tab", L"\xE711", ActiveSession() != nullptr, [weak](IInspectable const&, RoutedEventArgs const&) {
        if (auto self = weak.get(); self && self->ActiveSession()) self->RequestCloseSession(self->ActiveSession()->sessionId);
    });

    menu.ShowAt(sender.as<FrameworkElement>(), e.GetPosition(sender.as<UIElement>()));
    e.Handled(true);
}

void MainWindow::OnCanvasRightTapped(IInspectable const&, RightTappedRoutedEventArgs const& e)
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen) return;

    auto weak = get_weak();
    const auto pos = e.GetPosition(DocumentCanvas());
    uint32_t pageIdx = 0;
    float pageXPt = 0.0f, pageYPt = 0.0f;
    m_renderer->HitTestPage(static_cast<float>(pos.X), static_cast<float>(pos.Y), m_viewport->State(), pageIdx, pageXPt, pageYPt);

    MenuFlyout menu;
    auto addItem = [&](wchar_t const* text, wchar_t const* glyph, auto&& fn)
    {
        MenuFlyoutItem it;
        it.Text(text);
        FontIcon fi;
        fi.FontFamily(FontFamily(L"Segoe Fluent Icons"));
        fi.Glyph(glyph);
        it.Icon(fi);
        it.Click(std::forward<decltype(fn)>(fn));
        menu.Items().Append(it);
    };

    if (s->selection.valid)
    {
        // Text Selection Context Menu (design.md §6.3)
        addItem(L"Copy", L"\xE8C8", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->CopySelectionToClipboard();
        });
        addItem(L"Highlight selection", L"\xE7E6", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->HighlightCurrentSelection();
        });
        addItem(L"Search in document", L"\xE721", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get())
            {
                if (auto* sess = self->ActiveSession(); sess && sess->selection.valid)
                {
                    const auto q = Utf8ToWide(sess->selection.text);
                    self->OpenSidebar(::brink::SidebarTab::Search);
                    if (self->m_searchInputBox) self->m_searchInputBox.Text(q);
                }
            }
        });
        addItem(L"Read aloud from here", L"\xE767", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get())
            {
                if (auto* sess = self->ActiveSession(); sess && sess->selection.valid)
                {
                    self->SetBarMode(BarMode::ReadAloud);
                    self->StartReadAloudFrom(sess->selection.pageIndex, sess->selection.startChar);
                }
            }
        });
    }
    else
    {
        // PDF Canvas Context Menu (design.md §6.3)
        addItem(L"Add text box", L"\xE8D2", [weak, pageIdx, pageXPt, pageYPt](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OpenFreeTextEditor(pageIdx, 0, pageXPt, pageYPt);
        });
        addItem(L"Add sticky note", L"\xE70B", [weak, pageIdx, pageXPt, pageYPt](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OpenStickyNotePopup(pageIdx, 0, pageXPt, pageYPt);
        });
        menu.Items().Append(MenuFlyoutSeparator{});
        addItem(L"Rotate clockwise", L"\xE7AD", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnRotateCurrentPageCwClicked(nullptr, nullptr);
        });
        addItem(L"Zoom in", L"\xE710", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnZoomInClicked(nullptr, nullptr);
        });
        addItem(L"Zoom out", L"\xE738", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnZoomOutClicked(nullptr, nullptr);
        });
        addItem(L"Fit to page", L"\xE740", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->OnFitPageClicked(nullptr, nullptr);
        });
        menu.Items().Append(MenuFlyoutSeparator{});
        addItem(L"Print", L"\xE749", [weak](IInspectable const&, RoutedEventArgs const&) {
            if (auto self = weak.get()) self->TriggerPrintActiveFile();
        });
    }

    menu.ShowAt(DocumentCanvas(), pos);
    e.Handled(true);
}

void MainWindow::OnSaveAsClicked(IInspectable const&, RoutedEventArgs const&)
{
    TriggerSave(true);
}

void MainWindow::OnShareClicked(IInspectable const&, RoutedEventArgs const&)
{
    TriggerShareActiveFile();
}

void MainWindow::TriggerShareActiveFile()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || s->filePath.empty()) return;

    HWND hwnd = nullptr;
    if (auto native = try_as<IWindowNative>()) native->get_WindowHandle(&hwnd);
    if (!hwnd) return;

    const std::wstring path = s->filePath;
    const std::wstring title = s->displayTitle;
    try
    {
        auto factory = winrt::get_activation_factory<winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager>();
        auto interop = factory.as<IDataTransferManagerInterop>();
        winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager dtm{ nullptr };
        if (SUCCEEDED(interop->GetForWindow(hwnd, winrt::guid_of<winrt::Windows::ApplicationModel::DataTransfer::DataTransferManager>(), winrt::put_abi(dtm))) && dtm)
        {
            if (m_shareDataRequestedToken.value != 0)
            {
                dtm.DataRequested(m_shareDataRequestedToken);
                m_shareDataRequestedToken = {};
            }
            m_shareDataRequestedToken = dtm.DataRequested([path, title](auto const&, auto const& args)
            {
                auto deferral = args.Request().GetDeferral();
                try
                {
                    args.Request().Data().Properties().Title(title);
                    auto fileOp = winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path);
                    fileOp.Completed([args, deferral](auto const& op, auto const& status)
                    {
                        if (status == winrt::Windows::Foundation::AsyncStatus::Completed)
                        {
                            auto file = op.GetResults();
                            args.Request().Data().SetStorageItems({ file });
                        }
                        deferral.Complete();
                    });
                }
                catch (...) { deferral.Complete(); }
            });
            interop->ShowShareUIForWindow(hwnd);
        }
    }
    catch (...) {}
}

void MainWindow::OnPrintClicked(IInspectable const&, RoutedEventArgs const&)
{
    TriggerPrintActiveFile();
}

void MainWindow::TriggerPrintActiveFile()
{
    auto* s = ActiveSession();
    if (!s || !s->isOpen || s->filePath.empty()) return;
    ShellExecuteW(nullptr, L"print", s->filePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void MainWindow::OnDocumentPropertiesClicked(IInspectable const&, RoutedEventArgs const&)
{
    ShowDocumentPropertiesDialogAsync();
}

winrt::fire_and_forget MainWindow::ShowDocumentPropertiesDialogAsync()
{
    auto weak = get_weak();
    auto* s = ActiveSession();
    if (!s || !s->isOpen) co_return;
    const std::wstring fileName = s->displayTitle;
    const std::wstring filePath = s->filePath;
    const uint64_t docId = s->docId;

    winrt::apartment_context uiThread;
    // Fetch metadata asynchronously from MuPDF worker thread.
    auto props = std::make_shared<::brink::DocumentProperties>();
    auto evt = std::make_shared<winrt::handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    s->worker->RequestDocumentProperties(docId, [props, evt](uint64_t, ::brink::DocumentProperties&& p)
    {
        *props = std::move(p);
        SetEvent(evt->get());
    });
    co_await winrt::resume_background();
    WaitForSingleObject(evt->get(), 2000);
    co_await uiThread;
    auto self = weak.get();
    if (!self) co_return;

    ContentDialog dlg;
    dlg.XamlRoot(self->RootGrid().XamlRoot());
    dlg.Title(box_value(L"Document properties"));
    dlg.CloseButtonText(L"Close");

    StackPanel info;
    info.Spacing(6);
    auto addRow = [&](wchar_t const* k, const std::wstring& v)
    {
        if (v.empty()) return;
        Grid r;
        ColumnDefinition c0, c1;
        c0.Width(GridLengthHelper::FromPixels(110));
        c1.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
        r.ColumnDefinitions().Append(c0);
        r.ColumnDefinitions().Append(c1);
        TextBlock kl; kl.Text(k); kl.Opacity(0.65); kl.FontSize(12);
        TextBlock vl; vl.Text(v); vl.FontSize(12); vl.TextWrapping(TextWrapping::Wrap);
        Grid::SetColumn(vl, 1);
        r.Children().Append(kl);
        r.Children().Append(vl);
        info.Children().Append(r);
    };

    addRow(L"File", fileName);
    addRow(L"Path", filePath);
    addRow(L"Title", Utf8ToWide(props->title));
    addRow(L"Author", Utf8ToWide(props->author));
    addRow(L"Subject", Utf8ToWide(props->subject));
    addRow(L"Pages", std::to_wstring(props->pageCount));
    if (props->firstPageWidthPt > 0.0f)
    {
        wchar_t sbuf[64]{};
        swprintf_s(sbuf, L"%.1f × %.1f in", props->firstPageWidthPt / 72.0f, props->firstPageHeightPt / 72.0f);
        addRow(L"Page size", sbuf);
    }
    addRow(L"File size", FormatFileSizeCompact(props->fileSizeBytes));
    addRow(L"Format", Utf8ToWide(props->pdfVersion));
    addRow(L"Signatures", props->hasDigitalSignatures ? L"Digitally signed" : L"None");
    dlg.Content(info);
    co_await dlg.ShowAsync();
}

} // namespace winrt::brink::implementation
