#pragma once

#include "GraphicsDevice.h"
#include "DocumentWorker.h"
#include "AnnotationStore.h"
#include "PageLayout.h"

#include <d2d1_3.h>
#include <dwrite.h>
#include <winrt/base.h>

#include <cstdint>
#include <list>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace brink
{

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

// Manages document layout (Continuous / Single-Page / Two-Page Spread), Pass 1 low-res
// textures, Pass 2 512x512 GPU tile cache (LRU), Direct2D ID2D1Ink wet/dry vector overlay
// (with D2D1_BLEND_MODE_MULTIPLY for freehand & smart /Highlight), text selection & search
// match highlights, /FreeText DirectWrite overlays, and /Text sticky note pin badges.
class TileRenderer
{
public:
    static constexpr uint32_t kTileSizePx = 512;
    static constexpr uint32_t kLowResMaxDimPx = 384;
    static constexpr size_t kMaxLowResGpuBytes = 32ull * 1024ull * 1024ull;  // ~70 low-res previews
    static constexpr size_t kMaxTileGpuBytes = 128ull * 1024ull * 1024ull;   // ~128 crisp 512x512 tiles
    static constexpr uint32_t kSpatialTileKeepRadius = 12;                   // Keep +/-12 crisp pages around viewport
    static constexpr uint32_t kSpatialLowResKeepRadius = 24;                 // Keep +/-24 preview pages around viewport

    explicit TileRenderer(DocumentWorker* worker = nullptr);
    ~TileRenderer() = default;

    void SetAnnotationStore(AnnotationStore* store) noexcept;

    // Atomically switch active tab session (releases GPU tiles of previous tab to keep VRAM lean).
    void SetActiveSession(
        DocumentWorker* worker,
        AnnotationStore* store,
        uint64_t docId,
        const DocumentMetadata& metadata,
        ReadingLayoutMode layoutMode,
        bool twoPageCoverOffset);

    void SetDocument(uint64_t docId, const DocumentMetadata& metadata);
    void ClearDocument();

    void SetLayoutMode(ReadingLayoutMode mode, bool twoPageCoverOffset);
    ReadingLayoutMode LayoutMode() const noexcept;
    bool TwoPageCoverOffset() const noexcept;

    bool HasDocument() const noexcept;
    uint32_t PageCount() const noexcept;
    float ContentWidthPt() const noexcept { return m_contentWidthPt; }
    float ContentHeightPt() const noexcept { return m_contentHeightPt; }
    float FitWidthZoom(float viewportWidthDip) const noexcept;
    float FitPageZoom(float viewportWidthDip, float viewportHeightDip, uint32_t pageIndex) const noexcept;

    // Returns the 0-based page index currently centered in the viewport.
    uint32_t CurrentPageIndex(const ViewportState& vp) const noexcept;
    float PageTopYDip(uint32_t pageIndex, float zoom) const noexcept;
    bool PageRectDip(
        uint32_t pageIndex,
        const ViewportState& vp,
        float& outLeftDip,
        float& outTopDip,
        float& outWidthDip,
        float& outHeightDip) const noexcept;

    // Thread-safe coordinate mapping between SwapChainPanel DIPs and normalized 72-DPI page points.
    bool HitTestPage(
        float canvasXDip,
        float canvasYDip,
        const ViewportState& vp,
        uint32_t& outPageIndex,
        float& outPageXPt,
        float& outPageYPt) const noexcept;

    bool CanvasDipToPagePt(
        uint32_t pageIndex,
        float canvasXDip,
        float canvasYDip,
        const ViewportState& vp,
        float& outPageXPt,
        float& outPageYPt) const noexcept;

    // Transient UI overlays (selection, smart-highlight preview, search matches, inline editing).
    void SetTextSelection(const TextSelectionSpan& selection);
    void ClearTextSelection();
    void SetSearchHighlights(const std::vector<SearchMatch>& matches, int32_t activeIndex);
    void ClearSearchHighlights();
    void SetEditingFreeTextId(uint64_t id) noexcept;
    void SetPreviewHighlightQuads(uint32_t pageIndex, const std::vector<TextQuad>& quads, InkColor color);
    void ClearPreviewHighlightQuads();

    // Milestone 4: Targeted invalidation & subtle AcroForm field hints
    void InvalidatePage(uint32_t pageIndex);
    void InvalidateAllPagesAndSetSizes(const std::vector<PageSize>& newPageSizes);
    void SetPageFormOverlays(uint32_t pageIndex, const std::vector<FormFieldInfo>& fields);
    void ClearFormOverlays();
    void SetEditingFormWidget(uint32_t pageIndex, uint32_t widgetIndex, bool active) noexcept;

    // Milestone 5: Dark paper GPU effect, Vector Shapes, Read Aloud highlight
    void SetDarkPaperEnabled(bool enabled) noexcept;
    bool DarkPaperEnabled() const noexcept;
    void SetPreviewShape(bool active, const ShapeAnnot& shape);
    void SetReadAloudHighlight(uint32_t pageIndex, const std::vector<TextQuad>& quads);
    void ClearReadAloudHighlight();

    // Live wet-ink streaming API (callable from Thread 3 independent input or UI thread).
    void BeginWetStroke(
        GraphicsDevice& gfx,
        uint32_t pageIndex,
        InkStrokeKind kind,
        InkColor color,
        float baseWidthPt,
        bool pressureSensitive,
        const InkPoint& firstPt);

    void AppendWetPoints(
        GraphicsDevice& gfx,
        const InkPoint* pts,
        size_t count);

    InkStroke FinishWetStroke(GraphicsDevice& gfx);
    void CancelWetStroke(GraphicsDevice& gfx);
    bool HasActiveWetStroke() const noexcept;

    // Lightweight visual ring shown only while actively dragging an eraser tool.
    void SetEraserCursor(bool active, float xDip, float yDip, float radiusDip) noexcept;

    // Upload completed bitmaps from DocumentWorker onto the GPU.
    void OnLowResReady(GraphicsDevice& gfx, LowResResult&& result);
    void OnTileReady(GraphicsDevice& gfx, TileResult&& result);

    // Request Pass 1 + Pass 2 tiles for the current viewport (respecting gesture isolation).
    size_t ScheduleVisibleTiles(const ViewportState& vp, bool forceExactScale);

    // Event-driven render pass onto the GraphicsDevice's Direct2D context (thread-safe).
    void Render(GraphicsDevice& gfx, const ViewportState& vp);

    // Release all GPU textures and D2D ink caches (e.g. on device reset, minimize, or tab switch).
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

    struct VisiblePageRenderInfo
    {
        uint32_t pageIndex = 0;
        float leftDip = 0.0f;
        float topDip = 0.0f;
        float widthDip = 0.0f;
        float heightDip = 0.0f;
        D2D1_RECT_F pageRect{};
        bool exactPixelAligned = false;
        std::vector<InkStroke> dryStrokes;
        std::vector<HighlightAnnot> smartHighlights;
        std::vector<FreeTextAnnot> freeTexts;
        std::vector<StickyNoteAnnot> stickyNotes;
        std::vector<ShapeAnnot> shapes;
    };

    void RecomputeLayoutLocked();
    void ResetCachesLocked(bool keepDocument);
    void FindVisiblePagesLocked(float visTopPt, float visBottomPt, uint32_t& outFirst, uint32_t& outLast) const noexcept;
    void EvictLowResCacheIfNeeded();
    void EvictTileCacheIfNeeded();
    size_t PruneDistantPages(uint32_t firstVisible, uint32_t lastVisible);
    void SyncDeviceGeneration(GraphicsDevice& gfx);
    winrt::com_ptr<ID2D1Bitmap1> UploadBitmap(GraphicsDevice& gfx, const PixelBuffer& pixels);
    void EnsureBrushes(GraphicsDevice& gfx);
    bool EnsureDirectWrite();
    IDWriteTextFormat* GetOrCreateTextFormat(float fontSizePt, bool bold, bool italic);
    bool EnsurePageScratch(GraphicsDevice& gfx);
    bool EnsureHighlighterScratch(GraphicsDevice& gfx);
    void ReleaseHighlighterScratch();

    ID2D1Ink* GetOrCreateDryInk(ID2D1DeviceContext3* ctx, const InkStroke& stroke);
    void PruneDryInkCacheIfNeeded();
    void AppendPointToInk(
        ID2D1DeviceContext3* ctx,
        winrt::com_ptr<ID2D1Ink>& ink,
        std::vector<InkPoint>& points,
        const InkStroke& styleRef,
        const InkPoint& pt);
    void DrawPageBase(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        const ViewportState& vp,
        float zoom,
        float dpiScale,
        bool drawShadow = true);
    void DrawStrokeList(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        float zoom,
        InkStrokeKind filterKind);
    void DrawSmartHighlights(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        float zoom);
    void DrawSelectionAndSearch(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        float zoom);
    void DrawFreeTextsAndNotes(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        float zoom);
    void DrawFormFieldHints(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        float zoom);
    void DrawShapes(
        ID2D1DeviceContext3* ctx,
        const VisiblePageRenderInfo& info,
        float zoom);
    bool EnsureDarkPaperEffect(GraphicsDevice& gfx);

    DocumentWorker* m_worker = nullptr;
    AnnotationStore* m_annotationStore = nullptr;
    mutable std::mutex m_stateMutex;

    uint64_t m_docId = 0;
    uint64_t m_generation = 0;
    uint64_t m_deviceGeneration = 0;

    std::vector<PageSize> m_pageSizes;
    std::vector<PageLayout> m_pages;
    ReadingLayoutMode m_layoutMode = ReadingLayoutMode::Continuous;
    bool m_twoPageCoverOffset = true;
    float m_contentWidthPt = 0.0f;
    float m_contentHeightPt = 0.0f;

    float m_lastRasterPixelScale = 0.0f;
    uint32_t m_activeScaleBucket = 0;

    // Pass 1: Low-res full-page cache (LRU, dedicated 32 MB budget)
    std::list<CachedLowRes> m_lowResLru;
    std::unordered_map<uint32_t, std::list<CachedLowRes>::iterator> m_lowResMap;
    std::unordered_set<uint32_t> m_lowResPending;
    size_t m_lowResGpuBytes = 0;

    // Pass 2: 512x512 crisp tile cache (LRU, dedicated 128 MB budget)
    std::list<CachedTile> m_tileLru;
    std::unordered_map<TileKey, std::list<CachedTile>::iterator, TileKeyHash> m_tileMap;
    std::unordered_set<TileKey, TileKeyHash> m_tilePending;
    size_t m_tileGpuBytes = 0;

    // Dry ink GPU geometry cache (keyed by stroke.id, lives in 72-DPI page space)
    std::unordered_map<uint64_t, winrt::com_ptr<ID2D1Ink>> m_dryInkCache;
    uint64_t m_lastStoreRevision = 0;

    // Transient UI overlays
    TextSelectionSpan m_selection{};
    std::unordered_map<uint32_t, std::vector<std::pair<std::vector<TextQuad>, bool>>> m_searchByPage;
    uint64_t m_editingFreeTextId = 0;
    bool m_hasPreviewHighlight = false;
    uint32_t m_previewHighlightPage = 0;
    std::vector<TextQuad> m_previewHighlightQuads;
    InkColor m_previewHighlightColor{ 1.0f, 0.91f, 0.22f, 0.45f };

    // Subtle AcroForm editable-field highlight rectangles (populated strictly for pages with widgets)
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, PdfRect>>> m_formRectsByPage;
    bool m_hasEditingFormWidget = false;
    uint32_t m_editingFormPage = 0;
    uint32_t m_editingFormWidget = 0;

    // Milestone 5: Dark paper, live shape preview, Read Aloud sentence highlight
    bool m_darkPaperEnabled = false;
    winrt::com_ptr<ID2D1Effect> m_darkPaperEffect;
    bool m_hasPreviewShape = false;
    ShapeAnnot m_previewShape{};
    bool m_hasReadAloudHighlight = false;
    uint32_t m_readAloudPage = 0;
    std::vector<TextQuad> m_readAloudQuads;

    // Active wet ink stroke
    bool m_wetActive = false;
    InkStroke m_wetStroke{};
    winrt::com_ptr<ID2D1Ink> m_wetInk;

    // Eraser visual cursor
    bool m_eraserCursorActive = false;
    float m_eraserCursorXDip = 0.0f;
    float m_eraserCursorYDip = 0.0f;
    float m_eraserCursorRadiusDip = 10.0f;

    // Reusable Direct2D brushes & ink style
    ID2D1DeviceContext3* m_brushOwner = nullptr;
    winrt::com_ptr<ID2D1SolidColorBrush> m_paperBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_shadowBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_borderBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_inkBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_eraserBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_selectionBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_searchBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_searchActiveBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_formFillBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_formBorderBrush;
    winrt::com_ptr<ID2D1SolidColorBrush> m_readAloudBrush;
    winrt::com_ptr<ID2D1InkStyle> m_inkStyle;

    // Lazily created DirectWrite factory + cached text formats (only if a visible page has /FreeText)
    winrt::com_ptr<IDWriteFactory> m_dwriteFactory;
    std::unordered_map<uint32_t, winrt::com_ptr<IDWriteTextFormat>> m_textFormatCache;

    // Lazily allocated offscreen scratch bitmaps + CLSID_D2D1Blend (D2D1_BLEND_MODE_MULTIPLY)
    winrt::com_ptr<ID2D1Bitmap1> m_hlPageScratch;
    winrt::com_ptr<ID2D1Bitmap1> m_hlInkScratch;
    winrt::com_ptr<ID2D1Effect> m_multiplyBlendEffect;
    uint32_t m_hlScratchWidthPx = 0;
    uint32_t m_hlScratchHeightPx = 0;
    float m_hlScratchDpiScale = 0.0f;
};

} // namespace brink
