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
    float scrollX = 0.0f, scrollY = 0.0f;
    float zoom = 1.333333f;
    float viewportWidthDip = 0.0f, viewportHeightDip = 0.0f;
    float dpiScale = 1.0f;
    bool isInteracting = false, isFastScrolling = false;
};

struct VisiblePageCrop
{
    uint32_t pageIndex = 0;
    PdfRect visiblePt{}; // Visible region of this page in 72-DPI page points
};

class TileRenderer
{
public:
    static constexpr uint32_t kTileSizePx = 512;
    static constexpr uint32_t kLowResMaxDimPx = 384;
    static constexpr size_t kMaxLowResGpuBytes = 32ull * 1024ull * 1024ull;
    static constexpr size_t kMaxTileGpuBytes = 128ull * 1024ull * 1024ull;
    static constexpr uint32_t kSpatialTileKeepRadius = 12;
    static constexpr uint32_t kSpatialLowResKeepRadius = 24;

    explicit TileRenderer(DocumentWorker* worker = nullptr);
    ~TileRenderer() = default;

    void SetCacheBudgets(size_t lowResBytes, size_t tileBytes) noexcept;

    void SetActiveSession(DocumentWorker* worker, AnnotationStore* store, uint64_t docId,
                          const DocumentMetadata& metadata, const LayoutOptions& layout);
    void ClearDocument();

    void SetLayoutOptions(const LayoutOptions& layout);
    LayoutOptions Layout() const noexcept;
    bool IsDiscreteMode() const noexcept { return !Layout().continuousScroll; }
    void SetFullScreen(bool fullScreen);
    bool SetViewportAspect(float aspect);

    void SetDiscreteActivePage(uint32_t pageIndex);
    uint32_t NextSpreadRowPage(uint32_t currentPage) const noexcept;
    uint32_t PrevSpreadRowPage(uint32_t currentPage) const noexcept;

    bool HasDocument() const noexcept;
    uint32_t PageCount() const noexcept;
    float ContentWidthPt() const noexcept;
    float ContentHeightPt() const noexcept;
    float FitWidthZoom(float viewportWidthDip, uint32_t pageIndex = 0) const noexcept;
    float FitPageZoom(float viewportWidthDip, float viewportHeightDip, uint32_t pageIndex = 0) const noexcept;

    uint32_t CurrentPageIndex(const ViewportState& vp) const noexcept;
    float PageTopYDip(uint32_t pageIndex, float zoom) const noexcept;
    float PageCenterYDip(uint32_t pageIndex, float zoom, float viewportHeightDip) const noexcept;
    float MatchFocusYDip(uint32_t pageIndex, float matchMidYPt, float zoom, float viewportHeightDip) const noexcept;
    bool PageRectDip(uint32_t pageIndex, const ViewportState& vp,
                     float& outLeftDip, float& outTopDip, float& outWidthDip, float& outHeightDip) const noexcept;
    std::vector<VisiblePageCrop> VisibleViewportRegions(const ViewportState& vp, float leftInsetDip = 0.0f) const;

    bool HitTestPage(float canvasXDip, float canvasYDip, const ViewportState& vp,
                     uint32_t& outPageIndex, float& outPageXPt, float& outPageYPt) const noexcept;
    bool CanvasDipToPagePt(uint32_t pageIndex, float canvasXDip, float canvasYDip, const ViewportState& vp,
                           float& outPageXPt, float& outPageYPt) const noexcept;

    // Transient UI overlays
    void SetTextSelection(const TextSelectionSpan& selection);
    void ClearTextSelection();
    void SetSearchHighlights(const std::vector<SearchMatch>& matches, int32_t activeIndex);
    void ClearSearchHighlights();
    void SetEditingFreeTextId(uint64_t id) noexcept;
    void SetPreviewHighlightQuads(uint32_t pageIndex, const std::vector<TextQuad>& quads, InkColor color);
    void ClearPreviewHighlightQuads();

    void InvalidatePage(uint32_t pageIndex);
    void InvalidateAllPagesAndSetSizes(const std::vector<PageSize>& newPageSizes);
    void SetPageFormOverlays(uint32_t pageIndex, const std::vector<FormFieldInfo>& fields);
    void ClearFormOverlays();
    void SetEditingFormWidget(uint32_t pageIndex, uint32_t widgetIndex, bool active) noexcept;

