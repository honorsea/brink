#include "pch.h"
#include "TileRenderer.h"
#include "CoreUtils.h"

namespace brink
{

namespace
{

uint32_t QuantizeScaleBucket(float pixelScale) noexcept
{
    return std::max(10u, static_cast<uint32_t>(std::lround(pixelScale * 100.0f)));
}

float SnapToPhysicalPx(float dip, float dpiScale) noexcept
{
    return std::round(dip * dpiScale) / dpiScale;
}

D2D1_COLOR_F ToD2D(const InkColor& c) noexcept { return D2D1::ColorF(c.r, c.g, c.b, c.a); }

struct ScopedPageSpace
{
    ID2D1DeviceContext3* ctx;
    ScopedPageSpace(ID2D1DeviceContext3* c, const D2D1_RECT_F& clip, float leftDip, float topDip, float zoom) : ctx(c)
    {
        ctx->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
        ctx->SetTransform(D2D1::Matrix3x2F::Scale(zoom, zoom) * D2D1::Matrix3x2F::Translation(leftDip, topDip));
    }
    ~ScopedPageSpace() { ctx->SetTransform(D2D1::Matrix3x2F::Identity()); ctx->PopAxisAlignedClip(); }
};

constexpr float kDiscreteMarginPt = 10.0f;

} // namespace

TileRenderer::TileRenderer(DocumentWorker* worker) : m_worker(worker) {}

void TileRenderer::SetCacheBudgets(size_t lowResBytes, size_t tileBytes) noexcept
{
    std::lock_guard lk(m_stateMutex);
    m_maxLowResGpuBytes = std::max<size_t>(2ull * 1024ull * 1024ull, lowResBytes);
    m_maxTileGpuBytes = std::max<size_t>(8ull * 1024ull * 1024ull, tileBytes);
    EvictLowResLocked();
    EvictTilesLocked();
}

float TileRenderer::DiscreteMarginPtLocked() const noexcept
{
    return m_layout.fullScreen ? 0.0f : kDiscreteMarginPt;
}

void TileRenderer::ClearGpuResourcesLocked()
{
    m_lowResLru.clear(); m_lowResMap.clear(); m_lowResPending.clear(); m_lowResGpuBytes = 0;
    m_tileLru.clear(); m_tileMap.clear(); m_tilePending.clear(); m_tileGpuBytes = 0;
    m_dryInkCache.clear();
    m_selectedStrokeInk = nullptr;
    m_wetInk = nullptr; m_wetActive = false; m_wetStroke = {};
    m_lastRasterPixelScale = 0.0f; m_activeScaleBucket = 0;
    ReleaseScratchLocked();
    m_brushOwner = nullptr; m_solidBrush = nullptr; m_inkStyle = nullptr;
    m_darkPaperEffect = nullptr;
}

void TileRenderer::ClearTransientOverlaysLocked()
{
    m_selection = {}; m_searchByPage.clear(); m_editingFreeTextId = 0;
    m_hasPreviewHighlight = false; m_previewHighlightQuads.clear();
    m_formRectsByPage.clear(); m_hasEditingFormWidget = false;
    m_hasPreviewShape = false; m_hasSelectedShape = false;
    m_hasSelectedStroke = false; m_selectedStrokeInk = nullptr;
    m_hasReadAloudHighlight = false; m_readAloudQuads.clear();
    m_eraserCursorActive = false;
}

void TileRenderer::SetActiveSession(
    DocumentWorker* worker, AnnotationStore* store, uint64_t docId,
    const DocumentMetadata& metadata, const LayoutOptions& layout)
{
    std::lock_guard lock(m_stateMutex);
    ClearGpuResourcesLocked();
    ClearTransientOverlaysLocked();
    m_worker = worker; m_annotationStore = store; m_docId = docId;
    m_generation = m_worker ? m_worker->BumpGeneration() : 0;
    m_lastStoreRevision = 0;
    m_layout = layout;
    m_discretePageIndex = 0;
    m_pageSizes = metadata.pageSizes;
    RecomputeLayoutLocked();
}

void TileRenderer::ClearDocument()
{
    std::lock_guard lock(m_stateMutex);
    ClearGpuResourcesLocked();
    ClearTransientOverlaysLocked();
    m_docId = 0; m_pageSizes.clear(); m_pages.clear(); m_rows.clear();
    m_contentWidthPt = m_contentHeightPt = 0.0f;
    m_discreteContentWidthPt = m_discreteContentHeightPt = 0.0f;
    m_discreteRowMinXPt = m_discreteRowTopPt = 0.0f;
}

void TileRenderer::SetLayoutOptions(const LayoutOptions& layout)
{
    std::lock_guard lock(m_stateMutex);
    if (m_layout.pageMode == layout.pageMode &&
        m_layout.continuousScroll == layout.continuousScroll &&
        m_layout.twoPageCoverOffset == layout.twoPageCoverOffset &&
        m_layout.multiPageCount == layout.multiPageCount &&
        m_layout.fullScreen == layout.fullScreen &&
        std::abs(m_layout.viewportAspect - layout.viewportAspect) < 0.02f)
        return;
    m_layout = layout;
    RecomputeLayoutLocked();
}

LayoutOptions TileRenderer::Layout() const noexcept { std::lock_guard lk(m_stateMutex); return m_layout; }

void TileRenderer::SetFullScreen(bool fullScreen)
{
    std::lock_guard lock(m_stateMutex);
    if (m_layout.fullScreen == fullScreen) return;
    m_layout.fullScreen = fullScreen;
    RecomputeLayoutLocked();
}

bool TileRenderer::SetViewportAspect(float aspect)
{
    std::lock_guard lock(m_stateMutex);
    aspect = std::clamp(aspect, 0.3f, 5.0f);
    if (m_layout.pageMode != PageViewMode::MultiPage)
    {
        m_layout.viewportAspect = aspect;
        return false;
    }
    if (std::abs(m_layout.viewportAspect - aspect) < 0.04f) return false;
    float avgW = 612.0f, avgH = 792.0f;
    if (!m_pageSizes.empty())
    {
        double sw = 0, sh = 0;
        const size_t sample = std::min<size_t>(m_pageSizes.size(), 32);
        for (size_t i = 0; i < sample; ++i) { sw += m_pageSizes[i].widthPt; sh += m_pageSizes[i].heightPt; }
        avgW = static_cast<float>(sw / sample); avgH = static_cast<float>(sh / sample);
    }
    const uint32_t oldCols = PageLayoutCalculator::ComputeOptimalMultiColumns(m_layout.multiPageCount, avgW, avgH, m_layout.viewportAspect);
    const uint32_t newCols = PageLayoutCalculator::ComputeOptimalMultiColumns(m_layout.multiPageCount, avgW, avgH, aspect);
    m_layout.viewportAspect = aspect;
    if (oldCols == newCols) return false;
    RecomputeLayoutLocked();
    return true;
}

bool TileRenderer::HasDocument() const noexcept { std::lock_guard lk(m_stateMutex); return m_docId != 0 && !m_pages.empty(); }
uint32_t TileRenderer::PageCount() const noexcept { std::lock_guard lk(m_stateMutex); return static_cast<uint32_t>(m_pages.size()); }

void TileRenderer::ActiveRowBoundsPtLocked(uint32_t pageIndex, float& outMinX, float& outW, float& outH, float& outRowTopY) const noexcept
{
    if (m_pages.empty() || m_rows.empty()) { outMinX = 0.0f; outW = 612.0f; outH = 792.0f; outRowTopY = 0.0f; return; }
    pageIndex = std::min(pageIndex, static_cast<uint32_t>(m_pages.size() - 1));
    const uint32_t rowIdx = std::min(m_pages[pageIndex].spreadRow, static_cast<uint32_t>(m_rows.size() - 1));
    const RowSpan& rs = m_rows[rowIdx];
    outMinX = rs.minX;
    outW = std::max(1.0f, rs.maxX - rs.minX);
    outH = std::max(1.0f, rs.bottomY - rs.topY);
    outRowTopY = rs.topY;
}

void TileRenderer::RecomputeLayoutLocked()
{
    const auto layout = PageLayoutCalculator::Compute(m_pageSizes, m_layout);
    m_pages = layout.pages;
    m_contentWidthPt = layout.contentWidthPt;
    m_contentHeightPt = layout.contentHeightPt;
    m_rows.clear();
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_pages.size()); ++i)
    {
        const auto& p = m_pages[i];
        if (m_rows.empty() || p.spreadRow >= m_rows.size())
            m_rows.push_back({ i, i, p.yPt, p.yPt + p.heightPt, p.xPt, p.xPt + p.widthPt });
        else
        {
            auto& r = m_rows[p.spreadRow];
            r.lastPage = i;
            r.topY = std::min(r.topY, p.yPt);
            r.bottomY = std::max(r.bottomY, p.yPt + p.heightPt);
            r.minX = std::min(r.minX, p.xPt);
            r.maxX = std::max(r.maxX, p.xPt + p.widthPt);
        }
    }
    if (!m_pages.empty())
    {
        m_discretePageIndex = std::min(m_discretePageIndex, static_cast<uint32_t>(m_pages.size() - 1));
        float rminX = 0, rw = 0, rh = 0, rtop = 0;
        ActiveRowBoundsPtLocked(m_discretePageIndex, rminX, rw, rh, rtop);
        const float margin = DiscreteMarginPtLocked();
        m_discreteRowMinXPt = rminX;
        m_discreteRowTopPt = rtop;
        m_discreteContentWidthPt = rw + 2.0f * margin;
        m_discreteContentHeightPt = rh + 2.0f * margin;
    }
    else
    {
        m_discreteContentWidthPt = m_discreteContentHeightPt = 0.0f;
        m_discreteRowMinXPt = m_discreteRowTopPt = 0.0f;
    }
}

