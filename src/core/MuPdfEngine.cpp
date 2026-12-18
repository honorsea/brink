#include "MuPdfEngine.h"

#pragma warning(push)
#pragma warning(disable : 4100 4611)
#include <mupdf/fitz.h>
#pragma warning(pop)

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace brink
{

namespace
{

std::string WideToUtf8(const std::wstring& wide)
{
    if (wide.empty())
    {
        return {};
    }

    int len = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (len <= 0)
    {
        return {};
    }

    std::string utf8(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        utf8.data(), len, nullptr, nullptr);
    return utf8;
}

} // namespace

MuPdfEngine::MuPdfEngine(size_t displayListBudgetBytes)
    : m_budgetBytes(displayListBudgetBytes)
{
    // Cap MuPDF's internal resource store at 32 MB so total memory stays lean.
    m_ctx = fz_new_context(nullptr, nullptr, 32ull * 1024ull * 1024ull);
    if (m_ctx)
    {
        fz_register_document_handlers(m_ctx);
    }
}

MuPdfEngine::~MuPdfEngine()
{
    Close();
    if (m_ctx)
    {
        fz_drop_context(m_ctx);
        m_ctx = nullptr;
    }
}

bool MuPdfEngine::Open(const std::wstring& filePath, std::string& outError)
{
    Close();

    if (!m_ctx)
    {
        outError = "Failed to initialize MuPDF context.";
        return false;
    }

    std::string utf8Path = WideToUtf8(filePath);
    if (utf8Path.empty())
    {
        outError = "Invalid file path.";
        return false;
    }

    bool ok = false;
    fz_try(m_ctx)
    {
        m_doc = fz_open_document(m_ctx, utf8Path.c_str());
        int count = fz_count_pages(m_ctx, m_doc);
        if (count < 0)
        {
            count = 0;
        }

        m_pageSizes.clear();
        m_pageSizes.reserve(static_cast<size_t>(count));
        m_pageOrigins.clear();
        m_pageOrigins.reserve(static_cast<size_t>(count));

        // Fast page bounds scan. For huge PDFs, MuPDF caches page tree refs cleanly.
        for (int i = 0; i < count; ++i)
        {
            PageSize ps{};
            float ox = 0.0f;
            float oy = 0.0f;
            fz_page* page = nullptr;
            fz_try(m_ctx)
            {
                page = fz_load_page(m_ctx, m_doc, i);
                fz_rect bounds = fz_bound_page(m_ctx, page);
                ox = bounds.x0;
                oy = bounds.y0;
                ps.widthPt = std::max(1.0f, bounds.x1 - bounds.x0);
                ps.heightPt = std::max(1.0f, bounds.y1 - bounds.y0);
            }
            fz_always(m_ctx)
            {
                if (page)
                {
                    fz_drop_page(m_ctx, page);
                }
            }
            fz_catch(m_ctx)
            {
                // Fallback to US Letter if an individual page dict is corrupt.
                ps = PageSize{};
                ox = 0.0f;
                oy = 0.0f;
            }
            m_pageSizes.push_back(ps);
            m_pageOrigins.emplace_back(ox, oy);
        }

        ok = true;
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Unknown MuPDF error.";
        Close();
        ok = false;
    }

    return ok;
}

void MuPdfEngine::Close()
{
    ClearCache();
    m_pageSizes.clear();
    m_pageOrigins.clear();
    if (m_doc && m_ctx)
    {
        fz_drop_document(m_ctx, m_doc);
        m_doc = nullptr;
    }
}

bool MuPdfEngine::IsOpen() const
{
    return m_doc != nullptr;
}

uint32_t MuPdfEngine::PageCount() const
{
    return static_cast<uint32_t>(m_pageSizes.size());
}

PageSize MuPdfEngine::GetPageSize(uint32_t pageIndex) const
{
    if (pageIndex < m_pageSizes.size())
    {
        return m_pageSizes[pageIndex];
    }
    return PageSize{};
}

const std::vector<PageSize>& MuPdfEngine::GetAllPageSizes() const
{
    return m_pageSizes;
}

fz_display_list* MuPdfEngine::GetOrCreateDisplayList(uint32_t pageIndex)
{
    auto it = m_lruMap.find(pageIndex);
    if (it != m_lruMap.end())
    {
        // Promote to front (MRU).
        m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
        return it->second->list;
    }

    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size())
    {
        return nullptr;
    }

    fz_page* page = nullptr;
    fz_display_list* list = nullptr;
    fz_device* dev = nullptr;

    fz_try(m_ctx)
    {
        page = fz_load_page(m_ctx, m_doc, static_cast<int>(pageIndex));
        fz_rect bounds = fz_bound_page(m_ctx, page);
        // Normalize non-zero CropBox/MediaBox origins to (0, 0) so every page renders aligned.
        fz_matrix norm = fz_translate(-bounds.x0, -bounds.y0);
        fz_rect normBounds{ 0.0f, 0.0f, std::max(1.0f, bounds.x1 - bounds.x0), std::max(1.0f, bounds.y1 - bounds.y0) };
        list = fz_new_display_list(m_ctx, normBounds);
        dev = fz_new_list_device(m_ctx, list);
        fz_run_page(m_ctx, page, dev, norm, nullptr);
        fz_close_device(m_ctx, dev);
    }
    fz_always(m_ctx)
    {
        if (dev)
        {
            fz_drop_device(m_ctx, dev);
        }
        if (page)
        {
            fz_drop_page(m_ctx, page);
        }
    }
    fz_catch(m_ctx)
    {
        if (list)
        {
            fz_drop_display_list(m_ctx, list);
            list = nullptr;
        }
        return nullptr;
    }

    if (!list)
    {
        return nullptr;
    }

    // Conservative per-page display list memory estimate (~256 KB average, scaled by page area).
    const PageSize& ps = m_pageSizes[pageIndex];
    const double areaRatio = (static_cast<double>(ps.widthPt) * ps.heightPt) / (612.0 * 792.0);
    const size_t estimatedBytes = static_cast<size_t>(std::clamp(areaRatio, 0.25, 8.0) * 256.0 * 1024.0);

    m_lruList.push_front(CachedDisplayList{ pageIndex, list, estimatedBytes });
    m_lruMap[pageIndex] = m_lruList.begin();
    m_cachedBytes += estimatedBytes;

    EvictToBudget(m_budgetBytes);
    return list;
}

