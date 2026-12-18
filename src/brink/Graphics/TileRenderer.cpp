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

} // namespace

TileRenderer::TileRenderer(DocumentWorker& worker)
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

void TileRenderer::SetDocument(uint64_t docId, const DocumentMetadata& metadata)
{
    std::lock_guard lock(m_stateMutex);
    m_docId = 0;
    m_pages.clear();
    m_contentWidthPt = 0.0f;
    m_contentHeightPt = 0.0f;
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
    m_wetActive = false;
    m_wetStroke = InkStroke{};
    m_wetInk = nullptr;

    m_docId = docId;

    float maxWidth = 0.0f;
    for (const auto& ps : metadata.pageSizes)
    {
        maxWidth = std::max(maxWidth, ps.widthPt);
    }
    m_contentWidthPt = maxWidth + 2.0f * kHorizontalMarginPt;

    float cursorY = kVerticalMarginPt;
    m_pages.reserve(metadata.pageSizes.size());
    for (uint32_t i = 0; i < metadata.pageSizes.size(); ++i)
    {
        const auto& ps = metadata.pageSizes[i];
        PageLayout layout{};
        layout.pageIndex = i;
        layout.widthPt = ps.widthPt;
        layout.heightPt = ps.heightPt;
        layout.xPt = (m_contentWidthPt - ps.widthPt) * 0.5f;
        layout.yPt = cursorY;
        m_pages.push_back(layout);

        cursorY += ps.heightPt + kPageGapPt;
    }

    m_contentHeightPt = m_pages.empty() ? 0.0f : (cursorY - kPageGapPt + kVerticalMarginPt);
}

void TileRenderer::ClearDocument()
{
    std::lock_guard lock(m_stateMutex);
    m_docId = 0;
    m_pages.clear();
    m_contentWidthPt = 0.0f;
    m_contentHeightPt = 0.0f;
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
    m_wetActive = false;
    m_wetStroke = InkStroke{};
    m_wetInk = nullptr;
    ReleaseHighlighterScratch();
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
    m_inkStyle = nullptr;

    ReleaseHighlighterScratch();
}

void TileRenderer::ReleaseHighlighterScratch()
{
    m_hlPageScratch = nullptr;
    m_hlInkScratch = nullptr;
    m_multiplyBlendEffect = nullptr;
    m_hlScratchWidthPx = 0;
    m_hlScratchHeightPx = 0;
    m_hlScratchDpiScale = 0.0f;
}

float TileRenderer::FitWidthZoom(float viewportWidthDip) const noexcept
{
    if (m_contentWidthPt <= 1.0f || viewportWidthDip <= 1.0f)
    {
        return 1.333333f;
    }
    return std::clamp((viewportWidthDip * 0.92f) / m_contentWidthPt, 0.5f, 2.0f);
}

uint32_t TileRenderer::CurrentPageIndex(const ViewportState& vp) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (m_pages.empty())
    {
        return 0;
    }
    const float centerDocY = (vp.scrollY + vp.viewportHeightDip * 0.5f) / std::max(0.01f, vp.zoom);
    auto it = std::lower_bound(
        m_pages.begin(), m_pages.end(), centerDocY,
        [](const PageLayout& p, float y) { return (p.yPt + p.heightPt) < y; });

    if (it == m_pages.end())
    {
        return static_cast<uint32_t>(m_pages.size() - 1);
    }
    return it->pageIndex;
}

