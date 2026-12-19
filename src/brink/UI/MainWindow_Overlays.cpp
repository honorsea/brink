#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

#include <MemoryBuffer.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
namespace shapes = winrt::Microsoft::UI::Xaml::Shapes;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

void MainWindow::OpenFreeTextEditor(uint32_t pageIndex, float xPt, float yPt, uint64_t existingId, float initialWidthPt)
{
    CloseAllInlineOverlays(true);
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->annotations) return;

    m_editingFreeText = true;
    m_ftPage = pageIndex;
    m_ftExistingId = existingId;
    std::wstring initText;
    if (existingId != 0)
    {
        ::brink::FreeTextAnnot ex{};
        if (s->annotations->TryGetFreeText(existingId, ex))
        {
            m_ftRect = ex.rect; m_ftTextColor = ex.textColor;
            m_ftFontSizePt = ex.fontSizePt; m_ftBold = ex.bold; m_ftItalic = ex.italic;
            initText = ::brink::Utf8ToWide(ex.text);
        }
        m_renderer->SetEditingFreeTextId(existingId);
        RequestRender();
    }
    else
    {
        const float initW = std::clamp(initialWidthPt, 72.0f, 700.0f);
        m_ftRect = { xPt, yPt, xPt + initW, yPt + 38.0f };
        m_ftTextColor = kFreeTextPalette[0]; m_ftFontSizePt = 13.0f; m_ftBold = false; m_ftItalic = false;
    }

    const bool dark = IsDarkEffectiveTheme();
    const auto accentCol = winrt::Windows::UI::ColorHelper::FromArgb(220, 0x00, 0x78, 0xD4);
    const auto barBg = dark ? winrt::Windows::UI::ColorHelper::FromArgb(242, 44, 44, 48)
                            : winrt::Windows::UI::ColorHelper::FromArgb(245, 252, 252, 254);
    const auto barBorder = dark ? winrt::Windows::UI::ColorHelper::FromArgb(40, 255, 255, 255)
                                : winrt::Windows::UI::ColorHelper::FromArgb(32, 0, 0, 0);

    // 1. Sleek native Fluent 2 floating mini toolbar (Acrylic-like elevated card + ThemeShadow + icons)
    ctrl::Border mini;
    mini.CornerRadius({ 8, 8, 8, 8 }); mini.Padding({ 6, 4, 6, 4 });
    mini.Background(media::SolidColorBrush(barBg));
    mini.BorderBrush(media::SolidColorBrush(barBorder));
    mini.BorderThickness({ 1, 1, 1, 1 });
    mini.Shadow(media::ThemeShadow{}); mini.Translation({ 0, 0, 24 });
    ApplyThemeToElement(mini);

    ctrl::StackPanel bar; bar.Orientation(ctrl::Orientation::Horizontal); bar.Spacing(3); bar.VerticalAlignment(xaml::VerticalAlignment::Center);

    // Move handle inside toolbar (no weird floating blue circle!)
    ctrl::Border moveHandle; moveHandle.Width(26); moveHandle.Height(26); moveHandle.CornerRadius({ 4, 4, 4, 4 });
    moveHandle.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    moveHandle.Child(MakeIcon(L"\xE7C2", 12));
    ctrl::ToolTipService::SetToolTip(moveHandle, winrt::box_value(T(Str::DragToMove)));
    moveHandle.PointerPressed([this, moveHandle](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        m_ftMoving = true; auto p = e.GetCurrentPoint(InlineOverlayCanvas()).Position();
        m_ftMoveStartX = p.X; m_ftMoveStartY = p.Y; m_ftMoveStartRect = m_ftRect;
        moveHandle.CapturePointer(e.Pointer()); e.Handled(true);
    });
    moveHandle.PointerMoved([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        if (!m_ftMoving || !m_viewport) return;
        const float z = std::max(0.05f, m_viewport->State().zoom);
        auto p = e.GetCurrentPoint(InlineOverlayCanvas()).Position();
        const float dx = static_cast<float>((p.X - m_ftMoveStartX) / z);
        const float dy = static_cast<float>((p.Y - m_ftMoveStartY) / z);
        m_ftRect = { m_ftMoveStartRect.x0 + dx, m_ftMoveStartRect.y0 + dy, m_ftMoveStartRect.x1 + dx, m_ftMoveStartRect.y1 + dy };
        RepositionActiveInlineOverlay(); e.Handled(true);
    });
    moveHandle.PointerReleased([this, moveHandle](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        m_ftMoving = false; moveHandle.ReleasePointerCapture(e.Pointer()); e.Handled(true);
    });
    bar.Children().Append(moveHandle);

    auto addDiv = [&]() { ctrl::Border d; d.Width(1); d.Height(16); d.Margin({ 2, 0, 2, 0 }); d.Background(media::SolidColorBrush(barBorder)); bar.Children().Append(d); };
    addDiv();

    // Compact concentric Ellipse color swatches (0px DPI rounding offset, includes White!)
    const auto subtleDotBorder = dark ? winrt::Windows::UI::ColorHelper::FromArgb(75, 255, 255, 255)
                                      : winrt::Windows::UI::ColorHelper::FromArgb(75, 0, 0, 0);
    auto swatchRings = std::make_shared<std::vector<shapes::Ellipse>>();
    for (size_t i = 0; i < kFreeTextPalette.size(); ++i)
    {
        const auto c = kFreeTextPalette[i];
        ctrl::Grid cell; cell.Width(24); cell.Height(24);
        shapes::Ellipse ring; ring.Width(24); ring.Height(24);
        ring.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        ring.VerticalAlignment(xaml::VerticalAlignment::Center);
        ring.StrokeThickness(2.0);
        ring.Stroke(media::SolidColorBrush(ColorNear(c, m_ftTextColor) ? accentCol : winrt::Microsoft::UI::Colors::Transparent()));
        shapes::Ellipse dot; dot.Width(16); dot.Height(16);
        dot.HorizontalAlignment(xaml::HorizontalAlignment::Center);
        dot.VerticalAlignment(xaml::VerticalAlignment::Center);
        dot.Fill(media::SolidColorBrush(ToWinUiColor(c, true)));
        dot.Stroke(media::SolidColorBrush(subtleDotBorder));
        dot.StrokeThickness(1.0);
        cell.Children().Append(ring); cell.Children().Append(dot);
        swatchRings->push_back(ring);

        ctrl::Button sb; sb.Width(24); sb.Height(24); sb.Padding({ 0, 0, 0, 0 }); sb.MinWidth(0); sb.MinHeight(0);
        sb.HorizontalContentAlignment(xaml::HorizontalAlignment::Center);
        sb.VerticalContentAlignment(xaml::VerticalAlignment::Center);
        sb.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        sb.BorderThickness({ 0, 0, 0, 0 }); sb.CornerRadius({ 12, 12, 12, 12 }); sb.Content(cell);
        sb.Click([this, c, i, swatchRings, accentCol](auto const&, auto const&) {
            m_ftTextColor = c;
            if (m_ftTextBox)
            {
                auto br = media::SolidColorBrush(ToWinUiColor(c, true));
                const bool isLightText = (c.r > 0.8f && c.g > 0.8f && c.b > 0.8f);
                m_ftTextBox.Foreground(br);
                auto rd = m_ftTextBox.Resources();
                rd.Insert(winrt::box_value(L"TextControlForeground"), br);
                rd.Insert(winrt::box_value(L"TextControlForegroundPointerOver"), br);
                rd.Insert(winrt::box_value(L"TextControlForegroundFocused"), br);
                m_ftTextBox.RequestedTheme(isLightText ? xaml::ElementTheme::Light : xaml::ElementTheme::Dark);
                m_ftTextBox.RequestedTheme(isLightText ? xaml::ElementTheme::Dark : xaml::ElementTheme::Light);
                m_ftTextBox.Focus(xaml::FocusState::Programmatic);
            }
            for (size_t k = 0; k < swatchRings->size(); ++k)
                (*swatchRings)[k].Stroke(media::SolidColorBrush(k == i ? accentCol : winrt::Microsoft::UI::Colors::Transparent()));
        });
        bar.Children().Append(sb);
    }
    addDiv();

    // Size A- / A+ + Bold & Italic ToggleButtons + Delete & Done Fluent icons
    auto sizeDec = MakeIconBtn(L"\xE8E7", T(Str::DecreaseFontSize), [this]() { m_ftFontSizePt = std::max(8.0f, m_ftFontSizePt - 2.0f); RepositionActiveInlineOverlay(); }, 26, 26);
    auto sizeInc = MakeIconBtn(L"\xE8E8", T(Str::IncreaseFontSize), [this]() { m_ftFontSizePt = std::min(48.0f, m_ftFontSizePt + 2.0f); RepositionActiveInlineOverlay(); }, 26, 26);
    ctrl::Primitives::ToggleButton boldBtn; boldBtn.Width(26); boldBtn.Height(26); boldBtn.Padding({ 0, 0, 0, 0 });
    boldBtn.BorderThickness({ 0, 0, 0, 0 }); boldBtn.CornerRadius({ 4, 4, 4, 4 }); boldBtn.IsChecked(m_ftBold);
    boldBtn.Content(MakeIcon(L"\xE8DD", 12)); ctrl::ToolTipService::SetToolTip(boldBtn, winrt::box_value(T(Str::Bold)));
    boldBtn.Click([this, boldBtn](auto const&, auto const&) {
        m_ftBold = boldBtn.IsChecked().GetBoolean();
        if (m_ftTextBox) { m_ftTextBox.FontWeight(m_ftBold ? winrt::Microsoft::UI::Text::FontWeights::Bold() : winrt::Microsoft::UI::Text::FontWeights::Normal()); m_ftTextBox.Focus(xaml::FocusState::Programmatic); }
    });
    ctrl::Primitives::ToggleButton italBtn; italBtn.Width(26); italBtn.Height(26); italBtn.Padding({ 0, 0, 0, 0 });
    italBtn.BorderThickness({ 0, 0, 0, 0 }); italBtn.CornerRadius({ 4, 4, 4, 4 }); italBtn.IsChecked(m_ftItalic);
    italBtn.Content(MakeIcon(L"\xE8DB", 12)); ctrl::ToolTipService::SetToolTip(italBtn, winrt::box_value(T(Str::Italic)));
    italBtn.Click([this, italBtn](auto const&, auto const&) {
        m_ftItalic = italBtn.IsChecked().GetBoolean();
        if (m_ftTextBox) { m_ftTextBox.FontStyle(m_ftItalic ? winrt::Windows::UI::Text::FontStyle::Italic : winrt::Windows::UI::Text::FontStyle::Normal); m_ftTextBox.Focus(xaml::FocusState::Programmatic); }
    });
    bar.Children().Append(sizeDec); bar.Children().Append(sizeInc); bar.Children().Append(boldBtn); bar.Children().Append(italBtn);
    addDiv();

    auto delBtn = MakeIconBtn(L"\xE74D", T(Str::DeleteTextBox), [this]() {
        const uint64_t id = m_ftExistingId;
        CommitFreeTextEditor(false);
        if (id != 0) if (auto ses = ActiveSession(); ses && ses->annotations && ses->annotations->RemoveFreeText(id))
        { UpdateTabHeader(ses); RefreshToolbarUi(); RequestRender(); }
    }, 26, 26);
    auto okBtn = MakeIconBtn(L"\xE73E", T(Str::Done), [this]() { CommitFreeTextEditor(true); }, 26, 26);
    bar.Children().Append(delBtn); bar.Children().Append(okBtn);
    mini.Child(bar);
    m_ftMiniBar = mini;

    // 2. Truly transparent auto-growing TextBox with dashed outline + live right-edge width resize grip!
    ctrl::Grid boxWrap;
    shapes::Rectangle dashedBorder;
    dashedBorder.RadiusX(3); dashedBorder.RadiusY(3);
    dashedBorder.Stroke(media::SolidColorBrush(accentCol));
    dashedBorder.StrokeThickness(1.2);
    media::DoubleCollection dashes; dashes.Append(4.0); dashes.Append(3.0);
    dashedBorder.StrokeDashArray(dashes);
    dashedBorder.Fill(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(14, 0x00, 0x78, 0xD4)));
    dashedBorder.IsHitTestVisible(false);

    ctrl::TextBox tb;
    if (auto st = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"TransparentInlineTextBoxStyle")).try_as<xaml::Style>()) tb.Style(st);
    const bool isLightText = (m_ftTextColor.r > 0.8f && m_ftTextColor.g > 0.8f && m_ftTextColor.b > 0.8f);
    tb.RequestedTheme(isLightText ? xaml::ElementTheme::Dark : xaml::ElementTheme::Light);
    tb.FontFamily(media::FontFamily(L"Segoe UI"));
    tb.AcceptsReturn(true); tb.TextWrapping(xaml::TextWrapping::Wrap);
    tb.Padding({ 3, 2, 3, 2 });
    tb.PlaceholderText(T(Str::TypeTextPlaceholder));
    tb.Text(initText);
    {
        auto fg = media::SolidColorBrush(ToWinUiColor(m_ftTextColor, true));
        tb.Foreground(fg);
        auto rd = tb.Resources();
        rd.Insert(winrt::box_value(L"TextControlForeground"), fg);
        rd.Insert(winrt::box_value(L"TextControlForegroundPointerOver"), fg);
        rd.Insert(winrt::box_value(L"TextControlForegroundFocused"), fg);
        rd.Insert(winrt::box_value(L"TextControlPlaceholderForeground"), media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(140, 120, 120, 128)));
    }
    tb.FontWeight(m_ftBold ? winrt::Microsoft::UI::Text::FontWeights::Bold() : winrt::Microsoft::UI::Text::FontWeights::Normal());
    tb.FontStyle(m_ftItalic ? winrt::Windows::UI::Text::FontStyle::Italic : winrt::Windows::UI::Text::FontStyle::Normal());
    tb.KeyDown([this](auto const&, xaml::Input::KeyRoutedEventArgs const& e) {
        if (e.Key() == winrt::Windows::System::VirtualKey::Escape) { CommitFreeTextEditor(false); e.Handled(true); }
    });
    tb.Loaded([tb](auto const&, auto const&) {
        tb.Focus(xaml::FocusState::Programmatic);
        tb.SelectionStart(static_cast<int32_t>(tb.Text().size()));
    });

    // Right-edge width resize handle (positioned outside text area so wrap width matches rendered PDF 1:1!)
    ctrl::Border resizeGrip;
    resizeGrip.Width(10);
    resizeGrip.Margin({ 0, 0, -5, 0 });
    resizeGrip.HorizontalAlignment(xaml::HorizontalAlignment::Right);
    resizeGrip.VerticalAlignment(xaml::VerticalAlignment::Stretch);
    resizeGrip.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
    SetElementCursor(resizeGrip, winrt::Microsoft::UI::Input::InputSystemCursorShape::SizeWestEast);
    ctrl::ToolTipService::SetToolTip(resizeGrip, winrt::box_value(T(Str::DragToResizeWidth)));

    ctrl::Border gripPill;
    gripPill.Width(3); gripPill.Height(18); gripPill.CornerRadius({ 1.5, 1.5, 1.5, 1.5 });
    gripPill.HorizontalAlignment(xaml::HorizontalAlignment::Center);
    gripPill.VerticalAlignment(xaml::VerticalAlignment::Center);
    gripPill.Background(media::SolidColorBrush(accentCol));
    resizeGrip.Child(gripPill);

    resizeGrip.PointerPressed([this, resizeGrip](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        m_ftResizing = true;
        m_ftResizeStartX = e.GetCurrentPoint(InlineOverlayCanvas()).Position().X;
        m_ftResizeStartW = m_ftRect.Width();
        resizeGrip.CapturePointer(e.Pointer());
        e.Handled(true);
    });
    resizeGrip.PointerMoved([this](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        if (!m_ftResizing || !m_viewport) return;
        const float z = std::max(0.05f, m_viewport->State().zoom);
        const double dxPt = (e.GetCurrentPoint(InlineOverlayCanvas()).Position().X - m_ftResizeStartX) / z;
        const float newW = static_cast<float>(std::clamp(m_ftResizeStartW + dxPt, 72.0, 700.0));
        m_ftRect.x1 = m_ftRect.x0 + newW;
        RepositionActiveInlineOverlay();
        e.Handled(true);
    });
    resizeGrip.PointerReleased([this, resizeGrip](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
        m_ftResizing = false;
        resizeGrip.ReleasePointerCapture(e.Pointer());
        if (m_ftTextBox) m_ftTextBox.Focus(xaml::FocusState::Programmatic);
        e.Handled(true);
    });

    boxWrap.Children().Append(dashedBorder);
    boxWrap.Children().Append(tb);
    boxWrap.Children().Append(resizeGrip);
    m_ftTextBox = tb;
    m_ftContainer = boxWrap;

    InlineOverlayCanvas().Children().Append(m_ftMiniBar);
    InlineOverlayCanvas().Children().Append(m_ftContainer);
    InlineOverlayCanvas().Visibility(xaml::Visibility::Visible);
    RepositionActiveInlineOverlay();
    tb.Focus(xaml::FocusState::Programmatic);
    if (m_dispatcher)
        m_dispatcher.TryEnqueue([tb]() { try { tb.Focus(xaml::FocusState::Programmatic); tb.SelectionStart(static_cast<int32_t>(tb.Text().size())); } catch (...) {} });
}

