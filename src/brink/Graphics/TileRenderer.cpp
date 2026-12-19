#include "pch.h"
#include "TileRenderer.h"

namespace brink
{

namespace
{

uint32_t MakeScaleBucket(float pixelScale) noexcept
{
    return std::max(1u, static_cast<uint32_t>(std::lround(pixelScale * 100.0f)));
}

D2D1_INK_POINT ToD2DInkPoint(const InkStroke& styleRef, const InkPoint& pt) noexcept
{
    return D2D1::InkPoint(
        D2D1::Point2F(pt.xPt, pt.yPt),
        std::max(0.1f, styleRef.EffectiveRadiusPt(pt.pressure)));
}

D2D1_INK_POINT LerpInkPoint(const D2D1_INK_POINT& a, const D2D1_INK_POINT& b, float t) noexcept
{
    return D2D1::InkPoint(
        D2D1::Point2F(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t),
        std::max(0.1f, a.radius + (b.radius - a.radius) * t));
}

D2D1_INK_BEZIER_SEGMENT MakeLinearSegment(const D2D1_INK_POINT& a, const D2D1_INK_POINT& b) noexcept
{
    D2D1_INK_BEZIER_SEGMENT seg{};
    seg.point1 = LerpInkPoint(a, b, 1.0f / 3.0f);
    seg.point2 = LerpInkPoint(a, b, 2.0f / 3.0f);
    seg.point3 = b;
    return seg;
}

D2D1_INK_BEZIER_SEGMENT MakeQuadraticSegment(
    const D2D1_INK_POINT& start,
    const D2D1_INK_POINT& ctrl,
    const D2D1_INK_POINT& end) noexcept
{
    D2D1_INK_BEZIER_SEGMENT seg{};
    seg.point1 = LerpInkPoint(start, ctrl, 2.0f / 3.0f);
    seg.point2 = LerpInkPoint(end, ctrl, 2.0f / 3.0f);
    seg.point3 = end;
    return seg;
}

std::wstring Utf8ToWideLocal(const std::string& utf8)
{
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
    return w;
}

D2D1_RECT_F QuadToD2DRect(const TextQuad& q) noexcept
{
    const PdfRect r = q.Bounds();
    return D2D1::RectF(r.x0, r.y0, r.x1, r.y1);
}

} // namespace

TileRenderer::TileRenderer(DocumentWorker* worker)
    : m_worker(worker)
{
}

void TileRenderer::SetAnnotationStore(AnnotationStore* store) noexcept
{
    std::lock_guard lock(m_stateMutex);
    m_annotationStore = store;
    m_dryInkCache.clear();
    m_lastStoreRevision = 0;
}

void TileRenderer::ResetCachesLocked(bool keepDocument)
{
    m_lastRasterPixelScale = 0.0f;
    m_activeScaleBucket = 0;

    m_lowResLru.clear();
    m_lowResMap.clear();
    m_lowResPending.clear();
    m_lowResGpuBytes = 0;
    m_tileLru.clear();
    m_tileMap.clear();
    m_tilePending.clear();
    m_tileGpuBytes = 0;
    m_dryInkCache.clear();
    m_lastStoreRevision = 0;

    m_wetActive = false;
    m_wetStroke = InkStroke{};
    m_wetInk = nullptr;

    if (!keepDocument)
    {
        m_docId = 0;
        m_pageSizes.clear();
        m_pages.clear();
        m_contentWidthPt = 0.0f;
        m_contentHeightPt = 0.0f;
        m_selection = TextSelectionSpan{};
        m_searchByPage.clear();
        m_editingFreeTextId = 0;
        m_hasPreviewHighlight = false;
        m_previewHighlightQuads.clear();
        m_formRectsByPage.clear();
        m_hasEditingFormWidget = false;
        ReleaseHighlighterScratch();
    }
}

void TileRenderer::RecomputeLayoutLocked()
{
    const DocumentLayoutResult res = PageLayoutCalculator::Compute(
        m_pageSizes, m_layoutMode, m_twoPageCoverOffset);
    m_pages = res.pages;
    m_contentWidthPt = res.contentWidthPt;
    m_contentHeightPt = res.contentHeightPt;
}

void TileRenderer::SetActiveSession(
    DocumentWorker* worker,
    AnnotationStore* store,
    uint64_t docId,
    const DocumentMetadata& metadata,
    ReadingLayoutMode layoutMode,
    bool twoPageCoverOffset)
{
    std::lock_guard lock(m_stateMutex);
    ResetCachesLocked(false);
    m_worker = worker;
    m_annotationStore = store;
    m_docId = docId;
    m_pageSizes = metadata.pageSizes;
    m_layoutMode = layoutMode;
    m_twoPageCoverOffset = twoPageCoverOffset;
    RecomputeLayoutLocked();
}

void TileRenderer::SetDocument(uint64_t docId, const DocumentMetadata& metadata)
{
    std::lock_guard lock(m_stateMutex);
    ResetCachesLocked(false);
    m_docId = docId;
    m_pageSizes = metadata.pageSizes;
    RecomputeLayoutLocked();
}

void TileRenderer::ClearDocument()
{
    std::lock_guard lock(m_stateMutex);
    ResetCachesLocked(false);
}

void TileRenderer::SetLayoutMode(ReadingLayoutMode mode, bool twoPageCoverOffset)
{
    std::lock_guard lock(m_stateMutex);
    if (m_layoutMode == mode && m_twoPageCoverOffset == twoPageCoverOffset)
    {
        return;
    }
    m_layoutMode = mode;
    m_twoPageCoverOffset = twoPageCoverOffset;
    RecomputeLayoutLocked();
}

ReadingLayoutMode TileRenderer::LayoutMode() const noexcept
{
    std::lock_guard lock(m_stateMutex);
    return m_layoutMode;
}

bool TileRenderer::TwoPageCoverOffset() const noexcept
{
    std::lock_guard lock(m_stateMutex);
    return m_twoPageCoverOffset;
}

bool TileRenderer::HasDocument() const noexcept
{
    std::lock_guard lock(m_stateMutex);
    return !m_pages.empty();
}

uint32_t TileRenderer::PageCount() const noexcept
{
    std::lock_guard lock(m_stateMutex);
    return static_cast<uint32_t>(m_pages.size());
}

void TileRenderer::ReleaseGpuResources()
{
    std::lock_guard lock(m_stateMutex);
    m_lowResLru.clear();
    m_lowResMap.clear();
    m_lowResPending.clear();
    m_lowResGpuBytes = 0;
    m_tileLru.clear();
    m_tileMap.clear();
    m_tilePending.clear();
    m_tileGpuBytes = 0;
    m_dryInkCache.clear();
    m_wetInk = nullptr;

    m_brushOwner = nullptr;
    m_paperBrush = nullptr;
    m_shadowBrush = nullptr;
    m_borderBrush = nullptr;
    m_inkBrush = nullptr;
    m_eraserBrush = nullptr;
    m_selectionBrush = nullptr;
    m_searchBrush = nullptr;
    m_searchActiveBrush = nullptr;
    m_formFillBrush = nullptr;
    m_formBorderBrush = nullptr;
    m_readAloudBrush = nullptr;
    m_inkStyle = nullptr;

    ReleaseHighlighterScratch();
}

void TileRenderer::ReleaseHighlighterScratch()
{
    m_hlPageScratch = nullptr;
    m_hlInkScratch = nullptr;
    m_multiplyBlendEffect = nullptr;
    m_darkPaperEffect = nullptr;
    m_hlScratchWidthPx = 0;
    m_hlScratchHeightPx = 0;
    m_hlScratchDpiScale = 0.0f;
}

float TileRenderer::FitWidthZoom(float viewportWidthDip) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_contentWidthPt <= 1.0f || viewportWidthDip <= 1.0f)
    {
        return 1.333333f;
    }
    return std::clamp((viewportWidthDip * 0.94f) / m_contentWidthPt, 0.35f, 2.5f);
}

float TileRenderer::FitPageZoom(float viewportWidthDip, float viewportHeightDip, uint32_t pageIndex) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty() || viewportWidthDip <= 1.0f || viewportHeightDip <= 1.0f)
    {
        return 1.333333f;
    }
    const uint32_t idx = std::min(pageIndex, static_cast<uint32_t>(m_pages.size() - 1));
    const PageLayout& p = m_pages[idx];
    const float zw = (viewportWidthDip * 0.92f) / std::max(1.0f, p.widthPt + 2.0f * PageLayoutCalculator::kHorizontalMarginPt);
    const float zh = (viewportHeightDip * 0.92f) / std::max(1.0f, p.heightPt + 2.0f * PageLayoutCalculator::kVerticalMarginPt);
    return std::clamp(std::min(zw, zh), 0.25f, 4.0f);
}