bool MuPdfEngine::RenderTile(
    uint32_t pageIndex,
    float scale,
    int32_t originXPx,
    int32_t originYPx,
    uint32_t widthPx,
    uint32_t heightPx,
    PixelBuffer& outPixels)
{
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size() || widthPx == 0 || heightPx == 0 || scale <= 0.0f)
    {
        return false;
    }

    fz_display_list* list = GetOrCreateDisplayList(pageIndex);
    if (!list)
    {
        return false;
    }

    fz_pixmap* pix = nullptr;
    fz_device* dev = nullptr;
    bool ok = false;

    fz_try(m_ctx)
    {
        fz_irect bbox{
            originXPx,
            originYPx,
            originXPx + static_cast<int>(widthPx),
            originYPx + static_cast<int>(heightPx)
        };

        // Render directly into BGR + Alpha (BGRA8) with opaque white page background.
        pix = fz_new_pixmap_with_bbox(m_ctx, fz_device_bgr(m_ctx), bbox, nullptr, 1);
        fz_clear_pixmap_with_value(m_ctx, pix, 0xFF);

        fz_matrix ctm = fz_scale(scale, scale);
        dev = fz_new_draw_device(m_ctx, fz_identity, pix);
        fz_rect scissor = fz_rect_from_irect(bbox);
        fz_run_display_list(m_ctx, list, dev, ctm, scissor, nullptr);
        fz_close_device(m_ctx, dev);

        outPixels.width = static_cast<uint32_t>(pix->w);
        outPixels.height = static_cast<uint32_t>(pix->h);
        outPixels.stride = static_cast<uint32_t>(pix->stride);
        const size_t totalBytes = static_cast<size_t>(outPixels.stride) * outPixels.height;
        outPixels.bgra.resize(totalBytes);
        std::memcpy(outPixels.bgra.data(), pix->samples, totalBytes);
        ok = true;
    }
    fz_always(m_ctx)
    {
        if (dev)
        {
            fz_drop_device(m_ctx, dev);
        }
        if (pix)
        {
            fz_drop_pixmap(m_ctx, pix);
        }
    }
    fz_catch(m_ctx)
    {
        outPixels = PixelBuffer{};
        ok = false;
    }

    return ok;
}

bool MuPdfEngine::RenderLowResPage(
    uint32_t pageIndex,
    uint32_t maxDimensionPx,
    PixelBuffer& outPixels)
{
    if (pageIndex >= m_pageSizes.size() || maxDimensionPx == 0)
    {
        return false;
    }

    const PageSize ps = m_pageSizes[pageIndex];
    const float maxPt = std::max(ps.widthPt, ps.heightPt);
    const float scale = static_cast<float>(maxDimensionPx) / std::max(1.0f, maxPt);

    const uint32_t widthPx = std::max(1u, static_cast<uint32_t>(std::ceil(ps.widthPt * scale)));
    const uint32_t heightPx = std::max(1u, static_cast<uint32_t>(std::ceil(ps.heightPt * scale)));

    return RenderTile(pageIndex, scale, 0, 0, widthPx, heightPx, outPixels);
}

size_t MuPdfEngine::DisplayListCacheBytes() const
{
    return m_cachedBytes;
}

void MuPdfEngine::TrimDisplayListCache(size_t maxBytes)
{
    EvictToBudget(maxBytes);
    if (maxBytes == 0 && m_ctx)
    {
        fz_empty_store(m_ctx);
    }
}

void MuPdfEngine::EvictToBudget(size_t maxBytes)
{
    while (m_cachedBytes > maxBytes && m_lruList.size() > 1)
    {
        auto& victim = m_lruList.back();
        if (victim.list && m_ctx)
        {
            fz_drop_display_list(m_ctx, victim.list);
        }
        m_cachedBytes = (m_cachedBytes >= victim.estimatedBytes) ? (m_cachedBytes - victim.estimatedBytes) : 0;
        m_lruMap.erase(victim.pageIndex);
        m_lruList.pop_back();
    }
}

void MuPdfEngine::ClearCache()
{
    for (auto& entry : m_lruList)
    {
        if (entry.list && m_ctx)
        {
            fz_drop_display_list(m_ctx, entry.list);
        }
    }
    m_lruList.clear();
    m_lruMap.clear();
    m_cachedBytes = 0;
}

} // namespace brink
