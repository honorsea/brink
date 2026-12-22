#include "PageLayout.h"
#include "IDocumentEngine.h"

#include <algorithm>
#include <cmath>

namespace brink
{

namespace
{

bool IsLandscape(const PageSize& ps) noexcept
{
    return ps.widthPt > ps.heightPt + 1.0f;
}

} // namespace

uint32_t PageLayoutCalculator::ComputeOptimalMultiColumns(
    uint32_t count, float avgPageW, float avgPageH, float viewportAspect) noexcept
{
    count = std::clamp(count, 1u, 16u);
    if (count <= 1) return 1;
    const float pw = std::max(1.0f, avgPageW);
    const float ph = std::max(1.0f, avgPageH);
    const float va = std::clamp(viewportAspect, 0.35f, 4.0f);

    uint32_t bestCols = 1;
    float bestScore = -1.0f;
    for (uint32_t c = 1; c <= count; ++c)
    {
        const uint32_t r = (count + c - 1) / c;
        const float gw = c * pw + static_cast<float>(c - 1) * kSpreadGapPt;
        const float gh = r * ph + static_cast<float>(r - 1) * kSpreadGapPt;
        const float fitScale = std::min(va / gw, 1.0f / gh);
        // Tiny preference for filling rows evenly when scale is nearly tied.
        const float fillPenalty = 1.0f - 0.015f * static_cast<float>(c * r - count) / static_cast<float>(count);
        const float score = fitScale * fillPenalty;
        if (score > bestScore)
        {
            bestScore = score;
            bestCols = c;
        }
    }
    return bestCols;
}

DocumentLayoutResult PageLayoutCalculator::Compute(
    const std::vector<PageSize>& pageSizes,
    const LayoutOptions& opts)
{
    DocumentLayoutResult out{};
    const uint32_t count = static_cast<uint32_t>(pageSizes.size());
    if (count == 0) return out;

    const float hMargin = opts.fullScreen ? 0.0f : kHorizontalMarginPt;
    const float vMargin = opts.fullScreen ? 0.0f : kVerticalMarginPt;
    out.pages.reserve(count);

    // 1. Single page column
    if (opts.pageMode == PageViewMode::SinglePage)
    {
        float maxW = 0.0f;
        for (const auto& ps : pageSizes) maxW = std::max(maxW, ps.widthPt);
        out.contentWidthPt = maxW + 2.0f * hMargin;

        float cursorY = vMargin;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& ps = pageSizes[i];
            out.pages.push_back({ i, (out.contentWidthPt - ps.widthPt) * 0.5f, cursorY, ps.widthPt, ps.heightPt, i });
            cursorY += ps.heightPt + kPageGapPt;
        }
        out.contentHeightPt = cursorY - kPageGapPt + vMargin;
        out.rowCount = count;
        return out;
    }

    // 2. Two-page view (both landscape => stacked vertically; otherwise => side-by-side)
    if (opts.pageMode == PageViewMode::TwoPage)
    {
        struct PairRow
        {
            uint32_t first = 0, n = 1;
            bool stacked = false;
            float w = 0.0f, h = 0.0f;
        };
        std::vector<PairRow> rows;
        rows.reserve((count / 2) + 2);

        float maxRowW = 0.0f;
        for (uint32_t idx = 0; idx < count; )
        {
            PairRow row{};
            row.first = idx;
            const bool solo = (opts.twoPageCoverOffset && idx == 0) || (idx + 1 >= count);
            if (solo)
            {
                row.n = 1;
                row.w = pageSizes[idx].widthPt;
                row.h = pageSizes[idx].heightPt;
                idx += 1;
            }
            else
            {
                const auto& a = pageSizes[idx];
                const auto& b = pageSizes[idx + 1];
                row.n = 2;
                row.stacked = IsLandscape(a) && IsLandscape(b);
                if (row.stacked)
                {
                    row.w = std::max(a.widthPt, b.widthPt);
                    row.h = a.heightPt + kSpreadGapPt + b.heightPt;
                }
                else
                {
                    row.w = a.widthPt + kSpreadGapPt + b.widthPt;
                    row.h = std::max(a.heightPt, b.heightPt);
                }
                idx += 2;
            }
            maxRowW = std::max(maxRowW, row.w);
            rows.push_back(row);
        }

        out.contentWidthPt = maxRowW + 2.0f * hMargin;
        out.rowCount = static_cast<uint32_t>(rows.size());

        float cursorY = vMargin;
        for (uint32_t r = 0; r < rows.size(); ++r)
        {
            const auto& row = rows[r];
            const float startX = (out.contentWidthPt - row.w) * 0.5f;
            if (row.n == 1)
            {
                const auto& ps = pageSizes[row.first];
                out.pages.push_back({ row.first, startX, cursorY, ps.widthPt, ps.heightPt, r });
            }
            else if (row.stacked)
            {
                const auto& top = pageSizes[row.first];
                const auto& bot = pageSizes[row.first + 1];
                out.pages.push_back({ row.first, (out.contentWidthPt - top.widthPt) * 0.5f, cursorY, top.widthPt, top.heightPt, r });
                out.pages.push_back({ row.first + 1, (out.contentWidthPt - bot.widthPt) * 0.5f, cursorY + top.heightPt + kSpreadGapPt, bot.widthPt, bot.heightPt, r });
            }
            else
            {
                const auto& l = pageSizes[row.first];
                const auto& rt = pageSizes[row.first + 1];
                out.pages.push_back({ row.first, startX, cursorY + (row.h - l.heightPt) * 0.5f, l.widthPt, l.heightPt, r });
                out.pages.push_back({ row.first + 1, startX + l.widthPt + kSpreadGapPt, cursorY + (row.h - rt.heightPt) * 0.5f, rt.widthPt, rt.heightPt, r });
            }
            cursorY += row.h + kPageGapPt;
        }
        out.contentHeightPt = cursorY - kPageGapPt + vMargin;
        return out;
    }