void TileRenderer::FindVisiblePagesLocked(
    float visTopPt,
    float visBottomPt,
    uint32_t& outFirst,
    uint32_t& outLast) const noexcept
{
    outFirst = 0;
    outLast = 0;
    if (m_pages.empty())
    {
        return;
    }

    // Because TwoPageSpread places two pages per row with identical/overlapping yPt,
    // scan rows conservatively using a monotonic lower_bound on row bottom, then step back if needed.
    bool foundAny = false;
    uint32_t first = static_cast<uint32_t>(m_pages.size() - 1);
    uint32_t last = 0;

    auto it = std::lower_bound(
        m_pages.begin(), m_pages.end(), visTopPt,
        [](const PageLayout& p, float y) { return (p.yPt + p.heightPt) < y; });

    size_t startIdx = (it == m_pages.end()) ? (m_pages.size() - 1) : static_cast<size_t>(it - m_pages.begin());
    // Step back to cover sibling page in TwoPageSpread if heights differ.
    while (startIdx > 0 && m_pages[startIdx - 1].spreadRow == m_pages[startIdx].spreadRow)
    {
        --startIdx;
    }

    for (size_t i = startIdx; i < m_pages.size(); ++i)
    {
        const PageLayout& p = m_pages[i];
        if (p.yPt > visBottomPt && (!foundAny || p.spreadRow != m_pages[last].spreadRow))
        {
            break;
        }
        if ((p.yPt + p.heightPt) >= visTopPt && p.yPt <= visBottomPt)
        {
            if (!foundAny)
            {
                first = p.pageIndex;
                last = p.pageIndex;
                foundAny = true;
            }
            else
            {
                first = std::min(first, p.pageIndex);
                last = std::max(last, p.pageIndex);
            }
        }
    }

    if (!foundAny)
    {
        outFirst = m_pages[startIdx].pageIndex;
        outLast = outFirst;
    }
    else
    {
        outFirst = first;
        outLast = last;
    }
}

uint32_t TileRenderer::CurrentPageIndex(const ViewportState& vp) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty())
    {
        return 0;
    }
    const float centerDocY = (vp.scrollY + vp.viewportHeightDip * 0.5f) / std::max(0.01f, vp.zoom);
    uint32_t first = 0, last = 0;
    FindVisiblePagesLocked(centerDocY - 1.0f, centerDocY + 1.0f, first, last);
    return first;
}

float TileRenderer::PageTopYDip(uint32_t pageIndex, float zoom) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (pageIndex >= m_pages.size())
    {
        return 0.0f;
    }
    return std::max(0.0f, (m_pages[pageIndex].yPt - PageLayoutCalculator::kPageGapPt * 0.5f) * zoom);
}

bool TileRenderer::PageRectDip(
    uint32_t pageIndex,
    const ViewportState& vp,
    float& outLeftDip,
    float& outTopDip,
    float& outWidthDip,
    float& outHeightDip) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (pageIndex >= m_pages.size())
    {
        return false;
    }
    const PageLayout& p = m_pages[pageIndex];
    const float zoom = std::max(0.05f, vp.zoom);
    outLeftDip = p.xPt * zoom - vp.scrollX;
    outTopDip = p.yPt * zoom - vp.scrollY;
    outWidthDip = p.widthPt * zoom;
    outHeightDip = p.heightPt * zoom;
    return true;
}

bool TileRenderer::HitTestPage(
    float canvasXDip,
    float canvasYDip,
    const ViewportState& vp,
    uint32_t& outPageIndex,
    float& outPageXPt,
    float& outPageYPt) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty() || vp.zoom <= 0.01f)
    {
        return false;
    }

    const float docXPt = (canvasXDip + vp.scrollX) / vp.zoom;
    const float docYPt = (canvasYDip + vp.scrollY) / vp.zoom;

    uint32_t first = 0, last = 0;
    FindVisiblePagesLocked(docYPt - 1.0f, docYPt + 1.0f, first, last);
    for (uint32_t i = first; i <= last && i < m_pages.size(); ++i)
    {
        const PageLayout& p = m_pages[i];
        if (docXPt >= p.xPt && docXPt <= (p.xPt + p.widthPt) &&
            docYPt >= p.yPt && docYPt <= (p.yPt + p.heightPt))
        {
            outPageIndex = p.pageIndex;
            outPageXPt = docXPt - p.xPt;
            outPageYPt = docYPt - p.yPt;
            return true;
        }
    }

    return false;
}

bool TileRenderer::CanvasDipToPagePt(
    uint32_t pageIndex,
    float canvasXDip,
    float canvasYDip,
    const ViewportState& vp,
    float& outPageXPt,
    float& outPageYPt) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (pageIndex >= m_pages.size() || vp.zoom <= 0.01f)
    {
        return false;
    }

    const PageLayout& p = m_pages[pageIndex];
    const float docXPt = (canvasXDip + vp.scrollX) / vp.zoom;
    const float docYPt = (canvasYDip + vp.scrollY) / vp.zoom;
    outPageXPt = std::clamp(docXPt - p.xPt, 0.0f, p.widthPt);
    outPageYPt = std::clamp(docYPt - p.yPt, 0.0f, p.heightPt);
    return true;
}

void TileRenderer::SetTextSelection(const TextSelectionSpan& selection)
{
    std::lock_guard lock(m_stateMutex);
    m_selection = selection;
}

void TileRenderer::ClearTextSelection()
{
    std::lock_guard lock(m_stateMutex);
    m_selection = TextSelectionSpan{};
}

void TileRenderer::SetSearchHighlights(const std::vector<SearchMatch>& matches, int32_t activeIndex)
{
    std::lock_guard lock(m_stateMutex);
    m_searchByPage.clear();
    for (size_t i = 0; i < matches.size(); ++i)
    {
        if (!matches[i].quads.empty())
        {
            m_searchByPage[matches[i].pageIndex].emplace_back(
                matches[i].quads, static_cast<int32_t>(i) == activeIndex);
        }
    }
}

void TileRenderer::ClearSearchHighlights()
{
    std::lock_guard lock(m_stateMutex);
    m_searchByPage.clear();
}

void TileRenderer::SetEditingFreeTextId(uint64_t id) noexcept
{
    std::lock_guard lock(m_stateMutex);
    m_editingFreeTextId = id;
}

void TileRenderer::SetPreviewHighlightQuads(uint32_t pageIndex, const std::vector<TextQuad>& quads, InkColor color)
{
    std::lock_guard lock(m_stateMutex);
    m_hasPreviewHighlight = !quads.empty();
    m_previewHighlightPage = pageIndex;
    m_previewHighlightQuads = quads;
    m_previewHighlightColor = color;
}

void TileRenderer::ClearPreviewHighlightQuads()
{
    std::lock_guard lock(m_stateMutex);
    m_hasPreviewHighlight = false;
    m_previewHighlightQuads.clear();
}

void TileRenderer::AppendPointToInk(
    ID2D1DeviceContext3* ctx,
    winrt::com_ptr<ID2D1Ink>& ink,
    std::vector<InkPoint>& points,
    const InkStroke& styleRef,
    const InkPoint& pt)
{
    if (!ctx) return;

    if (!points.empty())
    {
        const auto& prev = points.back();
        const float dx = pt.xPt - prev.xPt;
        const float dy = pt.yPt - prev.yPt;
        if ((dx * dx + dy * dy) < 0.02f && std::abs(pt.pressure - prev.pressure) < 0.05f)
        {
            return;
        }
    }

    points.push_back(pt);
    const size_t n = points.size();

    if (n == 1)
    {
        const D2D1_INK_POINT p0 = ToD2DInkPoint(styleRef, points[0]);
        ink = nullptr;
        if (SUCCEEDED(ctx->CreateInk(p0, ink.put())) && ink)
        {
            D2D1_INK_POINT dotEnd = p0;
            dotEnd.x += 0.01f;
            const D2D1_INK_BEZIER_SEGMENT dotSeg = MakeLinearSegment(p0, dotEnd);
            ink->AddSegments(&dotSeg, 1);
        }
        return;
    }

    if (!ink) return;

    if (n == 2)
    {
        const D2D1_INK_POINT p0 = ToD2DInkPoint(styleRef, points[0]);
        const D2D1_INK_POINT p1 = ToD2DInkPoint(styleRef, points[1]);
        const D2D1_INK_BEZIER_SEGMENT seg = MakeLinearSegment(p0, p1);
        ink->SetSegmentAtEnd(&seg);
        return;
    }

    const D2D1_INK_POINT pPrev2 = ToD2DInkPoint(styleRef, points[n - 3]);
    const D2D1_INK_POINT pPrev1 = ToD2DInkPoint(styleRef, points[n - 2]);
    const D2D1_INK_POINT pCur = ToD2DInkPoint(styleRef, points[n - 1]);

    const D2D1_INK_POINT start = (n == 3) ? pPrev2 : LerpInkPoint(pPrev2, pPrev1, 0.5f);
    const D2D1_INK_POINT midEnd = LerpInkPoint(pPrev1, pCur, 0.5f);

    const D2D1_INK_BEZIER_SEGMENT smoothSeg = MakeQuadraticSegment(start, pPrev1, midEnd);
    ink->SetSegmentAtEnd(&smoothSeg);

    const D2D1_INK_BEZIER_SEGMENT tipSeg = MakeLinearSegment(midEnd, pCur);
    ink->AddSegments(&tipSeg, 1);
}

