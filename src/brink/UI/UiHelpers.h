#pragma once

#include "CoreUtils.h"
#include "InkTypes.h"
#include "MarkupTypes.h"
#include "UI/Localization.h"

#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Text.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Documents.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Windows.UI.h>
#include <ShObjIdl.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace brink::ui
{

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
namespace shapes = winrt::Microsoft::UI::Xaml::Shapes;
namespace docs = winrt::Microsoft::UI::Xaml::Documents;

// Snipping-Tool-inspired 30-color Pen palette (6 columns x 5 rows)
inline constexpr std::array<InkColor, 30> kPenPalette = {{
    { 0.08f, 0.08f, 0.10f, 1.0f }, { 0.98f, 0.98f, 0.98f, 1.0f }, { 0.80f, 0.80f, 0.82f, 1.0f },
    { 0.62f, 0.62f, 0.65f, 1.0f }, { 0.44f, 0.44f, 0.47f, 1.0f }, { 0.28f, 0.28f, 0.30f, 1.0f },

    { 0.65f, 0.08f, 0.34f, 1.0f }, { 0.88f, 0.15f, 0.15f, 1.0f }, { 0.95f, 0.38f, 0.08f, 1.0f },
    { 0.98f, 0.62f, 0.06f, 1.0f }, { 0.99f, 0.82f, 0.08f, 1.0f }, { 0.96f, 0.92f, 0.18f, 1.0f },

    { 0.60f, 0.84f, 0.12f, 1.0f }, { 0.14f, 0.78f, 0.18f, 1.0f }, { 0.04f, 0.52f, 0.34f, 1.0f },
    { 0.04f, 0.60f, 0.76f, 1.0f }, { 0.08f, 0.36f, 0.92f, 1.0f }, { 0.22f, 0.06f, 0.68f, 1.0f },

    { 0.46f, 0.08f, 0.80f, 1.0f }, { 0.38f, 0.04f, 0.48f, 1.0f }, { 0.96f, 0.82f, 0.74f, 1.0f },
    { 0.74f, 0.56f, 0.40f, 1.0f }, { 0.54f, 0.30f, 0.14f, 1.0f }, { 0.32f, 0.18f, 0.10f, 1.0f },

    { 0.96f, 0.54f, 0.86f, 1.0f }, { 0.98f, 0.76f, 0.48f, 1.0f }, { 0.99f, 0.96f, 0.58f, 1.0f },
    { 0.54f, 0.94f, 0.66f, 1.0f }, { 0.54f, 0.84f, 0.98f, 1.0f }, { 0.76f, 0.72f, 0.96f, 1.0f }
}};

// Snipping-Tool-inspired 6-color Highlighter palette
inline constexpr std::array<InkColor, 6> kHighlighterPalette = {{
    { 1.00f, 0.92f, 0.12f, 0.48f }, { 0.18f, 0.90f, 0.24f, 0.46f }, { 0.20f, 0.78f, 0.98f, 0.46f },
    { 0.96f, 0.22f, 0.60f, 0.44f }, { 0.98f, 0.46f, 0.12f, 0.46f }, { 0.58f, 0.24f, 0.92f, 0.44f }
}};

// Shape & FreeText palettes
inline constexpr std::array<InkColor, 12> kShapePalette = {{
    { 0.10f, 0.10f, 0.12f, 1.0f }, { 0.88f, 0.15f, 0.15f, 1.0f }, { 0.95f, 0.46f, 0.08f, 1.0f },
    { 0.98f, 0.78f, 0.08f, 1.0f }, { 0.12f, 0.66f, 0.28f, 1.0f }, { 0.04f, 0.60f, 0.76f, 1.0f },
    { 0.11f, 0.36f, 0.96f, 1.0f }, { 0.52f, 0.18f, 0.88f, 1.0f }, { 0.88f, 0.20f, 0.58f, 1.0f },
    { 0.50f, 0.30f, 0.14f, 1.0f }, { 0.52f, 0.54f, 0.58f, 1.0f }, { 0.98f, 0.98f, 0.98f, 1.0f }
}};

inline constexpr std::array<InkColor, 6> kFreeTextPalette = {{
    { 0.10f, 0.10f, 0.12f, 1.0f }, { 0.84f, 0.14f, 0.16f, 1.0f }, { 0.08f, 0.38f, 0.88f, 1.0f },
    { 0.10f, 0.56f, 0.26f, 1.0f }, { 0.46f, 0.16f, 0.64f, 1.0f }, { 0.98f, 0.98f, 0.98f, 1.0f }
}};

inline winrt::Windows::UI::Color ToWinUiColor(const InkColor& c, bool forceOpaque = true) noexcept
{
    auto b = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(v * 255.0f), 0l, 255l)); };
    return winrt::Windows::UI::ColorHelper::FromArgb(forceOpaque ? 255 : b(c.a), b(c.r), b(c.g), b(c.b));
}