float TileRenderer::PageTopYDip(uint32_t pageIndex, float zoom) const noexcept
{
    std::lock_guard lock(m_stateMutex);
    if (pageIndex >= m_pages.size())
    {
        return 0.0f;
    }
    return std::max(0.0f, (m_pages[pageIndex].yPt - kPageGapPt * 0.5f) * zoom);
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

    auto it = std::lower_bound(
        m_pages.begin(), m_pages.end(), docYPt,
        [](const PageLayout& p, float y) { return (p.yPt + p.heightPt) < y; });

    if (it == m_pages.end())
    {
        return false;
    }

    const PageLayout& p = *it;
    if (docXPt >= p.xPt && docXPt <= (p.xPt + p.widthPt) &&
        docYPt >= p.yPt && docYPt <= (p.yPt + p.heightPt))
    {
        outPageIndex = p.pageIndex;
        outPageXPt = docXPt - p.xPt;
        outPageYPt = docYPt - p.yPt;
        return true;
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

void TileRenderer::AppendPointToInk(
    ID2D1DeviceContext3* ctx,
    winrt::com_ptr<ID2D1Ink>& ink,
    std::vector<InkPoint>& points,
    const InkStroke& styleRef,
    const InkPoint& pt)
{
    if (!ctx)
    {
        return;
    }

    // Filter exact duplicates so D2D1 ink segments stay clean and smooth.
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

    if (!ink)
    {
        return;
    }

    if (n == 2)
    {
        const D2D1_INK_POINT p0 = ToD2DInkPoint(styleRef, points[0]);
        const D2D1_INK_POINT p1 = ToD2DInkPoint(styleRef, points[1]);
        const D2D1_INK_BEZIER_SEGMENT seg = MakeLinearSegment(p0, p1);
        ink->SetSegmentAtEnd(&seg);
        return;
    }

    // n >= 3: smooth quadratic midpoint curve through P_{n-2}, plus live straight tip to P_{n-1}.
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

    if (!gfx.IsReady() || pageIndex >= m_pages.size())
    {
        return;
    }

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
    if (!pts || count == 0)
    {
        return;
    }

    GraphicsDevice::ScopedRenderLock renderLock(gfx);
    std::lock_guard lock(m_stateMutex);

    if (!m_wetActive || !gfx.IsReady())
    {
        return;
    }

    SyncDeviceGeneration(gfx);
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!m_wetInk && !m_wetStroke.points.empty())
    {
        // Rebuild wet ID2D1Ink if device reset happened mid-stroke.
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
    if (!gfx.IsReady() || pixels.Empty())
    {
        return nullptr;
    }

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

    if (result.docId != m_docId)
    {
        return;
    }

    SyncDeviceGeneration(gfx);
    m_lowResPending.erase(result.pageIndex);

    auto bitmap = UploadBitmap(gfx, result.pixels);
    if (!bitmap)
    {
        return;
    }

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

    if (result.docId != m_docId)
    {
        return;
    }

    SyncDeviceGeneration(gfx);
    m_tilePending.erase(result.key);

    auto bitmap = UploadBitmap(gfx, result.pixels);
    if (!bitmap)
    {
        return;
    }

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
    if (m_pages.empty() || vp.viewportWidthDip <= 0.0f || vp.viewportHeightDip <= 0.0f)
    {
        return 0;
    }

    const float zoom = std::max(0.05f, vp.zoom);
    const float pixelScale = zoom * std::max(1.0f, vp.dpiScale);

    const float visTopPt = vp.scrollY / zoom;
    const float visBottomPt = (vp.scrollY + vp.viewportHeightDip) / zoom;

    auto firstIt = std::lower_bound(
        m_pages.begin(), m_pages.end(), visTopPt,
        [](const PageLayout& p, float y) { return (p.yPt + p.heightPt) < y; });

    uint32_t firstVisible = (firstIt == m_pages.end())
        ? static_cast<uint32_t>(m_pages.size() - 1)
        : firstIt->pageIndex;

    uint32_t lastVisible = firstVisible;
    for (uint32_t i = firstVisible; i < m_pages.size(); ++i)
    {
        if (m_pages[i].yPt > visBottomPt)
        {
            break;
        }
        lastVisible = i;
    }

    m_worker.UpdateVisiblePageRange(firstVisible, lastVisible);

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

    // Pass 1: Low-res previews for visible + 2 prefetch pages.
    const uint32_t lowResStart = (firstVisible >= 2) ? (firstVisible - 2) : 0;
    const uint32_t lowResEnd = std::min(static_cast<uint32_t>(m_pages.size() - 1), lastVisible + 2);
    for (uint32_t p = lowResStart; p <= lowResEnd; ++p)
    {
        if (m_lowResMap.find(p) == m_lowResMap.end() && m_lowResPending.find(p) == m_lowResPending.end())
        {
            const bool isVis = (p >= firstVisible && p <= lastVisible);
            m_lowResPending.insert(p);
            m_worker.RequestLowResPage(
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
        if (vp.isFastScrolling)
        {
            return 0;
        }
        if (vp.isInteracting && scaleChanging && !scaleDiverged)
        {
            return 0;
        }
    }

    size_t freedBytes = 0;
    if (scaleBucket != m_activeScaleBucket || forceExactScale)
    {
        m_generation = m_worker.BumpGeneration();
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

        if (localRightPt <= localLeftPt || localBottomPt <= localTopPt)
        {
            return;
        }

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
                m_worker.RequestTile(
                    m_docId,
                    m_generation,
                    key,
                    pixelScale,
                    originX,
                    originY,
                    tileW,
                    tileH,
                    prio);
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
    if (m_brushOwner == ctx && m_paperBrush && m_inkStyle)
    {
        return;
    }

    m_brushOwner = ctx;
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), m_paperBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f), m_shadowBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f), m_borderBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.1f, 0.1f, 0.1f, 1.0f), m_inkBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.25f, 0.25f, 0.28f, 0.72f), m_eraserBrush.put());

    D2D1_INK_STYLE_PROPERTIES styleProps = D2D1::InkStyleProperties(
        D2D1_INK_NIB_SHAPE_ROUND,
        D2D1::Matrix3x2F::Identity());
    ctx->CreateInkStyle(&styleProps, m_inkStyle.put());
}

