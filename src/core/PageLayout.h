#pragma once

#include "MarkupTypes.h"

#include <cstdint>
#include <vector>

namespace brink
{

struct PageSize;

struct PageLayout
{
    uint32_t pageIndex = 0;
    float xPt = 0.0f;
    float yPt = 0.0f;
    float widthPt = 612.0f;
    float heightPt = 792.0f;
    uint32_t spreadRow = 0; // Row index (for TwoPageSpread & SinglePageFit)
};

struct DocumentLayoutResult
{
    std::vector<PageLayout> pages;
    float contentWidthPt = 0.0f;
    float contentHeightPt = 0.0f;
    uint32_t rowCount = 0;
};

// Pure-C++ layout calculator shared by TileRenderer and headless unit tests.
class PageLayoutCalculator
{
public:
    static constexpr float kPageGapPt = 16.0f;
    static constexpr float kSpreadGapPt = 12.0f;
    static constexpr float kHorizontalMarginPt = 12.0f;
    static constexpr float kVerticalMarginPt = 18.0f;

    static uint32_t ComputeOptimalMultiColumns(
        uint32_t count, float avgPageW, float avgPageH, float viewportAspect) noexcept;

    static DocumentLayoutResult Compute(
        const std::vector<PageSize>& pageSizes,
        const LayoutOptions& opts);
};

} // namespace brink