void TileRenderer::SetDiscreteActivePage(uint32_t pageIndex)
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty()) return;
    m_discretePageIndex = std::min(pageIndex, static_cast<uint32_t>(m_pages.size() - 1));
    float rminX = 0, rw = 0, rh = 0, rtop = 0;
    ActiveRowBoundsPtLocked(m_discretePageIndex, rminX, rw, rh, rtop);
    const float margin = DiscreteMarginPtLocked();
    m_discreteRowMinXPt = rminX;
    m_discreteRowTopPt = rtop;
    m_discreteContentWidthPt = rw + 2.0f * margin;
    m_discreteContentHeightPt = rh + 2.0f * margin;
}

uint32_t TileRenderer::NextSpreadRowPage(uint32_t cur) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty() || m_rows.empty()) return 0;
    cur = std::min(cur, static_cast<uint32_t>(m_pages.size() - 1));
    const uint32_t curRow = m_pages[cur].spreadRow;
    if (curRow + 1 < m_rows.size()) return m_rows[curRow + 1].firstPage;
    return cur;
}

uint32_t TileRenderer::PrevSpreadRowPage(uint32_t cur) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty() || m_rows.empty()) return 0;
    cur = std::min(cur, static_cast<uint32_t>(m_pages.size() - 1));
    const uint32_t curRow = m_pages[cur].spreadRow;
    if (curRow == 0) return 0;
    return m_rows[curRow - 1].firstPage;
}

float TileRenderer::ContentWidthPt() const noexcept
{
    std::lock_guard lk(m_stateMutex);
    return !m_layout.continuousScroll ? m_discreteContentWidthPt : m_contentWidthPt;
}

float TileRenderer::ContentHeightPt() const noexcept
{
    std::lock_guard lk(m_stateMutex);
    return !m_layout.continuousScroll ? m_discreteContentHeightPt : m_contentHeightPt;
}

void TileRenderer::PageLocalOriginPtLocked(uint32_t pageIndex, float& outXPt, float& outYPt) const noexcept
{
    const PageLayout& p = m_pages[pageIndex];
    if (m_layout.continuousScroll) { outXPt = p.xPt; outYPt = p.yPt; return; }
    const float margin = DiscreteMarginPtLocked();
    outXPt = margin + (p.xPt - m_discreteRowMinXPt);
    outYPt = margin + (p.yPt - m_discreteRowTopPt);
}

float TileRenderer::FitWidthZoom(float viewportWidthDip, uint32_t pageIndex) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty() || viewportWidthDip <= 32.0f) return 1.333333f;
    float minX = 0, rw = 0, rh = 0, rtop = 0;
    ActiveRowBoundsPtLocked(pageIndex, minX, rw, rh, rtop);
    const float padDip = m_layout.fullScreen ? 0.0f : 16.0f;
    return std::clamp(std::max(1.0f, viewportWidthDip - padDip) / std::max(1.0f, rw), 0.10f, 8.0f);
}

// Maximize active page/spread cleanly to fill the viewport (edge-to-edge in fullscreen, ~12 DIP margin windowed).
float TileRenderer::FitPageZoom(float viewportWidthDip, float viewportHeightDip, uint32_t pageIndex) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty() || viewportWidthDip <= 32.0f || viewportHeightDip <= 32.0f) return 1.333333f;
    float minX = 0, rw = 0, rh = 0, rtop = 0;
    ActiveRowBoundsPtLocked(pageIndex, minX, rw, rh, rtop);
    const float padDip = m_layout.fullScreen ? 0.0f : 24.0f;
    const float zw = std::max(1.0f, viewportWidthDip - padDip) / std::max(1.0f, rw);
    const float zh = std::max(1.0f, viewportHeightDip - padDip) / std::max(1.0f, rh);
    return std::clamp(std::min(zw, zh), 0.10f, 8.0f);
}

uint32_t TileRenderer::CurrentPageIndex(const ViewportState& vp) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty()) return 0;
    if (!m_layout.continuousScroll) return m_discretePageIndex;
    const float z = std::max(0.05f, vp.zoom);
    const float visTop = vp.scrollY / z;
    const float visBot = (vp.scrollY + vp.viewportHeightDip) / z;
    const float visMid = (visTop + visBot) * 0.5f;
    uint32_t first = 0, last = 0;
    FindVisiblePagesLocked(visTop, visBot, first, last);
    uint32_t bestPage = first;
    float bestOverlap = -1.0f;
    float bestDist = 1e30f;
    for (uint32_t p = first; p <= last && p < m_pages.size(); ++p)
    {
        const auto& pg = m_pages[p];
        const float ov = std::max(0.0f, std::min(visBot, pg.yPt + pg.heightPt) - std::max(visTop, pg.yPt));
        const float dist = std::abs((pg.yPt + pg.heightPt * 0.5f) - visMid);
        if (ov > bestOverlap + 0.5f || (std::abs(ov - bestOverlap) <= 0.5f && dist < bestDist - 0.5f))
        {
            bestOverlap = ov;
            bestDist = dist;
            bestPage = p;
        }
    }
    return bestPage;
}

float TileRenderer::PageTopYDip(uint32_t pageIndex, float zoom) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty()) return 0.0f;
    if (!m_layout.continuousScroll) return 0.0f;
    pageIndex = std::min(pageIndex, static_cast<uint32_t>(m_pages.size() - 1));
    const float pad = m_layout.fullScreen ? 0.0f : (PageLayoutCalculator::kPageGapPt * 0.5f);
    return std::max(0.0f, (m_pages[pageIndex].yPt - pad) * zoom);
}

float TileRenderer::PageCenterYDip(uint32_t pageIndex, float zoom, float viewportHeightDip) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty()) return 0.0f;
    if (!m_layout.continuousScroll)
        return (m_discreteContentHeightPt * zoom - viewportHeightDip) * 0.5f;
    pageIndex = std::min(pageIndex, static_cast<uint32_t>(m_pages.size() - 1));
    const auto& p = m_pages[pageIndex];
    return std::max(0.0f, (p.yPt + p.heightPt * 0.5f) * zoom - viewportHeightDip * 0.5f);
}

float TileRenderer::MatchFocusYDip(uint32_t pageIndex, float matchMidYPt, float zoom, float viewportHeightDip) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty()) return 0.0f;
    pageIndex = std::min(pageIndex, static_cast<uint32_t>(m_pages.size() - 1));
    float ox = 0.0f, oy = 0.0f;
    PageLocalOriginPtLocked(pageIndex, ox, oy);
    const float clampedY = std::clamp(matchMidYPt, 0.0f, m_pages[pageIndex].heightPt);
    return std::max(0.0f, (oy + clampedY) * zoom - viewportHeightDip * 0.42f);
}

bool TileRenderer::PageRectDip(uint32_t pageIndex, const ViewportState& vp,
                               float& outL, float& outT, float& outW, float& outH) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (pageIndex >= m_pages.size()) return false;
    const float z = std::max(0.05f, vp.zoom);
    float px = 0, py = 0;
    PageLocalOriginPtLocked(pageIndex, px, py);
    outL = px * z - vp.scrollX; outT = py * z - vp.scrollY;
    outW = m_pages[pageIndex].widthPt * z; outH = m_pages[pageIndex].heightPt * z;
    return true;
}

std::vector<VisiblePageCrop> TileRenderer::VisibleViewportRegions(const ViewportState& vp, float leftInsetDip) const
{
    std::lock_guard lock(m_stateMutex);
    std::vector<VisiblePageCrop> out;
    if (m_pages.empty() || vp.viewportWidthDip <= 1.0f || vp.viewportHeightDip <= 1.0f) return out;
    const float z = std::max(0.05f, vp.zoom);
    uint32_t first = 0, last = 0;
    FindVisiblePagesLocked(vp.scrollY / z, (vp.scrollY + vp.viewportHeightDip) / z, first, last);
    const float viewL = std::max(0.0f, leftInsetDip);
    const float viewT = 0.0f;
    const float viewR = vp.viewportWidthDip;
    const float viewB = vp.viewportHeightDip;
    for (uint32_t p = first; p <= last && p < m_pages.size(); ++p)
    {
        float ox = 0, oy = 0;
        PageLocalOriginPtLocked(p, ox, oy);
        const auto& pg = m_pages[p];
        const float pL = ox * z - vp.scrollX, pT = oy * z - vp.scrollY;
        const float pR = pL + pg.widthPt * z, pB = pT + pg.heightPt * z;
        const float iL = std::max(viewL, pL), iT = std::max(viewT, pT);
        const float iR = std::min(viewR, pR), iB = std::min(viewB, pB);
        if (iR - iL <= 4.0f || iB - iT <= 4.0f) continue;
        PdfRect crop{
            std::clamp((iL - pL) / z, 0.0f, pg.widthPt),
            std::clamp((iT - pT) / z, 0.0f, pg.heightPt),
            std::clamp((iR - pL) / z, 0.0f, pg.widthPt),
            std::clamp((iB - pT) / z, 0.0f, pg.heightPt)
        };
        if (crop.Width() > 4.0f && crop.Height() > 4.0f) out.push_back({ p, crop });
    }
    return out;
}

