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

} // namespace

TileRenderer::TileRenderer(DocumentWorker& worker)
    : m_worker(worker)
{
}

void TileRenderer::SetDocument(uint64_t docId, const DocumentMetadata& metadata)
{
    ClearDocument();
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
    m_docId = 0;
    m_pages.clear();
    m_contentWidthPt = 0.0f;
    m_contentHeightPt = 0.0f;
    m_lastRasterPixelScale = 0.0f;
    m_activeScaleBucket = 0;
    ReleaseGpuResources();
}

void TileRenderer::ReleaseGpuResources()
{
    m_lowResLru.clear();
    m_lowResMap.clear();
    m_lowResPending.clear();
    m_lowResGpuBytes = 0;
    m_tileLru.clear();
    m_tileMap.clear();
    m_tilePending.clear();
    m_tileGpuBytes = 0;

    m_brushOwner = nullptr;
    m_paperBrush = nullptr;
    m_shadowBrush = nullptr;
    m_borderBrush = nullptr;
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
    if (pageIndex >= m_pages.size())
    {
        return 0.0f;
    }
    return std::max(0.0f, (m_pages[pageIndex].yPt - kPageGapPt * 0.5f) * zoom);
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
        ReleaseGpuResources();
        m_lastRasterPixelScale = 0.0f;
        m_activeScaleBucket = 0;
        m_deviceGeneration = gen;
    }
}

void TileRenderer::OnLowResReady(GraphicsDevice& gfx, LowResResult&& result)
{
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
    // First prefer evicting tiles from stale zoom scale buckets so zoom changes stay lean.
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

    // Then evict least-recently-used crisp tiles from off-screen pages.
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
    // Spatial distance-window pruning (event-driven on settle, zero background timers / 0% idle CPU):
    // Immediately frees crisp tiles & low-res previews from random checkpoint pages far away
    // while keeping a fast local reading window around the current viewport.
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
    if (m_pages.empty() || vp.viewportWidthDip <= 0.0f || vp.viewportHeightDip <= 0.0f)
    {
        return 0;
    }

    const float zoom = std::max(0.05f, vp.zoom);
    const float pixelScale = zoom * std::max(1.0f, vp.dpiScale);

    // Find visible page range in document coordinates.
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

    // Inform DocumentWorker of the active visible range so stale jobs from fast flings are culled in O(1).
    m_worker.UpdateVisiblePageRange(firstVisible, lastVisible);

    // Prune pending flags for pages culled outside the active window so scrolling back later always re-requests them.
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

    // Pass 1: Always ensure low-res full-page textures exist for visible + 2 prefetch pages.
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

    // Gesture Isolation:
    // - During active pinch-to-zoom (scale changing), defer Pass 2 tiles until scale diverges > 20% or settles.
    // - During high-speed flings (isFastScrolling), defer Pass 2 tiles so 120Hz stays effortless with minimal CPU.
    // - During calm/slow page-to-page scrolling at the SAME zoom scale, schedule crisp tiles immediately
    //   and prefetch +/-1 adjacent page so consecutive pages glide in already 100% razor-sharp!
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
        // On scale change OR settled viewport, bump generation and clear stale pending flags
        // so every missing visible crisp tile is guaranteed to be rasterized cleanly.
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

    // Visible pages first (highest priority).
    for (uint32_t p = firstVisible; p <= lastVisible; ++p)
    {
        schedulePageTiles(p, false, RenderPriority::VisibleTile);
    }

    // Zero-blur adjacent page prefetch (next & previous page at lower Prefetch priority)
    // whenever we are reading calmly or settled at reasonable zoom (<= 2.5x pixel scale).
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
    if (m_brushOwner == ctx && m_paperBrush)
    {
        return;
    }

    m_brushOwner = ctx;
    ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), m_paperBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.14f), m_shadowBrush.put());
    ctx->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f), m_borderBrush.put());
}