bool TileRenderer::EnsureHighlighterScratch(GraphicsDevice& gfx)
{
    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    if (!ctx)
    {
        return false;
    }

    const uint32_t w = gfx.WidthPx();
    const uint32_t h = gfx.HeightPx();
    const float dpiScale = gfx.DpiScale();
    if (w == 0 || h == 0)
    {
        return false;
    }

    if (m_hlPageScratch && m_hlInkScratch && m_multiplyBlendEffect &&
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
    if (FAILED(ctx->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &props, m_hlInkScratch.put())))
    {
        ReleaseHighlighterScratch();
        return false;
    }
    if (FAILED(ctx->CreateEffect(CLSID_D2D1Blend, m_multiplyBlendEffect.put())))
    {
        ReleaseHighlighterScratch();
        return false;
    }

    m_multiplyBlendEffect->SetValue(D2D1_BLEND_PROP_MODE, D2D1_BLEND_MODE_MULTIPLY);
    m_hlScratchWidthPx = w;
    m_hlScratchHeightPx = h;
    m_hlScratchDpiScale = dpiScale;
    return true;
}

void TileRenderer::PruneDryInkCacheIfNeeded()
{
    if (!m_annotationStore)
    {
        if (!m_dryInkCache.empty())
        {
            m_dryInkCache.clear();
        }
        return;
    }

    const uint64_t rev = m_annotationStore->Revision();
    if (rev == m_lastStoreRevision)
    {
        return;
    }
    m_lastStoreRevision = rev;

    if (m_dryInkCache.empty())
    {
        return;
    }

    const auto allLive = m_annotationStore->GetAllStrokesSnapshot();
    std::unordered_set<uint64_t> liveIds;
    liveIds.reserve(allLive.size());
    for (const auto& s : allLive)
    {
        liveIds.insert(s.id);
    }

    std::erase_if(m_dryInkCache, [&liveIds](const auto& kv)
    {
        return liveIds.find(kv.first) == liveIds.end();
    });
}