void TileRenderer::FindVisiblePagesLocked(float visTopPt, float visBotPt, uint32_t& outFirst, uint32_t& outLast) const noexcept
{
    if (m_pages.empty() || m_rows.empty()) { outFirst = outLast = 0; return; }
    if (!m_layout.continuousScroll)
    {
        const uint32_t rowIdx = std::min(m_pages[m_discretePageIndex].spreadRow, static_cast<uint32_t>(m_rows.size() - 1));
        outFirst = m_rows[rowIdx].firstPage;
        outLast = m_rows[rowIdx].lastPage;
        return;
    }
    // m_rows is strictly monotonic in topY & bottomY regardless of mixed page heights inside a spread/grid row!
    auto it = std::lower_bound(m_rows.begin(), m_rows.end(), visTopPt,
        [](const RowSpan& r, float y) { return r.bottomY < y; });
    size_t r0 = (it == m_rows.end()) ? (m_rows.size() - 1) : static_cast<size_t>(it - m_rows.begin());
    size_t r1 = r0;
    while (r1 + 1 < m_rows.size() && m_rows[r1 + 1].topY <= visBotPt) ++r1;
    outFirst = m_rows[r0].firstPage;
    outLast = m_rows[r1].lastPage;
}

bool TileRenderer::HitTestPage(float cx, float cy, const ViewportState& vp, uint32_t& outPage, float& outX, float& outY) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty()) return false;
    const float z = std::max(0.05f, vp.zoom);
    uint32_t first = 0, last = 0;
    FindVisiblePagesLocked(vp.scrollY / z, (vp.scrollY + vp.viewportHeightDip) / z, first, last);
    const float docX = (cx + vp.scrollX) / z, docY = (cy + vp.scrollY) / z;
    for (uint32_t p = first; p <= last && p < m_pages.size(); ++p)
    {
        float ox = 0, oy = 0;
        PageLocalOriginPtLocked(p, ox, oy);
        const auto& pg = m_pages[p];
        if (docX >= ox && docX <= ox + pg.widthPt && docY >= oy && docY <= oy + pg.heightPt)
        {
            outPage = p; outX = docX - ox; outY = docY - oy;
            return true;
        }
    }
    return false;
}

bool TileRenderer::CanvasDipToPagePt(uint32_t p, float cx, float cy, const ViewportState& vp, float& outX, float& outY) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (p >= m_pages.size()) return false;
    const float z = std::max(0.05f, vp.zoom);
    float ox = 0, oy = 0;
    PageLocalOriginPtLocked(p, ox, oy);
    outX = std::clamp((cx + vp.scrollX) / z - ox, 0.0f, m_pages[p].widthPt);
    outY = std::clamp((cy + vp.scrollY) / z - oy, 0.0f, m_pages[p].heightPt);
    return true;
}

// --- Simple overlay setters ---

void TileRenderer::SetTextSelection(const TextSelectionSpan& sel) { std::lock_guard lk(m_stateMutex); m_selection = sel; }
void TileRenderer::ClearTextSelection() { std::lock_guard lk(m_stateMutex); m_selection = {}; }
void TileRenderer::SetSearchHighlights(const std::vector<SearchMatch>& matches, int32_t activeIdx)
{
    std::lock_guard lk(m_stateMutex);
    m_searchByPage.clear();
    for (size_t i = 0; i < matches.size(); ++i)
        m_searchByPage[matches[i].pageIndex].emplace_back(matches[i].quads, static_cast<int32_t>(i) == activeIdx);
}
void TileRenderer::ClearSearchHighlights() { std::lock_guard lk(m_stateMutex); m_searchByPage.clear(); }
void TileRenderer::SetEditingFreeTextId(uint64_t id) noexcept { std::lock_guard lk(m_stateMutex); m_editingFreeTextId = id; }
void TileRenderer::SetPreviewHighlightQuads(uint32_t p, const std::vector<TextQuad>& q, InkColor c)
{
    std::lock_guard lk(m_stateMutex); m_hasPreviewHighlight = !q.empty(); m_previewHighlightPage = p; m_previewHighlightQuads = q; m_previewHighlightColor = c;
}
void TileRenderer::ClearPreviewHighlightQuads() { std::lock_guard lk(m_stateMutex); m_hasPreviewHighlight = false; m_previewHighlightQuads.clear(); }
void TileRenderer::SetPageFormOverlays(uint32_t p, const std::vector<FormFieldInfo>& fields)
{
    std::lock_guard lk(m_stateMutex);
    std::vector<std::pair<uint32_t, PdfRect>> rects;
    for (const auto& f : fields) if (f.IsEditable() && !f.rect.Empty()) rects.emplace_back(f.widgetIndex, f.rect);
    if (rects.empty()) m_formRectsByPage.erase(p); else m_formRectsByPage[p] = std::move(rects);
}
void TileRenderer::ClearFormOverlays() { std::lock_guard lk(m_stateMutex); m_formRectsByPage.clear(); m_hasEditingFormWidget = false; }
void TileRenderer::SetEditingFormWidget(uint32_t p, uint32_t w, bool a) noexcept { std::lock_guard lk(m_stateMutex); m_hasEditingFormWidget = a; m_editingFormPage = p; m_editingFormWidget = w; }
void TileRenderer::SetDarkPaperEnabled(bool e) noexcept { std::lock_guard lk(m_stateMutex); m_darkPaperEnabled = e; if (!e) m_darkPaperEffect = nullptr; }
bool TileRenderer::DarkPaperEnabled() const noexcept { std::lock_guard lk(m_stateMutex); return m_darkPaperEnabled; }
void TileRenderer::SetPreviewShape(bool a, const ShapeAnnot& s) { std::lock_guard lk(m_stateMutex); m_hasPreviewShape = a; m_previewShape = s; }
void TileRenderer::SetSelectedShapeOverlay(bool a, const ShapeAnnot& s) { std::lock_guard lk(m_stateMutex); m_hasSelectedShape = a; m_selectedShape = s; }
void TileRenderer::SetSelectedStrokeOverlay(bool a, const InkStroke& s) { std::lock_guard lk(m_stateMutex); m_hasSelectedStroke = a; m_selectedStroke = s; m_selectedStrokeInk = nullptr; }
void TileRenderer::SetReadAloudHighlight(uint32_t p, const std::vector<TextQuad>& q) { std::lock_guard lk(m_stateMutex); m_hasReadAloudHighlight = !q.empty(); m_readAloudPage = p; m_readAloudQuads = q; }
void TileRenderer::ClearReadAloudHighlight() { std::lock_guard lk(m_stateMutex); m_hasReadAloudHighlight = false; m_readAloudQuads.clear(); }
void TileRenderer::SetEraserCursor(bool a, float x, float y, float r) noexcept { std::lock_guard lk(m_stateMutex); m_eraserCursorActive = a; m_eraserCursorXDip = x; m_eraserCursorYDip = y; m_eraserCursorRadiusDip = r; }

void TileRenderer::InvalidatePage(uint32_t pageIndex)
{
    std::lock_guard lk(m_stateMutex);
    if (auto it = m_lowResMap.find(pageIndex); it != m_lowResMap.end())
    {
        m_lowResGpuBytes = (m_lowResGpuBytes >= it->second->bytes) ? (m_lowResGpuBytes - it->second->bytes) : 0;
        m_lowResLru.erase(it->second); m_lowResMap.erase(it);
    }
    m_lowResPending.erase(pageIndex);
    for (auto it = m_tileLru.begin(); it != m_tileLru.end(); )
    {
        if (it->key.pageIndex == pageIndex)
        {
            m_tileGpuBytes = (m_tileGpuBytes >= it->bytes) ? (m_tileGpuBytes - it->bytes) : 0;
            m_tileMap.erase(it->key); it = m_tileLru.erase(it);
        }
        else ++it;
    }
    std::erase_if(m_tilePending, [pageIndex](const TileKey& k) { return k.pageIndex == pageIndex; });
}

void TileRenderer::InvalidateAllPagesAndSetSizes(const std::vector<PageSize>& newSizes)
{
    std::lock_guard lk(m_stateMutex);
    m_lowResLru.clear(); m_lowResMap.clear(); m_lowResPending.clear(); m_lowResGpuBytes = 0;
    m_tileLru.clear(); m_tileMap.clear(); m_tilePending.clear(); m_tileGpuBytes = 0;
    m_dryInkCache.clear(); m_formRectsByPage.clear();
    m_selection = {}; m_searchByPage.clear(); m_hasEditingFormWidget = false;
    m_pageSizes = newSizes;
    if (m_worker) m_generation = m_worker->BumpGeneration();
    RecomputeLayoutLocked();
}

// --- Wet ink ---

