#include "pch.h"
#include "MainWindow.xaml.h"
#include "UI/UiHelpers.h"

#include <shellapi.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Storage.h>

#pragma comment(lib, "shell32.lib")

namespace xaml = winrt::Microsoft::UI::Xaml;
namespace ctrl = winrt::Microsoft::UI::Xaml::Controls;
namespace media = winrt::Microsoft::UI::Xaml::Media;
using winrt::Windows::System::VirtualKey;
using namespace ::brink::ui;

namespace winrt::brink::implementation
{

namespace
{

bool IsWordChar(uint32_t cp) noexcept { return std::iswalnum(static_cast<wint_t>(cp)) != 0 || cp == '_'; }

int32_t FindNearestChar(const ::brink::PageTextData& td, float xPt, float yPt) noexcept
{
    if (td.chars.empty()) return -1;
    int32_t best = -1;
    float bestDist = 1e18f;
    for (size_t i = 0; i < td.chars.size(); ++i)
    {
        const auto& b = td.chars[i].bbox;
        const float cx = std::clamp(xPt, b.x0, b.x1), cy = std::clamp(yPt, b.y0, b.y1);
        const float dx = xPt - cx, dy = yPt - cy;
        const float d = dx * dx + dy * dy * 4.0f;
        if (d < bestDist) { bestDist = d; best = static_cast<int32_t>(i); }
    }
    return (bestDist <= 900.0f) ? best : -1;
}

const ::brink::PageLink* HitTestPageLink(const ::brink::PageTextData& td, float xPt, float yPt) noexcept
{
    for (const auto& l : td.links)
        if (l.rect.Contains(xPt, yPt, 2.0f)) return &l;
    return nullptr;
}

bool IsSafeLaunchUri(const std::string& uri) noexcept
{
    const size_t colon = uri.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 24) return false;
    std::string scheme = uri.substr(0, colon);
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme == "file" || scheme == "javascript" || scheme == "vbscript" || scheme == "cmd" || scheme == "powershell")
        return false;
    for (char c : scheme)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '+' && c != '-' && c != '.') return false;
    return true;
}

std::string NormalizePlainText(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    bool lastSpace = false;
    for (size_t i = 0; i < raw.size(); ++i)
    {
        const char c = raw[i];
        if (c == '\r') continue;
        if (c == '-' && i + 1 < raw.size() && raw[i + 1] == '\n') { ++i; continue; } // Rejoin hyphenated wrap
        if (c == '\n')
        {
            if (i + 1 < raw.size() && raw[i + 1] == '\n')
            {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                out += "\r\n\r\n";
                while (i + 1 < raw.size() && (raw[i + 1] == '\n' || raw[i + 1] == '\r')) ++i;
                lastSpace = true;
            }
            else if (!lastSpace && !out.empty()) { out.push_back(' '); lastSpace = true; }
            continue;
        }
        if (c == ' ' || c == '\t')
        {
            if (!lastSpace && !out.empty()) { out.push_back(' '); lastSpace = true; }
            continue;
        }
        out.push_back(c);
        lastSpace = false;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

void BuildSpanFromRange(const ::brink::PageTextData& td, uint32_t c0, uint32_t c1,
                        std::vector<::brink::TextQuad>& outQuads, std::string& outUtf8)
{
    outQuads.clear(); outUtf8.clear();
    if (td.chars.empty()) return;
    if (c0 > c1) std::swap(c0, c1);
    c1 = std::min(c1, static_cast<uint32_t>(td.chars.size() - 1));
    uint32_t prevLine = UINT32_MAX;
    ::brink::PdfRect curRect{};
    bool hasRect = false;

    for (uint32_t i = c0; i <= c1; ++i)
    {
        const auto& ch = td.chars[i];
        if (prevLine != UINT32_MAX && ch.lineIndex != prevLine)
        {
            if (hasRect) { outQuads.push_back(::brink::TextQuad::FromRect(curRect)); hasRect = false; }
            outUtf8.push_back('\n');
        }
        prevLine = ch.lineIndex;
        const uint32_t cp = ch.codepoint;
        if (cp <= 0x7F) outUtf8.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FF) { outUtf8.push_back(char(0xC0 | (cp >> 6))); outUtf8.push_back(char(0x80 | (cp & 0x3F))); }
        else if (cp <= 0xFFFF) { outUtf8.push_back(char(0xE0 | (cp >> 12))); outUtf8.push_back(char(0x80 | ((cp >> 6) & 0x3F))); outUtf8.push_back(char(0x80 | (cp & 0x3F))); }
        else if (cp <= 0x10FFFF) { outUtf8.push_back(char(0xF0 | (cp >> 18))); outUtf8.push_back(char(0x80 | ((cp >> 12) & 0x3F))); outUtf8.push_back(char(0x80 | ((cp >> 6) & 0x3F))); outUtf8.push_back(char(0x80 | (cp & 0x3F))); }

        if (!ch.bbox.Empty())
        {
            if (!hasRect) { curRect = ch.bbox; hasRect = true; }
            else { curRect.x0 = std::min(curRect.x0, ch.bbox.x0); curRect.y0 = std::min(curRect.y0, ch.bbox.y0);
                   curRect.x1 = std::max(curRect.x1, ch.bbox.x1); curRect.y1 = std::max(curRect.y1, ch.bbox.y1); }
        }
    }
    if (hasRect) outQuads.push_back(::brink::TextQuad::FromRect(curRect));
}

int HitTestShapeHandle(const ::brink::ShapeAnnot& sh, float xPt, float yPt, float tolPt) noexcept
{
    auto nearPt = [xPt, yPt, tolPt](float hx, float hy) noexcept {
        return std::hypot(xPt - hx, yPt - hy) <= tolPt;
    };
    if (sh.kind == ::brink::ShapeKind::Line || sh.kind == ::brink::ShapeKind::Arrow)
    {
        if (nearPt(sh.x0, sh.y0)) return 10;
        if (nearPt(sh.x1, sh.y1)) return 11;
        return -1;
    }
    if (sh.kind == ::brink::ShapeKind::Triangle && sh.hasCustomTriangle)
    {
        float vx[3], vy[3];
        sh.TriangleVertices(vx[0], vy[0], vx[1], vy[1], vx[2], vy[2]);
        if (nearPt(vx[0], vy[0])) return 20;
        if (nearPt(vx[1], vy[1])) return 21;
        if (nearPt(vx[2], vy[2])) return 22;
        return -1;
    }
    const ::brink::PdfRect b = sh.Bounds();
    const float mx = (b.x0 + b.x1) * 0.5f, my = (b.y0 + b.y1) * 0.5f;
    if (nearPt(b.x0, b.y0)) return 1; // TL
    if (nearPt(mx,   b.y0)) return 2; // T
    if (nearPt(b.x1, b.y0)) return 3; // TR
    if (nearPt(b.x1, my))   return 4; // R
    if (nearPt(b.x1, b.y1)) return 5; // BR
    if (nearPt(mx,   b.y1)) return 6; // B
    if (nearPt(b.x0, b.y1)) return 7; // BL
    if (nearPt(b.x0, my))   return 8; // L
    return -1;
}

int HitTestStrokeCorner(const ::brink::InkStroke& st, float xPt, float yPt, float zoom, float tolPt) noexcept
{
    const float pad = std::max(3.0f, st.baseWidthPt * 0.6f) + 2.0f / std::max(0.25f, zoom);
    const float x0 = st.bounds.minX - pad, y0 = st.bounds.minY - pad;
    const float x1 = st.bounds.maxX + pad, y1 = st.bounds.maxY + pad;
    auto nearPt = [xPt, yPt, tolPt](float hx, float hy) noexcept { return std::hypot(xPt - hx, yPt - hy) <= tolPt; };
    if (nearPt(x0, y0)) return 1; // TL
    if (nearPt(x1, y0)) return 2; // TR
    if (nearPt(x1, y1)) return 3; // BR
    if (nearPt(x0, y1)) return 4; // BL
    return -1;
}

} // namespace