    void SetDarkPaperEnabled(bool enabled) noexcept;
    bool DarkPaperEnabled() const noexcept;
    void SetPreviewShape(bool active, const ShapeAnnot& shape);
    void SetSelectedShapeOverlay(bool active, const ShapeAnnot& shape);
    void SetSelectedStrokeOverlay(bool active, const InkStroke& stroke);
    void SetReadAloudHighlight(uint32_t pageIndex, const std::vector<TextQuad>& quads);
    void ClearReadAloudHighlight();

    // Wet ink & eraser cursor
    void BeginWetStroke(GraphicsDevice& gfx, uint32_t pageIndex, InkStrokeKind kind, InkColor color,
                        float baseWidthPt, bool pressureSensitive, const InkPoint& firstPt);
    void AppendWetPoints(GraphicsDevice& gfx, const InkPoint* pts, size_t count);
    InkStroke FinishWetStroke(GraphicsDevice& gfx);
    void CancelWetStroke(GraphicsDevice& gfx);
    void SetEraserCursor(bool active, float xDip, float yDip, float radiusDip) noexcept;

    void OnLowResReady(GraphicsDevice& gfx, LowResResult&& result);
    void OnTileReady(GraphicsDevice& gfx, TileResult&& result);
    size_t ScheduleVisibleTiles(const ViewportState& vp, bool forceExactScale);
    void Render(GraphicsDevice& gfx, const ViewportState& vp);
    void ReleaseGpuResources();

private:
    struct CachedTile   { TileKey key{}; winrt::com_ptr<ID2D1Bitmap1> bitmap; size_t bytes = 0; uint32_t widthPx = 0, heightPx = 0; };
    struct CachedLowRes { uint32_t pageIndex = 0; winrt::com_ptr<ID2D1Bitmap1> bitmap; size_t bytes = 0; };

    struct VisiblePageInfo
    {
        uint32_t pageIndex = 0;
        float leftDip = 0, topDip = 0, widthDip = 0, heightDip = 0;
        D2D1_RECT_F pageRect{};
        bool exactPixelAligned = false;
        std::vector<InkStroke> dryStrokes;
        std::vector<HighlightAnnot> smartHighlights;
        std::vector<FreeTextAnnot> freeTexts;
        std::vector<StickyNoteAnnot> stickyNotes;
        std::vector<ShapeAnnot> shapes;
    };

