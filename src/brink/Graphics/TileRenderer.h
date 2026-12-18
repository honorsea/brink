#pragma once

#include "GraphicsDevice.h"
#include "DocumentWorker.h"

#include <d2d1_3.h>
#include <winrt/base.h>

#include <cstdint>
#include <list>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace brink
{

struct PageLayout
{
    uint32_t pageIndex = 0;
    float xPt = 0.0f;
    float yPt = 0.0f;
    float widthPt = 612.0f;
    float heightPt = 792.0f;
};

struct ViewportState
{
    float scrollX = 0.0f;        // Scaled DIPs
    float scrollY = 0.0f;        // Scaled DIPs
    float zoom = 1.333333f;      // DIPs per 72-DPI PDF point (1.3333 = 100% at 96 DPI)
    float viewportWidthDip = 0.0f;
    float viewportHeightDip = 0.0f;
    float dpiScale = 1.0f;
    bool isInteracting = false;   // True during active pinch/pan/inertia gesture
    bool isFastScrolling = false; // True during high-speed fling (defers Pass 2 crisp tiles)
};

// Manages document layout, Pass 1 low-res page textures, Pass 2 512x512 GPU tile cache (LRU),
// and strictly event-driven Direct2D rendering.
class TileRenderer
{
public:
    static constexpr uint32_t kTileSizePx = 512;
    static constexpr uint32_t kLowResMaxDimPx = 384;
    // Balanced RAM-for-CPU budgets + spatial distance-window pruning:
    // - Keeps +/-12 crisp pages in VRAM so local back-and-forth reading has 0% re-rasterization
    //   and adjacent pages prefetch razor-sharp before entering the viewport.
    // - Still frees distant random checkpoint pages immediately on settle with 0% idle CPU.
    static constexpr size_t kMaxLowResGpuBytes = 32ull * 1024ull * 1024ull;  // ~70 low-res previews
    static constexpr size_t kMaxTileGpuBytes = 128ull * 1024ull * 1024ull;   // ~128 crisp 512x512 tiles
    static constexpr uint32_t kSpatialTileKeepRadius = 12;                   // Keep +/-12 crisp pages around viewport
    static constexpr uint32_t kSpatialLowResKeepRadius = 24;                 // Keep +/-24 preview pages around viewport
    static constexpr float kPageGapPt = 16.0f;
    static constexpr float kHorizontalMarginPt = 24.0f;
    static constexpr float kVerticalMarginPt = 24.0f;

    explicit TileRenderer(DocumentWorker& worker);
    ~TileRenderer() = default;

    void SetDocument(uint64_t docId, const DocumentMetadata& metadata);
    void ClearDocument();

    bool HasDocument() const noexcept { return !m_pages.empty(); }
    uint32_t PageCount() const noexcept { return static_cast<uint32_t>(m_pages.size()); }
    float ContentWidthPt() const noexcept { return m_contentWidthPt; }
    float ContentHeightPt() const noexcept { return m_contentHeightPt; }
    float FitWidthZoom(float viewportWidthDip) const noexcept;

    // Returns the 0-based page index currently centered in the viewport.
    uint32_t CurrentPageIndex(const ViewportState& vp) const noexcept;
    float PageTopYDip(uint32_t pageIndex, float zoom) const noexcept;

    // Upload completed bitmaps from DocumentWorker onto the GPU.
    void OnLowResReady(GraphicsDevice& gfx, LowResResult&& result);
    void OnTileReady(GraphicsDevice& gfx, TileResult&& result);

    // Request Pass 1 + Pass 2 tiles for the current viewport (respecting gesture isolation).
    // Returns bytes freed by spatial-window pruning (caller may call GraphicsDevice::Trim() if large).
    size_t ScheduleVisibleTiles(const ViewportState& vp, bool forceExactScale);

    // Event-driven render pass onto the GraphicsDevice's Direct2D context.
    void Render(GraphicsDevice& gfx, const ViewportState& vp);

    // Release all GPU textures (e.g. on device reset or background tab switch).
    void ReleaseGpuResources();

    size_t GpuCacheBytes() const noexcept { return m_lowResGpuBytes + m_tileGpuBytes; }

private:
    struct CachedTile
    {
        TileKey key{};
        winrt::com_ptr<ID2D1Bitmap1> bitmap;
        size_t bytes = 0;
        uint32_t widthPx = 0;
        uint32_t heightPx = 0;
    };

    struct CachedLowRes
    {
        uint32_t pageIndex = 0;
        winrt::com_ptr<ID2D1Bitmap1> bitmap;
        size_t bytes = 0;
    };

    void EvictLowResCacheIfNeeded();
    void EvictTileCacheIfNeeded();
    size_t PruneDistantPages(uint32_t firstVisible, uint32_t lastVisible);
    void SyncDeviceGeneration(GraphicsDevice& gfx);
    winrt::com_ptr<ID2D1Bitmap1> UploadBitmap(GraphicsDevice& gfx, const PixelBuffer& pixels);
    void EnsureBrushes(GraphicsDevice& gfx);

    DocumentWorker& m_worker;
    uint64_t m_docId = 0;
    uint64_t m_generation = 0;
    uint64_t m_deviceGeneration = 0;

    std::vector<PageLayout> m_pages;
    float m_contentWidthPt = 0.0f;
    float m_contentHeightPt = 0.0f;

    float m_lastRasterPixelScale = 0.0f;
    uint32_t m_activeScaleBucket = 0;

    // Pass 1: Low-res full-page cache (LRU, dedicated 40 MB budget)
    std::list<CachedLowRes> m_lowResLru;
    std::unordered_map<uint32_t, std::list<CachedLowRes>::iterator> m_lowResMap;
    std::unordered_set<uint32_t> m_lowResPending;
    size_t m_lowResGpuBytes = 0;

    // Pass 2: 512x512 crisp tile cache (LRU, dedicated 160 MB budget)
    std::list<CachedTile> m_tileLru;
    std::unordered_map<TileKey, std::list<CachedTile>::iterator, TileKeyHash> m_tileMap;
    std::unordered_set<TileKey, TileKeyHash> m_tilePending;
    size_t m_tileGpuBytes = 0;

    // Reusable Direct2D brushes (invalidated on device reset)
    ID2D1DeviceContext3* m_brushOwner = nullptr;
    winrt::com_ptr<ID2D1SolidColorBrush> m_paperBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_shadowBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_borderBrush;
};

} // namespace brink