void MainWindow::CommitFreeTextEditor(bool saveChanges)
{
    if (!m_editingFreeText) return;
    const std::string text = m_ftTextBox ? ::brink::WideToUtf8(m_ftTextBox.Text().c_str()) : "";
    // Capture actual auto-grown wrapped height BEFORE removing from visual tree (preserve user's exact m_ftRect width!)
    if (m_ftContainer && m_viewport)
    {
        const float z = std::max(0.05f, m_viewport->State().zoom);
        const double actH = m_ftContainer.ActualHeight();
        if (actH > 12.0) m_ftRect.y1 = m_ftRect.y0 + std::max(24.0f, static_cast<float>(actH / z) + 6.0f);
    }
    if (m_ftContainer) { uint32_t i = 0; if (InlineOverlayCanvas().Children().IndexOf(m_ftContainer, i)) InlineOverlayCanvas().Children().RemoveAt(i); }
    if (m_ftMiniBar)   { uint32_t i = 0; if (InlineOverlayCanvas().Children().IndexOf(m_ftMiniBar, i)) InlineOverlayCanvas().Children().RemoveAt(i); }
    m_ftContainer = nullptr; m_ftMiniBar = nullptr; m_ftTextBox = nullptr;
    m_editingFreeText = false; m_ftMoving = false; m_ftResizing = false;
    m_renderer->SetEditingFreeTextId(0);
    if (InlineOverlayCanvas().Children().Size() == 0) InlineOverlayCanvas().Visibility(xaml::Visibility::Collapsed);

    auto s = ActiveSession();
    if (saveChanges && s && s->annotations && !text.empty())
    {
        ::brink::FreeTextAnnot ft{};
        ft.pageIndex = m_ftPage; ft.rect = m_ftRect; ft.text = text;
        ft.textColor = m_ftTextColor; ft.fontSizePt = m_ftFontSizePt;
        ft.bold = m_ftBold; ft.italic = m_ftItalic; ft.hasBackground = false;
        if (m_ftExistingId != 0) s->annotations->UpdateFreeTextFull(m_ftExistingId, ft);
        else s->annotations->AddFreeText(std::move(ft));
        UpdateTabHeader(s); RefreshToolbarUi();
        if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
    }
    RequestRender();
}