    float DiscreteMarginPtLocked() const noexcept;
    void RecomputeLayoutLocked();
    void ClearGpuResourcesLocked();
    void ClearTransientOverlaysLocked();
    void FindVisiblePagesLocked(float visTopPt, float visBottomPt, uint32_t& outFirst, uint32_t& outLast) const noexcept;
    void PageLocalOriginPtLocked(uint32_t pageIndex, float& outXPt, float& outYPt) const noexcept;
    void ActiveRowBoundsPtLocked(uint32_t pageIndex, float& outMinX, float& outW, float& outH, float& outRowTopY) const noexcept;
    void EvictLowResLocked();
    void EvictTilesLocked();
    size_t PruneDistantPagesLocked(uint32_t firstVis, uint32_t lastVis);
    void SyncDeviceGenerationLocked(GraphicsDevice& gfx);
    winrt::com_ptr<ID2D1Bitmap1> UploadBitmap(GraphicsDevice& gfx, const PixelBuffer& pixels);
    void EnsureBrushesLocked(GraphicsDevice& gfx);
    IDWriteTextFormat* GetOrCreateTextFormatLocked(float fontSizePt, bool bold, bool italic);
    bool EnsurePageScratchLocked(GraphicsDevice& gfx);
    bool EnsureHighlighterScratchLocked(GraphicsDevice& gfx);
    bool EnsureDarkPaperEffectLocked(GraphicsDevice& gfx);
    void ReleaseScratchLocked();
    ID2D1Ink* GetOrCreateDryInkLocked(ID2D1DeviceContext3* ctx, const InkStroke& stroke);
    void PruneDryInkCacheLocked();
    void AppendPointToInkLocked(ID2D1DeviceContext3* ctx, winrt::com_ptr<ID2D1Ink>& ink,
                                std::vector<InkPoint>& pts, const InkStroke& styleRef, const InkPoint& pt);
    void DrawPageBaseLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info, float zoom, float dpiScale, bool drawShadow);
    void DrawStrokeListLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info, InkStrokeKind filterKind);
    void DrawSmartHighlightsLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info);
    void DrawPageOverlaysLocked(ID2D1DeviceContext3* ctx, const VisiblePageInfo& info, float zoom);

    DocumentWorker* m_worker = nullptr;
    AnnotationStore* m_annotationStore = nullptr;
    mutable std::mutex m_stateMutex;

    size_t m_maxLowResGpuBytes = kMaxLowResGpuBytes;
    size_t m_maxTileGpuBytes = kMaxTileGpuBytes;

    struct RowSpan { uint32_t firstPage = 0, lastPage = 0; float topY = 0.0f, bottomY = 0.0f, minX = 0.0f, maxX = 0.0f; };

    uint64_t m_docId = 0, m_generation = 0, m_deviceGeneration = 0;
    std::vector<PageSize> m_pageSizes;
    std::vector<PageLayout> m_pages;
    std::vector<RowSpan> m_rows;
    LayoutOptions m_layout{};
    uint32_t m_discretePageIndex = 0;
    float m_contentWidthPt = 0.0f, m_contentHeightPt = 0.0f;
    float m_discreteContentWidthPt = 0.0f, m_discreteContentHeightPt = 0.0f;
    float m_discreteRowMinXPt = 0.0f, m_discreteRowTopPt = 0.0f;

    float m_lastRasterPixelScale = 0.0f;
    uint32_t m_activeScaleBucket = 0;

    std::list<CachedLowRes> m_lowResLru;
    std::unordered_map<uint32_t, std::list<CachedLowRes>::iterator> m_lowResMap;
    std::unordered_set<uint32_t> m_lowResPending;
    size_t m_lowResGpuBytes = 0;

    std::list<CachedTile> m_tileLru;
    std::unordered_map<TileKey, std::list<CachedTile>::iterator, TileKeyHash> m_tileMap;
    std::unordered_set<TileKey, TileKeyHash> m_tilePending;
    size_t m_tileGpuBytes = 0;

    std::unordered_map<uint64_t, winrt::com_ptr<ID2D1Ink>> m_dryInkCache;
    uint64_t m_lastStoreRevision = 0;

    TextSelectionSpan m_selection{};
    std::unordered_map<uint32_t, std::vector<std::pair<std::vector<TextQuad>, bool>>> m_searchByPage;
    uint64_t m_editingFreeTextId = 0;
    bool m_hasPreviewHighlight = false;
    uint32_t m_previewHighlightPage = 0;
    std::vector<TextQuad> m_previewHighlightQuads;
    InkColor m_previewHighlightColor{ 1.0f, 0.91f, 0.22f, 0.45f };

    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, PdfRect>>> m_formRectsByPage;
    bool m_hasEditingFormWidget = false;
    uint32_t m_editingFormPage = 0, m_editingFormWidget = 0;

    bool m_darkPaperEnabled = false;
    winrt::com_ptr<ID2D1Effect> m_darkPaperEffect;
    bool m_hasPreviewShape = false;
    ShapeAnnot m_previewShape{};
    bool m_hasSelectedShape = false;
    ShapeAnnot m_selectedShape{};
    bool m_hasSelectedStroke = false;
    InkStroke m_selectedStroke{};
    winrt::com_ptr<ID2D1Ink> m_selectedStrokeInk;
    bool m_hasReadAloudHighlight = false;
    uint32_t m_readAloudPage = 0;
    std::vector<TextQuad> m_readAloudQuads;

    bool m_wetActive = false;
    InkStroke m_wetStroke{};
    winrt::com_ptr<ID2D1Ink> m_wetInk;

    bool m_eraserCursorActive = false;
    float m_eraserCursorXDip = 0, m_eraserCursorYDip = 0, m_eraserCursorRadiusDip = 10.0f;

    ID2D1DeviceContext3* m_brushOwner = nullptr;
    winrt::com_ptr<ID2D1SolidColorBrush> m_solidBrush;
    winrt::com_ptr<ID2D1InkStyle> m_inkStyle;
    winrt::com_ptr<IDWriteFactory> m_dwriteFactory;
    std::unordered_map<uint32_t, winrt::com_ptr<IDWriteTextFormat>> m_textFormatCache;

    winrt::com_ptr<ID2D1Bitmap1> m_hlPageScratch, m_hlInkScratch;
    winrt::com_ptr<ID2D1Effect> m_multiplyBlendEffect;
    uint32_t m_hlScratchWidthPx = 0, m_hlScratchHeightPx = 0;
    float m_hlScratchDpiScale = 0.0f;
};

} // namespace brink