inline bool ColorNear(const InkColor& a, const InkColor& b) noexcept
{
    return std::abs(a.r - b.r) < 0.06f && std::abs(a.g - b.g) < 0.06f && std::abs(a.b - b.b) < 0.06f;
}

inline ctrl::FontIcon MakeIcon(const wchar_t* glyph, double size = 16.0)
{
    ctrl::FontIcon ic;
    ic.FontFamily(media::FontFamily(L"Segoe Fluent Icons"));
    ic.Glyph(glyph);
    ic.FontSize(size);
    return ic;
}

inline void SetElementCursor(xaml::UIElement const& el, winrt::Microsoft::UI::Input::InputSystemCursorShape shape)
{
    if (!el) return;
    try
    {
        if (auto prot = el.try_as<xaml::IUIElementProtected>())
            prot.ProtectedCursor(winrt::Microsoft::UI::Input::InputSystemCursor::Create(shape));
    }
    catch (...) {}
}

inline ctrl::Button MakeIconBtn(const wchar_t* glyph, const wchar_t* tip, std::function<void()> onClick, double w = 34, double h = 32)
{
    ctrl::Button btn;
    btn.Width(w); btn.Height(h); btn.Padding({ 0, 0, 0, 0 });
    btn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    btn.BorderThickness({ 0, 0, 0, 0 });
    btn.CornerRadius({ 4, 4, 4, 4 });
    btn.Content(MakeIcon(glyph, (h <= 26.0) ? 14.0 : 16.0));
    if (tip && tip[0]) ctrl::ToolTipService::SetToolTip(btn, winrt::box_value(tip));
    if (onClick) btn.Click([fn = std::move(onClick)](auto const&, auto const&) { fn(); });
    return btn;
}

inline ctrl::Button MakeLabeledBtn(const wchar_t* glyph, const wchar_t* text, std::function<void()> onClick)
{
    ctrl::Button btn;
    btn.Height(32); btn.Padding({ 10, 0, 10, 0 });
    btn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    btn.BorderThickness({ 0, 0, 0, 0 });
    btn.CornerRadius({ 4, 4, 4, 4 });
    ctrl::StackPanel sp; sp.Orientation(ctrl::Orientation::Horizontal); sp.Spacing(6);
    if (glyph && glyph[0]) sp.Children().Append(MakeIcon(glyph, 15.0));
    ctrl::TextBlock tb; tb.Text(text); tb.FontSize(12); tb.VerticalAlignment(xaml::VerticalAlignment::Center);
    sp.Children().Append(tb);
    btn.Content(sp);
    if (onClick) btn.Click([fn = std::move(onClick)](auto const&, auto const&) { fn(); });
    return btn;
}

inline void AddMenuItem(ctrl::MenuFlyout const& menu, const wchar_t* text, const wchar_t* glyph,
                        std::function<void()> onClick, bool enabled = true)
{
    ctrl::MenuFlyoutItem item;
    item.Text(text);
    item.IsEnabled(enabled);
    if (glyph && glyph[0]) item.Icon(MakeIcon(glyph, 16.0));
    if (onClick) item.Click([fn = std::move(onClick)](auto const&, auto const&) { fn(); });
    menu.Items().Append(item);
}

inline void SetCols(ctrl::Grid const& g, std::initializer_list<std::pair<double, xaml::GridUnitType>> defs)
{
    for (const auto& [v, t] : defs) { ctrl::ColumnDefinition c; c.Width({ v, t }); g.ColumnDefinitions().Append(c); }
}

inline void SetRows(ctrl::Grid const& g, std::initializer_list<std::pair<double, xaml::GridUnitType>> defs)
{
    for (const auto& [v, t] : defs) { ctrl::RowDefinition r; r.Height({ v, t }); g.RowDefinitions().Append(r); }
}