void MainWindow::OpenStickyNotePopup(uint32_t pageIndex, float xPt, float yPt, uint64_t existingId)
{
    CloseAllInlineOverlays(true);
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->annotations) return;
    m_editingNote = true; m_notePage = pageIndex; m_noteExistingId = existingId; m_noteXPt = xPt; m_noteYPt = yPt;

    std::wstring initText;
    if (existingId != 0)
    {
        ::brink::StickyNoteAnnot n{};
        if (s->annotations->TryGetStickyNote(existingId, n)) { m_noteXPt = n.xPt; m_noteYPt = n.yPt; initText = ::brink::Utf8ToWide(n.text); }
    }

    const bool dark = IsDarkEffectiveTheme();
    ctrl::Border card; card.Width(244); card.CornerRadius({ 8, 8, 8, 8 }); card.Padding({ 10, 8, 10, 10 });
    card.Background(media::SolidColorBrush(dark ? winrt::Windows::UI::ColorHelper::FromArgb(245, 42, 42, 46) : winrt::Windows::UI::ColorHelper::FromArgb(250, 255, 252, 240)));
    card.BorderBrush(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(140, 234, 179, 8)));
    card.BorderThickness({ 1, 1, 1, 1 });
    card.Shadow(media::ThemeShadow{}); card.Translation({ 0, 0, 24 });
    ApplyThemeToElement(card);

    ctrl::StackPanel sp; sp.Spacing(8);
    ctrl::Grid hdr;
    SetCols(hdr, { { 1, xaml::GridUnitType::Star }, { 0, xaml::GridUnitType::Auto }, { 0, xaml::GridUnitType::Auto } });
    ctrl::TextBlock ttl; ttl.Text(T(Str::StickyNoteTitle)); ttl.FontSize(12); ttl.FontWeight(winrt::Microsoft::UI::Text::FontWeights::SemiBold()); ttl.VerticalAlignment(xaml::VerticalAlignment::Center);
    auto del = MakeIconBtn(L"\xE74D", T(Str::DeleteNote), [this]() {
        const uint64_t id = m_noteExistingId;
        CloseStickyNotePopup(false);
        if (id != 0) if (auto ses = ActiveSession(); ses && ses->annotations && ses->annotations->RemoveStickyNote(id))
        { UpdateTabHeader(ses); RefreshToolbarUi(); RequestRender(); }
    }, 26, 26);
    auto done = MakeIconBtn(L"\xE73E", T(Str::SaveNoteTip), [this]() { CloseStickyNotePopup(true); }, 26, 26);
    ctrl::Grid::SetColumn(ttl, 0); ctrl::Grid::SetColumn(del, 1); ctrl::Grid::SetColumn(done, 2);
    hdr.Children().Append(ttl); hdr.Children().Append(del); hdr.Children().Append(done);

    ctrl::TextBox tb; tb.AcceptsReturn(true); tb.TextWrapping(xaml::TextWrapping::Wrap);
    tb.MinHeight(72); tb.MaxHeight(160); tb.FontSize(12); tb.PlaceholderText(T(Str::TypeNotePlaceholder)); tb.Text(initText);
    tb.KeyDown([this](auto const&, xaml::Input::KeyRoutedEventArgs const& e) {
        if (e.Key() == winrt::Windows::System::VirtualKey::Escape) { CloseStickyNotePopup(false); e.Handled(true); }
    });
    sp.Children().Append(hdr); sp.Children().Append(tb);
    card.Child(sp);

    m_noteTextBox = tb; m_noteContainer = card;
    InlineOverlayCanvas().Children().Append(m_noteContainer);
    InlineOverlayCanvas().Visibility(xaml::Visibility::Visible);
    RepositionActiveInlineOverlay();
    tb.Focus(xaml::FocusState::Programmatic);
}