void MainWindow::SetCanvasCursor(bool handCursor)
{
    if (m_cursorIsHand == handCursor) return;
    m_cursorIsHand = handCursor;
    SetElementCursor(DocumentCanvas(), handCursor
        ? winrt::Microsoft::UI::Input::InputSystemCursorShape::Hand
        : winrt::Microsoft::UI::Input::InputSystemCursorShape::Arrow);
}

void MainWindow::RequestVisiblePageText(uint32_t pageIndex)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !s->worker || s->textPages.contains(pageIndex) || s->textPending.contains(pageIndex)) return;
    s->textPending.insert(pageIndex);
    s->worker->RequestTextExtract(s->docId, pageIndex);
}

void MainWindow::UpdateTextSelectionRange(uint32_t pageIndex, uint32_t c0, uint32_t c1)
{
    auto s = ActiveSession();
    if (!s || !s->textPages.contains(pageIndex)) return;
    const auto& td = s->textPages[pageIndex];
    if (m_smartHighlighting)
    {
        BuildSpanFromRange(td, c0, c1, m_previewHlQuads, m_previewHlText);
        m_renderer->SetPreviewHighlightQuads(pageIndex, m_previewHlQuads, m_toolSettings.highlighterColor);
    }
    else
    {
        s->selection.valid = true; s->selection.pageIndex = pageIndex;
        s->selection.startChar = std::min(c0, c1); s->selection.endChar = std::max(c0, c1);
        BuildSpanFromRange(td, c0, c1, s->selection.quads, s->selection.text);
        m_renderer->SetTextSelection(s->selection);
    }
    RequestRender();
}

void MainWindow::CopySelectionToClipboard(bool plainText)
{
    auto s = ActiveSession();
    if (!s || !s->selection.valid || s->selection.text.empty()) return;
    const std::string text = plainText ? NormalizePlainText(s->selection.text) : s->selection.text;
    winrt::Windows::ApplicationModel::DataTransfer::DataPackage dp;
    dp.SetText(::brink::Utf8ToWide(text));
    winrt::Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(dp);
}

void MainWindow::ClearTextSelection()
{
    if (auto s = ActiveSession()) s->selection = {};
    if (m_renderer) { m_renderer->ClearTextSelection(); m_renderer->ClearPreviewHighlightQuads(); }
    m_previewHlQuads.clear(); m_previewHlText.clear();
    RequestRender();
}

void MainWindow::CommitSmartHighlightFromSelection()
{
    auto s = ActiveSession();
    if (!s || !s->selection.valid || s->selection.quads.empty() || !s->annotations) return;
    ::brink::HighlightAnnot hl{};
    hl.pageIndex = s->selection.pageIndex;
    hl.color = m_toolSettings.highlighterColor;
    hl.quads = s->selection.quads;
    hl.selectedText = s->selection.text;
    s->annotations->AddHighlight(std::move(hl));
    ClearTextSelection();
    UpdateTabHeader(s); RefreshToolbarUi();
    if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
}

// Forwarded Thread-3 stylus events for non-ink tools (SmartText Highlighter, Shapes, TextBox, StickyNote, Select/Pan).
void MainWindow::HandleForwardedPenEvent(const ::brink::ForwardedPenEvent& ev)
{
    SetSplitFocused(false);
    bool handled = false;
    if (ev.kind == ::brink::ForwardedPenEvent::Kind::Press)
        HandleCanvasPointerDown(ev.xDip, ev.yDip, nullptr, handled);
    else if (ev.kind == ::brink::ForwardedPenEvent::Kind::Move)
        HandleCanvasPointerMove(ev.xDip, ev.yDip, handled);
    else if (ev.kind == ::brink::ForwardedPenEvent::Kind::Release)
        HandleCanvasPointerUp(ev.xDip, ev.yDip, nullptr, handled);
    else
        HandleCanvasPointerCancel();
}