void TileRenderer::AppendPointToInkLocked(
    ID2D1DeviceContext3* ctx, winrt::com_ptr<ID2D1Ink>& ink, std::vector<InkPoint>& pts, const InkStroke& ref, const InkPoint& pt)
{
    if (!ctx) return;
    const float r = ref.EffectiveRadiusPt(pt.pressure);
    const D2D1_INK_POINT d2p = D2D1::InkPoint(D2D1::Point2F(pt.xPt, pt.yPt), r);
    if (!ink)
    {
        pts.push_back(pt);
        ctx->CreateInk(&d2p, ink.put());
        return;
    }
    const InkPoint prev = pts.back();
    pts.push_back(pt);
    const float rPrev = ref.EffectiveRadiusPt(prev.pressure);
    const D2D1_INK_BEZIER_SEGMENT seg{
        D2D1::InkPoint(D2D1::Point2F(prev.xPt + (pt.xPt - prev.xPt) * 0.333f, prev.yPt + (pt.yPt - prev.yPt) * 0.333f), rPrev + (r - rPrev) * 0.333f),
        D2D1::InkPoint(D2D1::Point2F(prev.xPt + (pt.xPt - prev.xPt) * 0.666f, prev.yPt + (pt.yPt - prev.yPt) * 0.666f), rPrev + (r - rPrev) * 0.666f),
        d2p
    };
    ink->AddSegments(&seg, 1);
}

void TileRenderer::BeginWetStroke(GraphicsDevice& gfx, uint32_t p, InkStrokeKind kind, InkColor color, float widthPt, bool pressure, const InkPoint& firstPt)
{
    GraphicsDevice::ScopedRenderLock rl(gfx);
    std::lock_guard lk(m_stateMutex);
    SyncDeviceGenerationLocked(gfx);
    m_wetActive = true; m_wetInk = nullptr;
    m_wetStroke = { 0, p, kind, color, widthPt, pressure, {}, {} };
    if (gfx.IsReady()) AppendPointToInkLocked(gfx.D2DContext(), m_wetInk, m_wetStroke.points, m_wetStroke, firstPt);
}

void TileRenderer::AppendWetPoints(GraphicsDevice& gfx, const InkPoint* pts, size_t count)
{
    if (!pts || !count) return;
    GraphicsDevice::ScopedRenderLock rl(gfx);
    std::lock_guard lk(m_stateMutex);
    if (!m_wetActive || !gfx.IsReady()) return;
    for (size_t i = 0; i < count; ++i) AppendPointToInkLocked(gfx.D2DContext(), m_wetInk, m_wetStroke.points, m_wetStroke, pts[i]);
}

InkStroke TileRenderer::FinishWetStroke(GraphicsDevice& gfx)
{
    GraphicsDevice::ScopedRenderLock rl(gfx);
    std::lock_guard lk(m_stateMutex);
    InkStroke out{};
    if (m_wetActive) { out = std::move(m_wetStroke); out.RecomputeBounds(); }
    m_wetActive = false; m_wetInk = nullptr; m_wetStroke = {};
    return out;
}

void TileRenderer::CancelWetStroke(GraphicsDevice& gfx)
{
    GraphicsDevice::ScopedRenderLock rl(gfx);
    std::lock_guard lk(m_stateMutex);
    m_wetActive = false; m_wetInk = nullptr; m_wetStroke = {};
}

// --- GPU cache management ---

void TileRenderer::SyncDeviceGenerationLocked(GraphicsDevice& gfx)
{
    if (m_deviceGeneration == gfx.DeviceGeneration()) return;
    ClearGpuResourcesLocked();
    m_deviceGeneration = gfx.DeviceGeneration();
}

void TileRenderer::ReleaseGpuResources()
{
    std::lock_guard lk(m_stateMutex);
    ClearGpuResourcesLocked();
}

void TileRenderer::ReleaseScratchLocked()
{
    m_hlPageScratch = nullptr; m_hlInkScratch = nullptr; m_multiplyBlendEffect = nullptr;
    m_hlScratchWidthPx = m_hlScratchHeightPx = 0; m_hlScratchDpiScale = 0.0f;
}

winrt::com_ptr<ID2D1Bitmap1> TileRenderer::UploadBitmap(GraphicsDevice& gfx, const PixelBuffer& px)
{
    if (!gfx.IsReady() || px.Empty()) return nullptr;
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    winrt::com_ptr<ID2D1Bitmap1> bmp;
    gfx.D2DContext()->CreateBitmap(D2D1::SizeU(px.width, px.height), px.bgra.data(), px.stride, &props, bmp.put());
    return bmp;
}

void TileRenderer::OnLowResReady(GraphicsDevice& gfx, LowResResult&& res)
{
    GraphicsDevice::ScopedRenderLock rl(gfx);
    std::lock_guard lk(m_stateMutex);
    SyncDeviceGenerationLocked(gfx);
    if (res.docId != m_docId) return;
    m_lowResPending.erase(res.pageIndex);
    auto bmp = UploadBitmap(gfx, res.pixels);
    if (!bmp) return;
    const size_t bytes = size_t(res.pixels.width) * res.pixels.height * 4u;
    if (auto it = m_lowResMap.find(res.pageIndex); it != m_lowResMap.end())
    {
        m_lowResGpuBytes = (m_lowResGpuBytes >= it->second->bytes) ? (m_lowResGpuBytes - it->second->bytes) : 0;
        m_lowResLru.erase(it->second); m_lowResMap.erase(it);
    }
    m_lowResLru.push_front({ res.pageIndex, std::move(bmp), bytes });
    m_lowResMap[res.pageIndex] = m_lowResLru.begin();
    m_lowResGpuBytes += bytes;
    EvictLowResLocked();
}

void TileRenderer::OnTileReady(GraphicsDevice& gfx, TileResult&& res)
{
    GraphicsDevice::ScopedRenderLock rl(gfx);
    std::lock_guard lk(m_stateMutex);
    SyncDeviceGenerationLocked(gfx);
    if (res.docId != m_docId) return;
    m_tilePending.erase(res.key);
    auto bmp = UploadBitmap(gfx, res.pixels);
    if (!bmp) return;
    const size_t bytes = size_t(res.pixels.width) * res.pixels.height * 4u;
    if (auto it = m_tileMap.find(res.key); it != m_tileMap.end())
    {
        m_tileGpuBytes = (m_tileGpuBytes >= it->second->bytes) ? (m_tileGpuBytes - it->second->bytes) : 0;
        m_tileLru.erase(it->second); m_tileMap.erase(it);
    }
    m_tileLru.push_front({ res.key, std::move(bmp), bytes, res.pixels.width, res.pixels.height });
    m_tileMap[res.key] = m_tileLru.begin();
    m_tileGpuBytes += bytes;
    EvictTilesLocked();
}

void TileRenderer::EvictLowResLocked()
{
    while (m_lowResGpuBytes > m_maxLowResGpuBytes && m_lowResLru.size() > 2)
    {
        m_lowResGpuBytes = (m_lowResGpuBytes >= m_lowResLru.back().bytes) ? (m_lowResGpuBytes - m_lowResLru.back().bytes) : 0;
        m_lowResMap.erase(m_lowResLru.back().pageIndex);
        m_lowResLru.pop_back();
    }
}

void TileRenderer::EvictTilesLocked()
{
    while (m_tileGpuBytes > m_maxTileGpuBytes && m_tileLru.size() > 4)
    {
        m_tileGpuBytes = (m_tileGpuBytes >= m_tileLru.back().bytes) ? (m_tileGpuBytes - m_tileLru.back().bytes) : 0;
        m_tileMap.erase(m_tileLru.back().key);
        m_tileLru.pop_back();
    }
}

size_t TileRenderer::PruneDistantPagesLocked(uint32_t firstVis, uint32_t lastVis)
{
    size_t freed = 0;
    const uint32_t tLo = (firstVis > kSpatialTileKeepRadius) ? (firstVis - kSpatialTileKeepRadius) : 0;
    const uint32_t tHi = lastVis + kSpatialTileKeepRadius;
    for (auto it = m_tileLru.begin(); it != m_tileLru.end(); )
    {
        if (it->key.pageIndex < tLo || it->key.pageIndex > tHi)
        {
            freed += it->bytes;
            m_tileGpuBytes = (m_tileGpuBytes >= it->bytes) ? (m_tileGpuBytes - it->bytes) : 0;
            m_tileMap.erase(it->key); it = m_tileLru.erase(it);
        }
        else ++it;
    }
    const uint32_t lLo = (firstVis > kSpatialLowResKeepRadius) ? (firstVis - kSpatialLowResKeepRadius) : 0;
    const uint32_t lHi = lastVis + kSpatialLowResKeepRadius;
    for (auto it = m_lowResLru.begin(); it != m_lowResLru.end(); )
    {
        if (it->pageIndex < lLo || it->pageIndex > lHi)
        {
            freed += it->bytes;
            m_lowResGpuBytes = (m_lowResGpuBytes >= it->bytes) ? (m_lowResGpuBytes - it->bytes) : 0;
            m_lowResMap.erase(it->pageIndex); it = m_lowResLru.erase(it);
        }
        else ++it;
    }
    return freed;
}

