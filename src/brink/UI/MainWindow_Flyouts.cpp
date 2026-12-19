#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

// Windows 11 Photos / Snipping-Tool-inspired Acrylic Pen & Highlighter Flyout:
// Colors label -> crisp 6-column circular swatches -> Size label -> vibrant live wave preview -> Slider -> Toggle.
void MainWindow::ShowInkFlyout(bool isHighlighter, xaml::FrameworkElement const& anchor)
{
    if (m_activeToolFlyout) { try { m_activeToolFlyout.Hide(); } catch (...) {} }

    const bool dark = IsDarkEffectiveTheme();
    const ::brink::InkColor curCol = isHighlighter ? m_toolSettings.highlighterColor : m_toolSettings.penColor;
    const double curSize = isHighlighter ? m_toolSettings.highlighterWidthPt : m_toolSettings.penWidthPt;
    const double minSz = isHighlighter ? 6.0 : 0.75;
    const double maxSz = isHighlighter ? 36.0 : 14.0;

    ctrl::StackPanel root;
    root.Spacing(12);
    root.Width(270);

    ctrl::TextBlock colorsLbl;
    colorsLbl.Text(T(Str::Colors));
    colorsLbl.FontSize(13);
    colorsLbl.Opacity(0.92);
    root.Children().Append(colorsLbl);

    auto wave = MakeWavePreview(270, isHighlighter ? 50 : 42, curCol, std::clamp(curSize * (isHighlighter ? 0.95 : 1.5), 1.8, 26.0), isHighlighter);

    auto onPickColor = [this, isHighlighter, wave](const ::brink::InkColor& c, std::vector<xaml::Shapes::Ellipse>&, size_t) {
        if (isHighlighter)
        {
            m_toolSettings.highlighterColor = c;
            m_toolSettings.activeTool = ::brink::InkTool::Highlighter;
            m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Highlighter;
        }
        else
        {
            m_toolSettings.penColor = c;
            m_toolSettings.activeTool = ::brink::InkTool::Pen;
            m_toolSettings.lastInkKind = ::brink::InkStrokeKind::Pen;
        }
        wave.Stroke(media::SolidColorBrush(ToWinUiColor(c, true)));
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
        RefreshToolbarUi();
    };

    if (isHighlighter) root.Children().Append(MakeSwatchGrid(kHighlighterPalette, curCol, 6, dark, onPickColor));
    else               root.Children().Append(MakeSwatchGrid(kPenPalette, curCol, 6, dark, onPickColor));

    ctrl::TextBlock sizeLbl;
    sizeLbl.Text(T(Str::Size));
    sizeLbl.FontSize(13);
    sizeLbl.Opacity(0.92);
    sizeLbl.Margin({ 0, 4, 0, 0 });
    root.Children().Append(sizeLbl);
    root.Children().Append(wave);

    ctrl::Slider slider;
    slider.Minimum(minSz); slider.Maximum(maxSz); slider.StepFrequency(isHighlighter ? 1.0 : 0.25);
    slider.Value(std::clamp(curSize, minSz, maxSz));
    slider.IsThumbToolTipEnabled(true);
    slider.Margin({ 0, -4, 0, 2 });
    slider.ValueChanged([this, isHighlighter, wave](auto const&, ctrl::Primitives::RangeBaseValueChangedEventArgs const& e) {
        const float v = static_cast<float>(e.NewValue());
        if (isHighlighter) m_toolSettings.highlighterWidthPt = v;
        else m_toolSettings.penWidthPt = v;
        wave.StrokeThickness(std::clamp(double(v) * (isHighlighter ? 0.95 : 1.5), 1.8, 26.0));
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    root.Children().Append(slider);

    // Subtle divider + mode toggle
    ctrl::Border div; div.Height(1);
    if (auto d = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"DividerStrokeColorDefaultBrush")).try_as<media::Brush>()) div.Background(d);
    root.Children().Append(div);

    ctrl::Grid togRow;
    SetCols(togRow, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto } });
    ctrl::TextBlock togLbl; togLbl.Text(isHighlighter ? T(Str::SnapToText) : T(Str::PressureSensitivity));
    togLbl.FontSize(13); togLbl.Opacity(0.92); togLbl.VerticalAlignment(xaml::VerticalAlignment::Center);
    ctrl::ToggleSwitch sw; sw.MinWidth(0); sw.OnContent(winrt::box_value(L"")); sw.OffContent(winrt::box_value(L""));
    sw.IsOn(isHighlighter ? (m_toolSettings.highlighterMode == ::brink::HighlighterMode::SmartText) : m_toolSettings.pressureSensitive);
    sw.Toggled([this, isHighlighter, sw](auto const&, auto const&) {
        if (isHighlighter) m_toolSettings.highlighterMode = sw.IsOn() ? ::brink::HighlighterMode::SmartText : ::brink::HighlighterMode::Freehand;
        else m_toolSettings.pressureSensitive = sw.IsOn();
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    ctrl::Grid::SetColumn(togLbl, 0); ctrl::Grid::SetColumn(sw, 1);
    togRow.Children().Append(togLbl); togRow.Children().Append(sw);
    root.Children().Append(togRow);

    ctrl::Flyout flyout;
    flyout.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom);
    flyout.FlyoutPresenterStyle(xaml::Markup::XamlReader::Load(
        L"<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='FlyoutPresenter'>"
        L"<Setter Property='Background' Value='{ThemeResource AcrylicInAppFillColorDefaultBrush}' />"
        L"<Setter Property='BorderBrush' Value='{ThemeResource SurfaceStrokeColorFlyoutBrush}' />"
        L"<Setter Property='BorderThickness' Value='1' />"
        L"<Setter Property='CornerRadius' Value='8' />"
        L"<Setter Property='Padding' Value='16,14,16,14' />"
        L"<Setter Property='MaxWidth' Value='340' />"
        L"</Style>").as<xaml::Style>());
    flyout.Content(root);
    ApplyThemeToFlyout(flyout);
    m_activeToolFlyout = flyout;
    flyout.ShowAt(anchor);
}