void MainWindow::HandleCanvasPointerDown(float xDip, float yDip, xaml::Input::Pointer const& capturePtr, bool& handled)
{
    auto s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer || !m_viewport) return;

    auto capture = [&]() { if (capturePtr) DocumentCanvas().CapturePointer(capturePtr); };
    const bool isSmartHl = (m_toolSettings.activeTool == ::brink::InkTool::Highlighter && m_toolSettings.highlighterMode == ::brink::HighlighterMode::SmartText);

    CloseAllInlineOverlays(true);
    uint32_t pi = 0; float px = 0, py = 0;
    if (!m_renderer->HitTestPage(xDip, yDip, m_viewport->State(), pi, px, py))
    {
        ClearTextSelection();
        ClearShapeSelection();
        ClearStrokeSelection();
        return;
    }

    const float zoom = std::max(0.05f, m_viewport->State().zoom);
    const float handleTolPt = 9.0f / zoom;

    // 1. Active selected shape resize handle or body drag
    if (m_selectedShapeId != 0 && m_selectedShapeSnapshot.pageIndex == pi)
    {
        const int h = HitTestShapeHandle(m_selectedShapeSnapshot, px, py, handleTolPt);
        if (h >= 0)
        {
            m_shapeDragHandle = h; m_shapeDragStartXPt = px; m_shapeDragStartYPt = py; m_shapeDragOrig = m_selectedShapeSnapshot;
            capture(); handled = true; return;
        }
        if (m_selectedShapeSnapshot.Bounds().Contains(px, py, handleTolPt * 0.6f))
        {
            m_shapeDragHandle = 0; m_shapeDragStartXPt = px; m_shapeDragStartYPt = py; m_shapeDragOrig = m_selectedShapeSnapshot;
            capture(); handled = true; return;
        }
        ClearShapeSelection();
    }

    // 2. Active selected ink stroke corner resize or body drag
    if (m_selectedStrokeId != 0 && m_selectedStrokeSnapshot.pageIndex == pi)
    {
        const int ch = HitTestStrokeCorner(m_selectedStrokeSnapshot, px, py, zoom, handleTolPt);
        if (ch >= 0)
        {
            m_strokeDragHandle = ch; m_strokeDragStartXPt = px; m_strokeDragStartYPt = py; m_strokeDragOrig = m_selectedStrokeSnapshot;
            capture(); handled = true; return;
        }
        const float pad = std::max(4.0f, m_selectedStrokeSnapshot.baseWidthPt * 0.6f) + handleTolPt * 0.5f;
        if (m_selectedStrokeSnapshot.bounds.IntersectsExpanded(px, py, px, py, pad))
        {
            m_strokeDragHandle = 0; m_strokeDragStartXPt = px; m_strokeDragStartYPt = py; m_strokeDragOrig = m_selectedStrokeSnapshot;
            capture(); handled = true; return;
        }
        ClearStrokeSelection();
    }

    // 3. Vector Shape drag
    if (m_toolSettings.activeTool == ::brink::InkTool::Shape)
    {
        m_drawingShape = true;
        m_dragShape = { 0, pi, m_toolSettings.shapeKind, px, py, px, py,
                        m_toolSettings.shapeColor, m_toolSettings.shapeWidthPt,
                        m_toolSettings.shapeHasFill, m_toolSettings.shapeFillColor,
                        m_toolSettings.shapeHasStroke };
        m_renderer->SetPreviewShape(true, m_dragShape);
        capture();
        RequestRender();
        handled = true;
        return;
    }

    // 4. TextBox & StickyNote
    if (m_toolSettings.activeTool == ::brink::InkTool::TextBox)
    {
        if (const auto existing = s->annotations->HitTestFreeText(pi, px, py, 4.0f))
        {
            OpenFreeTextEditor(pi, px, py, *existing);
            handled = true; return;
        }
        m_placingFreeText = true;
        m_ftDragPage = pi; m_ftDragStartXPt = px; m_ftDragStartYPt = py;
        capture(); handled = true; return;
    }
    if (m_toolSettings.activeTool == ::brink::InkTool::StickyNote)
    {
        const auto existing = s->annotations->HitTestStickyNote(pi, px, py, 6.0f);
        OpenStickyNotePopup(pi, px, py, existing.value_or(0));
        handled = true; return;
    }

    // 5. Existing annotation / shape / individual ink stroke (in Markup mode) / AcroForm hit-testing in Pan mode
    if (m_toolSettings.activeTool == ::brink::InkTool::Pan)
    {
        if (auto nid = s->annotations->HitTestStickyNote(pi, px, py, 4.0f)) { OpenStickyNotePopup(pi, px, py, *nid); handled = true; return; }
        if (auto fid = s->annotations->HitTestFreeText(pi, px, py, 2.0f)) { OpenFreeTextEditor(pi, px, py, *fid); handled = true; return; }
        if (auto shid = s->annotations->HitTestShape(pi, px, py, std::max(5.0f, handleTolPt)))
        {
            SelectShapeForEdit(*shid);
            m_shapeDragHandle = 0; m_shapeDragStartXPt = px; m_shapeDragStartYPt = py; m_shapeDragOrig = m_selectedShapeSnapshot;
            capture(); handled = true; return;
        }
        if (m_barMode == BarMode::Markup)
        {
            if (auto stid = s->annotations->HitTestStroke(pi, px, py, std::max(6.0f, handleTolPt)))
            {
                SelectStrokeForEdit(*stid);
                m_strokeDragHandle = 0; m_strokeDragStartXPt = px; m_strokeDragStartYPt = py; m_strokeDragOrig = m_selectedStrokeSnapshot;
                capture(); handled = true; return;
            }
        }
        if (auto it = s->formFieldsByPage.find(pi); it != s->formFieldsByPage.end())
        {
            for (const auto& f : it->second)
                if (f.IsEditable() && f.rect.Contains(px, py, 2.0f)) { TryHandleFormFieldClick(pi, px, py); handled = true; return; }
        }
    }

    // 6. Text selection + double/triple click + Smart Highlight
    if (m_toolSettings.activeTool == ::brink::InkTool::Pan || isSmartHl)
    {
        ClearTextSelection();
        RequestVisiblePageText(pi);
        const uint64_t nowMs = GetTickCount64();
        if (nowMs - m_lastClickMs <= 450 && std::hypot(double(xDip) - m_lastClickX, double(yDip) - m_lastClickY) <= 6.0)
            m_clickStreak = (m_clickStreak % 3) + 1;
        else m_clickStreak = 1;
        m_lastClickMs = nowMs; m_lastClickX = xDip; m_lastClickY = yDip;

        if (auto it = s->textPages.find(pi); it != s->textPages.end())
        {
            const auto& td = it->second;
            const int32_t ci = FindNearestChar(td, px, py);
            if (!isSmartHl && ci >= 0 && m_clickStreak == 2)
            {
                uint32_t a = static_cast<uint32_t>(ci), b = a;
                while (a > 0 && IsWordChar(td.chars[a - 1].codepoint)) --a;
                while (b + 1 < td.chars.size() && IsWordChar(td.chars[b + 1].codepoint)) ++b;
                UpdateTextSelectionRange(pi, a, b);
                handled = true; return;
            }
            if (!isSmartHl && ci >= 0 && m_clickStreak == 3)
            {
                const uint32_t ln = td.chars[static_cast<size_t>(ci)].lineIndex;
                if (ln < td.lines.size())
                {
                    const auto& li = td.lines[ln];
                    if (li.charCount > 0) UpdateTextSelectionRange(pi, li.firstChar, li.firstChar + li.charCount - 1);
                }
                handled = true; return;
            }
            m_selectingText = true; m_selDragStarted = false; m_smartHighlighting = isSmartHl;
            m_selPage = pi; m_selPressX = xDip; m_selPressY = yDip;
            m_selAnchorChar = (ci >= 0) ? static_cast<uint32_t>(ci) : UINT32_MAX;
            capture(); handled = true;
        }
    }
}