void MainWindow::CloseStickyNotePopup(bool saveChanges)
{
    if (!m_editingNote) return;
    const std::string text = m_noteTextBox ? ::brink::WideToUtf8(m_noteTextBox.Text().c_str()) : "";
    if (m_noteContainer) { uint32_t i = 0; if (InlineOverlayCanvas().Children().IndexOf(m_noteContainer, i)) InlineOverlayCanvas().Children().RemoveAt(i); }
    m_noteContainer = nullptr; m_noteTextBox = nullptr; m_editingNote = false;
    if (InlineOverlayCanvas().Children().Size() == 0) InlineOverlayCanvas().Visibility(xaml::Visibility::Collapsed);

    auto s = ActiveSession();
    if (saveChanges && s && s->annotations && !text.empty())
    {
        if (m_noteExistingId != 0) s->annotations->UpdateStickyNote(m_noteExistingId, text);
        else s->annotations->AddStickyNote({ 0, m_notePage, m_noteXPt, m_noteYPt, { 0.98f, 0.75f, 0.14f, 1.0f }, text });
        UpdateTabHeader(s); RefreshToolbarUi();
        if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
    }
    RequestRender();
}

void MainWindow::RepositionActiveInlineOverlay()
{
    if (!m_renderer || !m_viewport) return;
    const auto& vp = m_viewport->State();
    const float z = std::max(0.05f, vp.zoom);

    if (m_editingFreeText && m_ftContainer && m_ftMiniBar)
    {
        float pL = 0, pT = 0, pW = 0, pH = 0;
        if (m_renderer->PageRectDip(m_ftPage, vp, pL, pT, pW, pH))
        {
            const double x = pL + m_ftRect.x0 * z, y = pT + m_ftRect.y0 * z;
            const double w = std::max(96.0, double(m_ftRect.Width()) * z);
            const double h = std::max(30.0, double(m_ftRect.Height()) * z);
            m_ftContainer.Width(w); m_ftContainer.MinHeight(h);
            if (m_ftTextBox) m_ftTextBox.FontSize(std::clamp(double(m_ftFontSizePt) * z, 9.0, 64.0));
            ctrl::Canvas::SetLeft(m_ftContainer, x); ctrl::Canvas::SetTop(m_ftContainer, y);
            ctrl::Canvas::SetLeft(m_ftMiniBar, std::max(8.0, x));
            ctrl::Canvas::SetTop(m_ftMiniBar, std::max(6.0, y - 44.0));
        }
    }
    if (m_editingNote && m_noteContainer)
    {
        float pL = 0, pT = 0, pW = 0, pH = 0;
        if (m_renderer->PageRectDip(m_notePage, vp, pL, pT, pW, pH))
        {
            ctrl::Canvas::SetLeft(m_noteContainer, std::max(8.0, double(pL + (m_noteXPt + 24.0f) * z)));
            ctrl::Canvas::SetTop(m_noteContainer, std::max(8.0, double(pT + m_noteYPt * z)));
        }
    }
    if (m_editingForm && m_formContainer)
    {
        float pL = 0, pT = 0, pW = 0, pH = 0;
        if (m_renderer->PageRectDip(m_activeFormField.pageIndex, vp, pL, pT, pW, pH))
        {
            const auto& r = m_activeFormField.rect;
            m_formContainer.Width(std::max(36.0, double(r.Width()) * z));
            m_formContainer.Height(std::max(26.0, double(r.Height()) * z));
            ctrl::Canvas::SetLeft(m_formContainer, pL + r.x0 * z);
            ctrl::Canvas::SetTop(m_formContainer, pT + r.y0 * z);
        }
    }
    if (m_selectedShapeId != 0 && m_shapeMiniBar)
    {
        float pL = 0, pT = 0, pW = 0, pH = 0;
        if (m_renderer->PageRectDip(m_selectedShapeSnapshot.pageIndex, vp, pL, pT, pW, pH))
        {
            const auto b = m_selectedShapeSnapshot.Bounds();
            ctrl::Canvas::SetLeft(m_shapeMiniBar, std::max(8.0, double(pL + b.x0 * z)));
            ctrl::Canvas::SetTop(m_shapeMiniBar, std::max(6.0, double(pT + b.y0 * z - 44.0)));
        }
    }
}