void TileRenderer::BeginWetStroke(
    GraphicsDevice& gfx,
    uint32_t pageIndex,
    InkStrokeKind kind,
    InkColor color,
    float baseWidthPt,
    bool pressureSensitive,
    const InkPoint& firstPt)
{
    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    if (!gfx.IsReady() || pageIndex >= m_pages.size()) return;

    SyncDeviceGeneration(gfx);

    m_wetActive = true;
    m_wetStroke = InkStroke{};
    m_wetStroke.pageIndex = pageIndex;
    m_wetStroke.kind = kind;
    m_wetStroke.color = color;
    m_wetStroke.baseWidthPt = baseWidthPt;
    m_wetStroke.pressureSensitive = pressureSensitive;
    m_wetStroke.points.reserve(256);
    m_wetInk = nullptr;

    AppendPointToInk(gfx.D2DContext(), m_wetInk, m_wetStroke.points, m_wetStroke, firstPt);
}

void TileRenderer::AppendWetPoints(
    GraphicsDevice& gfx,
    const InkPoint* pts,
    size_t count)
{
    if (!pts || count == 0) return;

    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    if (!m_wetActive || !gfx.IsReady()) return;

    SyncDeviceGeneration(gfx);
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!m_wetInk && !m_wetStroke.points.empty())
    {
        auto existing = std::move(m_wetStroke.points);
        m_wetStroke.points.clear();
        for (const auto& p : existing)
        {
            AppendPointToInk(ctx, m_wetInk, m_wetStroke.points, m_wetStroke, p);
        }
    }

    for (size_t i = 0; i < count; ++i)
    {
        AppendPointToInk(ctx, m_wetInk, m_wetStroke.points, m_wetStroke, pts[i]);
    }
}

InkStroke TileRenderer::FinishWetStroke(GraphicsDevice& gfx)
{
    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    InkStroke finished{};
    if (m_wetActive)
    {
        finished = std::move(m_wetStroke);
        finished.RecomputeBounds();
    }
    m_wetActive = false;
    m_wetStroke = InkStroke{};
    m_wetInk = nullptr;
    return finished;
}

void TileRenderer::CancelWetStroke(GraphicsDevice& gfx)
{
    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    m_wetActive = false;
    m_wetStroke = InkStroke{};
    m_wetInk = nullptr;
}

bool TileRenderer::HasActiveWetStroke() const noexcept
{
    std::lock_guard lock(m_stateMutex);
    return m_wetActive;
}

void TileRenderer::SetEraserCursor(bool active, float xDip, float yDip, float radiusDip) noexcept
{
    std::lock_guard lock(m_stateMutex);
    m_eraserCursorActive = active;
    m_eraserCursorXDip = xDip;
    m_eraserCursorYDip = yDip;
    m_eraserCursorRadiusDip = std::max(2.0f, radiusDip);
}

winrt::com_ptr<ID2D1Bitmap1> TileRenderer::UploadBitmap(GraphicsDevice& gfx, const PixelBuffer& pixels)
{
    if (!gfx.IsReady() || pixels.Empty()) return nullptr;

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    winrt::com_ptr<ID2D1Bitmap1> bitmap;
    HRESULT hr = gfx.D2DContext()->CreateBitmap(
        D2D1::SizeU(pixels.width, pixels.height),
        pixels.bgra.data(),
        pixels.stride,
        &props,
        bitmap.put());

    return SUCCEEDED(hr) ? bitmap : nullptr;
}

void TileRenderer::SyncDeviceGeneration(GraphicsDevice& gfx)
{
    const uint64_t gen = gfx.DeviceGeneration();
    if (m_deviceGeneration != gen)
    {
        m_lowResLru.clear();
        m_lowResMap.clear();
        m_lowResPending.clear();
        m_lowResGpuBytes = 0;
        m_tileLru.clear();
        m_tileMap.clear();
        m_tilePending.clear();
        m_tileGpuBytes = 0;
        m_dryInkCache.clear();
        m_wetInk = nullptr;

        m_brushOwner = nullptr;
        m_paperBrush = nullptr;
        m_shadowBrush = nullptr;
        m_borderBrush = nullptr;
        m_inkBrush = nullptr;
        m_eraserBrush = nullptr;
        m_selectionBrush = nullptr;
        m_searchBrush = nullptr;
        m_searchActiveBrush = nullptr;
        m_formFillBrush = nullptr;
        m_formBorderBrush = nullptr;
        m_readAloudBrush = nullptr;
        m_inkStyle = nullptr;
        ReleaseHighlighterScratch();

        m_lastRasterPixelScale = 0.0f;
        m_activeScaleBucket = 0;
        m_deviceGeneration = gen;
    }
}

void TileRenderer::OnLowResReady(GraphicsDevice& gfx, LowResResult&& result)
{
    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    if (result.docId != m_docId) return;

    SyncDeviceGeneration(gfx);
    m_lowResPending.erase(result.pageIndex);

    auto bitmap = UploadBitmap(gfx, result.pixels);
    if (!bitmap) return;

    const size_t bytes = static_cast<size_t>(result.pixels.stride) * result.pixels.height;

    auto existing = m_lowResMap.find(result.pageIndex);
    if (existing != m_lowResMap.end())
    {
        m_lowResGpuBytes = (m_lowResGpuBytes >= existing->second->bytes) ? (m_lowResGpuBytes - existing->second->bytes) : 0;
        m_lowResLru.erase(existing->second);
        m_lowResMap.erase(existing);
    }

    m_lowResLru.push_front(CachedLowRes{ result.pageIndex, std::move(bitmap), bytes });
    m_lowResMap[result.pageIndex] = m_lowResLru.begin();
    m_lowResGpuBytes += bytes;

    EvictLowResCacheIfNeeded();
}

void TileRenderer::OnTileReady(GraphicsDevice& gfx, TileResult&& result)
{
    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    if (result.docId != m_docId) return;

    SyncDeviceGeneration(gfx);
    m_tilePending.erase(result.key);

    // Discard stale off-scale tiles before uploading to GPU VRAM.
    if (m_activeScaleBucket > 0 && result.key.scaleBucket != m_activeScaleBucket)
    {
        return;
    }

    auto bitmap = UploadBitmap(gfx, result.pixels);
    if (!bitmap) return;

    const size_t bytes = static_cast<size_t>(result.pixels.stride) * result.pixels.height;

    auto existing = m_tileMap.find(result.key);
    if (existing != m_tileMap.end())
    {
        m_tileGpuBytes = (m_tileGpuBytes >= existing->second->bytes) ? (m_tileGpuBytes - existing->second->bytes) : 0;
        m_tileLru.erase(existing->second);
        m_tileMap.erase(existing);
    }

    m_tileLru.push_front(CachedTile{
        result.key,
        std::move(bitmap),
        bytes,
        result.pixels.width,
        result.pixels.height
    });
    m_tileMap[result.key] = m_tileLru.begin();
    m_tileGpuBytes += bytes;

    EvictTileCacheIfNeeded();
}

void TileRenderer::EvictLowResCacheIfNeeded()
{
    while (m_lowResGpuBytes > kMaxLowResGpuBytes && m_lowResLru.size() > 8)
    {
        const auto& victim = m_lowResLru.back();
        m_lowResGpuBytes = (m_lowResGpuBytes >= victim.bytes) ? (m_lowResGpuBytes - victim.bytes) : 0;
        m_lowResMap.erase(victim.pageIndex);
        m_lowResLru.pop_back();
    }
}

void TileRenderer::EvictTileCacheIfNeeded()
{
    if (m_tileGpuBytes > kMaxTileGpuBytes && m_activeScaleBucket > 0)
    {
        for (auto it = m_tileLru.rbegin(); it != m_tileLru.rend() && m_tileGpuBytes > kMaxTileGpuBytes; )
        {
            if (it->key.scaleBucket != m_activeScaleBucket)
            {
                m_tileGpuBytes = (m_tileGpuBytes >= it->bytes) ? (m_tileGpuBytes - it->bytes) : 0;
                m_tileMap.erase(it->key);
                auto fwd = std::next(it).base();
                fwd = m_tileLru.erase(fwd);
                it = std::make_reverse_iterator(fwd);
            }
            else
            {
                ++it;
            }
        }
    }

    while (m_tileGpuBytes > kMaxTileGpuBytes && !m_tileLru.empty())
    {
        const auto& victim = m_tileLru.back();
        m_tileGpuBytes = (m_tileGpuBytes >= victim.bytes) ? (m_tileGpuBytes - victim.bytes) : 0;
        m_tileMap.erase(victim.key);
        m_tileLru.pop_back();
    }
}