ID2D1Ink* TileRenderer::GetOrCreateDryInk(ID2D1DeviceContext3* ctx, const InkStroke& stroke)
{
    if (!ctx || stroke.points.empty())
    {
        return nullptr;
    }

    auto it = m_dryInkCache.find(stroke.id);
    if (it != m_dryInkCache.end() && it->second)
    {
        return it->second.get();
    }

    winrt::com_ptr<ID2D1Ink> ink;
    std::vector<InkPoint> built;
    built.reserve(stroke.points.size());
    for (const auto& pt : stroke.points)
    {
        AppendPointToInk(ctx, ink, built, stroke, pt);
    }

    if (!ink)
    {
        return nullptr;
    }

    ID2D1Ink* raw = ink.get();
    m_dryInkCache[stroke.id] = std::move(ink);
    return raw;
}

void TileRenderer::DrawPageBase(
    ID2D1DeviceContext3* ctx,
    const VisiblePageRenderInfo& info,
    const ViewportState& vp,
    float zoom,
    float /*dpiScale*/)
{
    const PageLayout& page = m_pages[info.pageIndex];

    // Soft elevation shadow behind the paper.
    const D2D1_RECT_F shadowRect = D2D1::RectF(
        info.leftDip + 2.0f, info.topDip + 3.0f,
        info.leftDip + info.widthDip + 2.0f, info.topDip + info.heightDip + 4.0f);
    ctx->FillRectangle(shadowRect, m_shadowBrush.get());

    // Crisp paper base.
    ctx->FillRectangle(info.pageRect, m_paperBrush.get());

    // Pass 1: Low-res full-page bitmap first (zero white flash).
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

    // Pass 2: Crisp 512x512 tiles at the active scale bucket.
    if (m_activeScaleBucket > 0 && m_lastRasterPixelScale > 0.0f)
    {
        const float tilePixelScale = m_lastRasterPixelScale;
        const uint32_t pageWidthPx = std::max(1u, static_cast<uint32_t>(std::ceil(page.widthPt * tilePixelScale)));
        const uint32_t pageHeightPx = std::max(1u, static_cast<uint32_t>(std::ceil(page.heightPt * tilePixelScale)));
        const uint32_t numTilesX = (pageWidthPx + kTileSizePx - 1) / kTileSizePx;
        const uint32_t numTilesY = (pageHeightPx + kTileSizePx - 1) / kTileSizePx;

        const float pxToDip = zoom / tilePixelScale;

        for (uint32_t ty = 0; ty < numTilesY; ++ty)
        {
            const float tileTopDip = info.topDip + (ty * kTileSizePx) * pxToDip;
            if (tileTopDip > vp.viewportHeightDip)
            {
                break;
            }
            const uint32_t tileHPx = std::min(kTileSizePx, pageHeightPx - ty * kTileSizePx);
            const float tileBottomDip = tileTopDip + tileHPx * pxToDip;
            if (tileBottomDip < 0.0f)
            {
                continue;
            }

            for (uint32_t tx = 0; tx < numTilesX; ++tx)
            {
                const float tileLeftDip = info.leftDip + (tx * kTileSizePx) * pxToDip;
                if (tileLeftDip > vp.viewportWidthDip)
                {
                    break;
                }
                const uint32_t tileWPx = std::min(kTileSizePx, pageWidthPx - tx * kTileSizePx);
                const float tileRightDip = tileLeftDip + tileWPx * pxToDip;
                if (tileRightDip < 0.0f)
                {
                    continue;
                }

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
    if (!m_inkBrush || !m_inkStyle)
    {
        return;
    }

    const bool hasWetOnPage = m_wetActive && m_wetInk &&
        m_wetStroke.pageIndex == info.pageIndex &&
        m_wetStroke.kind == filterKind;

    bool hasDryMatching = false;
    for (const auto& s : info.dryStrokes)
    {
        if (s.kind == filterKind)
        {
            hasDryMatching = true;
            break;
        }
    }

    if (!hasDryMatching && !hasWetOnPage)
    {
        return;
    }

    ctx->PushAxisAlignedClip(info.pageRect, D2D1_ANTIALIAS_MODE_ALIASED);
    ctx->SetTransform(
        D2D1::Matrix3x2F::Scale(zoom, zoom) *
        D2D1::Matrix3x2F::Translation(info.leftDip, info.topDip));

    for (const auto& stroke : info.dryStrokes)
    {
        if (stroke.kind != filterKind)
        {
            continue;
        }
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
        if (!gfx.IsReady())
        {
            return;
        }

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

            auto firstIt = std::lower_bound(
                m_pages.begin(), m_pages.end(), visTopPt,
                [](const PageLayout& p, float y) { return (p.yPt + p.heightPt) < y; });

            const uint32_t firstVisible = (firstIt == m_pages.end())
                ? static_cast<uint32_t>(m_pages.size() - 1)
                : firstIt->pageIndex;

            for (uint32_t p = firstVisible; p < m_pages.size(); ++p)
            {
                const PageLayout& page = m_pages[p];
                if (page.yPt > visBottomPt)
                {
                    break;
                }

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

                if (m_annotationStore)
                {
                    info.dryStrokes = m_annotationStore->GetPageStrokes(p);
                    for (const auto& s : info.dryStrokes)
                    {
                        if (s.kind == InkStrokeKind::Highlighter)
                        {
                            anyVisibleHighlighter = true;
                            break;
                        }
                    }
                }
                if (m_wetActive && m_wetStroke.pageIndex == p && m_wetStroke.kind == InkStrokeKind::Highlighter)
                {
                    anyVisibleHighlighter = true;
                }

                visiblePages.push_back(std::move(info));
            }
        }

        ID2D1DeviceContext3* ctx = gfx.D2DContext();
        bool useMultiplyPath = anyVisibleHighlighter && EnsureHighlighterScratch(gfx);

        if (useMultiplyPath)
        {
            // Pass A: Render document pages into offscreen scratch bitmap.
            ctx->SetTarget(m_hlPageScratch.get());
            ctx->BeginDraw();
            ctx->SetTransform(D2D1::Matrix3x2F::Identity());
            ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            for (const auto& info : visiblePages)
            {
                DrawPageBase(ctx, info, vp, zoom, dpiScale);
            }
            ctx->EndDraw();

            // Pass B: Render freehand highlighter ID2D1Ink strokes into offscreen ink bitmap.
            ctx->SetTarget(m_hlInkScratch.get());
            ctx->BeginDraw();
            ctx->SetTransform(D2D1::Matrix3x2F::Identity());
            ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
            for (const auto& info : visiblePages)
            {
                DrawStrokeList(ctx, info, zoom, InkStrokeKind::Highlighter);
            }
            ctx->EndDraw();

            // Restore swap-chain backbuffer target for final Multiply composite + Pen overlay.
            ctx->SetTarget(gfx.TargetBitmap());
        }

        if (!gfx.BeginDraw())
        {
            return;
        }

        ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        ctx->SetTransform(D2D1::Matrix3x2F::Identity());

        if (useMultiplyPath)
        {
            // Multiply-blend highlighters onto PDF page pixels so black text stays 100% crisp black.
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

        // Draw opaque Pen strokes (dry + wet) and crisp page borders on top.
        for (const auto& info : visiblePages)
        {
            DrawStrokeList(ctx, info, zoom, InkStrokeKind::Pen);
            ctx->DrawRectangle(info.pageRect, m_borderBrush.get(), 1.0f / dpiScale);
        }

        // Subtle eraser radius preview ring while actively dragging an eraser tool.
        if (m_eraserCursorActive && m_eraserBrush)
        {
            const D2D1_ELLIPSE ellipse = D2D1::Ellipse(
                D2D1::Point2F(m_eraserCursorXDip, m_eraserCursorYDip),
                m_eraserCursorRadiusDip,
                m_eraserCursorRadiusDip);
            ctx->DrawEllipse(ellipse, m_eraserBrush.get(), 1.5f);
        }

        gfx.EndDrawAndPresent();
    }

    if (needRescheduleAfterReset)
    {
        ScheduleVisibleTiles(vp, true);
    }
}

} // namespace brink
