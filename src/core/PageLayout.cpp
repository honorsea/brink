#include "PageLayout.h"
#include "IDocumentEngine.h"

#include <algorithm>

namespace brink
{

DocumentLayoutResult PageLayoutCalculator::Compute(
    const std::vector<PageSize>& pageSizes,
    ReadingLayoutMode mode,
    bool twoPageCoverOffset)
{
    DocumentLayoutResult out{};
    const uint32_t count = static_cast<uint32_t>(pageSizes.size());
    if (count == 0)
    {
        return out;
    }

    out.pages.reserve(count);

    if (mode == ReadingLayoutMode::Continuous || mode == ReadingLayoutMode::SinglePageFit)
    {
        float maxWidth = 0.0f;
        for (const auto& ps : pageSizes)
        {
            maxWidth = std::max(maxWidth, ps.widthPt);
        }
        out.contentWidthPt = maxWidth + 2.0f * kHorizontalMarginPt;

        float cursorY = kVerticalMarginPt;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& ps = pageSizes[i];
            PageLayout p{};
            p.pageIndex = i;
            p.widthPt = ps.widthPt;
            p.heightPt = ps.heightPt;
            p.xPt = (out.contentWidthPt - ps.widthPt) * 0.5f;
            p.yPt = cursorY;
            p.spreadRow = i;
            out.pages.push_back(p);
            cursorY += ps.heightPt + kPageGapPt;
        }
        out.contentHeightPt = cursorY - kPageGapPt + kVerticalMarginPt;
        out.rowCount = count;
        return out;
    }

    // TwoPageSpread (book spread with optional solo cover page 0).
    struct RowSpec
    {
        uint32_t first = 0;
        uint32_t count = 1;
        float rowWidthPt = 0.0f;
        float rowHeightPt = 0.0f;
    };

    std::vector<RowSpec> rows;
    rows.reserve((count / 2) + 2);

    float maxRowWidthPt = 0.0f;
    uint32_t idx = 0;
    while (idx < count)
    {
        RowSpec row{};
        row.first = idx;
        const bool isSoloCover = (twoPageCoverOffset && idx == 0);
        if (isSoloCover || idx + 1 >= count)
        {
            row.count = 1;
            row.rowWidthPt = pageSizes[idx].widthPt;
            row.rowHeightPt = pageSizes[idx].heightPt;
            idx += 1;
        }
        else
        {
            row.count = 2;
            row.rowWidthPt = pageSizes[idx].widthPt + kSpreadGapPt + pageSizes[idx + 1].widthPt;
            row.rowHeightPt = std::max(pageSizes[idx].heightPt, pageSizes[idx + 1].heightPt);
            idx += 2;
        }
        maxRowWidthPt = std::max(maxRowWidthPt, row.rowWidthPt);
        rows.push_back(row);
    }

    out.contentWidthPt = maxRowWidthPt + 2.0f * kHorizontalMarginPt;
    out.rowCount = static_cast<uint32_t>(rows.size());

    float cursorY = kVerticalMarginPt;
    for (uint32_t r = 0; r < rows.size(); ++r)
    {
        const RowSpec& row = rows[r];
        const float startX = (out.contentWidthPt - row.rowWidthPt) * 0.5f;

        if (row.count == 1)
        {
            const auto& ps = pageSizes[row.first];
            PageLayout p{};
            p.pageIndex = row.first;
            p.widthPt = ps.widthPt;
            p.heightPt = ps.heightPt;
            p.xPt = startX;
            p.yPt = cursorY;
            p.spreadRow = r;
            out.pages.push_back(p);
        }
        else
        {
            const auto& left = pageSizes[row.first];
            const auto& right = pageSizes[row.first + 1];

            PageLayout lp{};
            lp.pageIndex = row.first;
            lp.widthPt = left.widthPt;
            lp.heightPt = left.heightPt;
            lp.xPt = startX;
            lp.yPt = cursorY + (row.rowHeightPt - left.heightPt) * 0.5f;
            lp.spreadRow = r;
            out.pages.push_back(lp);

            PageLayout rp{};
            rp.pageIndex = row.first + 1;
            rp.widthPt = right.widthPt;
            rp.heightPt = right.heightPt;
            rp.xPt = startX + left.widthPt + kSpreadGapPt;
            rp.yPt = cursorY + (row.rowHeightPt - right.heightPt) * 0.5f;
            rp.spreadRow = r;
            out.pages.push_back(rp);
        }

        cursorY += row.rowHeightPt + kPageGapPt;
    }

    out.contentHeightPt = cursorY - kPageGapPt + kVerticalMarginPt;
    return out;
}

} // namespace brink