void MainWindow::SelectShapeForEdit(uint64_t shapeId)
{
    ClearShapeSelection();
    auto s = ActiveSession();
    if (!s || !s->annotations || !m_renderer) return;
    ::brink::ShapeAnnot sh{};
    if (!s->annotations->TryGetShape(shapeId, sh)) return;
    m_selectedShapeId = shapeId;
    m_selectedShapeSnapshot = sh;
    m_renderer->SetSelectedShapeOverlay(true, sh);
    ShowSelectedShapeToolbar();
    RequestRender();
}

void MainWindow::ClearShapeSelection()
{
    if (m_shapeMiniBar)
    {
        uint32_t idx = 0;
        if (InlineOverlayCanvas().Children().IndexOf(m_shapeMiniBar, idx)) InlineOverlayCanvas().Children().RemoveAt(idx);
        m_shapeMiniBar = nullptr;
    }
    m_selectedShapeId = 0;
    m_shapeDragHandle = -1;
    if (m_renderer) m_renderer->SetSelectedShapeOverlay(false, {});
    if (InlineOverlayCanvas().Children().Size() == 0) InlineOverlayCanvas().Visibility(xaml::Visibility::Collapsed);
    RequestRender();
}

void MainWindow::ShowSelectedShapeToolbar()
{
    if (m_selectedShapeId == 0) return;
    const bool dark = IsDarkEffectiveTheme();
    const auto barBg = dark ? winrt::Windows::UI::ColorHelper::FromArgb(242, 44, 44, 48)
                            : winrt::Windows::UI::ColorHelper::FromArgb(245, 252, 252, 254);
    const auto barBorder = dark ? winrt::Windows::UI::ColorHelper::FromArgb(40, 255, 255, 255)
                                : winrt::Windows::UI::ColorHelper::FromArgb(32, 0, 0, 0);

    ctrl::Border mini;
    mini.CornerRadius({ 8, 8, 8, 8 }); mini.Padding({ 6, 4, 6, 4 });
    mini.Background(media::SolidColorBrush(barBg));
    mini.BorderBrush(media::SolidColorBrush(barBorder));
    mini.BorderThickness({ 1, 1, 1, 1 });
    mini.Shadow(media::ThemeShadow{}); mini.Translation({ 0, 0, 24 });
    ApplyThemeToElement(mini);

    auto commitUpdate = [this](auto mutator) {
        if (m_selectedShapeId == 0) return;
        mutator(m_selectedShapeSnapshot);
        if (auto s = ActiveSession(); s && s->annotations)
        {
            const uint64_t newId = s->annotations->UpdateShapeFull(m_selectedShapeId, m_selectedShapeSnapshot);
            if (newId != 0)
            {
                m_selectedShapeId = newId; m_selectedShapeSnapshot.id = newId;
                m_renderer->SetSelectedShapeOverlay(true, m_selectedShapeSnapshot);
                UpdateTabHeader(s); RefreshToolbarUi(); RequestRender();
            }
        }
    };

    ctrl::StackPanel bar; bar.Orientation(ctrl::Orientation::Horizontal); bar.Spacing(4); bar.VerticalAlignment(xaml::VerticalAlignment::Center);

    // Outline color + width button
    ctrl::Button outBtn; outBtn.Height(26); outBtn.Padding({ 6, 0, 6, 0 });
    outBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent())); outBtn.BorderThickness({ 0, 0, 0, 0 });
    ctrl::Border outDot; outDot.Width(13); outDot.Height(13); outDot.CornerRadius({ 6.5, 6.5, 6.5, 6.5 });
    outDot.BorderThickness({ 2.2, 2.2, 2.2, 2.2 });
    outDot.BorderBrush(media::SolidColorBrush(ToWinUiColor(m_selectedShapeSnapshot.strokeColor, true)));
    ctrl::StackPanel oc; oc.Orientation(ctrl::Orientation::Horizontal); oc.Spacing(4);
    ctrl::TextBlock ol; ol.Text(L"Outline"); ol.FontSize(11.5); ol.VerticalAlignment(xaml::VerticalAlignment::Center);
    oc.Children().Append(outDot); oc.Children().Append(ol);
    outBtn.Content(oc);
    {
        ctrl::StackPanel sp; sp.Spacing(8); sp.Width(208);
        if (m_selectedShapeSnapshot.kind != ::brink::ShapeKind::Line && m_selectedShapeSnapshot.kind != ::brink::ShapeKind::Arrow)
        {
            ctrl::Button noOut; noOut.Content(winrt::box_value(L"No outline")); noOut.HorizontalAlignment(xaml::HorizontalAlignment::Stretch); noOut.Height(28); noOut.FontSize(12);
            noOut.Click([commitUpdate, outDot, barBorder](auto const&, auto const&) {
                outDot.BorderBrush(media::SolidColorBrush(barBorder));
                commitUpdate([](::brink::ShapeAnnot& sh) { sh.hasStroke = false; if (!sh.hasFill) sh.hasFill = true; });
            });
            sp.Children().Append(noOut);
        }
        sp.Children().Append(MakeSwatchGrid(kShapePalette, m_selectedShapeSnapshot.strokeColor, 6, dark,
            [commitUpdate, outDot](const ::brink::InkColor& c, std::vector<shapes::Ellipse>&, size_t) {
                outDot.BorderBrush(media::SolidColorBrush(ToWinUiColor(c, true)));
                commitUpdate([c](::brink::ShapeAnnot& sh) { sh.strokeColor = c; sh.hasStroke = true; });
            }, 34.0, 26.0, 4.0));
        ctrl::Slider ws; ws.Minimum(1.0); ws.Maximum(10.0); ws.StepFrequency(0.5);
        ws.Value(std::clamp(double(m_selectedShapeSnapshot.strokeWidthPt), 1.0, 10.0));
        ws.ValueChanged([commitUpdate](auto const&, ctrl::Primitives::RangeBaseValueChangedEventArgs const& e) {
            const float w = static_cast<float>(e.NewValue());
            commitUpdate([w](::brink::ShapeAnnot& sh) { sh.strokeWidthPt = w; });
        });
        sp.Children().Append(ws);
        ctrl::Flyout fl; fl.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom); fl.Content(sp);
        ApplyThemeToFlyout(fl); outBtn.Flyout(fl);
    }
    bar.Children().Append(outBtn);

    // Fill button (for closed shapes)
    if (m_selectedShapeSnapshot.kind != ::brink::ShapeKind::Line && m_selectedShapeSnapshot.kind != ::brink::ShapeKind::Arrow)
    {
        ctrl::Button fillBtn; fillBtn.Height(26); fillBtn.Padding({ 6, 0, 6, 0 });
        fillBtn.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent())); fillBtn.BorderThickness({ 0, 0, 0, 0 });
        ctrl::Border fDot; fDot.Width(13); fDot.Height(13); fDot.CornerRadius({ 6.5, 6.5, 6.5, 6.5 });
        fDot.BorderThickness({ 1.2, 1.2, 1.2, 1.2 }); fDot.BorderBrush(media::SolidColorBrush(barBorder));
        fDot.Background(m_selectedShapeSnapshot.hasFill
            ? media::SolidColorBrush(ToWinUiColor(m_selectedShapeSnapshot.fillColor, true))
            : media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
        ctrl::StackPanel fc; fc.Orientation(ctrl::Orientation::Horizontal); fc.Spacing(4);
        ctrl::TextBlock fl; fl.Text(T(Str::Fill)); fl.FontSize(11.5); fl.VerticalAlignment(xaml::VerticalAlignment::Center);
        fc.Children().Append(fDot); fc.Children().Append(fl);
        fillBtn.Content(fc);
        {
            ctrl::StackPanel sp; sp.Spacing(8); sp.Width(228);
            ctrl::Button nf; nf.Content(winrt::box_value(T(Str::NoFill))); nf.HorizontalAlignment(xaml::HorizontalAlignment::Stretch); nf.Height(28); nf.FontSize(12);
            nf.Click([commitUpdate, fDot](auto const&, auto const&) {
                fDot.Background(media::SolidColorBrush(winrt::Microsoft::UI::Colors::Transparent()));
                commitUpdate([](::brink::ShapeAnnot& sh) { sh.hasFill = false; });
            });
            sp.Children().Append(nf);
            sp.Children().Append(MakeSwatchGrid(kShapePalette, m_selectedShapeSnapshot.fillColor, 6, dark,
                [commitUpdate, fDot](const ::brink::InkColor& c, std::vector<shapes::Ellipse>&, size_t) {
                    fDot.Background(media::SolidColorBrush(ToWinUiColor(c, true)));
                    commitUpdate([c](::brink::ShapeAnnot& sh) {
                        sh.hasFill = true;
                        sh.fillColor = { c.r, c.g, c.b, std::clamp(sh.fillColor.a, 0.15f, 1.0f) };
                    });
                }, 34.0, 26.0, 4.0));
            ctrl::Slider op; op.Minimum(10.0); op.Maximum(100.0); op.StepFrequency(5.0);
            op.Value(std::clamp(double(m_selectedShapeSnapshot.fillColor.a * 100.0f), 10.0, 100.0));
            op.ValueChanged([commitUpdate](auto const&, ctrl::Primitives::RangeBaseValueChangedEventArgs const& e) {
                const float a = static_cast<float>(e.NewValue() / 100.0);
                commitUpdate([a](::brink::ShapeAnnot& sh) { sh.hasFill = true; sh.fillColor.a = a; });
            });
            sp.Children().Append(op);
            ctrl::Flyout flOut; flOut.Placement(ctrl::Primitives::FlyoutPlacementMode::Bottom); flOut.Content(sp);
            ApplyThemeToFlyout(flOut); fillBtn.Flyout(flOut);
        }
        bar.Children().Append(fillBtn);
    }

    auto delBtn = MakeIconBtn(L"\xE74D", L"Delete shape", [this]() {
        const uint64_t id = m_selectedShapeId;
        ClearShapeSelection();
        if (auto s = ActiveSession(); s && s->annotations && s->annotations->RemoveShape(id))
        { UpdateTabHeader(s); RefreshToolbarUi(); RequestRender(); if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList(); }
    }, 26, 26);
    auto okBtn = MakeIconBtn(L"\xE73E", L"Done", [this]() { ClearShapeSelection(); }, 26, 26);
    bar.Children().Append(delBtn); bar.Children().Append(okBtn);
    mini.Child(bar);

    m_shapeMiniBar = mini;
    InlineOverlayCanvas().Children().Append(m_shapeMiniBar);
    InlineOverlayCanvas().Visibility(xaml::Visibility::Visible);
    RepositionActiveInlineOverlay();
}