size_t TileRenderer::ScheduleVisibleTiles(const ViewportState& vp, bool forceExactScale)
{
    if (!m_worker) return 0;
    std::lock_guard lk(m_stateMutex);
    if (m_docId == 0 || m_pages.empty() || vp.viewportWidthDip <= 0.0f || vp.viewportHeightDip <= 0.0f) return 0;

    const float zoom = std::max(0.05f, vp.zoom), dpi = std::max(1.0f, vp.dpiScale);
    const float pixelScale = zoom * dpi;
    const uint32_t bucket = QuantizeScaleBucket(pixelScale);
    uint32_t firstVis = 0, lastVis = 0;
    FindVisiblePagesLocked(vp.scrollY / zoom, (vp.scrollY + vp.viewportHeightDip) / zoom, firstVis, lastVis);
    m_worker->UpdateVisiblePageRange(firstVis, lastVis);

    if (forceExactScale && !vp.isInteracting)
    {
        PruneDistantPagesLocked(firstVis, lastVis);
        // Clear pending sets & bump generation on settle so tiles culled during fast scroll NEVER get stuck blurry!
        m_lowResPending.clear();
        m_tilePending.clear();
        m_generation = m_worker->BumpGeneration();
    }

    size_t scheduled = 0;
    const uint32_t lrFirst = (firstVis > 2) ? (firstVis - 2) : 0;
    const uint32_t lrLast = std::min(static_cast<uint32_t>(m_pages.size() - 1), lastVis + 2);
    for (uint32_t p = lrFirst; p <= lrLast; ++p)
    {
        if (!m_lowResMap.contains(p) && !m_lowResPending.contains(p))
        {
            m_lowResPending.insert(p);
            const auto prio = (p >= firstVis && p <= lastVis) ? RenderPriority::VisibleLowRes : RenderPriority::Prefetch;
            m_worker->RequestLowResPage(m_docId, p, kLowResMaxDimPx, prio);
            ++scheduled;
        }
    }

    if (vp.isFastScrolling && !forceExactScale) return scheduled;
    if (vp.isInteracting && !forceExactScale && m_activeScaleBucket != 0 && bucket != m_activeScaleBucket) return scheduled;

    if (forceExactScale || m_activeScaleBucket == 0)
    {
        if (bucket != m_activeScaleBucket)
        {
            m_activeScaleBucket = bucket; m_lastRasterPixelScale = pixelScale;
            m_tilePending.clear();
            m_generation = m_worker->BumpGeneration();
        }
        else if (m_lastRasterPixelScale <= 0.0f) m_lastRasterPixelScale = pixelScale;
    }

    const float rs = (m_lastRasterPixelScale > 0.0f) ? m_lastRasterPixelScale : pixelScale;
    const uint32_t rb = (m_activeScaleBucket != 0) ? m_activeScaleBucket : bucket;

    auto schedulePageTiles = [&](uint32_t p, bool clipToViewport, RenderPriority prio) {
        const PageLayout& pg = m_pages[p];
        float ox = 0, oy = 0;
        PageLocalOriginPtLocked(p, ox, oy);
        const uint32_t fullW = std::max(1u, static_cast<uint32_t>(std::ceil(pg.widthPt * rs)));
        const uint32_t fullH = std::max(1u, static_cast<uint32_t>(std::ceil(pg.heightPt * rs)));
        const uint32_t nx = (fullW + kTileSizePx - 1) / kTileSizePx;
        const uint32_t ny = (fullH + kTileSizePx - 1) / kTileSizePx;
        uint32_t tx0 = 0, tx1 = nx - 1, ty0 = 0, ty1 = ny - 1;
        if (clipToViewport)
        {
            const float pageL = ox * zoom - vp.scrollX, pageT = oy * zoom - vp.scrollY;
            const float d2p = rs / zoom;
            const float vl = std::max(0.0f, -pageL) * d2p, vt = std::max(0.0f, -pageT) * d2p;
            const float vr = std::min(pg.widthPt * zoom, vp.viewportWidthDip - pageL) * d2p;
            const float vb = std::min(pg.heightPt * zoom, vp.viewportHeightDip - pageT) * d2p;
            if (vr <= vl || vb <= vt) return;
            tx0 = std::min(nx - 1, static_cast<uint32_t>(vl / kTileSizePx));
            tx1 = std::min(nx - 1, static_cast<uint32_t>(std::max(0.0f, vr - 1.0f) / kTileSizePx));
            ty0 = std::min(ny - 1, static_cast<uint32_t>(vt / kTileSizePx));
            ty1 = std::min(ny - 1, static_cast<uint32_t>(std::max(0.0f, vb - 1.0f) / kTileSizePx));
        }
        for (uint32_t ty = ty0; ty <= ty1; ++ty)
            for (uint32_t tx = tx0; tx <= tx1; ++tx)
            {
                const TileKey key{ p, rb, static_cast<uint16_t>(tx), static_cast<uint16_t>(ty) };
                if (m_tileMap.contains(key) || m_tilePending.contains(key)) continue;
                m_tilePending.insert(key);
                const uint32_t xPx = tx * kTileSizePx, yPx = ty * kTileSizePx;
                m_worker->RequestTile(m_docId, m_generation, key, rs,
                    static_cast<int32_t>(xPx), static_cast<int32_t>(yPx),
                    std::min(kTileSizePx, fullW - xPx), std::min(kTileSizePx, fullH - yPx), prio);
                ++scheduled;
            }
    };

    for (uint32_t p = firstVis; p <= lastVis && p < m_pages.size(); ++p) schedulePageTiles(p, true, RenderPriority::VisibleTile);
    if (forceExactScale && !vp.isInteracting)
    {
        if (firstVis > 0) schedulePageTiles(firstVis - 1, false, RenderPriority::Prefetch);
        if (lastVis + 1 < m_pages.size()) schedulePageTiles(lastVis + 1, false, RenderPriority::Prefetch);
    }
    return scheduled;
}

// --- D2D resources & helpers ---

void TileRenderer::EnsureBrushesLocked(GraphicsDevice& gfx)
{
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!ctx || (m_brushOwner == ctx && m_solidBrush && m_inkStyle)) return;
    m_brushOwner = ctx;
    ctx->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), m_solidBrush.put());
    const auto sp = D2D1::InkStyleProperties(D2D1_INK_NIB_SHAPE_ROUND, D2D1::Matrix3x2F::Identity());
    ctx->CreateInkStyle(&sp, m_inkStyle.put());
}

IDWriteTextFormat* TileRenderer::GetOrCreateTextFormatLocked(float fontSizePt, bool bold, bool italic)
{
    if (!m_dwriteFactory && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(m_dwriteFactory.put()))))
        return nullptr;
    const float sz = std::clamp(fontSizePt, 6.0f, 72.0f);
    const uint32_t key = (static_cast<uint32_t>(std::lround(sz * 4.0f)) << 2) | (bold ? 2u : 0u) | (italic ? 1u : 0u);
    if (auto it = m_textFormatCache.find(key); it != m_textFormatCache.end() && it->second) return it->second.get();

    winrt::com_ptr<IDWriteTextFormat> fmt;
    if (FAILED(m_dwriteFactory->CreateTextFormat(L"Segoe UI", nullptr,
        bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
        italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, sz, L"", fmt.put())) || !fmt)
        return nullptr;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
    if (m_textFormatCache.size() >= 32) m_textFormatCache.clear();
    IDWriteTextFormat* raw = fmt.get();
    m_textFormatCache[key] = std::move(fmt);
    return raw;
}

bool TileRenderer::EnsurePageScratchLocked(GraphicsDevice& gfx)
{
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    const uint32_t w = gfx.WidthPx(), h = gfx.HeightPx();
    const float dpi = gfx.DpiScale();
    if (!ctx || !w || !h) return false;
    if (m_hlPageScratch && m_hlScratchWidthPx == w && m_hlScratchHeightPx == h && std::abs(m_hlScratchDpiScale - dpi) < 0.001f) return true;
    ReleaseScratchLocked();
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f * dpi, 96.0f * dpi);
    if (FAILED(ctx->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &props, m_hlPageScratch.put()))) { ReleaseScratchLocked(); return false; }
    m_hlScratchWidthPx = w; m_hlScratchHeightPx = h; m_hlScratchDpiScale = dpi;
    return true;
}

bool TileRenderer::EnsureHighlighterScratchLocked(GraphicsDevice& gfx)
{
    if (!EnsurePageScratchLocked(gfx)) return false;
    if (m_hlInkScratch && m_multiplyBlendEffect) return true;
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    const float dpi = 96.0f * m_hlScratchDpiScale;
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
    if (!m_hlInkScratch && FAILED(ctx->CreateBitmap(D2D1::SizeU(m_hlScratchWidthPx, m_hlScratchHeightPx), nullptr, 0, &props, m_hlInkScratch.put()))) return false;
    if (!m_multiplyBlendEffect && FAILED(ctx->CreateEffect(CLSID_D2D1Blend, m_multiplyBlendEffect.put()))) return false;
    m_multiplyBlendEffect->SetValue(D2D1_BLEND_PROP_MODE, D2D1_BLEND_MODE_MULTIPLY);
    return true;
}

bool TileRenderer::EnsureDarkPaperEffectLocked(GraphicsDevice& gfx)
{
    if (!EnsurePageScratchLocked(gfx)) return false;
    if (!m_darkPaperEffect)
    {
        if (FAILED(gfx.D2DContext()->CreateEffect(CLSID_D2D1ColorMatrix, m_darkPaperEffect.put()))) return false;
        const D2D1_MATRIX_5X4_F mat = D2D1::Matrix5x4F(
            -0.79f, 0, 0, 0,  0, -0.79f, 0, 0,  0, 0, -0.78f, 0,  0, 0, 0, 1.0f,  0.90f, 0.90f, 0.91f, 0);
        m_darkPaperEffect->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, mat);
        m_darkPaperEffect->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
    }
    return true;
}