size_t TileRenderer::PruneDistantPages(uint32_t firstVisible, uint32_t lastVisible)
{
    size_t freedBytes = 0;
    const uint32_t tileKeepStart = (firstVisible >= kSpatialTileKeepRadius) ? (firstVisible - kSpatialTileKeepRadius) : 0;
    const uint32_t tileKeepEnd = lastVisible + kSpatialTileKeepRadius;

    for (auto it = m_tileLru.begin(); it != m_tileLru.end(); )
    {
        const bool outOfWindow = (it->key.pageIndex < tileKeepStart || it->key.pageIndex > tileKeepEnd);
        const bool staleScale = (m_activeScaleBucket > 0 && it->key.scaleBucket != m_activeScaleBucket);
        if (outOfWindow || staleScale)
        {
            freedBytes += it->bytes;
            m_tileGpuBytes = (m_tileGpuBytes >= it->bytes) ? (m_tileGpuBytes - it->bytes) : 0;
            m_tileMap.erase(it->key);
            it = m_tileLru.erase(it);
        }
        else
        {
            ++it;
        }
    }

    const uint32_t lowKeepStart = (firstVisible >= kSpatialLowResKeepRadius) ? (firstVisible - kSpatialLowResKeepRadius) : 0;
    const uint32_t lowKeepEnd = lastVisible + kSpatialLowResKeepRadius;

    for (auto it = m_lowResLru.begin(); it != m_lowResLru.end(); )
    {
        if (it->pageIndex < lowKeepStart || it->pageIndex > lowKeepEnd)
        {
            freedBytes += it->bytes;
            m_lowResGpuBytes = (m_lowResGpuBytes >= it->bytes) ? (m_lowResGpuBytes - it->bytes) : 0;
            m_lowResMap.erase(it->pageIndex);
            it = m_lowResLru.erase(it);
        }
        else
        {
            ++it;
        }
    }

    return freedBytes;
}

size_t TileRenderer::ScheduleVisibleTiles(const ViewportState& vp, bool forceExactScale)
{
    std::lock_guard lock(m_stateMutex);
    if (!m_worker || m_pages.empty() || vp.viewportWidthDip <= 0.0f || vp.viewportHeightDip <= 0.0f)
    {
        return 0;
    }

    const float zoom = std::max(0.05f, vp.zoom);
    const float pixelScale = zoom * std::max(1.0f, vp.dpiScale);

    const float visTopPt = vp.scrollY / zoom;
    const float visBottomPt = (vp.scrollY + vp.viewportHeightDip) / zoom;

    uint32_t firstVisible = 0;
    uint32_t lastVisible = 0;
    FindVisiblePagesLocked(visTopPt, visBottomPt, firstVisible, lastVisible);

    m_worker->UpdateVisiblePageRange(firstVisible, lastVisible);

    const uint32_t keepLowStart = (firstVisible >= 3) ? (firstVisible - 3) : 0;
    const uint32_t keepLowEnd = lastVisible + 3;
    std::erase_if(m_lowResPending, [keepLowStart, keepLowEnd](uint32_t pageIdx)
    {
        return pageIdx < keepLowStart || pageIdx > keepLowEnd;
    });

    const uint32_t keepTileStart = (firstVisible >= 2) ? (firstVisible - 2) : 0;
    const uint32_t keepTileEnd = lastVisible + 2;
    std::erase_if(m_tilePending, [keepTileStart, keepTileEnd](const TileKey& k)
    {
        return k.pageIndex < keepTileStart || k.pageIndex > keepTileEnd;
    });

    const uint32_t lowResStart = (firstVisible >= 2) ? (firstVisible - 2) : 0;
    const uint32_t lowResEnd = std::min(static_cast<uint32_t>(m_pages.size() - 1), lastVisible + 2);
    for (uint32_t p = lowResStart; p <= lowResEnd; ++p)
    {
        if (m_lowResMap.find(p) == m_lowResMap.end() && m_lowResPending.find(p) == m_lowResPending.end())
        {
            const bool isVis = (p >= firstVisible && p <= lastVisible);
            m_lowResPending.insert(p);
            m_worker->RequestLowResPage(
                m_docId,
                p,
                kLowResMaxDimPx,
                isVis ? RenderPriority::VisibleLowRes : RenderPriority::Prefetch);
        }
    }

    const uint32_t scaleBucket = MakeScaleBucket(pixelScale);
    const bool scaleChanging = (m_activeScaleBucket != 0 && scaleBucket != m_activeScaleBucket);
    const bool scaleDiverged = (m_lastRasterPixelScale <= 0.0f) ||
        (std::abs(pixelScale - m_lastRasterPixelScale) / m_lastRasterPixelScale > 0.20f);

    if (!forceExactScale)
    {
        if (vp.isFastScrolling) return 0;
        if (vp.isInteracting && scaleChanging && !scaleDiverged) return 0;
    }

    size_t freedBytes = 0;
    if (scaleBucket != m_activeScaleBucket || forceExactScale)
    {
        m_generation = m_worker->BumpGeneration();
        m_tilePending.clear();
        m_activeScaleBucket = scaleBucket;
        m_lastRasterPixelScale = pixelScale;

        if (forceExactScale)
        {
            freedBytes = PruneDistantPages(firstVisible, lastVisible);
        }
    }

    const float visLeftPt = vp.scrollX / zoom;
    const float visRightPt = (vp.scrollX + vp.viewportWidthDip) / zoom;

    auto schedulePageTiles = [&](uint32_t p, bool fullPage, RenderPriority prio)
    {
        const PageLayout& page = m_pages[p];
        const uint32_t pageWidthPx = std::max(1u, static_cast<uint32_t>(std::ceil(page.widthPt * pixelScale)));
        const uint32_t pageHeightPx = std::max(1u, static_cast<uint32_t>(std::ceil(page.heightPt * pixelScale)));

        const float localLeftPt = fullPage ? 0.0f : std::max(0.0f, visLeftPt - page.xPt);
        const float localRightPt = fullPage ? page.widthPt : std::min(page.widthPt, visRightPt - page.xPt);
        const float localTopPt = fullPage ? 0.0f : std::max(0.0f, visTopPt - page.yPt);
        const float localBottomPt = fullPage ? page.heightPt : std::min(page.heightPt, visBottomPt - page.yPt);

        if (localRightPt <= localLeftPt || localBottomPt <= localTopPt) return;

        const uint32_t minTileX = static_cast<uint32_t>(std::floor((localLeftPt * pixelScale) / kTileSizePx));
        const uint32_t maxTileX = static_cast<uint32_t>(std::floor((localRightPt * pixelScale) / kTileSizePx));
        const uint32_t minTileY = static_cast<uint32_t>(std::floor((localTopPt * pixelScale) / kTileSizePx));
        const uint32_t maxTileY = static_cast<uint32_t>(std::floor((localBottomPt * pixelScale) / kTileSizePx));

        const uint32_t numTilesX = (pageWidthPx + kTileSizePx - 1) / kTileSizePx;
        const uint32_t numTilesY = (pageHeightPx + kTileSizePx - 1) / kTileSizePx;

        for (uint32_t ty = minTileY; ty <= std::min(maxTileY, numTilesY - 1); ++ty)
        {
            for (uint32_t tx = minTileX; tx <= std::min(maxTileX, numTilesX - 1); ++tx)
            {
                TileKey key{ p, scaleBucket, static_cast<uint16_t>(tx), static_cast<uint16_t>(ty) };
                if (m_tileMap.find(key) != m_tileMap.end() || m_tilePending.find(key) != m_tilePending.end())
                {
                    continue;
                }

                const int32_t originX = static_cast<int32_t>(tx * kTileSizePx);
                const int32_t originY = static_cast<int32_t>(ty * kTileSizePx);
                const uint32_t tileW = std::min(kTileSizePx, pageWidthPx - static_cast<uint32_t>(originX));
                const uint32_t tileH = std::min(kTileSizePx, pageHeightPx - static_cast<uint32_t>(originY));

                m_tilePending.insert(key);
                m_worker->RequestTile(
                    m_docId, m_generation, key, pixelScale, originX, originY, tileW, tileH, prio);
            }
        }
    };

    for (uint32_t p = firstVisible; p <= lastVisible; ++p)
    {
        schedulePageTiles(p, false, RenderPriority::VisibleTile);
    }

    if (!vp.isFastScrolling && pixelScale <= 3.5f)
    {
        if (lastVisible + 1 < m_pages.size())
        {
            schedulePageTiles(lastVisible + 1, true, RenderPriority::Prefetch);
        }
        if (firstVisible > 0)
        {
            schedulePageTiles(firstVisible - 1, true, RenderPriority::Prefetch);
        }
    }

    return freedBytes;
}