// --- Built-in Windows 11 OCR (Windows.Media.Ocr) — Snipping-Tool-style Text Actions ---

void MainWindow::CloseOcrOverlay()
{
    m_ocrActive = false;
    OcrOverlayHost().Content(nullptr);
    OcrOverlayHost().Visibility(xaml::Visibility::Collapsed);
}

winrt::Windows::Foundation::IAsyncAction MainWindow::RunOcrOnCurrentPageAsync()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || !m_renderer || !m_viewport) co_return;
    CloseAllInlineOverlays(true);
    ClearShapeSelection();
    m_ocrActive = true;

    const uint32_t curPage = m_renderer->CurrentPageIndex(m_viewport->State());
    const bool dark = IsDarkEffectiveTheme();
    const auto barBg = dark ? winrt::Windows::UI::ColorHelper::FromArgb(245, 38, 38, 42)
                            : winrt::Windows::UI::ColorHelper::FromArgb(248, 252, 252, 254);
    const auto barBorder = dark ? winrt::Windows::UI::ColorHelper::FromArgb(40, 255, 255, 255)
                                : winrt::Windows::UI::ColorHelper::FromArgb(30, 0, 0, 0);

    // Immediate non-blocking scanning indicator
    ctrl::Grid busyRoot;
    busyRoot.Background(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(90, 0, 0, 0)));
    ctrl::Border pill; pill.CornerRadius({ 8, 8, 8, 8 }); pill.Padding({ 16, 10, 16, 10 });
    pill.HorizontalAlignment(xaml::HorizontalAlignment::Center); pill.VerticalAlignment(xaml::VerticalAlignment::Top);
    pill.Margin({ 0, 16, 0, 0 }); pill.Background(media::SolidColorBrush(barBg));
    pill.BorderBrush(media::SolidColorBrush(barBorder)); pill.BorderThickness({ 1, 1, 1, 1 });
    pill.Shadow(media::ThemeShadow{}); pill.Translation({ 0, 0, 24 });
    ctrl::TextBlock busyTxt; busyTxt.Text(std::wstring(T(Str::RecognizingPagePrefix)) + std::to_wstring(curPage + 1) + L"\u2026"); busyTxt.FontSize(12.5);
    pill.Child(busyTxt);
    ApplyThemeToElement(pill);
    busyRoot.Children().Append(pill);
    OcrOverlayHost().Content(busyRoot);
    OcrOverlayHost().Visibility(xaml::Visibility::Visible);

    winrt::apartment_context uiThread;
    auto worker = s->worker.get();
    const uint64_t docId = s->docId;

    co_await winrt::resume_background();
    ::brink::PixelBuffer px{};
    worker->RequestRenderPageSync(docId, curPage, 2.5f, px);

    struct OcrLineBox { std::wstring text; double x, y, w, h; };
    std::vector<OcrLineBox> lines;
    std::wstring fullText;
    std::wstring errMsg;

    if (!px.Empty())
    {
        try
        {
            auto engine = winrt::Windows::Media::Ocr::OcrEngine::TryCreateFromUserProfileLanguages();
            if (!engine) errMsg = T(Str::OcrNoLangPack);
            else
            {
                winrt::Windows::Graphics::Imaging::SoftwareBitmap sb(
                    winrt::Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8,
                    static_cast<int32_t>(px.width), static_cast<int32_t>(px.height),
                    winrt::Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied);
                {
                    auto buf = sb.LockBuffer(winrt::Windows::Graphics::Imaging::BitmapBufferAccessMode::Write);
                    auto ref = buf.CreateReference();
                    uint8_t* dst = nullptr; uint32_t cap = 0;
                    if (auto acc = ref.try_as<::Windows::Foundation::IMemoryBufferByteAccess>(); acc && SUCCEEDED(acc->GetBuffer(&dst, &cap)) && dst)
                    {
                        const auto plane = buf.GetPlaneDescription(0);
                        const uint32_t rowBytes = std::min<uint32_t>(px.stride, static_cast<uint32_t>(plane.Stride));
                        for (uint32_t y = 0; y < px.height; ++y)
                            std::memcpy(dst + plane.StartIndex + y * plane.Stride, px.bgra.data() + y * px.stride, rowBytes);
                    }
                }
                auto res = co_await engine.RecognizeAsync(sb);
                if (res)
                {
                    for (auto const& ln : res.Lines())
                    {
                        std::wstring lt = ln.Text().c_str();
                        if (lt.empty()) continue;
                        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
                        for (auto const& wd : ln.Words())
                        {
                            const auto r = wd.BoundingRect();
                            x0 = std::min(x0, double(r.X)); y0 = std::min(y0, double(r.Y));
                            x1 = std::max(x1, double(r.X + r.Width)); y1 = std::max(y1, double(r.Y + r.Height));
                        }
                        if (x1 > x0 && y1 > y0)
                        {
                            lines.push_back({ lt, x0 / px.width, y0 / px.height, (x1 - x0) / px.width, (y1 - y0) / px.height });
                            if (!fullText.empty()) fullText += L"\r\n";
                            fullText += lt;
                        }
                    }
                }
            }
        }
        catch (...) { errMsg = T(Str::OcrFailed); }
    }
    else errMsg = T(Str::OcrRenderFailed);

    co_await uiThread;
    if (m_isClosed || !m_ocrActive) co_return;

    // Build Snipping-Tool-style Text Actions overlay: dimmed scrim + crisp bright clickable/selectable text pills + top pill bar!
    ctrl::Grid root;
    root.Background(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(120, 0, 0, 0)));

    ctrl::Canvas boxesCanvas;
    float pL = 0, pT = 0, pW = 0, pH = 0;
    const bool hasRect = m_renderer && m_viewport && m_renderer->PageRectDip(curPage, m_viewport->State(), pL, pT, pW, pH);

    auto selected = std::make_shared<std::vector<bool>>(lines.size(), false);
    auto lineBorders = std::make_shared<std::vector<ctrl::Border>>();
    auto allLines = std::make_shared<std::vector<std::wstring>>();
    for (const auto& l : lines) allLines->push_back(l.text);

    auto accCol = winrt::Windows::UI::ColorHelper::FromArgb(255, 0x00, 0x78, 0xD4);
    if (auto a = xaml::Application::Current().Resources().TryLookup(winrt::box_value(L"SystemAccentColor")).try_as<winrt::Windows::UI::Color>()) accCol = *a;
    const auto selFill = winrt::Windows::UI::ColorHelper::FromArgb(145, accCol.R, accCol.G, accCol.B);
    const auto normFill = winrt::Windows::UI::ColorHelper::FromArgb(52, 255, 255, 255);

    auto statusTxt = ctrl::TextBlock{};
    statusTxt.FontSize(12); statusTxt.VerticalAlignment(xaml::VerticalAlignment::Center); statusTxt.Opacity(0.8);
    if (!errMsg.empty()) statusTxt.Text(errMsg);
    else if (lines.empty()) statusTxt.Text(T(Str::OcrNoTextFound));
    else statusTxt.Text(std::to_wstring(lines.size()) + T(Str::OcrLinesDetectedSuffix));

    if (hasRect)
    {
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const auto& l = lines[i];
            ctrl::Border b;
            b.Width(std::max(12.0, l.w * pW + 6.0));
            b.Height(std::max(12.0, l.h * pH + 4.0));
            b.CornerRadius({ 3, 3, 3, 3 });
            b.Background(media::SolidColorBrush(normFill));
            b.BorderBrush(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(160, 255, 255, 255)));
            b.BorderThickness({ 1, 1, 1, 1 });
            ctrl::ToolTipService::SetToolTip(b, winrt::box_value(l.text));
            ctrl::Canvas::SetLeft(b, pL + l.x * pW - 3.0);
            ctrl::Canvas::SetTop(b, pT + l.y * pH - 2.0);
            b.PointerPressed([i, selected, b, selFill, normFill, statusTxt](auto const&, xaml::Input::PointerRoutedEventArgs const& e) {
                (*selected)[i] = !(*selected)[i];
                b.Background(media::SolidColorBrush((*selected)[i] ? selFill : normFill));
                size_t cnt = 0; for (bool v : *selected) if (v) ++cnt;
                statusTxt.Text(cnt > 0 ? (std::to_wstring(cnt) + T(Str::OcrLinesSelectedSuffix)) : T(Str::OcrClickToSelect));
                e.Handled(true);
            });
            lineBorders->push_back(b);
            boxesCanvas.Children().Append(b);
        }
    }
    root.Children().Append(boxesCanvas);

    // Floating Snipping-Tool-style action bar at top center
    ctrl::Border barCard;
    barCard.CornerRadius({ 10, 10, 10, 10 }); barCard.Padding({ 10, 6, 10, 6 });
    barCard.HorizontalAlignment(xaml::HorizontalAlignment::Center); barCard.VerticalAlignment(xaml::VerticalAlignment::Top);
    barCard.Margin({ 0, 14, 0, 0 }); barCard.Background(media::SolidColorBrush(barBg));
    barCard.BorderBrush(media::SolidColorBrush(barBorder)); barCard.BorderThickness({ 1, 1, 1, 1 });
    barCard.Shadow(media::ThemeShadow{}); barCard.Translation({ 0, 0, 28 });
    ApplyThemeToElement(barCard);

    ctrl::StackPanel bar; bar.Orientation(ctrl::Orientation::Horizontal); bar.Spacing(6); bar.VerticalAlignment(xaml::VerticalAlignment::Center);
    auto copyStr = [](std::wstring const& txt) {
        if (txt.empty()) return;
        winrt::Windows::ApplicationModel::DataTransfer::DataPackage dp;
        dp.SetText(txt);
        winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dp);
    };

    if (!lines.empty())
    {
        auto copyAllBtn = MakeLabeledBtn(L"\xE8C8", T(Str::CopyAllText), [copyStr, fullText, statusTxt]() {
            copyStr(fullText); statusTxt.Text(T(Str::OcrCopiedAll));
        });
        auto copySelBtn = MakeLabeledBtn(L"\xE8D2", T(Str::CopySelected), [copyStr, selected, allLines, statusTxt]() {
            std::wstring out;
            for (size_t i = 0; i < selected->size(); ++i)
                if ((*selected)[i]) { if (!out.empty()) out += L"\r\n"; out += (*allLines)[i]; }
            if (!out.empty()) { copyStr(out); statusTxt.Text(T(Str::OcrCopiedSelected)); }
            else statusTxt.Text(T(Str::OcrSelectFirst));
        });
        auto selAllBtn = MakeLabeledBtn(L"\xE8B3", T(Str::SelectAll), [selected, lineBorders, selFill, statusTxt]() {
            for (size_t i = 0; i < selected->size(); ++i) { (*selected)[i] = true; (*lineBorders)[i].Background(media::SolidColorBrush(selFill)); }
            statusTxt.Text(std::to_wstring(selected->size()) + T(Str::OcrLinesSelectedSuffix));
        });
        bar.Children().Append(copyAllBtn); bar.Children().Append(copySelBtn); bar.Children().Append(selAllBtn);
    }
    bar.Children().Append(statusTxt);
    bar.Children().Append(MakeIconBtn(L"\xE711", T(Str::CloseOcrTip), [this]() { CloseOcrOverlay(); }, 28, 28));
    barCard.Child(bar);
    root.Children().Append(barCard);

    OcrOverlayHost().Content(root);
}