// Windows 11 Snipping-Tool-inspired compact horizontal Shapes Bar + GoodNotes Auto-Shape toggle!
void MainWindow::ShowShapesFlyout(xaml::FrameworkElement const& anchor)
{
    if (m_activeToolFlyout) { try { m_activeToolFlyout.Hide(); } catch (...) {} }

    const bool dark = IsDarkEffectiveTheme();
    ctrl::StackPanel bar;
    bar.Orientation(ctrl::Orientation::Horizontal);
    bar.Spacing(4);
    bar.VerticalAlignment(xaml::VerticalAlignment::Center);

    // 1. Auto-Shape (GoodNotes hold-to-snap) toggle button with Fluent PenSparkle (F6C7) icon!
    const auto fgCol = dark ? winrt::Microsoft::UI::Colors::White() : winrt::Windows::UI::ColorHelper::FromArgb(255, 28, 28, 32);
    ctrl::Primitives::ToggleButton autoBtn;
    autoBtn.Width(34); autoBtn.Height(32); autoBtn.Padding({ 0, 0, 0, 0 });
    autoBtn.CornerRadius({ 4, 4, 4, 4 }); autoBtn.BorderThickness({ 0, 0, 0, 0 });
    autoBtn.IsChecked(m_toolSettings.autoShape);
    {
        auto ic = MakeIcon(L"\xF6C7", 16.0);
        ic.Foreground(media::SolidColorBrush(fgCol));
        autoBtn.Content(ic);
    }
    ctrl::ToolTipService::SetToolTip(autoBtn, winrt::box_value(T(Str::AutoShapeTip)));
    autoBtn.Click([this, autoBtn](auto const&, auto const&) {
        m_toolSettings.autoShape = autoBtn.IsChecked().GetBoolean();
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    bar.Children().Append(autoBtn);

    auto addDiv = [&]() {
        ctrl::Border d; d.Width(1); d.Height(20); d.Margin({ 2, 0, 2, 0 });
        if (auto br = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"DividerStrokeColorDefaultBrush")).try_as<media::Brush>()) d.Background(br);
        bar.Children().Append(d);
    };
    addDiv();

    // 2. Crisp vector shape icon buttons (Rectangle, RoundedRect, Ellipse, Triangle, Line, Arrow)
    struct ShapeDef { ::brink::ShapeKind kind; Str tip; const wchar_t* pathData; };
    static constexpr ShapeDef kShapes[] = {
        { ::brink::ShapeKind::Rectangle,   Str::Rectangle,        L"M 2,3 L 14,3 L 14,13 L 2,13 Z" },
        { ::brink::ShapeKind::RoundedRect, Str::RoundedRectangle, L"M 4,3 L 12,3 A 2,2 0 0 1 14,5 L 14,11 A 2,2 0 0 1 12,13 L 4,13 A 2,2 0 0 1 2,11 L 2,5 A 2,2 0 0 1 4,3 Z" },
        { ::brink::ShapeKind::Ellipse,     Str::Oval,             L"M 8,2 A 6,6 0 1 0 8,14 A 6,6 0 1 0 8,2 Z" },
        { ::brink::ShapeKind::Triangle,    Str::Triangle,         L"M 8,2.5 L 14,13.5 L 2,13.5 Z" },
        { ::brink::ShapeKind::Line,        Str::Line,             L"M 2,14 L 14,2" },
        { ::brink::ShapeKind::Arrow,       Str::Arrow,            L"M 2,14 L 13,3 M 7,3 L 13,3 L 13,9" }
    };

    auto shapeBtns = std::make_shared<std::vector<ctrl::Primitives::ToggleButton>>();
    for (const auto& sd : kShapes)
    {
        ctrl::Primitives::ToggleButton tb;
        tb.Width(34); tb.Height(32); tb.Padding({ 0, 0, 0, 0 });
        tb.CornerRadius({ 4, 4, 4, 4 }); tb.BorderThickness({ 0, 0, 0, 0 });
        tb.IsChecked(m_toolSettings.shapeKind == sd.kind);
        ctrl::ToolTipService::SetToolTip(tb, winrt::box_value(T(sd.tip)));

        const std::wstring xamlPath = std::wstring(
            L"<Path xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Width='16' Height='16' StrokeThickness='1.4' "
            L"StrokeStartLineCap='Round' StrokeEndLineCap='Round' StrokeLineJoin='Round' Data='") + sd.pathData + L"'/>";
        auto p = xaml::Markup::XamlReader::Load(xamlPath).as<xaml::Shapes::Path>();
        p.Stroke(media::SolidColorBrush(fgCol));
        tb.Content(p);
        shapeBtns->push_back(tb);

        tb.Click([this, kind = sd.kind, tb, shapeBtns](auto const&, auto const&) {
            m_toolSettings.shapeKind = kind;
            m_toolSettings.activeTool = ::brink::InkTool::Shape;
            for (auto& b : *shapeBtns) b.IsChecked(b == tb);
            if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
            RefreshToolbarUi();
        });
        bar.Children().Append(tb);
    }
    addDiv();

    // 3. Outline color + stroke width picker button (Snipping-Tool style)
    ctrl::Button outlineBtn;
    outlineBtn.Height(32); outlineBtn.Padding({ 8, 0, 8, 0 });
    outlineBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    outlineBtn.BorderThickness({ 0, 0, 0, 0 }); outlineBtn.CornerRadius({ 4, 4, 4, 4 });

    ctrl::StackPanel oc; oc.Orientation(ctrl::Orientation::Horizontal); oc.Spacing(6); oc.VerticalAlignment(xaml::VerticalAlignment::Center);
    ctrl::Border swatchDot; swatchDot.Width(14); swatchDot.Height(14); swatchDot.CornerRadius({ 7, 7, 7, 7 });
    swatchDot.BorderThickness({ 2.5, 2.5, 2.5, 2.5 });
    auto syncStrokeDot = [this, swatchDot, dark]() {
        swatchDot.BorderBrush(m_toolSettings.shapeHasStroke
            ? media::SolidColorBrush(ToWinUiColor(m_toolSettings.shapeColor, true))
            : media::SolidColorBrush(dark ? winrt::Windows::UI::ColorHelper::FromArgb(80, 255, 255, 255) : winrt::Windows::UI::ColorHelper::FromArgb(70, 0, 0, 0)));
    };
    syncStrokeDot();
    ctrl::TextBlock olLbl; olLbl.Text(T(Str::Outline)); olLbl.FontSize(12); olLbl.VerticalAlignment(xaml::VerticalAlignment::Center);
    oc.Children().Append(swatchDot); oc.Children().Append(olLbl); oc.Children().Append(MakeIcon(L"\xE70D", 9));
    outlineBtn.Content(oc);

    ctrl::StackPanel subPanel; subPanel.Spacing(10); subPanel.Width(264);
    ctrl::Button noOutlineBtn; noOutlineBtn.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
    noOutlineBtn.Content(winrt::box_value(T(Str::NoOutline))); noOutlineBtn.FontSize(12); noOutlineBtn.Height(30);
    noOutlineBtn.Click([this, syncStrokeDot](auto const&, auto const&) {
        m_toolSettings.shapeHasStroke = false;
        if (!m_toolSettings.shapeHasFill) m_toolSettings.shapeHasFill = true; // Keep shape visible!
        syncStrokeDot();
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    subPanel.Children().Append(noOutlineBtn);
    subPanel.Children().Append(MakeSwatchGrid(kShapePalette, m_toolSettings.shapeColor, 6, dark,
        [this, syncStrokeDot](const ::brink::InkColor& c, std::vector<xaml::Shapes::Ellipse>&, size_t) {
            m_toolSettings.shapeColor = c;
            m_toolSettings.shapeHasStroke = true;
            m_toolSettings.activeTool = ::brink::InkTool::Shape;
            syncStrokeDot();
            if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
            RefreshToolbarUi();
        }, 38.0, 28.0, 6.0));
    ctrl::TextBlock sl; sl.Text(T(Str::StrokeWidth)); sl.FontSize(12); sl.Opacity(0.85);
    ctrl::Slider wSlider; wSlider.Minimum(1.0); wSlider.Maximum(10.0); wSlider.StepFrequency(0.5);
    wSlider.Value(std::clamp(double(m_toolSettings.shapeWidthPt), 1.0, 10.0));
    wSlider.ValueChanged([this](auto const&, ctrl::Primitives::RangeBaseValueChangedEventArgs const& e) {
        m_toolSettings.shapeWidthPt = static_cast<float>(e.NewValue());
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    subPanel.Children().Append(sl); subPanel.Children().Append(wSlider);
    ctrl::Flyout outlineFlyout; outlineFlyout.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom); outlineFlyout.Content(subPanel);
    outlineFlyout.FlyoutPresenterStyle(xaml::Markup::XamlReader::Load(
        L"<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='FlyoutPresenter'>"
        L"<Setter Property='Background' Value='{ThemeResource AcrylicInAppFillColorDefaultBrush}' />"
        L"<Setter Property='BorderBrush' Value='{ThemeResource SurfaceStrokeColorFlyoutBrush}' />"
        L"<Setter Property='BorderThickness' Value='1' />"
        L"<Setter Property='CornerRadius' Value='8' />"
        L"<Setter Property='Padding' Value='16,14,16,14' />"
        L"<Setter Property='MaxWidth' Value='340' />"
        L"</Style>").as<xaml::Style>());
    ApplyThemeToFlyout(outlineFlyout);
    outlineBtn.Flyout(outlineFlyout);
    bar.Children().Append(outlineBtn);

    // 4. Fill color + opacity + No-fill picker button (Snipping-Tool style)
    ctrl::Button fillBtn;
    fillBtn.Height(32); fillBtn.Padding({ 8, 0, 8, 0 });
    fillBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    fillBtn.BorderThickness({ 0, 0, 0, 0 }); fillBtn.CornerRadius({ 4, 4, 4, 4 });

    ctrl::StackPanel fc; fc.Orientation(ctrl::Orientation::Horizontal); fc.Spacing(6); fc.VerticalAlignment(xaml::VerticalAlignment::Center);
    ctrl::Border fillDot; fillDot.Width(14); fillDot.Height(14); fillDot.CornerRadius({ 7, 7, 7, 7 });
    fillDot.BorderThickness({ 1.2, 1.2, 1.2, 1.2 });
    fillDot.BorderBrush(media::SolidColorBrush(dark ? winrt::Windows::UI::ColorHelper::FromArgb(140, 255, 255, 255) : winrt::Windows::UI::ColorHelper::FromArgb(120, 0, 0, 0)));
    auto syncFillDot = [this, fillDot]() {
        fillDot.Background(m_toolSettings.shapeHasFill
            ? media::SolidColorBrush(ToWinUiColor(m_toolSettings.shapeFillColor, true))
            : media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    };
    syncFillDot();
    ctrl::TextBlock flLbl; flLbl.Text(T(Str::Fill)); flLbl.FontSize(12); flLbl.VerticalAlignment(xaml::VerticalAlignment::Center);
    fc.Children().Append(fillDot); fc.Children().Append(flLbl); fc.Children().Append(MakeIcon(L"\xE70D", 9));
    fillBtn.Content(fc);

    ctrl::StackPanel fillPanel; fillPanel.Spacing(10); fillPanel.Width(264);
    ctrl::Button noFillBtn; noFillBtn.HorizontalAlignment(xaml::HorizontalAlignment::Stretch);
    noFillBtn.Content(winrt::box_value(T(Str::NoFill))); noFillBtn.FontSize(12); noFillBtn.Height(30);
    noFillBtn.Click([this, syncFillDot](auto const&, auto const&) {
        m_toolSettings.shapeHasFill = false;
        syncFillDot();
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    fillPanel.Children().Append(noFillBtn);
    fillPanel.Children().Append(MakeSwatchGrid(kShapePalette, m_toolSettings.shapeFillColor, 6, dark,
        [this, syncFillDot](const ::brink::InkColor& c, std::vector<xaml::Shapes::Ellipse>&, size_t) {
            const float a = std::clamp(m_toolSettings.shapeFillColor.a, 0.10f, 1.0f);
            m_toolSettings.shapeFillColor = { c.r, c.g, c.b, a };
            m_toolSettings.shapeHasFill = true;
            m_toolSettings.activeTool = ::brink::InkTool::Shape;
            syncFillDot();
            if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
            RefreshToolbarUi();
        }, 38.0, 28.0, 6.0));
    ctrl::TextBlock opLbl; opLbl.Text(T(Str::FillOpacity)); opLbl.FontSize(12); opLbl.Opacity(0.85);
    ctrl::Slider opSlider; opSlider.Minimum(10.0); opSlider.Maximum(100.0); opSlider.StepFrequency(5.0);
    opSlider.Value(std::clamp(double(m_toolSettings.shapeFillColor.a * 100.0f), 10.0, 100.0));
    opSlider.ValueChanged([this](auto const&, ctrl::Primitives::RangeBaseValueChangedEventArgs const& e) {
        m_toolSettings.shapeFillColor.a = static_cast<float>(e.NewValue() / 100.0);
        if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings);
    });
    fillPanel.Children().Append(opLbl); fillPanel.Children().Append(opSlider);
    ctrl::Flyout fillFlyout; fillFlyout.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom); fillFlyout.Content(fillPanel);
    fillFlyout.FlyoutPresenterStyle(xaml::Markup::XamlReader::Load(
        L"<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='FlyoutPresenter'>"
        L"<Setter Property='Background' Value='{ThemeResource AcrylicInAppFillColorDefaultBrush}' />"
        L"<Setter Property='BorderBrush' Value='{ThemeResource SurfaceStrokeColorFlyoutBrush}' />"
        L"<Setter Property='BorderThickness' Value='1' />"
        L"<Setter Property='CornerRadius' Value='8' />"
        L"<Setter Property='Padding' Value='16,14,16,14' />"
        L"<Setter Property='MaxWidth' Value='340' />"
        L"</Style>").as<xaml::Style>());
    ApplyThemeToFlyout(fillFlyout);
    fillBtn.Flyout(fillFlyout);
    bar.Children().Append(fillBtn);

    ctrl::Flyout flyout;
    flyout.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom);
    flyout.FlyoutPresenterStyle(xaml::Markup::XamlReader::Load(
        L"<Style xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='FlyoutPresenter'>"
        L"<Setter Property='MaxWidth' Value='640' /><Setter Property='Padding' Value='8,6,8,6' /></Style>").as<xaml::Style>());
    flyout.Content(bar);
    ApplyThemeToFlyout(flyout);
    m_activeToolFlyout = flyout;
    flyout.ShowAt(anchor);
}

} // namespace winrt::brink::implementation