void TileRenderer::EnsureBrushes(GraphicsDevice& gfx)
{
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (m_brushOwner == ctx && m_paperBrush && m_inkStyle) return;

    m_brushOwner = ctx;
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), m_paperBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f), m_shadowBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f), m_borderBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.1f, 0.1f, 0.1f, 1.0f), m_inkBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.25f, 0.25f, 0.28f, 0.72f), m_eraserBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.26f), m_selectionBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.98f, 0.82f, 0.18f, 0.42f), m_searchBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.48f, 0.08f, 0.58f), m_searchActiveBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.09f), m_formFillBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.47f, 0.84f, 0.35f), m_formBorderBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.16f, 0.56f, 0.60f, 0.30f), m_readAloudBrush.put());

    D2D1_INK_STYLE_PROPERTIES styleProps = D2D1::InkStyleProperties(
        D2D1_INK_NIB_SHAPE_ROUND,
        D2D1::Matrix3x2F::Identity());
    ctx->CreateInkStyle(&styleProps, m_inkStyle.put());
}

bool TileRenderer::EnsureDirectWrite()
{
    if (m_dwriteFactory) return true;
    return SUCCEEDED(DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(m_dwriteFactory.put())));
}

IDWriteTextFormat* TileRenderer::GetOrCreateTextFormat(float fontSizePt, bool bold, bool italic)
{
    if (!EnsureDirectWrite()) return nullptr;
    const float clamped = std::clamp(fontSizePt, 6.0f, 72.0f);
    const uint32_t key = (static_cast<uint32_t>(std::lround(clamped * 4.0f)) << 2) |
                         (bold ? 2u : 0u) | (italic ? 1u : 0u);
    auto it = m_textFormatCache.find(key);
    if (it != m_textFormatCache.end() && it->second)
    {
        return it->second.get();
    }

    winrt::com_ptr<IDWriteTextFormat> fmt;
    if (FAILED(m_dwriteFactory->CreateTextFormat(
            L"Segoe UI",
            nullptr,
            bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            clamped,
            L"",
            fmt.put())) || !fmt)
    {
        return nullptr;
    }
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    if (m_textFormatCache.size() >= 32)
    {
        m_textFormatCache.clear();
    }
    IDWriteTextFormat* raw = fmt.get();
    m_textFormatCache[key] = std::move(fmt);
    return raw;
}

bool TileRenderer::EnsurePageScratch(GraphicsDevice& gfx)
{
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!ctx) return false;

    const uint32_t w = gfx.WidthPx();
    const uint32_t h = gfx.HeightPx();
    const float dpiScale = gfx.DpiScale();
    if (w == 0 || h == 0) return false;

    if (m_hlPageScratch &&
        m_hlScratchWidthPx == w && m_hlScratchHeightPx == h &&
        std::abs(m_hlScratchDpiScale - dpiScale) < 0.001f)
    {
        return true;
    }

    ReleaseHighlighterScratch();

    const float dpi = 96.0f * dpiScale;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi,
        dpi);

    if (FAILED(ctx->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &props, m_hlPageScratch.put())))
    {
        ReleaseHighlighterScratch();
        return false;
    }

    m_hlScratchWidthPx = w;
    m_hlScratchHeightPx = h;
    m_hlScratchDpiScale = dpiScale;
    return true;
}

bool TileRenderer::EnsureHighlighterScratch(GraphicsDevice& gfx)
{
    if (!EnsurePageScratch(gfx)) return false;
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!ctx) return false;

    if (m_hlInkScratch && m_multiplyBlendEffect)
    {
        return true;
    }

    const float dpi = 96.0f * m_hlScratchDpiScale;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi,
        dpi);

    if (!m_hlInkScratch &&
        FAILED(ctx->CreateBitmap(D2D1::SizeU(m_hlScratchWidthPx, m_hlScratchHeightPx), nullptr, 0, &props, m_hlInkScratch.put())))
    {
        m_hlInkScratch = nullptr;
        return false;
    }
    if (!m_multiplyBlendEffect &&
        FAILED(ctx->CreateEffect(CLSID_D2D1Blend, m_multiplyBlendEffect.put())))
    {
        m_multiplyBlendEffect = nullptr;
        return false;
    }

    m_multiplyBlendEffect->SetValue(D2D1_BLEND_PROP_MODE, D2D1_BLEND_MODE_MULTIPLY);
    return true;
}

void TileRenderer::PruneDryInkCacheIfNeeded()
{
    if (!m_annotationStore)
    {
        m_dryInkCache.clear();
        return;
    }

    const uint64_t rev = m_annotationStore->Revision();
    if (rev == m_lastStoreRevision) return;
    m_lastStoreRevision = rev;

    if (m_dryInkCache.empty()) return;

    const auto allLive = m_annotationStore->GetAllStrokesSnapshot();
    std::unordered_set<uint64_t> liveIds;
    liveIds.reserve(allLive.size());
    for (const auto& s : allLive) liveIds.insert(s.id);

    std::erase_if(m_dryInkCache, [&liveIds](const auto& kv)
    {
        return liveIds.find(kv.first) == liveIds.end();
    });
}

ID2D1Ink* TileRenderer::GetOrCreateDryInk(ID2D1DeviceContext3* ctx, const InkStroke& stroke)
{
    if (!ctx || stroke.points.empty()) return nullptr;

    auto it = m_dryInkCache.find(stroke.id);
    if (it != m_dryInkCache.end() && it->second) return it->second.get();

    winrt::com_ptr<ID2D1Ink> ink;
    std::vector<InkPoint> built;
    built.reserve(stroke.points.size());
    for (const auto& pt : stroke.points)
    {
        AppendPointToInk(ctx, ink, built, stroke, pt);
    }
    if (!ink) return nullptr;

    ID2D1Ink* raw = ink.get();
    m_dryInkCache[stroke.id] = std::move(ink);
    return raw;
}

void TileRenderer::DrawPageBase(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    const ViewportState& vp,
    float zoom,
    float /*dpiScale*/,
    bool drawShadow)
{
    const PageLayout& page = m_pages[info.pageIndex];

    if (drawShadow)
    {
        const D2D1_RECT_F shadowRect = D2D1::RectF(
            info.leftDip + 2.0f, info.topDip + 3.0f,
            info.leftDip + info.widthDip + 2.0f, info.topDip + info.heightDip + 4.0f);
        ctx->FillRectangle(shadowRect, m_shadowBrush.get());
    }

    // Check if crisp tiles fully cover the visible portion of this page so we can skip
    // redundant paper + low-res GPU fillrate when settled.
    bool allVisibleTilesResident = false;
    uint32_t pageWidthPx = 0, pageHeightPx = 0, numTilesX = 0, numTilesY = 0;
    float pxToDip = 1.0f;
    if (m_activeScaleBucket > 0 && m_lastRasterPixelScale > 0.0f)
    {
        const float tilePixelScale = m_lastRasterPixelScale;
        pageWidthPx = std::max(1u, static_cast<uint32_t>(std::ceil(page.widthPt * tilePixelScale)));
        pageHeightPx = std::max(1u, static_cast<uint32_t>(std::ceil(page.heightPt * tilePixelScale)));
        numTilesX = (pageWidthPx + kTileSizePx - 1) / kTileSizePx;
        numTilesY = (pageHeightPx + kTileSizePx - 1) / kTileSizePx;
        pxToDip = zoom / tilePixelScale;

        allVisibleTilesResident = true;
        bool sawAnyVisibleTile = false;
        for (uint32_t ty = 0; ty < numTilesY && allVisibleTilesResident; ++ty)
        {
            const float tileTopDip = info.topDip + (ty * kTileSizePx) * pxToDip;
            if (tileTopDip > vp.viewportHeightDip) break;
            const uint32_t tileHPx = std::min(kTileSizePx, pageHeightPx - ty * kTileSizePx);
            if (tileTopDip + tileHPx * pxToDip < 0.0f) continue;

            for (uint32_t tx = 0; tx < numTilesX; ++tx)
            {
                const float tileLeftDip = info.leftDip + (tx * kTileSizePx) * pxToDip;
                if (tileLeftDip > vp.viewportWidthDip) break;
                const uint32_t tileWPx = std::min(kTileSizePx, pageWidthPx - tx * kTileSizePx);
                if (tileLeftDip + tileWPx * pxToDip < 0.0f) continue;

                sawAnyVisibleTile = true;
                TileKey key{ info.pageIndex, m_activeScaleBucket, static_cast<uint16_t>(tx), static_cast<uint16_t>(ty) };
                auto tileIt = m_tileMap.find(key);
                if (tileIt == m_tileMap.end() || !tileIt->second->bitmap)
                {
                    allVisibleTilesResident = false;
                    break;
                }
            }
        }
        if (!sawAnyVisibleTile) allVisibleTilesResident = false;
    }

    if (!allVisibleTilesResident)
    {
        ctx->FillRectangle(info.pageRect, m_paperBrush.get());
        auto lowIt = m_lowResMap.find(info.pageIndex);
        if (lowIt != m_lowResMap.end() && lowIt->second->bitmap)
        {
            m_lowResLru.splice(m_lowResLru.begin(), m_lowResLru, lowIt->second);
            ctx->DrawBitmap(
                lowIt->second->bitmap.get(),
                info.pageRect,
                1.0f,
                D2D1_INTERPOLATION_MODE_LINEAR);
        }
    }

    if (m_activeScaleBucket > 0 && m_lastRasterPixelScale > 0.0f)
    {
        for (uint32_t ty = 0; ty < numTilesY; ++ty)
        {
            const float tileTopDip = info.topDip + (ty * kTileSizePx) * pxToDip;
            if (tileTopDip > vp.viewportHeightDip) break;
            const uint32_t tileHPx = std::min(kTileSizePx, pageHeightPx - ty * kTileSizePx);
            const float tileBottomDip = tileTopDip + tileHPx * pxToDip;
            if (tileBottomDip < 0.0f) continue;

            for (uint32_t tx = 0; tx < numTilesX; ++tx)
            {
                const float tileLeftDip = info.leftDip + (tx * kTileSizePx) * pxToDip;
                if (tileLeftDip > vp.viewportWidthDip) break;
                const uint32_t tileWPx = std::min(kTileSizePx, pageWidthPx - tx * kTileSizePx);
                const float tileRightDip = tileLeftDip + tileWPx * pxToDip;
                if (tileRightDip < 0.0f) continue;

                TileKey key{ info.pageIndex, m_activeScaleBucket, static_cast<uint16_t>(tx), static_cast<uint16_t>(ty) };
                auto tileIt = m_tileMap.find(key);
                if (tileIt != m_tileMap.end() && tileIt->second->bitmap)
                {
                    m_tileLru.splice(m_tileLru.begin(), m_tileLru, tileIt->second);
                    const D2D1_RECT_F destRect = D2D1::RectF(
                        tileLeftDip,
                        tileTopDip,
                        std::min(tileRightDip, info.pageRect.right),
                        std::min(tileBottomDip, info.pageRect.bottom));

                    const D2D1_INTERPOLATION_MODE interp = info.exactPixelAligned
                        ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                        : (vp.isInteracting
                            ? D2D1_INTERPOLATION_MODE_LINEAR
                            : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);

                    ctx->DrawBitmap(tileIt->second->bitmap.get(), destRect, 1.0f, interp);
                }
            }
        }
    }
}