void TileRenderer::Render(GraphicsDevice& gfx, const ViewportState& vp)
{
    if (!gfx.BeginDraw())
    {
        return;
    }

    const bool deviceReset = (m_deviceGeneration != gfx.DeviceGeneration());
    SyncDeviceGeneration(gfx);
    if (deviceReset && HasDocument())
    {
        ScheduleVisibleTiles(vp, true);
    }

    ID2D1DeviceContext3* ctx = gfx.D2DContext();
    EnsureBrushes(gfx);

    // Clear with transparent so the Mica Alt backdrop subtly shines around the document canvas,
    // or a subtle neutral tint. Transparent lets WinUI Mica Alt show cleanly!
    ctx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    ctx->SetTransform(D2D1::Matrix3x2F::Identity());

    if (!m_pages.empty())
    {
        const float zoom = std::max(0.05f, vp.zoom);
        const float dpiScale = std::max(1.0f, vp.dpiScale);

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

            const float leftDip = snapDip(page.xPt * zoom - vp.scrollX);
            const float topDip = snapDip(page.yPt * zoom - vp.scrollY);
            const float widthDip = page.widthPt * zoom;
            const float heightDip = page.heightPt * zoom;
            const D2D1_RECT_F pageRect = D2D1::RectF(leftDip, topDip, leftDip + widthDip, topDip + heightDip);

            // Soft elevation shadow behind the paper.
            const D2D1_RECT_F shadowRect = D2D1::RectF(
                leftDip + 2.0f, topDip + 3.0f, leftDip + widthDip + 2.0f, topDip + heightDip + 4.0f);
            ctx->FillRectangle(shadowRect, m_shadowBrush.get());

            // Crisp paper base.
            ctx->FillRectangle(pageRect, m_paperBrush.get());

            // Pass 1: Draw low-res full-page bitmap first (zero white flash).
            auto lowIt = m_lowResMap.find(p);
            if (lowIt != m_lowResMap.end() && lowIt->second->bitmap)
            {
                m_lowResLru.splice(m_lowResLru.begin(), m_lowResLru, lowIt->second);
                ctx->DrawBitmap(
                    lowIt->second->bitmap.get(),
                    pageRect,
                    1.0f,
                    D2D1_INTERPOLATION_MODE_LINEAR);
            }

            // Pass 2: Draw crisp 512x512 tiles at the active scale bucket.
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
                    const float tileTopDip = topDip + (ty * kTileSizePx) * pxToDip;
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
                        const float tileLeftDip = leftDip + (tx * kTileSizePx) * pxToDip;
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

                        TileKey key{ p, m_activeScaleBucket, static_cast<uint16_t>(tx), static_cast<uint16_t>(ty) };
                        auto tileIt = m_tileMap.find(key);
                        if (tileIt != m_tileMap.end() && tileIt->second->bitmap)
                        {
                            m_tileLru.splice(m_tileLru.begin(), m_tileLru, tileIt->second);
                            const D2D1_RECT_F destRect = D2D1::RectF(
                                tileLeftDip,
                                tileTopDip,
                                std::min(tileRightDip, pageRect.right),
                                std::min(tileBottomDip, pageRect.bottom));

                            // Fast hardware bilinear during 120Hz gestures; exact 1:1 nearest or high-quality cubic when settled.
                            const D2D1_INTERPOLATION_MODE interp = exactPixelAligned
                                ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                                : (vp.isInteracting
                                    ? D2D1_INTERPOLATION_MODE_LINEAR
                                    : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);

                            ctx->DrawBitmap(tileIt->second->bitmap.get(), destRect, 1.0f, interp);
                        }
                    }
                }
            }

            // Hairline page border.
            ctx->DrawRectangle(pageRect, m_borderBrush.get(), 1.0f / dpiScale);
        }
    }

    gfx.EndDrawAndPresent();
}

} // namespace brink