// Theme-reactive Windows 11 Photos / Snipping-Tool circular swatch grid with dead-centered outer ring on active color.
template <size_t N>
ctrl::Grid MakeSwatchGrid(const std::array<InkColor, N>& palette, const InkColor& current, int cols,
                          bool darkTheme, std::function<void(const InkColor&, std::vector<ctrl::Border>&, size_t)> onPick,
                          double ringSize = 40.0, double dotSize = 32.0, double spacing = 6.0)
{
    ctrl::Grid grid;
    grid.ColumnSpacing(spacing); grid.RowSpacing(spacing);
    const int rows = static_cast<int>((N + cols - 1) / cols);
    for (int c = 0; c < cols; ++c) { ctrl::ColumnDefinition cd; cd.Width({ 1, xaml::GridUnitType::Auto }); grid.ColumnDefinitions().Append(cd); }
    for (int r = 0; r < rows; ++r) { ctrl::RowDefinition rd; rd.Height({ 1, xaml::GridUnitType::Auto }); grid.RowDefinitions().Append(rd); }

    auto rings = std::make_shared<std::vector<ctrl::Border>>();
    rings->reserve(N);
    const auto activeCol = darkTheme ? winrt::Windows::UI::ColorHelper::FromArgb(255, 255, 255, 255)
                                     : winrt::Windows::UI::ColorHelper::FromArgb(235, 28, 28, 32);
    const auto subtleCol = darkTheme ? winrt::Windows::UI::ColorHelper::FromArgb(65, 255, 255, 255)
                                     : winrt::Windows::UI::ColorHelper::FromArgb(55, 0, 0, 0);
    const double ringRadius = ringSize * 0.5;
    const double dotRadius = dotSize * 0.5;

    for (size_t i = 0; i < N; ++i)
    {
        const InkColor c = palette[i];
        ctrl::Border ring;
        ring.Width(ringSize); ring.Height(ringSize); ring.CornerRadius({ ringRadius, ringRadius, ringRadius, ringRadius });
        ring.Padding({ 2, 2, 2, 2 }); ring.BorderThickness({ 2, 2, 2, 2 });
        ring.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        ring.VerticalAlignment(xaml::VerticalAlignment::Center);
        ring.BorderBrush(media::SolidColorBrush(ColorNear(c, current) ? activeCol : winrt::Microsoft::UI::Colors::Transparent()));

        ctrl::Border dot;
        dot.Width(dotSize); dot.Height(dotSize); dot.CornerRadius({ dotRadius, dotRadius, dotRadius, dotRadius });
        dot.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        dot.VerticalAlignment(xaml::VerticalAlignment::Center);
        dot.Background(media::SolidColorBrush(ToWinUiColor(c, true)));
        dot.BorderBrush(media::SolidColorBrush(subtleCol));
        dot.BorderThickness({ 1, 1, 1, 1 });
        ring.Child(dot);

        ctrl::Button btn;
        btn.Width(ringSize); btn.Height(ringSize);
        btn.Padding({ 0, 0, 0, 0 }); btn.MinWidth(0); btn.MinHeight(0);
        btn.HorizontalContentAlignment(xaml::HorizontalAlignment::Center);
        btn.VerticalContentAlignment(xaml::VerticalAlignment::Center);
        btn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        btn.BorderThickness({ 0, 0, 0, 0 }); btn.CornerRadius({ ringRadius, ringRadius, ringRadius, ringRadius });
        btn.Content(ring);
        rings->push_back(ring);

        btn.Click([rings, i, c, activeCol, onPick](auto const&, auto const&) {
            for (size_t k = 0; k < rings->size(); ++k)
                (*rings)[k].BorderBrush(media::SolidColorBrush(k == i ? activeCol : winrt::Microsoft::UI::Colors::Transparent()));
            if (onPick) onPick(c, *rings, i);
        });

        ctrl::Grid::SetColumn(btn, static_cast<int>(i % cols));
        ctrl::Grid::SetRow(btn, static_cast<int>(i / cols));
        grid.Children().Append(btn);
    }
    return grid;
}