void TileRenderer::DrawStrokeList(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    float zoom,
    InkStrokeKind filterKind)
{
    if (!m_inkBrush || !m_inkStyle) return;

    const bool hasWetOnPage = m_wetActive && m_wetInk &&
        m_wetStroke.pageIndex == info.pageIndex &&
        m_wetStroke.kind == filterKind;

    bool hasDryMatching = false;
    for (const auto& s : info.dryStrokes)
    {
        if (s.kind == filterKind) { hasDryMatching = true; break; }
    }
    if (!hasDryMatching && !hasWetOnPage) return;

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    for (const auto& stroke : info.dryStrokes)
    {
        if (stroke.kind != filterKind) continue;
        if (ID2D1Ink* ink = GetOrCreateDryInk(ctx, stroke))
        {
            m_inkBrush->SetColor(D2D1::ColorF(stroke.color.r, stroke.color.g, stroke.color.b, stroke.color.a));
            ctx->DrawInk(ink, m_inkBrush.get(), m_inkStyle.get());
        }
    }

    if (hasWetOnPage)
    {
        m_inkBrush->SetColor(D2D1::ColorF(
            m_wetStroke.color.r, m_wetStroke.color.g, m_wetStroke.color.b, m_wetStroke.color.a));
        ctx->DrawInk(m_wetInk.get(), m_inkBrush.get(), m_inkStyle.get());
    }

    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PopAxisAlignedClip();
}

void TileRenderer::DrawSmartHighlights(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    float zoom)
{
    if (!m_inkBrush) return;
    const bool hasPreview = m_hasPreviewHighlight && m_previewHighlightPage == info.pageIndex && !m_previewHighlightQuads.empty();
    if (info.smartHighlights.empty() && !hasPreview) return;

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    for (const auto& hl : info.smartHighlights)
    {
        m_inkBrush->SetColor(D2D1::ColorF(hl.color.r, hl.color.g, hl.color.b, hl.color.a));
        for (const auto& q : hl.quads)
        {
            ctx->FillRectangle(QuadToD2DRect(q), m_inkBrush.get());
        }
    }

    if (hasPreview)
    {
        m_inkBrush->SetColor(D2D1::ColorF(
            m_previewHighlightColor.r, m_previewHighlightColor.g,
            m_previewHighlightColor.b, m_previewHighlightColor.a));
        for (const auto& q : m_previewHighlightQuads)
        {
            ctx->FillRectangle(QuadToD2DRect(q), m_inkBrush.get());
        }
    }

    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PopAxisAlignedClip();
}

void TileRenderer::DrawSelectionAndSearch(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    float zoom)
{
    auto searchIt = m_searchByPage.find(info.pageIndex);
    const bool hasSearch = (searchIt != m_searchByPage.end() && !searchIt->second.empty());
    const bool hasSel = m_selection.valid && m_selection.pageIndex == info.pageIndex && !m_selection.quads.empty();
    const bool hasReadAloud = m_hasReadAloudHighlight && m_readAloudPage == info.pageIndex && !m_readAloudQuads.empty() && m_readAloudBrush;
    if (!hasSearch && !hasSel && !hasReadAloud) return;

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    if (hasSearch)
    {
        for (const auto& [quads, isActive] : searchIt->second)
        {
            auto* brush = isActive ? m_searchActiveBrush.get() : m_searchBrush.get();
            for (const auto& q : quads)
            {
                const D2D1_RECT_F r = QuadToD2DRect(q);
                ctx->FillRectangle(r, brush);
                if (isActive)
                {
                    ctx->DrawRectangle(r, m_searchActiveBrush.get(), 1.2f / zoom);
                }
            }
        }
    }

    if (hasSel)
    {
        for (const auto& q : m_selection.quads)
        {
            ctx->FillRectangle(QuadToD2DRect(q), m_selectionBrush.get());
        }
    }

    if (m_hasReadAloudHighlight && m_readAloudPage == info.pageIndex && m_readAloudBrush)
    {
        for (const auto& q : m_readAloudQuads)
        {
            ctx->FillRectangle(QuadToD2DRect(q), m_readAloudBrush.get());
        }
    }

    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PopAxisAlignedClip();
}