void TileRenderer::PruneDryInkCacheLocked()
{
    if (!m_annotationStore) { m_dryInkCache.clear(); return; }
    const uint64_t rev = m_annotationStore->Revision();
    if (rev == m_lastStoreRevision) return;
    m_lastStoreRevision = rev;
    m_dryInkCache.clear();
}

ID2D1Ink* TileRenderer::GetOrCreateDryInkLocked(ID2D1DeviceContext3* ctx, const InkStroke& s)
{
    if (!ctx || s.points.empty()) return nullptr;
    if (auto it = m_dryInkCache.find(s.id); it != m_dryInkCache.end() && it->second) return it->second.get();
    winrt::com_ptr<ID2D1Ink> ink;
    std::vector<InkPoint> built; built.reserve(s.points.size());
    for (const auto& pt : s.points) AppendPointToInkLocked(ctx, ink, built, s, pt);
    if (!ink) return nullptr;
    ID2D1Ink* raw = ink.get();
    m_dryInkCache[s.id] = std::move(ink);
    return raw;
}

// --- Rendering (zero tile seams!) ---

void TileRenderer::DrawPageBaseLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info, float zoom, float dpiScale, bool drawShadow)
{
    const PageLayout& pg = m_pages[info.pageIndex];
    if (drawShadow)
    {
        m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f));
        ctx->FillRectangle(D2D1::RectF(info.leftDip + 2.0f, info.topDip + 3.0f, info.leftDip + info.widthDip + 2.0f, info.topDip + info.heightDip + 4.0f), m_solidBrush.get());
    }

    // ALWAYS draw opaque white paper backing under tiles so transparent canvas backdrop can never bleed through!
    m_solidBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f));
    ctx->FillRectangle(info.pageRect, m_solidBrush.get());

    // Collect resident tiles in ONE pass; draw low-res fallback only if any tile is missing.
    struct DrawTileRef { ID2D1Bitmap1* bmp; uint32_t tx, ty, wPx, hPx; };
    std::vector<DrawTileRef> resident;
    bool allResident = false;
    const float rs = m_lastRasterPixelScale;
    const uint32_t rb = m_activeScaleBucket;

    if (rs > 0.0f && rb != 0)
    {
        const uint32_t fullW = std::max(1u, static_cast<uint32_t>(std::ceil(pg.widthPt * rs)));
        const uint32_t fullH = std::max(1u, static_cast<uint32_t>(std::ceil(pg.heightPt * rs)));
        const uint32_t nx = (fullW + kTileSizePx - 1) / kTileSizePx;
        const uint32_t ny = (fullH + kTileSizePx - 1) / kTileSizePx;
        allResident = true;
        resident.reserve(size_t(nx) * ny);
        for (uint32_t ty = 0; ty < ny; ++ty)
            for (uint32_t tx = 0; tx < nx; ++tx)
            {
                const TileKey key{ info.pageIndex, rb, static_cast<uint16_t>(tx), static_cast<uint16_t>(ty) };
                if (auto it = m_tileMap.find(key); it != m_tileMap.end() && it->second->bitmap)
                {
                    m_tileLru.splice(m_tileLru.begin(), m_tileLru, it->second);
                    resident.push_back({ it->second->bitmap.get(), tx, ty, it->second->widthPx, it->second->heightPx });
                }
                else allResident = false;
            }
    }

    // Use ALIASED edge mode + snapped shared physical pixel boundaries + LINEAR interpolation
    // so adjacent 512x512 tiles abut seamlessly with ZERO faint grey grid outlines at any zoom!
    ctx->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);

    if (!allResident)
    {
        if (auto it = m_lowResMap.find(info.pageIndex); it != m_lowResMap.end() && it->second->bitmap)
        {
            m_lowResLru.splice(m_lowResLru.begin(), m_lowResLru, it->second);
            ctx->DrawBitmap(it->second->bitmap.get(), info.pageRect, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
        }
    }

    if (!resident.empty())
    {
        const float pxToDip = zoom / rs;
        const auto interp = info.exactPixelAligned ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_LINEAR;
        for (const auto& t : resident)
        {
            const float rawL = info.leftDip + static_cast<float>(t.tx * kTileSizePx) * pxToDip;
            const float rawT = info.topDip + static_cast<float>(t.ty * kTileSizePx) * pxToDip;
            const float rawR = info.leftDip + static_cast<float>(t.tx * kTileSizePx + t.wPx) * pxToDip;
            const float rawB = info.topDip + static_cast<float>(t.ty * kTileSizePx + t.hPx) * pxToDip;

            // Snap shared interior tile boundaries to exact physical pixels (adjacent right == next left).
            const float dstL = SnapToPhysicalPx(rawL, dpiScale);
            const float dstT = SnapToPhysicalPx(rawT, dpiScale);
            const float dstR = std::min(info.pageRect.right, SnapToPhysicalPx(rawR, dpiScale));
            const float dstB = std::min(info.pageRect.bottom, SnapToPhysicalPx(rawB, dpiScale));
            if (dstR <= dstL || dstB <= dstT) continue;

            // Proportionally clamp sourceRect when right/bottom edge is clipped to pageRect.
            const float fracW = (rawR > rawL) ? std::clamp((dstR - dstL) / (rawR - rawL), 0.0f, 1.0f) : 1.0f;
            const float fracH = (rawB > rawT) ? std::clamp((dstB - dstT) / (rawB - rawT), 0.0f, 1.0f) : 1.0f;
            const D2D1_RECT_F srcRect = D2D1::RectF(0.0f, 0.0f, static_cast<float>(t.wPx) * fracW, static_cast<float>(t.hPx) * fracH);
            ctx->DrawBitmap(t.bmp, D2D1::RectF(dstL, dstT, dstR, dstB), 1.0f, interp, &srcRect);
        }
    }

    ctx->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void TileRenderer::DrawStrokeListLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info, InkStrokeKind kind)
{
    if (!m_solidBrush || !m_inkStyle) return;
    for (const auto& s : info.dryStrokes)
    {
        if (s.kind != kind) continue;
        if (m_hasSelectedStroke && s.id == m_selectedStroke.id) continue;
        if (ID2D1Ink* ink = GetOrCreateDryInkLocked(ctx, s))
        { m_solidBrush->SetColor(ToD2D(s.color)); ctx->DrawInk(ink, m_solidBrush.get(), m_inkStyle.get()); }
    }
    if (m_hasSelectedStroke && m_selectedStroke.pageIndex == info.pageIndex && m_selectedStroke.kind == kind && !m_selectedStroke.points.empty())
    {
        if (!m_selectedStrokeInk)
        {
            std::vector<InkPoint> built; built.reserve(m_selectedStroke.points.size());
            for (const auto& pt : m_selectedStroke.points)
                AppendPointToInkLocked(ctx, m_selectedStrokeInk, built, m_selectedStroke, pt);
        }
        if (m_selectedStrokeInk)
        { m_solidBrush->SetColor(ToD2D(m_selectedStroke.color)); ctx->DrawInk(m_selectedStrokeInk.get(), m_solidBrush.get(), m_inkStyle.get()); }
    }
    if (m_wetActive && m_wetInk && m_wetStroke.pageIndex == info.pageIndex && m_wetStroke.kind == kind)
    { m_solidBrush->SetColor(ToD2D(m_wetStroke.color)); ctx->DrawInk(m_wetInk.get(), m_solidBrush.get(), m_inkStyle.get()); }
}

void TileRenderer::DrawSmartHighlightsLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info)
{
    auto fillQuads = [&](const std::vector<TextQuad>& qs, InkColor col) {
        m_solidBrush->SetColor(ToD2D(col));
        for (const auto& q : qs) { const PdfRect r = q.Bounds(); ctx->FillRectangle(D2D1::RectF(r.x0, r.y0, r.x1, r.y1), m_solidBrush.get()); }
    };
    for (const auto& hl : info.smartHighlights) fillQuads(hl.quads, hl.color);
    if (m_hasPreviewHighlight && m_previewHighlightPage == info.pageIndex) fillQuads(m_previewHighlightQuads, m_previewHighlightColor);
}