// Transparent-background Windows 11 Photos / Snipping-Tool live wave preview.
inline shapes::Path MakeWavePreview(double width, double height, const InkColor& color, double thickness, bool isHighlighter)
{
    shapes::Path path;
    path.Width(width); path.Height(height);
    // Keep highlighter wave vibrant (full saturation) on dark Acrylic just like Windows 11 Photos!
    path.Stroke(media::SolidColorBrush(ToWinUiColor(color, true)));
    path.Opacity(isHighlighter ? 0.92 : 1.0);
    path.StrokeThickness(thickness);
    path.StrokeStartLineCap(media::PenLineCap::Round);
    path.StrokeEndLineCap(media::PenLineCap::Round);
    path.StrokeLineJoin(media::PenLineJoin::Round);
    media::PathGeometry geom;
    media::PathFigure fig;
    const double midY = height * 0.5;
    fig.StartPoint({ 16, static_cast<float>(midY + 6) });
    media::BezierSegment s1;
    s1.Point1({ static_cast<float>(width * 0.26), static_cast<float>(midY - 18) });
    s1.Point2({ static_cast<float>(width * 0.40), static_cast<float>(midY - 14) });
    s1.Point3({ static_cast<float>(width * 0.52), static_cast<float>(midY) });
    media::BezierSegment s2;
    s2.Point1({ static_cast<float>(width * 0.65), static_cast<float>(midY + 16) });
    s2.Point2({ static_cast<float>(width * 0.80), static_cast<float>(midY + 14) });
    s2.Point3({ static_cast<float>(width - 16), static_cast<float>(midY - 6) });
    fig.Segments().Append(s1); fig.Segments().Append(s2);
    geom.Figures().Append(fig);
    path.Data(geom);
    return path;
}

inline ctrl::TextBlock MakeBoldSearchSnippet(const std::string& snippetUtf8, const std::string& queryUtf8, bool matchCase)
{
    ctrl::TextBlock tb;
    tb.FontSize(11);
    tb.TextWrapping(xaml::TextWrapping::Wrap);
    tb.MaxLines(2);
    tb.Opacity(0.84);

    const std::wstring text = Utf8ToWide(snippetUtf8);
    const std::wstring query = Utf8ToWide(queryUtf8);
    if (query.empty()) { tb.Text(text); return tb; }

    auto lowerW = [](std::wstring s) {
        for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
        return s;
    };
    const std::wstring hay = matchCase ? text : lowerW(text);
    const std::wstring ndl = matchCase ? query : lowerW(query);

    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t hit = hay.find(ndl, pos);
        if (hit == std::wstring::npos)
        {
            docs::Run r; r.Text(text.substr(pos)); tb.Inlines().Append(r);
            break;
        }
        if (hit > pos) { docs::Run r; r.Text(text.substr(pos, hit - pos)); tb.Inlines().Append(r); }
        docs::Run boldRun;
        boldRun.Text(text.substr(hit, ndl.size()));
        boldRun.FontWeight(winrt::Microsoft::UI::Text::FontWeights::Bold());
        tb.Inlines().Append(boldRun);
        pos = hit + ndl.size();
    }
    return tb;
}

template <typename PickerT>
inline void InitPickerWithHwnd(PickerT const& picker, HWND hwnd)
{
    if (hwnd) picker.template as<IInitializeWithWindow>()->Initialize(hwnd);
}

inline std::wstring FormatFileSize(uint64_t bytes)
{
    wchar_t buf[64]{};
    if (bytes >= 1024ull * 1024ull) std::swprintf(buf, std::size(buf), L"%.1f MB", double(bytes) / (1024.0 * 1024.0));
    else if (bytes >= 1024ull) std::swprintf(buf, std::size(buf), L"%.0f KB", double(bytes) / 1024.0);
    else std::swprintf(buf, std::size(buf), L"%llu B", static_cast<unsigned long long>(bytes));
    return buf;
}

inline std::wstring FormatRelativeTime(int64_t unixSec)
{
    if (unixSec <= 0) return L"";
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t d = std::max<int64_t>(0, now - unixSec);
    if (d < 60) return T(Str::JustNow);
    if (d < 3600) return std::to_wstring(d / 60) + T(Str::MinAgoSuffix);
    if (d < 86400) return std::to_wstring(d / 3600) + T(Str::HourAgoSuffix);
    if (d < 86400 * 30) return std::to_wstring(d / 86400) + T(Str::DayAgoSuffix);
    return std::to_wstring(d / (86400 * 30)) + T(Str::MonthAgoSuffix);
}

inline std::wstring ExtractFileName(const std::wstring& path)
{
    const size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

inline std::wstring MakeCleanSearchWord(const std::wstring& s)
{
    std::wstring out = s;
    while (!out.empty() && iswspace(out.front())) out.erase(out.begin());
    while (!out.empty() && iswspace(out.back())) out.pop_back();
    return out;
}

} // namespace brink::ui