    // 3. Multi-page grid (user-specified N simultaneous pages, optimal cols for viewport aspect)
    const uint32_t groupN = std::clamp(opts.multiPageCount, 2u, 16u);
    float sumW = 0.0f, sumH = 0.0f;
    const uint32_t sampleN = std::min(count, 24u);
    for (uint32_t i = 0; i < sampleN; ++i) { sumW += pageSizes[i].widthPt; sumH += pageSizes[i].heightPt; }
    const uint32_t cols = ComputeOptimalMultiColumns(groupN, sumW / sampleN, sumH / sampleN, opts.viewportAspect);

    struct SubRow { uint32_t first = 0, n = 0, groupIdx = 0; float w = 0.0f, h = 0.0f; };
    std::vector<SubRow> subRows;
    float maxRowW = 0.0f;
    uint32_t groupIdx = 0;
    for (uint32_t gStart = 0; gStart < count; gStart += groupN, ++groupIdx)
    {
        const uint32_t gEnd = std::min(count, gStart + groupN);
        for (uint32_t rStart = gStart; rStart < gEnd; rStart += cols)
        {
            const uint32_t rEnd = std::min(gEnd, rStart + cols);
            SubRow sr{ rStart, rEnd - rStart, groupIdx, 0.0f, 0.0f };
            for (uint32_t i = rStart; i < rEnd; ++i)
            {
                sr.w += pageSizes[i].widthPt;
                sr.h = std::max(sr.h, pageSizes[i].heightPt);
            }
            if (sr.n > 1) sr.w += static_cast<float>(sr.n - 1) * kSpreadGapPt;
            maxRowW = std::max(maxRowW, sr.w);
            subRows.push_back(sr);
        }
    }

    out.contentWidthPt = maxRowW + 2.0f * hMargin;
    out.rowCount = groupIdx;

    float cursorY = vMargin;
    for (size_t s = 0; s < subRows.size(); ++s)
    {
        const auto& sr = subRows[s];
        float cursorX = (out.contentWidthPt - sr.w) * 0.5f;
        for (uint32_t k = 0; k < sr.n; ++k)
        {
            const uint32_t pi = sr.first + k;
            const auto& ps = pageSizes[pi];
            out.pages.push_back({ pi, cursorX, cursorY + (sr.h - ps.heightPt) * 0.5f, ps.widthPt, ps.heightPt, sr.groupIdx });
            cursorX += ps.widthPt + kSpreadGapPt;
        }
        if (s + 1 < subRows.size())
        {
            const bool sameGroup = (subRows[s + 1].groupIdx == sr.groupIdx);
            cursorY += sr.h + ((sameGroup || opts.continuousScroll) ? kSpreadGapPt : kPageGapPt);
        }
        else cursorY += sr.h;
    }

    out.contentHeightPt = cursorY + vMargin;
    return out;
}

} // namespace brink