void TileRenderer::DrawPageOverlaysLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info, float zoom)
{
    ScopedPageSpace scope(ctx, info.pageRect, info.leftDip, info.topDip, zoom);

    // 1. Subtle AcroForm field hints
    if (auto it = m_formRectsByPage.find(info.pageIndex); it != m_formRectsByPage.end())
    {
        const float bw = 1.0f / std::max(0.5f, zoom);
        for (const auto& [wIdx, r] : it->second)
        {
            if (m_hasEditingFormWidget && m_editingFormPage == info.pageIndex && m_editingFormWidget == wIdx) continue;
            const auto rr = D2D1::RoundedRect(D2D1::RectF(r.x0, r.y0, r.x1, r.y1), 2.0f, 2.0f);
            m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.09f)); ctx->FillRoundedRectangle(rr, m_solidBrush.get());
            m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.35f)); ctx->DrawRoundedRectangle(rr, m_solidBrush.get(), bw);
        }
    }

    // 2. Search matches, text selection & Read Aloud sentence highlight
    auto drawQuads = [&](const std::vector<TextQuad>& qs, D2D1_COLOR_F col) {
        m_solidBrush->SetColor(col);
        for (const auto& q : qs) { const PdfRect r = q.Bounds(); ctx->FillRectangle(D2D1::RectF(r.x0, r.y0, r.x1, r.y1), m_solidBrush.get()); }
    };
    if (auto it = m_searchByPage.find(info.pageIndex); it != m_searchByPage.end())
        for (const auto& [qs, active] : it->second)
            drawQuads(qs, active ? D2D1::ColorF(0.96f, 0.48f, 0.08f, 0.58f) : D2D1::ColorF(0.98f, 0.82f, 0.16f, 0.45f));
    if (m_selection.valid && m_selection.pageIndex == info.pageIndex) drawQuads(m_selection.quads, D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.28f));
    if (m_hasReadAloudHighlight && m_readAloudPage == info.pageIndex) drawQuads(m_readAloudQuads, D2D1::ColorF(0.16f, 0.56f, 0.60f, 0.30f));

    // 3. Pen ink
    DrawStrokeListLocked(ctx, info, InkStrokeKind::Pen);

    const float invZ = 1.0f / std::max(0.25f, zoom);
    const float hr = 4.5f * invZ;
    auto drawHandle = [&](float hx, float hy) {
        const auto e = D2D1::Ellipse(D2D1::Point2F(hx, hy), hr, hr);
        m_solidBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f)); ctx->FillEllipse(e, m_solidBrush.get());
        m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.95f)); ctx->DrawEllipse(e, m_solidBrush.get(), 1.4f * invZ);
    };

    // Selected ink stroke selection frame & 4 corner resize handles
    if (m_hasSelectedStroke && m_selectedStroke.pageIndex == info.pageIndex && !m_selectedStroke.points.empty())
    {
        const InkBounds& sb = m_selectedStroke.bounds;
        const float pad = std::max(3.0f, m_selectedStroke.baseWidthPt * 0.6f) + 2.0f * invZ;
        const float x0 = sb.minX - pad, y0 = sb.minY - pad, x1 = sb.maxX + pad, y1 = sb.maxY + pad;
        m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.78f));
        ctx->DrawRectangle(D2D1::RectF(x0, y0, x1, y1), m_solidBrush.get(), 1.1f * invZ);
        drawHandle(x0, y0); drawHandle(x1, y0); drawHandle(x1, y1); drawHandle(x0, y1);
    }

    // 4. Vector shapes (+ live preview / auto-shape / selected shape fill + resize handles)
    auto drawShape = [&](const ShapeAnnot& sh) {
        const float sw = std::max(0.5f, sh.strokeWidthPt);
        const PdfRect b = sh.Bounds();
        const D2D1_RECT_F dr = D2D1::RectF(b.x0, b.y0, b.x1, b.y1);
        const bool doFill = sh.hasFill && sh.fillColor.a > 0.01f;
        const bool doStroke = sh.hasStroke || !doFill;
        if (sh.kind == ShapeKind::Rectangle)
        {
            if (doFill) { m_solidBrush->SetColor(ToD2D(sh.fillColor)); ctx->FillRectangle(dr, m_solidBrush.get()); }
            if (doStroke) { m_solidBrush->SetColor(ToD2D(sh.strokeColor)); ctx->DrawRectangle(dr, m_solidBrush.get(), sw); }
        }
        else if (sh.kind == ShapeKind::RoundedRect)
        {
            const float rr = std::min({ 10.0f, b.Width() * 0.25f, b.Height() * 0.25f });
            const auto rrect = D2D1::RoundedRect(dr, rr, rr);
            if (doFill) { m_solidBrush->SetColor(ToD2D(sh.fillColor)); ctx->FillRoundedRectangle(rrect, m_solidBrush.get()); }
            if (doStroke) { m_solidBrush->SetColor(ToD2D(sh.strokeColor)); ctx->DrawRoundedRectangle(rrect, m_solidBrush.get(), sw); }
        }
        else if (sh.kind == ShapeKind::Ellipse)
        {
            const auto ell = D2D1::Ellipse(D2D1::Point2F((b.x0 + b.x1) * 0.5f, (b.y0 + b.y1) * 0.5f), b.Width() * 0.5f, b.Height() * 0.5f);
            if (doFill) { m_solidBrush->SetColor(ToD2D(sh.fillColor)); ctx->FillEllipse(ell, m_solidBrush.get()); }
            if (doStroke) { m_solidBrush->SetColor(ToD2D(sh.strokeColor)); ctx->DrawEllipse(ell, m_solidBrush.get(), sw); }
        }
        else if (sh.kind == ShapeKind::Triangle)
        {
            winrt::com_ptr<ID2D1Factory> fac;
            ctx->GetFactory(fac.put());
            winrt::com_ptr<ID2D1PathGeometry> geo;
            if (fac && SUCCEEDED(fac->CreatePathGeometry(geo.put())))
            {
                float vx[3], vy[3];
                sh.TriangleVertices(vx[0], vy[0], vx[1], vy[1], vx[2], vy[2]);
                winrt::com_ptr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(geo->Open(sink.put())))
                {
                    sink->BeginFigure(D2D1::Point2F(vx[0], vy[0]), doFill ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
                    sink->AddLine(D2D1::Point2F(vx[1], vy[1]));
                    sink->AddLine(D2D1::Point2F(vx[2], vy[2]));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                }
                if (doFill) { m_solidBrush->SetColor(ToD2D(sh.fillColor)); ctx->FillGeometry(geo.get(), m_solidBrush.get()); }
                if (doStroke) { m_solidBrush->SetColor(ToD2D(sh.strokeColor)); ctx->DrawGeometry(geo.get(), m_solidBrush.get(), sw); }
            }
        }
        else
        {
            m_solidBrush->SetColor(ToD2D(sh.strokeColor));
            const auto p0 = D2D1::Point2F(sh.x0, sh.y0), p1 = D2D1::Point2F(sh.x1, sh.y1);
            ctx->DrawLine(p0, p1, m_solidBrush.get(), sw);
            if (sh.kind == ShapeKind::Arrow)
            {
                const float dx = sh.x1 - sh.x0, dy = sh.y1 - sh.y0, len = std::hypot(dx, dy);
                if (len > 1.0f)
                {
                    const float ux = dx / len, uy = dy / len, hl = std::max(8.0f, sw * 4.0f), hw = hl * 0.45f;
                    const float bx = sh.x1 - ux * hl, by = sh.y1 - uy * hl;
                    ctx->DrawLine(D2D1::Point2F(bx - uy * hw, by + ux * hw), p1, m_solidBrush.get(), sw);
                    ctx->DrawLine(D2D1::Point2F(bx + uy * hw, by - ux * hw), p1, m_solidBrush.get(), sw);
                }
            }
        }
    };
    for (const auto& sh : info.shapes)
    {
        if (m_hasSelectedShape && sh.id == m_selectedShape.id) continue;
        drawShape(sh);
    }
    if (m_hasSelectedShape && m_selectedShape.pageIndex == info.pageIndex)
    {
        drawShape(m_selectedShape);
        if (m_selectedShape.kind == ShapeKind::Line || m_selectedShape.kind == ShapeKind::Arrow)
        {
            drawHandle(m_selectedShape.x0, m_selectedShape.y0);
            drawHandle(m_selectedShape.x1, m_selectedShape.y1);
        }
        else if (m_selectedShape.kind == ShapeKind::Triangle && m_selectedShape.hasCustomTriangle)
        {
            const PdfRect sb = m_selectedShape.Bounds();
            m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.45f));
            ctx->DrawRectangle(D2D1::RectF(sb.x0 - 2.0f * invZ, sb.y0 - 2.0f * invZ, sb.x1 + 2.0f * invZ, sb.y1 + 2.0f * invZ), m_solidBrush.get(), 1.0f * invZ);
            float vx[3], vy[3];
            m_selectedShape.TriangleVertices(vx[0], vy[0], vx[1], vy[1], vx[2], vy[2]);
            drawHandle(vx[0], vy[0]); drawHandle(vx[1], vy[1]); drawHandle(vx[2], vy[2]);
        }
        else
        {
            const PdfRect sb = m_selectedShape.Bounds();
            const float mx = (sb.x0 + sb.x1) * 0.5f, my = (sb.y0 + sb.y1) * 0.5f;
            m_solidBrush->SetColor(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.75f));
            ctx->DrawRectangle(D2D1::RectF(sb.x0 - 2.0f * invZ, sb.y0 - 2.0f * invZ, sb.x1 + 2.0f * invZ, sb.y1 + 2.0f * invZ), m_solidBrush.get(), 1.1f * invZ);
            drawHandle(sb.x0, sb.y0); drawHandle(mx, sb.y0); drawHandle(sb.x1, sb.y0);
            drawHandle(sb.x1, my);    drawHandle(sb.x1, sb.y1); drawHandle(mx, sb.y1);
            drawHandle(sb.x0, sb.y1); drawHandle(sb.x0, my);
        }
    }
    if (m_hasPreviewShape && m_previewShape.pageIndex == info.pageIndex) drawShape(m_previewShape);

    // 5. FreeText & Sticky Notes
    for (const auto& ft : info.freeTexts)
    {
        if (ft.id == m_editingFreeTextId) continue;
        const auto rr = D2D1::RectF(ft.rect.x0, ft.rect.y0, ft.rect.x1, ft.rect.y1);
        if (ft.hasBackground)
        {
            m_solidBrush->SetColor(ToD2D(ft.bgColor)); ctx->FillRoundedRectangle(D2D1::RoundedRect(rr, 3, 3), m_solidBrush.get());
            m_solidBrush->SetColor(D2D1::ColorF(0.62f, 0.62f, 0.66f, 0.7f)); ctx->DrawRoundedRectangle(D2D1::RoundedRect(rr, 3, 3), m_solidBrush.get(), 0.75f);
        }
        if (auto* fmt = GetOrCreateTextFormatLocked(ft.fontSizePt, ft.bold, ft.italic); fmt && !ft.text.empty())
        {
            const std::wstring wt = Utf8ToWide(ft.text);
            m_solidBrush->SetColor(ToD2D(ft.textColor));
            ctx->DrawText(wt.c_str(), static_cast<UINT32>(wt.size()), fmt,
                D2D1::RectF(ft.rect.x0 + 3, ft.rect.y0 + 2, std::max(ft.rect.x0 + 8, ft.rect.x1 - 3), std::max(ft.rect.y0 + 8, ft.rect.y1 - 2)),
                m_solidBrush.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
    }
    for (const auto& n : info.stickyNotes)
    {
        const PdfRect pr = n.PinRect();
        const auto pin = D2D1::RoundedRect(D2D1::RectF(pr.x0, pr.y0, pr.x1, pr.y1), 4, 4);
        m_solidBrush->SetColor(D2D1::ColorF(0, 0, 0, 0.22f)); ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(pr.x0 + 1, pr.y0 + 1.5f, pr.x1 + 1, pr.y1 + 1.5f), 4, 4), m_solidBrush.get());
        m_solidBrush->SetColor(ToD2D(n.color)); ctx->FillRoundedRectangle(pin, m_solidBrush.get());
        m_solidBrush->SetColor(D2D1::ColorF(0.45f, 0.30f, 0.04f, 0.8f)); ctx->DrawRoundedRectangle(pin, m_solidBrush.get(), 1.0f);
        for (int i = 0; i < 3; ++i)
        {
            const float y = pr.y0 + 6.0f + i * 4.0f;
            ctx->DrawLine(D2D1::Point2F(pr.x0 + 4.5f, y), D2D1::Point2F(pr.x1 - (i == 2 ? 7.0f : 4.5f), y), m_solidBrush.get(), 1.2f);
        }
    }
}