void MainWindow::CloseAllInlineOverlays(bool commit)
{
    if (m_editingFreeText) CommitFreeTextEditor(commit);
    if (m_editingNote) CloseStickyNotePopup(commit);
    if (m_editingForm) CloseFormFieldEditor(commit);
}

void MainWindow::RequestVisiblePageFormFields()
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || !m_renderer || !m_viewport) return;
    const uint32_t cur = m_renderer->CurrentPageIndex(m_viewport->State());
    if (!s->formFieldsByPage.contains(cur) && !s->formFieldsPending.contains(cur))
    {
        s->formFieldsPending.insert(cur);
        s->worker->RequestPageWidgets(s->docId, cur);
    }
}

void MainWindow::TryHandleFormFieldClick(uint32_t pageIndex, float xPt, float yPt)
{
    auto s = ActiveSession();
    if (!s || !s->worker || !s->formFieldsByPage.contains(pageIndex)) return;
    for (const auto& f : s->formFieldsByPage[pageIndex])
    {
        if (!f.IsEditable() || !f.rect.Contains(xPt, yPt, 2.0f)) continue;
        if (f.kind == ::brink::FormFieldKind::Checkbox || f.kind == ::brink::FormFieldKind::RadioButton)
        {
            s->worker->RequestSetWidgetValue(s->docId, f.pageIndex, f.widgetIndex, f.checked ? "Off" : f.onStateName, true);
        }
        else OpenFormFieldEditor(f);
        return;
    }
}