void TileRenderer::DrawFreeTextsAndNotes(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    float zoom)
{
    if (info.freeTexts.empty() && info.stickyNotes.empty()) return;

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    if (!info.freeTexts.empty() && EnsureDirectWrite())
    {
        for (const auto& ft : info.freeTexts)
        {
            if (ft.id == m_editingFreeTextId) continue;

            const D2D1_RECT_F box = D2D1::RectF(ft.rect.x0, ft.rect.y0, ft.rect.x1, ft.rect.y1);
            if (ft.hasBackground)
            {
                m_inkBrush->SetColor(D2D1::ColorF(ft.bgColor.r, ft.bgColor.g, ft.bgColor.b, ft.bgColor.a));
                ctx->FillRectangle(box, m_inkBrush.get());
                m_inkBrush->SetColor(D2D1::ColorF(0.45f, 0.45f, 0.50f, 0.45f));
                ctx->DrawRectangle(box, m_inkBrush.get(), 0.75f);
            }

            const std::wstring wtext = Utf8ToWideLocal(ft.text);
            if (!wtext.empty())
            {
                if (IDWriteTextFormat* fmt = GetOrCreateTextFormat(ft.fontSizePt, ft.bold, ft.italic))
                {
                    const D2D1_RECT_F textRect = D2D1::RectF(
                        box.left + 4.0f, box.top + 3.0f,
                        std::max(box.left + 6.0f, box.right - 4.0f),
                        std::max(box.top + 6.0f, box.bottom - 3.0f));
                    m_inkBrush->SetColor(D2D1::ColorF(ft.textColor.r, ft.textColor.g, ft.textColor.b, ft.textColor.a));
                    ctx->DrawText(
                        wtext.c_str(),
                        static_cast<UINT32>(wtext.size()),
                        fmt,
                        textRect,
                        m_inkBrush.get(),
                        D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
        }
    }

    for (const auto& note : info.stickyNotes)
    {
        const PdfRect pr = note.PinRect();
        const D2D1_ROUNDED_RECT shadow = D2D1::RoundedRect(
            D2D1::RectF(pr.x0 + 1.0f, pr.y0 + 1.5f, pr.x1 + 1.0f, pr.y1 + 1.5f), 4.0f, 4.0f);
        ctx->FillRoundedRectangle(shadow, m_shadowBrush.get());

        const D2D1_ROUNDED_RECT bubble = D2D1::RoundedRect(
            D2D1::RectF(pr.x0, pr.y0, pr.x1, pr.y1), 4.0f, 4.0f);
        m_inkBrush->SetColor(D2D1::ColorF(note.color.r, note.color.g, note.color.b, 0.96f));
        ctx->FillRoundedRectangle(bubble, m_inkBrush.get());

        m_inkBrush->SetColor(D2D1::ColorF(0.25f, 0.18f, 0.02f, 0.65f));
        ctx->DrawRoundedRectangle(bubble, m_inkBrush.get(), 0.9f);

        // Minimal comment lines glyph inside the sticky note badge.
        ctx->DrawLine(D2D1::Point2F(pr.x0 + 4.5f, pr.y0 + 6.5f), D2D1::Point2F(pr.x1 - 4.5f, pr.y0 + 6.5f), m_inkBrush.get(), 1.2f);
        ctx->DrawLine(D2D1::Point2F(pr.x0 + 4.5f, pr.y0 + 10.0f), D2D1::Point2F(pr.x1 - 4.5f, pr.y0 + 10.0f), m_inkBrush.get(), 1.2f);
        ctx->DrawLine(D2D1::Point2F(pr.x0 + 4.5f, pr.y0 + 13.5f), D2D1::Point2F(pr.x1 - 7.5f, pr.y0 + 13.5f), m_inkBrush.get(), 1.2f);
    }

    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PopAxisAlignedClip();
}

void TileRenderer::InvalidatePage(uint32_t pageIndex)
{
    std::lock_guard lock(m_stateMutex);
    auto lrIt = m_lowResMap.find(pageIndex);
    if (lrIt != m_lowResMap.end())
    {
        m_lowResGpuBytes = (m_lowResGpuBytes >= lrIt->second->bytes) ? (m_lowResGpuBytes - lrIt->second->bytes) : 0;
        m_lowResLru.erase(lrIt->second);
        m_lowResMap.erase(lrIt);
    }
    m_lowResPending.erase(pageIndex);

    for (auto it = m_tileLru.begin(); it != m_tileLru.end(); )
    {
        if (it->key.pageIndex == pageIndex)
        {
            m_tileGpuBytes = (m_tileGpuBytes >= it->bytes) ? (m_tileGpuBytes - it->bytes) : 0;
            m_tileMap.erase(it->key);
            it = m_tileLru.erase(it);
        }
        else
        {
            ++it;
        }
    }
    std::erase_if(m_tilePending, [pageIndex](const TileKey& k) { return k.pageIndex == pageIndex; });
}

void TileRenderer::InvalidateAllPagesAndSetSizes(const std::vector<PageSize>& newPageSizes)
{
    std::lock_guard lock(m_stateMutex);
    ResetCachesLocked(true);
    m_pageSizes = newPageSizes;
    m_selection = TextSelectionSpan{};
    m_searchByPage.clear();
    m_formRectsByPage.clear();
    m_hasEditingFormWidget = false;
    m_editingFreeTextId = 0;
    m_hasPreviewHighlight = false;
    m_previewHighlightQuads.clear();
    m_hasPreviewShape = false;
    m_hasReadAloudHighlight = false;
    m_readAloudQuads.clear();
    RecomputeLayoutLocked();
}

void TileRenderer::SetPageFormOverlays(uint32_t pageIndex, const std::vector<FormFieldInfo>& fields)
{
    std::lock_guard lock(m_stateMutex);
    std::vector<std::pair<uint32_t, PdfRect>> rects;
    rects.reserve(fields.size());
    for (const auto& f : fields)
    {
        if (f.IsEditable() && !f.rect.Empty())
        {
            rects.emplace_back(f.widgetIndex, f.rect);
        }
    }
    if (rects.empty())
    {
        m_formRectsByPage.erase(pageIndex);
    }
    else
    {
        m_formRectsByPage[pageIndex] = std::move(rects);
    }
}

void TileRenderer::ClearFormOverlays()
{
    std::lock_guard lock(m_stateMutex);
    m_formRectsByPage.clear();
    m_hasEditingFormWidget = false;
}

void TileRenderer::SetEditingFormWidget(uint32_t pageIndex, uint32_t widgetIndex, bool active) noexcept
{
    std::lock_guard lock(m_stateMutex);
    m_hasEditingFormWidget = active;
    m_editingFormPage = pageIndex;
    m_editingFormWidget = widgetIndex;
}

void TileRenderer::DrawFormFieldHints(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    float zoom)
{
    auto it = m_formRectsByPage.find(info.pageIndex);
    if (it == m_formRectsByPage.end() || it->second.empty() || !m_formFillBrush || !m_formBorderBrush)
    {
        return;
    }

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    for (const auto& [wIdx, r] : it->second)
    {
        if (m_hasEditingFormWidget && m_editingFormPage == info.pageIndex && m_editingFormWidget == wIdx)
        {
            continue;
        }
        const D2D1_RECT_F dr = D2D1::RectF(r.x0, r.y0, r.x1, r.y1);
        ctx->FillRectangle(dr, m_formFillBrush.get());
        ctx->DrawRectangle(dr, m_formBorderBrush.get(), 0.75f / std::max(0.5f, zoom));
    }

    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PopAxisAlignedClip();
}

void TileRenderer::SetDarkPaperEnabled(bool enabled) noexcept
{
    std::lock_guard lock(m_stateMutex);
    m_darkPaperEnabled = enabled;
}

bool TileRenderer::DarkPaperEnabled() const noexcept
{
    std::lock_guard lock(m_stateMutex);
    return m_darkPaperEnabled;
}

void TileRenderer::SetPreviewShape(bool active, const ShapeAnnot& shape)
{
    std::lock_guard lock(m_stateMutex);
    m_hasPreviewShape = active;
    m_previewShape = shape;
}

void TileRenderer::SetReadAloudHighlight(uint32_t pageIndex, const std::vector<TextQuad>& quads)
{
    std::lock_guard lock(m_stateMutex);
    m_hasReadAloudHighlight = !quads.empty();
    m_readAloudPage = pageIndex;
    m_readAloudQuads = quads;
}

void TileRenderer::ClearReadAloudHighlight()
{
    std::lock_guard lock(m_stateMutex);
    m_hasReadAloudHighlight = false;
    m_readAloudQuads.clear();
}

bool TileRenderer::EnsureDarkPaperEffect(GraphicsDevice& gfx)
{
    // Dark paper only needs 1 offscreen scratch surface (m_hlPageScratch), saving 50% VRAM vs 2!
    if (!EnsurePageScratch(gfx)) return false;
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!ctx) return false;
    if (!m_darkPaperEffect)
    {
        if (FAILED(ctx->CreateEffect(CLSID_D2D1ColorMatrix, m_darkPaperEffect.put())))
        {
            return false;
        }
        // Soft charcoal-inverted dark paper: white (1.0) -> #1C1D21 (~0.11), black (0.0) -> #E6E6EA (~0.90)
        // Mild warm-neutral balance preserves readability without harsh neon inversion.
        const D2D1_MATRIX_5X4_F mat = D2D1::Matrix5x4F(
            -0.79f, 0.0f,   0.0f,   0.0f,
             0.0f, -0.79f,  0.0f,   0.0f,
             0.0f,  0.0f,  -0.78f,  0.0f,
             0.0f,  0.0f,   0.0f,   1.0f,
             0.90f, 0.90f,  0.91f,  0.0f);
        m_darkPaperEffect->SetValue(D2D1_COLORMATRIX_PROP_COLOR_MATRIX, mat);
        m_darkPaperEffect->SetValue(D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, TRUE);
    }
    return true;
}

void TileRenderer::DrawShapes(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    float zoom)
{
    const bool hasPreview = (m_hasPreviewShape && m_previewShape.pageIndex == info.pageIndex);
    if (info.shapes.empty() && !hasPreview) return;

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    auto drawOne = [&](const ShapeAnnot& sh)
    {
        m_inkBrush->SetColor(D2D1::ColorF(sh.strokeColor.r, sh.strokeColor.g, sh.strokeColor.b, sh.strokeColor.a));
        const float sw = std::max(0.5f, sh.strokeWidthPt);
        const PdfRect b = sh.Bounds();
        const D2D1_RECT_F dr = D2D1::RectF(b.x0, b.y0, b.x1, b.y1);
        if (sh.kind == ShapeKind::Rectangle)
        {
            ctx->DrawRectangle(dr, m_inkBrush.get(), sw);
        }
        else if (sh.kind == ShapeKind::RoundedRect)
        {
            const float rr = std::min({ 10.0f, b.Width() * 0.25f, b.Height() * 0.25f });
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(dr, rr, rr), m_inkBrush.get(), sw);
        }
        else if (sh.kind == ShapeKind::Ellipse)
        {
            const D2D1_ELLIPSE el = D2D1::Ellipse(
                D2D1::Point2F((b.x0 + b.x1) * 0.5f, (b.y0 + b.y1) * 0.5f),
                b.Width() * 0.5f, b.Height() * 0.5f);
            ctx->DrawEllipse(el, m_inkBrush.get(), sw);
        }
        else
        {
            const D2D1_POINT_2F p0 = D2D1::Point2F(sh.x0, sh.y0);
            const D2D1_POINT_2F p1 = D2D1::Point2F(sh.x1, sh.y1);
            ctx->DrawLine(p0, p1, m_inkBrush.get(), sw);
            if (sh.kind == ShapeKind::Arrow)
            {
                const float dx = sh.x1 - sh.x0, dy = sh.y1 - sh.y0;
                const float len = std::hypot(dx, dy);
                if (len > 1.0f)
                {
                    const float ux = dx / len, uy = dy / len;
                    const float hl = std::max(8.0f, sw * 4.0f);
                    const float hw = hl * 0.45f;
                    const float bx = sh.x1 - ux * hl, by = sh.y1 - uy * hl;
                    ctx->DrawLine(D2D1::Point2F(bx - uy * hw, by + ux * hw), p1, m_inkBrush.get(), sw);
                    ctx->DrawLine(D2D1::Point2F(bx + uy * hw, by - ux * hw), p1, m_inkBrush.get(), sw);
                }
            }
        }
    };

    for (const auto& sh : info.shapes) drawOne(sh);
    if (hasPreview) drawOne(m_previewShape);

    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PopAxisAlignedClip();
}

void TileRenderer::Render(GraphicsDevice& gfx, const ViewportState& vp)
{
    GraphicsDevice::ScopedRenderLock renderLock(gfx);

    bool needRescheduleAfterReset = false;
    std::vector<VisiblePageRenderInfo> visiblePages;
    bool anyVisibleHighlighter = false;

    const float zoom = std::max(0.05f, vp.zoom);
    const float dpiScale = std::max(1.0f, vp.dpiScale);

    {
        std::lock_guard lock(m_stateMutex);
        if (!gfx.IsReady()) return;

        const bool deviceReset = (m_deviceGeneration != gfx.DeviceGeneration());
        SyncDeviceGeneration(gfx);
        if (deviceReset && !m_pages.empty())
        {
            needRescheduleAfterReset = true;
        }

        EnsureBrushes(gfx);
        PruneDryInkCacheIfNeeded();

        if (!m_pages.empty())
        {
            const float visTopPt = vp.scrollY / zoom;
            const float visBottomPt = (vp.scrollY + vp.viewportHeightDip) / zoom;

            uint32_t firstVisible = 0;
            uint32_t lastVisible = 0;
            FindVisiblePagesLocked(visTopPt, visBottomPt, firstVisible, lastVisible);

            for (uint32_t p = firstVisible; p <= lastVisible && p < m_pages.size(); ++p)
            {
                const PageLayout& page = m_pages[p];
                const bool exactPixelAligned = !vp.isInteracting &&
                    (m_lastRasterPixelScale > 0.0f) &&
                    (std::abs(zoom * dpiScale - m_lastRasterPixelScale) < 0.01f);

                const auto snapDip = [dpiScale, exactPixelAligned](float v) noexcept -> float
                {
                    return exactPixelAligned ? (std::round(v * dpiScale) / dpiScale) : v;
                };

                VisiblePageRenderInfo info{};
                info.pageIndex = p;
                info.leftDip = snapDip(page.xPt * zoom - vp.scrollX);
                info.topDip = snapDip(page.yPt * zoom - vp.scrollY);
                info.widthDip = page.widthPt * zoom;
                info.heightDip = page.heightPt * zoom;
                info.pageRect = D2D1::RectF(
                    info.leftDip, info.topDip,
                    info.leftDip + info.widthDip, info.topDip + info.heightDip);
                info.exactPixelAligned = exactPixelAligned;

                if (m_annotationStore && m_annotationStore->HasAnyAnnotations())
                {
                    info.dryStrokes = m_annotationStore->GetPageStrokes(p);
                    info.smartHighlights = m_annotationStore->GetPageHighlights(p);
                    info.freeTexts = m_annotationStore->GetPageFreeTexts(p);
                    info.stickyNotes = m_annotationStore->GetPageStickyNotes(p);
                    info.shapes = m_annotationStore->GetPageShapes(p);
                    if (!info.smartHighlights.empty())
                    {
                        anyVisibleHighlighter = true;
                    }
                    for (const auto& s : info.dryStrokes)
                    {
                        if (s.kind == InkStrokeKind::Highlighter)
                        {
                            anyVisibleHighlighter = true;
                            break;
                        }
                    }
                }
                if (m_hasPreviewHighlight && m_previewHighlightPage == p && !m_previewHighlightQuads.empty())
                {
                    anyVisibleHighlighter = true;
                }
                if (m_wetActive && m_wetStroke.pageIndex == p && m_wetStroke.kind == InkStrokeKind::Highlighter)
                {
                    anyVisibleHighlighter = true;
                }

                visiblePages.push_back(std::move(info));
            }
        }

        ID2D1DeviceContext3* ctx = gfx.D2DContext();
        const bool useDarkPaper = m_darkPaperEnabled && !visiblePages.empty() && EnsureDarkPaperEffect(gfx);
        const bool useMultiplyPath = anyVisibleHighlighter && EnsureHighlighterScratch(gfx);

        // Automatically reclaim offscreen scratch VRAM when neither Dark Paper nor Multiply highlighters are needed.
        if (!useDarkPaper && !useMultiplyPath && m_hlPageScratch)
        {
            ReleaseHighlighterScratch();
        }
        else if (useDarkPaper && !useMultiplyPath && m_hlInkScratch)
        {
            m_hlInkScratch = nullptr;
            m_multiplyBlendEffect = nullptr;
        }

        if (useMultiplyPath || useDarkPaper)
        {
            ctx->SetTarget(m_hlPageScratch.get());
            ctx->BeginDraw();
            ctx->SetTransform(D2D1::Matrix3x2F::Identity());
            ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            for (const auto& info : visiblePages)
            {
                // Draw shadow directly on swap chain below so Dark Paper never inverts drop shadow into white halo!
                DrawPageBase(ctx, info, vp, zoom, dpiScale, !useDarkPaper);
            }
            ctx->EndDraw();

            if (useMultiplyPath)
            {
                ctx->SetTarget(m_hlInkScratch.get());
                ctx->BeginDraw();
                ctx->SetTransform(D2D1::Matrix3x2F::Identity());
                ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
                for (const auto& info : visiblePages)
                {
                    DrawSmartHighlights(ctx, info, zoom);
                    DrawStrokeList(ctx, info, zoom, InkStrokeKind::Highlighter);
                }
                ctx->EndDraw();
            }

            ctx->SetTarget(gfx.TargetBitmap());
        }

        if (!gfx.BeginDraw()) return;

        ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        ctx->SetTransform(D2D1::Matrix3x2F::Identity());

        if (useDarkPaper)
        {
            // Render crisp dark drop shadows directly onto the swap chain underneath the inverted page surface.
            for (const auto& info : visiblePages)
            {
                const D2D1_RECT_F shadowRect = D2D1::RectF(
                    info.leftDip + 2.0f, info.topDip + 3.0f,
                    info.leftDip + info.widthDip + 2.0f, info.topDip + info.heightDip + 4.0f);
                ctx->FillRectangle(shadowRect, m_shadowBrush.get());
            }
        }

        if (useDarkPaper && useMultiplyPath)
        {
            m_darkPaperEffect->SetInput(0, m_hlPageScratch.get());
            m_multiplyBlendEffect->SetInputEffect(0, m_darkPaperEffect.get());
            m_multiplyBlendEffect->SetInput(1, m_hlInkScratch.get());
            ctx->DrawImage(m_multiplyBlendEffect.get());
        }
        else if (useDarkPaper)
        {
            m_darkPaperEffect->SetInput(0, m_hlPageScratch.get());
            ctx->DrawImage(m_darkPaperEffect.get());
        }
        else if (useMultiplyPath)
        {
            m_multiplyBlendEffect->SetInput(0, m_hlPageScratch.get());
            m_multiplyBlendEffect->SetInput(1, m_hlInkScratch.get());
            ctx->DrawImage(m_multiplyBlendEffect.get());
        }
        else
        {
            for (const auto& info : visiblePages)
            {
                DrawPageBase(ctx, info, vp, zoom, dpiScale);
            }
        }

        for (const auto& info : visiblePages)
        {
            DrawFormFieldHints(ctx, info, zoom);
            DrawSelectionAndSearch(ctx, info, zoom);
            DrawStrokeList(ctx, info, zoom, InkStrokeKind::Pen);
            DrawShapes(ctx, info, zoom);
            DrawFreeTextsAndNotes(ctx, info, zoom);
            ctx->DrawRectangle(info.pageRect, m_borderBrush.get(), 1.0f / dpiScale);
        }

        if (m_eraserCursorActive && m_eraserBrush)
        {
            ctx->DrawEllipse(
                D2D1::Ellipse(
                    D2D1::Point2F(m_eraserCursorXDip, m_eraserCursorYDip),
                    m_eraserCursorRadiusDip,
                    m_eraserCursorRadiusDip),
                m_eraserBrush.get(),
                1.5f);
        }

        const bool presentOk = gfx.EndDrawAndPresent();
        if (!presentOk && !m_pages.empty())
        {
            needRescheduleAfterReset = true;
        }
    }

    if (needRescheduleAfterReset)
    {
        ScheduleVisibleTiles(vp, true);
    }
}

} // namespace brink