void TileRenderer::Render(GraphicsDevice& gfx, const ViewportState& vp)
{
    GraphicsDevice::ScopedRenderLock rl(gfx);
    bool needReschedule = false;
    const float zoom = std::max(0.05f, vp.zoom), dpiScale = std::max(1.0f, vp.dpiScale);

    {
        std::lock_guard lk(m_stateMutex);
        if (!gfx.IsReady()) return;
        const bool reset = (m_deviceGeneration != gfx.DeviceGeneration());
        SyncDeviceGenerationLocked(gfx);
        if (reset && !m_pages.empty()) needReschedule = true;
        EnsureBrushesLocked(gfx);
        PruneDryInkCacheLocked();

        std::vector<VisiblePageInfo> visible;
        bool anyHl = false;
        if (!m_pages.empty())
        {
            uint32_t first = 0, last = 0;
            FindVisiblePagesLocked(vp.scrollY / zoom, (vp.scrollY + vp.viewportHeightDip) / zoom, first, last);
            const bool exact = !vp.isInteracting && m_lastRasterPixelScale > 0.0f && std::abs(zoom * dpiScale - m_lastRasterPixelScale) < 0.01f;
            for (uint32_t p = first; p <= last && p < m_pages.size(); ++p)
            {
                float ox = 0, oy = 0;
                PageLocalOriginPtLocked(p, ox, oy);
                VisiblePageInfo info{};
                info.pageIndex = p; info.exactPixelAligned = exact;
                info.leftDip = exact ? SnapToPhysicalPx(ox * zoom - vp.scrollX, dpiScale) : (ox * zoom - vp.scrollX);
                info.topDip  = exact ? SnapToPhysicalPx(oy * zoom - vp.scrollY, dpiScale) : (oy * zoom - vp.scrollY);
                info.widthDip = m_pages[p].widthPt * zoom; info.heightDip = m_pages[p].heightPt * zoom;
                info.pageRect = D2D1::RectF(info.leftDip, info.topDip, info.leftDip + info.widthDip, info.topDip + info.heightDip);
                if (m_annotationStore && m_annotationStore->HasAnyAnnotations())
                {
                    info.dryStrokes = m_annotationStore->GetPageStrokes(p);
                    info.smartHighlights = m_annotationStore->GetPageHighlights(p);
                    info.freeTexts = m_annotationStore->GetPageFreeTexts(p);
                    info.stickyNotes = m_annotationStore->GetPageStickyNotes(p);
                    info.shapes = m_annotationStore->GetPageShapes(p);
                    if (!info.smartHighlights.empty()) anyHl = true;
                    for (const auto& s : info.dryStrokes) if (s.kind == InkStrokeKind::Highlighter) { anyHl = true; break; }
                }
                if ((m_hasPreviewHighlight && m_previewHighlightPage == p && !m_previewHighlightQuads.empty()) ||
                    (m_hasSelectedStroke && m_selectedStroke.pageIndex == p && m_selectedStroke.kind == InkStrokeKind::Highlighter) ||
                    (m_wetActive && m_wetStroke.pageIndex == p && m_wetStroke.kind == InkStrokeKind::Highlighter))
                    anyHl = true;
                visible.push_back(std::move(info));
            }
        }

        ID2D1DeviceContext3* ctx = gfx.D2DContext();
        const bool drawShadow = !m_layout.fullScreen;
        const bool useDark = m_darkPaperEnabled && !visible.empty() && EnsureDarkPaperEffectLocked(gfx);
        const bool useMul = anyHl && EnsureHighlighterScratchLocked(gfx);
        if (!useDark && !useMul && m_hlPageScratch) ReleaseScratchLocked();
        else if (useDark && !useMul && m_hlInkScratch) { m_hlInkScratch = nullptr; m_multiplyBlendEffect = nullptr; }

        if (useDark || useMul)
        {
            ctx->SetTarget(m_hlPageScratch.get());
            ctx->BeginDraw(); ctx->SetTransform(D2D1::Matrix3x2F::Identity()); ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
            for (const auto& info : visible) DrawPageBaseLocked(ctx, info, zoom, dpiScale, drawShadow && !useDark);
            ctx->EndDraw();

            if (useMul)
            {
                ctx->SetTarget(m_hlInkScratch.get());
                ctx->BeginDraw(); ctx->SetTransform(D2D1::Matrix3x2F::Identity()); ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
                for (const auto& info : visible)
                {
                    ScopedPageSpace sc(ctx, info.pageRect, info.leftDip, info.topDip, zoom);
                    DrawSmartHighlightsLocked(ctx, info);
                    DrawStrokeListLocked(ctx, info, InkStrokeKind::Highlighter);
                }
                ctx->EndDraw();
            }
            ctx->SetTarget(gfx.TargetBitmap());
        }

        if (!gfx.BeginDraw()) return;
        ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
        ctx->SetTransform(D2D1::Matrix3x2F::Identity());

        if (useDark && drawShadow)
        {
            m_solidBrush->SetColor(D2D1::ColorF(0, 0, 0, 0.22f));
            for (const auto& info : visible)
                ctx->FillRectangle(D2D1::RectF(info.leftDip + 2, info.topDip + 3, info.leftDip + info.widthDip + 2, info.topDip + info.heightDip + 4), m_solidBrush.get());
        }
        if (useDark && useMul) { m_darkPaperEffect->SetInput(0, m_hlPageScratch.get()); m_multiplyBlendEffect->SetInputEffect(0, m_darkPaperEffect.get()); m_multiplyBlendEffect->SetInput(1, m_hlInkScratch.get()); ctx->DrawImage(m_multiplyBlendEffect.get()); }
        else if (useDark)      { m_darkPaperEffect->SetInput(0, m_hlPageScratch.get()); ctx->DrawImage(m_darkPaperEffect.get()); }
        else if (useMul)       { m_multiplyBlendEffect->SetInput(0, m_hlPageScratch.get()); m_multiplyBlendEffect->SetInput(1, m_hlInkScratch.get()); ctx->DrawImage(m_multiplyBlendEffect.get()); }
        else                   { for (const auto& info : visible) DrawPageBaseLocked(ctx, info, zoom, dpiScale, drawShadow); }

        for (const auto& info : visible)
        {
            DrawPageOverlaysLocked(ctx, info, zoom);
            if (!m_layout.fullScreen)
            {
                m_solidBrush->SetColor(D2D1::ColorF(0, 0, 0, 0.10f));
                ctx->DrawRectangle(info.pageRect, m_solidBrush.get(), 1.0f / dpiScale);
            }
        }

        if (m_eraserCursorActive && m_solidBrush)
        {
            m_solidBrush->SetColor(D2D1::ColorF(0.15f, 0.15f, 0.20f, 0.65f));
            ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(m_eraserCursorXDip, m_eraserCursorYDip), m_eraserCursorRadiusDip, m_eraserCursorRadiusDip), m_solidBrush.get(), 1.5f);
        }

        if (!gfx.EndDrawAndPresent() && !m_pages.empty()) needReschedule = true;
    }

    if (needReschedule) ScheduleVisibleTiles(vp, true);
}

} // namespace brink