void MainWindow::OpenFormFieldEditor(const ::brink::FormFieldInfo& f)
{
    CloseAllInlineOverlays(true);
    m_editingForm = true; m_activeFormField = f;
    m_renderer->SetEditingFormWidget(f.pageIndex, f.widgetIndex, true);
    RequestRender();

    if (f.kind == ::brink::FormFieldKind::ComboBox || f.kind == ::brink::FormFieldKind::ListBox)
    {
        ctrl::ComboBox cb; cb.FontSize(12);
        int sel = -1;
        for (size_t i = 0; i < f.options.size(); ++i)
        {
            cb.Items().Append(winrt::box_value(::brink::Utf8ToWide(f.options[i])));
            if (f.options[i] == f.value || (i < f.exportOptions.size() && f.exportOptions[i] == f.value)) sel = static_cast<int>(i);
        }
        if (sel >= 0) cb.SelectedIndex(sel);
        cb.SelectionChanged([this](auto const&, auto const&) { CloseFormFieldEditor(true); });
        m_formComboBox = cb; m_formContainer = cb;
    }
    else if (f.password)
    {
        ctrl::PasswordBox pb; pb.Password(::brink::Utf8ToWide(f.value)); pb.FontSize(12);
        if (f.maxLength > 0) pb.MaxLength(f.maxLength);
        pb.KeyDown([this](auto const&, xaml::Input::KeyRoutedEventArgs const& e) {
            if (e.Key() == winrt::Windows::System::VirtualKey::Enter) { CloseFormFieldEditor(true); e.Handled(true); }
            else if (e.Key() == winrt::Windows::System::VirtualKey::Escape) { CloseFormFieldEditor(false); e.Handled(true); }
        });
        m_formPassBox = pb; m_formContainer = pb;
    }
    else
    {
        ctrl::TextBox tb; tb.Text(::brink::Utf8ToWide(f.value)); tb.FontSize(12);
        tb.AcceptsReturn(f.multiline);
        if (f.multiline) tb.TextWrapping(xaml::TextWrapping::Wrap);
        if (f.maxLength > 0) tb.MaxLength(f.maxLength);
        tb.KeyDown([this, ml = f.multiline](auto const&, xaml::Input::KeyRoutedEventArgs const& e) {
            if (!ml && e.Key() == winrt::Windows::System::VirtualKey::Enter) { CloseFormFieldEditor(true); e.Handled(true); }
            else if (e.Key() == winrt::Windows::System::VirtualKey::Escape) { CloseFormFieldEditor(false); e.Handled(true); }
        });
        m_formTextBox = tb; m_formContainer = tb;
    }

    ApplyThemeToElement(m_formContainer);
    InlineOverlayCanvas().Children().Append(m_formContainer);
    InlineOverlayCanvas().Visibility(xaml::Visibility::Visible);
    RepositionActiveInlineOverlay();
    if (auto c = m_formContainer.try_as<ctrl::Control>()) c.Focus(xaml::FocusState::Programmatic);
}

void MainWindow::CloseFormFieldEditor(bool commit)
{
    if (!m_editingForm) return;
    std::string val;
    if (m_formTextBox) val = ::brink::WideToUtf8(m_formTextBox.Text().c_str());
    else if (m_formPassBox) val = ::brink::WideToUtf8(m_formPassBox.Password().c_str());
    else if (m_formComboBox && m_formComboBox.SelectedIndex() >= 0)
    {
        const size_t idx = static_cast<size_t>(m_formComboBox.SelectedIndex());
        val = (idx < m_activeFormField.exportOptions.size()) ? m_activeFormField.exportOptions[idx] : m_activeFormField.options[idx];
    }

    if (m_formContainer) { uint32_t i = 0; if (InlineOverlayCanvas().Children().IndexOf(m_formContainer, i)) InlineOverlayCanvas().Children().RemoveAt(i); }
    m_formContainer = nullptr; m_formTextBox = nullptr; m_formPassBox = nullptr; m_formComboBox = nullptr;
    m_editingForm = false;
    m_renderer->SetEditingFormWidget(m_activeFormField.pageIndex, m_activeFormField.widgetIndex, false);
    if (InlineOverlayCanvas().Children().Size() == 0) InlineOverlayCanvas().Visibility(xaml::Visibility::Collapsed);

    if (commit)
        if (auto s = ActiveSession(); s && s->worker)
            s->worker->RequestSetWidgetValue(s->docId, m_activeFormField.pageIndex, m_activeFormField.widgetIndex, std::move(val), false);
    RequestRender();
}

} // namespace winrt::brink::implementation