void MainWindow::HandleCanvasPointerMove(float xDip, float yDip, bool& handled)
{
    if (m_shapeDragHandle >= 0 && m_selectedShapeId != 0 && m_renderer && m_viewport)
    {
        float px = 0, py = 0;
        if (m_renderer->CanvasDipToPagePt(m_shapeDragOrig.pageIndex, xDip, yDip, m_viewport->State(), px, py))
        {
            ::brink::ShapeAnnot sh = m_shapeDragOrig;
            const float dx = px - m_shapeDragStartXPt, dy = py - m_shapeDragStartYPt;
            if (m_shapeDragHandle == 0)
            {
                sh.x0 += dx; sh.y0 += dy; sh.x1 += dx; sh.y1 += dy;
                if (sh.hasCustomTriangle) { sh.x2 += dx; sh.y2 += dy; }
            }
            else if (m_shapeDragHandle == 10 || m_shapeDragHandle == 20) { sh.x0 = px; sh.y0 = py; }
            else if (m_shapeDragHandle == 11 || m_shapeDragHandle == 21) { sh.x1 = px; sh.y1 = py; }
            else if (m_shapeDragHandle == 22) { sh.x2 = px; sh.y2 = py; }
            else
            {
                ::brink::PdfRect b = sh.Bounds();
                if (m_shapeDragHandle == 1 || m_shapeDragHandle == 7 || m_shapeDragHandle == 8) b.x0 = px;
                if (m_shapeDragHandle == 3 || m_shapeDragHandle == 4 || m_shapeDragHandle == 5) b.x1 = px;
                if (m_shapeDragHandle == 1 || m_shapeDragHandle == 2 || m_shapeDragHandle == 3) b.y0 = py;
                if (m_shapeDragHandle == 5 || m_shapeDragHandle == 6 || m_shapeDragHandle == 7) b.y1 = py;
                sh.x0 = std::min(b.x0, b.x1); sh.y0 = std::min(b.y0, b.y1);
                sh.x1 = std::max(b.x0, b.x1); sh.y1 = std::max(b.y0, b.y1);
            }
            m_selectedShapeSnapshot = sh;
            m_renderer->SetSelectedShapeOverlay(true, sh);
            RepositionActiveInlineOverlay();
            RequestRender();
        }
        handled = true; return;
    }
    if (m_strokeDragHandle >= 0 && m_selectedStrokeId != 0 && m_renderer && m_viewport)
    {
        float px = 0, py = 0;
        if (m_renderer->CanvasDipToPagePt(m_strokeDragOrig.pageIndex, xDip, yDip, m_viewport->State(), px, py))
        {
            ::brink::InkStroke st = m_strokeDragOrig;
            if (m_strokeDragHandle == 0)
            {
                const float dx = px - m_strokeDragStartXPt, dy = py - m_strokeDragStartYPt;
                for (auto& pt : st.points) { pt.xPt += dx; pt.yPt += dy; }
            }
            else
            {
                const ::brink::InkBounds& ob = m_strokeDragOrig.bounds;
                const float ow = std::max(4.0f, ob.maxX - ob.minX), oh = std::max(4.0f, ob.maxY - ob.minY);
                const float ax = (m_strokeDragHandle == 1 || m_strokeDragHandle == 4) ? ob.maxX : ob.minX;
                const float ay = (m_strokeDragHandle == 1 || m_strokeDragHandle == 2) ? ob.maxY : ob.minY;
                const float nx = (m_strokeDragHandle == 1 || m_strokeDragHandle == 4) ? (ax - px) : (px - ax);
                const float ny = (m_strokeDragHandle == 1 || m_strokeDragHandle == 2) ? (ay - py) : (py - ay);
                const float sx = std::clamp(nx / ow, 0.12f, 12.0f);
                const float sy = std::clamp(ny / oh, 0.12f, 12.0f);
                for (auto& pt : st.points)
                {
                    pt.xPt = ax + (pt.xPt - ax) * sx;
                    pt.yPt = ay + (pt.yPt - ay) * sy;
                }
            }
            st.RecomputeBounds();
            m_selectedStrokeSnapshot = std::move(st);
            m_renderer->SetSelectedStrokeOverlay(true, m_selectedStrokeSnapshot);
            RepositionActiveInlineOverlay();
            RequestRender();
        }
        handled = true; return;
    }
    if (m_placingFreeText && m_renderer && m_viewport)
    {
        float px = 0, py = 0;
        if (m_renderer->CanvasDipToPagePt(m_ftDragPage, xDip, yDip, m_viewport->State(), px, py))
        {
            const float x0 = std::min(m_ftDragStartXPt, px);
            const float wPt = std::abs(px - m_ftDragStartXPt);
            if (wPt >= 16.0f)
            {
                if (!m_ftDragPreview)
                {
                    ctrl::Border b;
                    b.CornerRadius({ 3, 3, 3, 3 });
                    b.BorderThickness({ 1.5, 1.5, 1.5, 1.5 });
                    b.BorderBrush(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(220, 0x00, 0x78, 0xD4)));
                    b.Background(media::SolidColorBrush(winrt::Windows::UI::ColorHelper::FromArgb(24, 0x00, 0x78, 0xD4)));
                    b.IsHitTestVisible(false);
                    m_ftDragPreview = b;
                    InlineOverlayCanvas().Children().Append(b);
                    InlineOverlayCanvas().Visibility(xaml::Visibility::Visible);
                }
                float pL = 0, pT = 0, pW = 0, pH = 0;
                const auto& vp = m_viewport->State();
                if (m_renderer->PageRectDip(m_ftDragPage, vp, pL, pT, pW, pH))
                {
                    const float z = std::max(0.05f, vp.zoom);
                    m_ftDragPreview.Width(std::max(36.0, double(wPt) * z));
                    m_ftDragPreview.Height(std::max(30.0, 38.0 * z));
                    ctrl::Canvas::SetLeft(m_ftDragPreview, pL + x0 * z);
                    ctrl::Canvas::SetTop(m_ftDragPreview, pT + m_ftDragStartYPt * z);
                }
            }
        }
        handled = true; return;
    }
    if (m_drawingShape && m_renderer && m_viewport)
    {
        float px = 0, py = 0;
        if (m_renderer->CanvasDipToPagePt(m_dragShape.pageIndex, xDip, yDip, m_viewport->State(), px, py))
        {
            m_dragShape.x1 = px; m_dragShape.y1 = py;
            m_renderer->SetPreviewShape(true, m_dragShape);
            RequestRender();
        }
        handled = true; return;
    }
    if (m_selectingText && m_renderer && m_viewport)
    {
        if (!m_selDragStarted && std::hypot(double(xDip) - m_selPressX, double(yDip) - m_selPressY) >= 4.0)
            m_selDragStarted = true;
        if (m_selDragStarted && m_selAnchorChar != UINT32_MAX)
        {
            auto s = ActiveSession();
            float px = 0, py = 0;
            if (s && s->textPages.contains(m_selPage) &&
                m_renderer->CanvasDipToPagePt(m_selPage, xDip, yDip, m_viewport->State(), px, py))
            {
                const int32_t ci = FindNearestChar(s->textPages[m_selPage], px, py);
                if (ci >= 0) UpdateTextSelectionRange(m_selPage, m_selAnchorChar, static_cast<uint32_t>(ci));
            }
        }
        handled = true; return;
    }
}

void MainWindow::HandleCanvasPointerUp(float xDip, float yDip, xaml::Input::Pointer const& releasePtr, bool& handled)
{
    auto release = [&]() { if (releasePtr) DocumentCanvas().ReleasePointerCapture(releasePtr); };

    if (m_shapeDragHandle >= 0)
    {
        m_shapeDragHandle = -1;
        release();
        const bool moved = (std::abs(m_selectedShapeSnapshot.x0 - m_shapeDragOrig.x0) > 0.25f ||
                            std::abs(m_selectedShapeSnapshot.y0 - m_shapeDragOrig.y0) > 0.25f ||
                            std::abs(m_selectedShapeSnapshot.x1 - m_shapeDragOrig.x1) > 0.25f ||
                            std::abs(m_selectedShapeSnapshot.y1 - m_shapeDragOrig.y1) > 0.25f ||
                            std::abs(m_selectedShapeSnapshot.x2 - m_shapeDragOrig.x2) > 0.25f ||
                            std::abs(m_selectedShapeSnapshot.y2 - m_shapeDragOrig.y2) > 0.25f);
        if (moved)
        {
            if (auto s = ActiveSession(); s && s->annotations)
            {
                const uint64_t newId = s->annotations->UpdateShapeFull(m_selectedShapeId, m_selectedShapeSnapshot);
                if (newId != 0)
                {
                    m_selectedShapeId = newId; m_selectedShapeSnapshot.id = newId;
                    m_renderer->SetSelectedShapeOverlay(true, m_selectedShapeSnapshot);
                    UpdateTabHeader(s); RefreshToolbarUi();
                }
            }
        }
        RepositionActiveInlineOverlay();
        RequestRender();
        handled = true; return;
    }
    if (m_strokeDragHandle >= 0)
    {
        m_strokeDragHandle = -1;
        release();
        const bool moved = (std::abs(m_selectedStrokeSnapshot.bounds.minX - m_strokeDragOrig.bounds.minX) > 0.25f ||
                            std::abs(m_selectedStrokeSnapshot.bounds.minY - m_strokeDragOrig.bounds.minY) > 0.25f ||
                            std::abs(m_selectedStrokeSnapshot.bounds.maxX - m_strokeDragOrig.bounds.maxX) > 0.25f ||
                            std::abs(m_selectedStrokeSnapshot.bounds.maxY - m_strokeDragOrig.bounds.maxY) > 0.25f);
        if (moved)
        {
            if (auto s = ActiveSession(); s && s->annotations)
            {
                const uint64_t newId = s->annotations->UpdateStrokeFull(m_selectedStrokeId, m_selectedStrokeSnapshot);
                if (newId != 0)
                {
                    m_selectedStrokeId = newId; m_selectedStrokeSnapshot.id = newId;
                    m_renderer->SetSelectedStrokeOverlay(true, m_selectedStrokeSnapshot);
                    UpdateTabHeader(s); RefreshToolbarUi();
                }
            }
        }
        RepositionActiveInlineOverlay();
        RequestRender();
        handled = true; return;
    }
    if (m_placingFreeText)
    {
        m_placingFreeText = false;
        release();
        if (m_ftDragPreview)
        {
            uint32_t idx = 0;
            if (InlineOverlayCanvas().Children().IndexOf(m_ftDragPreview, idx)) InlineOverlayCanvas().Children().RemoveAt(idx);
            m_ftDragPreview = nullptr;
            if (InlineOverlayCanvas().Children().Size() == 0) InlineOverlayCanvas().Visibility(xaml::Visibility::Collapsed);
        }
        float px = m_ftDragStartXPt, py = m_ftDragStartYPt;
        if (m_renderer && m_viewport)
            m_renderer->CanvasDipToPagePt(m_ftDragPage, xDip, yDip, m_viewport->State(), px, py);
        const float draggedW = std::abs(px - m_ftDragStartXPt);
        const float startX = (draggedW >= 36.0f) ? std::min(m_ftDragStartXPt, px) : m_ftDragStartXPt;
        const float widthPt = (draggedW >= 36.0f) ? std::clamp(draggedW, 72.0f, 700.0f) : 200.0f;
        OpenFreeTextEditor(m_ftDragPage, startX, m_ftDragStartYPt, 0, widthPt);
        handled = true; return;
    }
    if (m_drawingShape)
    {
        m_drawingShape = false;
        release();
        m_renderer->SetPreviewShape(false, {});
        if (std::hypot(m_dragShape.x1 - m_dragShape.x0, m_dragShape.y1 - m_dragShape.y0) >= 4.0f)
        {
            if (auto s = ActiveSession(); s && s->annotations)
            {
                const uint64_t id = s->annotations->AddShape(m_dragShape);
                UpdateTabHeader(s); RefreshToolbarUi();
                if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
                if (id != 0) SelectShapeForEdit(id);
            }
        }
        RequestRender();
        handled = true; return;
    }
    if (m_selectingText)
    {
        const bool wasDrag = m_selDragStarted;
        const bool wasSmartHl = m_smartHighlighting;
        m_selectingText = false; m_selDragStarted = false;
        release();
        if (wasSmartHl)
        {
            m_smartHighlighting = false;
            m_renderer->ClearPreviewHighlightQuads();
            if (wasDrag && !m_previewHlQuads.empty())
            {
                if (auto s = ActiveSession(); s && s->annotations)
                {
                    ::brink::HighlightAnnot hl{};
                    hl.pageIndex = m_selPage; hl.color = m_toolSettings.highlighterColor;
                    hl.quads = std::move(m_previewHlQuads); hl.selectedText = std::move(m_previewHlText);
                    s->annotations->AddHighlight(std::move(hl));
                    UpdateTabHeader(s); RefreshToolbarUi();
                    if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList();
                }
            }
            RequestRender();
        }
        else if (!wasDrag)
        {
            auto s = ActiveSession();
            uint32_t pi = 0; float px = 0, py = 0;
            if (s && s->isOpen && m_renderer->HitTestPage(xDip, yDip, m_viewport->State(), pi, px, py))
            {
                if (auto it = s->textPages.find(pi); it != s->textPages.end())
                {
                    if (const auto* lnk = HitTestPageLink(it->second, px, py))
                    {
                        if (!lnk->uri.empty() && IsSafeLaunchUri(lnk->uri))
                            ShellExecuteW(nullptr, L"open", ::brink::Utf8ToWide(lnk->uri).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        else if (lnk->destPage >= 0)
                            JumpToPage(static_cast<uint32_t>(lnk->destPage), m_renderer->IsDiscreteMode(), true);
                    }
                }
            }
        }
        handled = true;
    }
}

void MainWindow::HandleCanvasPointerCancel()
{
    m_middlePanning = false; m_shapeDragHandle = -1; m_strokeDragHandle = -1;
    if (m_placingFreeText)
    {
        m_placingFreeText = false;
        if (m_ftDragPreview)
        {
            uint32_t idx = 0;
            if (InlineOverlayCanvas().Children().IndexOf(m_ftDragPreview, idx)) InlineOverlayCanvas().Children().RemoveAt(idx);
            m_ftDragPreview = nullptr;
            if (InlineOverlayCanvas().Children().Size() == 0) InlineOverlayCanvas().Visibility(xaml::Visibility::Collapsed);
        }
    }
    if (m_drawingShape) { m_drawingShape = false; if (m_renderer) m_renderer->SetPreviewShape(false, {}); RequestRender(); }
    if (m_selectingText) { m_selectingText = false; m_selDragStarted = false; m_smartHighlighting = false; if (m_renderer) m_renderer->ClearPreviewHighlightQuads(); RequestRender(); }
}

void MainWindow::OnCanvasPointerPressed(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& args)
{
    SetSplitFocused(false);
    auto s = ActiveSession();
    if (!s || !s->isOpen || !m_renderer || !m_viewport) return;

    const auto dev = args.Pointer().PointerDeviceType();
    const auto pt = args.GetCurrentPoint(DocumentCanvas());
    const auto props = pt.Properties();

    if (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Mouse && props.IsMiddleButtonPressed())
    {
        m_middlePanning = true; m_middleLastX = pt.Position().X; m_middleLastY = pt.Position().Y;
        DocumentCanvas().CapturePointer(args.Pointer());
        args.Handled(true); return;
    }

    if (m_inkInput && m_inkInput->HandleUiPointerPressed(DocumentCanvas(), args))
    { ClearShapeSelection(); ClearStrokeSelection(); return; }

    const bool isSmartHl = (m_toolSettings.activeTool == ::brink::InkTool::Highlighter && m_toolSettings.highlighterMode == ::brink::HighlighterMode::SmartText);
    const bool touchCanAct = (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Touch) && m_toolSettings.drawWithTouchOrMouse &&
        (m_toolSettings.activeTool == ::brink::InkTool::Shape || m_toolSettings.activeTool == ::brink::InkTool::TextBox ||
         m_toolSettings.activeTool == ::brink::InkTool::StickyNote || isSmartHl || m_selectedShapeId != 0 || m_selectedStrokeId != 0);

    if ((dev == winrt::Microsoft::UI::Input::PointerDeviceType::Touch && !touchCanAct) ||
        dev == winrt::Microsoft::UI::Input::PointerDeviceType::Touchpad)
    {
        m_viewport->OnPointerPressed(args);
        return;
    }

    if (dev == winrt::Microsoft::UI::Input::PointerDeviceType::Mouse && !props.IsLeftButtonPressed()) return;

    bool handled = false;
    HandleCanvasPointerDown(pt.Position().X, pt.Position().Y, args.Pointer(), handled);
    if (handled) args.Handled(true);
}

void MainWindow::OnCanvasPointerMoved(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& args)
{
    if (m_inkInput && m_inkInput->HandleUiPointerMoved(DocumentCanvas(), args)) return;
    const auto pt = args.GetCurrentPoint(DocumentCanvas());
    if (m_middlePanning && m_viewport)
    {
        const double dx = pt.Position().X - m_middleLastX, dy = pt.Position().Y - m_middleLastY;
        m_middleLastX = pt.Position().X; m_middleLastY = pt.Position().Y;
        m_viewport->ScrollBy(static_cast<float>(-dx), static_cast<float>(-dy), false);
        args.Handled(true); return;
    }

    bool handled = false;
    HandleCanvasPointerMove(pt.Position().X, pt.Position().Y, handled);
    if (handled) { args.Handled(true); return; }

    // Hover feedback over PDF links in Pan mode
    if (m_toolSettings.activeTool == ::brink::InkTool::Pan && m_renderer && m_viewport)
    {
        auto s = ActiveSession();
        uint32_t pi = 0; float px = 0, py = 0;
        bool overLink = false;
        if (s && s->isOpen && m_renderer->HitTestPage(pt.Position().X, pt.Position().Y, m_viewport->State(), pi, px, py))
        {
            if (auto it = s->textPages.find(pi); it != s->textPages.end())
                overLink = (HitTestPageLink(it->second, px, py) != nullptr);
            else RequestVisiblePageText(pi);
        }
        SetCanvasCursor(overLink);
    }
}

void MainWindow::OnCanvasPointerReleased(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& args)
{
    if (m_inkInput && m_inkInput->HandleUiPointerReleased(DocumentCanvas(), args)) return;
    if (m_middlePanning)
    {
        m_middlePanning = false;
        DocumentCanvas().ReleasePointerCapture(args.Pointer());
        args.Handled(true); return;
    }
    const auto pt = args.GetCurrentPoint(DocumentCanvas());
    bool handled = false;
    HandleCanvasPointerUp(pt.Position().X, pt.Position().Y, args.Pointer(), handled);
    if (handled) args.Handled(true);
}

void MainWindow::OnCanvasPointerCaptureLost(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& args)
{
    if (m_inkInput) m_inkInput->HandleUiPointerCaptureLost(args);
    HandleCanvasPointerCancel();
}

void MainWindow::OnCanvasPointerWheelChanged(winrt::Windows::Foundation::IInspectable const&, xaml::Input::PointerRoutedEventArgs const& args)
{
    SetSplitFocused(false);
    if (args.KeyModifiers() == winrt::Windows::System::VirtualKeyModifiers::Control)
        if (auto s = ActiveSession()) s->zoomFitMode = ::brink::ZoomFitMode::Manual;
    if (m_viewport) m_viewport->OnPointerWheelChanged(args, DocumentCanvas());
}

void MainWindow::OnCanvasRightTapped(winrt::Windows::Foundation::IInspectable const&, xaml::Input::RightTappedRoutedEventArgs const& e)
{
    SetSplitFocused(false);
    auto s = ActiveSession();
    const auto pt = e.GetPosition(DocumentCanvas());
    const bool hasSel = (s && s->selection.valid && !s->selection.text.empty());
    std::string linkUri;
    if (s && s->isOpen && m_renderer && m_viewport)
    {
        uint32_t pi = 0; float px = 0, py = 0;
        if (m_renderer->HitTestPage(pt.X, pt.Y, m_viewport->State(), pi, px, py))
        {
            if (auto it = s->textPages.find(pi); it != s->textPages.end())
            {
                if (const auto* lnk = HitTestPageLink(it->second, px, py); lnk && !lnk->uri.empty())
                    linkUri = lnk->uri;
            }
        }
    }
    ShowCanvasContextMenu(pt, hasSel, std::move(linkUri));
    e.Handled(true);
}

void MainWindow::OnRootDragOver(winrt::Windows::Foundation::IInspectable const&, xaml::DragEventArgs const& e)
{
    if (e.DataView().Contains(winrt::Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
        e.AcceptedOperation(winrt::Windows::ApplicationModel::DataTransfer::DataPackageOperation::Copy);
}

void MainWindow::OnRootDrop(winrt::Windows::Foundation::IInspectable const&, xaml::DragEventArgs const& e)
{
    auto view = e.DataView();
    if (!view.Contains(winrt::Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems())) return;
    [](MainWindow* self, winrt::Windows::ApplicationModel::DataTransfer::DataPackageView dv) -> winrt::fire_and_forget {
        auto items = co_await dv.GetStorageItemsAsync();
        bool first = true;
        for (auto const& it : items)
        {
            if (auto sf = it.try_as<winrt::Windows::Storage::IStorageFile>())
            {
                std::wstring p = sf.Path().c_str();
                if (p.size() >= 4 && _wcsicmp(p.c_str() + p.size() - 4, L".pdf") == 0)
                {
                    if (first && !self->HasOpenDocumentInActiveTab()) self->OpenFile(p);
                    else self->OpenFileInNewTab(p);
                    first = false;
                }
            }
        }
    }(this, view);
}

void MainWindow::OnRootKeyDown(winrt::Windows::Foundation::IInspectable const&, xaml::Input::KeyRoutedEventArgs const& args)
{
    const auto key = args.Key();
    const auto ctrlDown = (winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control) & winrt::Windows::UI::Core::CoreVirtualKeyStates::Down) == winrt::Windows::UI::Core::CoreVirtualKeyStates::Down;
    const auto shiftDown = (winrt::Microsoft::UI::Input::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Shift) & winrt::Windows::UI::Core::CoreVirtualKeyStates::Down) == winrt::Windows::UI::Core::CoreVirtualKeyStates::Down;

    auto focused = xaml::Input::FocusManager::GetFocusedElement(RootGrid().XamlRoot());
    const bool typing = focused && (focused.try_as<ctrl::TextBox>() || focused.try_as<ctrl::PasswordBox>());

    if (key == VirtualKey::F11) { ToggleFullScreen(); args.Handled(true); return; }
    if (key == VirtualKey::Escape)
    {
        if (m_ocrActive) { CloseOcrOverlay(); args.Handled(true); return; }
        if (m_fullScreen) { ToggleFullScreen(); args.Handled(true); return; }
        if (m_editingFreeText || m_editingNote || m_editingForm) { CloseAllInlineOverlays(false); args.Handled(true); return; }
        if (m_selectedShapeId != 0) { ClearShapeSelection(); args.Handled(true); return; }
        if (m_selectedStrokeId != 0) { ClearStrokeSelection(); args.Handled(true); return; }
        if (m_organizerOpen) { ClosePageOrganizer(); args.Handled(true); return; }
        if (m_barMode == BarMode::Markup) { m_toolSettings.activeTool = ::brink::InkTool::Pan; if (m_inkInput) m_inkInput->UpdateToolSettings(m_toolSettings); RefreshToolbarUi(); args.Handled(true); return; }
        ClearTextSelection();
        return;
    }

    if (!typing && (key == VirtualKey::Delete || key == VirtualKey::Back))
    {
        if (m_organizerOpen && !m_organizerOpPending)
        {
            auto s = ActiveSession();
            auto sel = GetSelectedOrganizerPages();
            if (s && !sel.empty() && sel.size() < s->metadata.pageCount)
                DispatchPageOp({ ::brink::PageOpKind::Delete, std::move(sel), 0, {}, 0, 0, 0 });
            args.Handled(true); return;
        }
        if (m_selectedShapeId != 0)
        {
            const uint64_t id = m_selectedShapeId;
            ClearShapeSelection();
            if (auto s = ActiveSession(); s && s->annotations && s->annotations->RemoveShape(id))
            { UpdateTabHeader(s); RefreshToolbarUi(); RequestRender(); if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList(); }
            args.Handled(true); return;
        }
        if (m_selectedStrokeId != 0)
        {
            const uint64_t id = m_selectedStrokeId;
            ClearStrokeSelection();
            if (auto s = ActiveSession(); s && s->annotations && s->annotations->RemoveStroke(id))
            { UpdateTabHeader(s); RefreshToolbarUi(); RequestRender(); if (m_sidebarOpen && m_sidebarTab == ::brink::SidebarTab::Annotations) PopulateAnnotationsList(); }
            args.Handled(true); return;
        }
    }

    if (ctrlDown)
    {
        if (key == VirtualKey::O && shiftDown) { OnOrganizePagesClicked(nullptr, nullptr); args.Handled(true); return; }
        if (key == VirtualKey::O) { PickAndOpenFileAsync(); args.Handled(true); return; }
        if (key == VirtualKey::S) { TriggerSaveActiveSession(shiftDown); args.Handled(true); return; }
        if (key == VirtualKey::P) { TriggerPrintActiveFile(); args.Handled(true); return; }
        if (key == VirtualKey::F) { OnSearchButtonClicked(nullptr, nullptr); args.Handled(true); return; }
        if (key == VirtualKey::B) { SetSidebarVisible(!m_sidebarOpen, m_sidebarTab); args.Handled(true); return; }
        if (key == VirtualKey::T && shiftDown) { ReopenClosedTab(); args.Handled(true); return; }
        if (key == VirtualKey::T) { CreateSession(true); args.Handled(true); return; }
        if (key == VirtualKey::W) { RequestCloseSession(m_activeSessionId); args.Handled(true); return; }
        if (key == VirtualKey::Tab && m_sessions.size() > 1)
        {
            size_t idx = 0;
            for (size_t i = 0; i < m_sessions.size(); ++i) if (m_sessions[i]->sessionId == m_activeSessionId) { idx = i; break; }
            const size_t next = shiftDown ? ((idx + m_sessions.size() - 1) % m_sessions.size()) : ((idx + 1) % m_sessions.size());
            SwitchToSession(m_sessions[next]->sessionId);
            DocumentTabs().SelectedItem(m_sessions[next]->tabItem);
            args.Handled(true); return;
        }
        if (key == VirtualKey::Add || static_cast<int>(key) == 187) { OnZoomInClicked(nullptr, nullptr); args.Handled(true); return; }
        if (key == VirtualKey::Subtract || static_cast<int>(key) == 189) { OnZoomOutClicked(nullptr, nullptr); args.Handled(true); return; }
        if (key == VirtualKey::Number0) { OnFitWidthClicked(nullptr, nullptr); args.Handled(true); return; }
        if (static_cast<int>(key) == 220) { if (m_splitOpen) CloseSplitView(); else OpenSplitView(); args.Handled(true); return; }
        if (!typing && !m_editingFreeText && !m_editingNote && !m_editingForm)
        {
            if (key == VirtualKey::A)
            {
                if (m_ocrActive)
                {
                    if (m_ocrSelectAllFn) m_ocrSelectAllFn();
                    args.Handled(true); return;
                }
                if (m_organizerOpen && m_organizerGrid)
                {
                    m_organizerGrid.SelectAll();
                    args.Handled(true); return;
                }
                auto s = ActiveSession();
                if (s && s->isOpen && m_renderer && m_viewport)
                {
                    const uint32_t curPage = m_renderer->CurrentPageIndex(m_viewport->State());
                    if (auto it = s->textPages.find(curPage); it != s->textPages.end())
                    {
                        if (!it->second.chars.empty())
                            UpdateTextSelectionRange(curPage, 0, static_cast<uint32_t>(it->second.chars.size() - 1));
                    }
                    else
                    {
                        m_pendingSelectAllPage = curPage;
                        RequestVisiblePageText(curPage);
                    }
                }
                args.Handled(true); return;
            }
            if (key == VirtualKey::C)
            {
                if (m_ocrActive)
                {
                    if (m_ocrCopySelectedFn) m_ocrCopySelectedFn();
                    args.Handled(true); return;
                }
                CopySelectionToClipboard(shiftDown);
                args.Handled(true); return;
            }
            if (key == VirtualKey::Z) { if (shiftDown) OnRedoClicked(nullptr, nullptr); else OnUndoClicked(nullptr, nullptr); args.Handled(true); return; }
            if (key == VirtualKey::Y) { OnRedoClicked(nullptr, nullptr); args.Handled(true); return; }
        }
        return;
    }

    if (typing || m_editingFreeText || m_editingNote || m_editingForm || m_organizerOpen || m_ocrActive) return;
    if (auto xr = RootGrid().XamlRoot())
    {
        auto popups = media::VisualTreeHelper::GetOpenPopupsForXamlRoot(xr);
        if (popups.Size() > 0) return;
    }

    auto* r = ActiveRenderer();
    auto* v = ActiveViewport();
    if (!r || !v || !r->HasDocument()) return;

    const auto& vp = v->State();
    const bool discrete = r->IsDiscreteMode();
    const bool canPanLeft  = (vp.scrollX > v->MinScrollX(vp.zoom) + 3.0f);
    const bool canPanRight = (vp.scrollX < v->MaxScrollX(vp.zoom) - 3.0f);
    const bool canPanUp    = (vp.scrollY > v->MinScrollY(vp.zoom) + 3.0f);
    const bool canPanDown  = (vp.scrollY < v->MaxScrollY(vp.zoom) - 3.0f);
    const bool fitsY = (!canPanUp && !canPanDown);

    // Edge-aware arrow navigation: pans when room remains in that direction, cleanly steps pages at edges!
    if (key == VirtualKey::Left)
    {
        if (canPanLeft) v->ScrollBy(-120.0f, 0.0f, true);
        else HandleDiscretePageStep(-1);
        args.Handled(true); return;
    }
    if (key == VirtualKey::Right)
    {
        if (canPanRight) v->ScrollBy(120.0f, 0.0f, true);
        else HandleDiscretePageStep(1);
        args.Handled(true); return;
    }
    if (key == VirtualKey::Up)
    {
        if (discrete && !canPanUp) HandleDiscretePageStep(-1);
        else v->ScrollBy(0.0f, -120.0f, true);
        args.Handled(true); return;
    }
    if (key == VirtualKey::Down)
    {
        if (discrete && !canPanDown) HandleDiscretePageStep(1);
        else v->ScrollBy(0.0f, 120.0f, true);
        args.Handled(true); return;
    }
    if (key == VirtualKey::PageDown || key == VirtualKey::PageUp || key == VirtualKey::Space)
    {
        const int dir = (key == VirtualKey::PageUp || (key == VirtualKey::Space && shiftDown)) ? -1 : 1;
        if (discrete)
        {
            if (dir > 0 && canPanDown) v->ScrollBy(0.0f, std::max(120.0f, vp.viewportHeightDip * 0.85f), true);
            else if (dir < 0 && canPanUp) v->ScrollBy(0.0f, -std::max(120.0f, vp.viewportHeightDip * 0.85f), true);
            else HandleDiscretePageStep(dir);
        }
        else v->ScrollBy(0.0f, dir * std::max(120.0f, vp.viewportHeightDip * 0.88f), true);
        args.Handled(true); return;
    }
    if (key == VirtualKey::Home) { JumpToPage(0, discrete && fitsY, true); args.Handled(true); return; }
    if (key == VirtualKey::End && r->PageCount() > 0) { JumpToPage(r->PageCount() - 1, discrete && fitsY, true); args.Handled(true); return; }

    // Quick markup shortcuts (primary document)
    auto s = ActiveSession();
    if (!s || !s->isOpen) return;
    if (key == VirtualKey::P) { SetSplitFocused(false); if (m_barMode != BarMode::Markup) SetBarMode(BarMode::Markup); OnToolSelected(PenToolButton(), nullptr); args.Handled(true); }
    else if (key == VirtualKey::H)
    {
        SetSplitFocused(false);
        if (s->selection.valid && !s->selection.quads.empty()) CommitSmartHighlightFromSelection();
        else { if (m_barMode != BarMode::Markup) SetBarMode(BarMode::Markup); OnToolSelected(HighlighterToolButton(), nullptr); }
        args.Handled(true);
    }
    else if (key == VirtualKey::E && m_barMode == BarMode::Markup) { OnToolSelected(EraserToolButton(), nullptr); args.Handled(true); }
    else if (key == VirtualKey::S && m_barMode == BarMode::Markup) { OnToolSelected(ShapesToolButton(), nullptr); args.Handled(true); }
    else if (key == VirtualKey::T && m_barMode == BarMode::Markup) { OnToolSelected(TextBoxToolButton(), nullptr); args.Handled(true); }
    else if (key == VirtualKey::N && m_barMode == BarMode::Markup) { OnToolSelected(StickyNoteToolButton(), nullptr); args.Handled(true); }
}

} // namespace winrt::brink::implementation
