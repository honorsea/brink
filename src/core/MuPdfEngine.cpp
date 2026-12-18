#include "MuPdfEngine.h"
#include "StrokeGeometry.h"

#pragma warning(push)
#pragma warning(disable : 4100 4611)
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#pragma warning(pop)

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_map>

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

std::string FormatWin32Error(DWORD err)
{
    char buf[256]{};
    DWORD n = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        0,
        buf,
        static_cast<DWORD>(sizeof(buf) - 1),
        nullptr);
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' '))
    {
        buf[--n] = '\0';
    }
    if (n == 0)
    {
        std::snprintf(buf, sizeof(buf), "Win32 error %lu", static_cast<unsigned long>(err));
    }
    return std::string(buf);
}

bool FlushFileToDisk(const std::wstring& path)
{
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    const BOOL ok = FlushFileBuffers(h);
    CloseHandle(h);
    return ok != FALSE;
}

bool WalkAcroFormFieldsForSig(
    fz_context* ctx,
    pdf_obj* fieldsArray,
    bool inheritedSig,
    int depth,
    int* visitedNums,
    int& visitedCount,
    int visitedCap)
{
    if (!fieldsArray || depth > 32 || !pdf_is_array(ctx, fieldsArray))
    {
        return false;
    }

    const int count = pdf_array_len(ctx, fieldsArray);
    for (int i = 0; i < count; ++i)
    {
        pdf_obj* field = pdf_array_get(ctx, fieldsArray, i);
        if (!field)
        {
            continue;
        }
        if (pdf_is_indirect(ctx, field))
        {
            const int objNum = pdf_to_num(ctx, field);
            bool seen = false;
            for (int k = 0; k < visitedCount; ++k)
            {
                if (visitedNums[k] == objNum)
                {
                    seen = true;
                    break;
                }
            }
            if (seen)
            {
                continue;
            }
            if (visitedCount < visitedCap)
            {
                visitedNums[visitedCount++] = objNum;
            }
        }

        pdf_obj* resolved = pdf_resolve_indirect(ctx, field);
        if (!pdf_is_dict(ctx, resolved))
        {
            continue;
        }

        bool isSig = inheritedSig;
        pdf_obj* ft = pdf_dict_get(ctx, resolved, PDF_NAME(FT));
        if (ft && pdf_name_eq(ctx, ft, PDF_NAME(Sig)))
        {
            isSig = true;
        }

        if (isSig)
        {
            return true;
        }

        // Also check /V for a signature dictionary (/Type /Sig or /SubFilter).
        pdf_obj* v = pdf_dict_get(ctx, resolved, PDF_NAME(V));
        if (v && pdf_is_dict(ctx, v))
        {
            pdf_obj* vType = pdf_dict_get(ctx, v, PDF_NAME(Type));
            pdf_obj* subFilter = pdf_dict_get(ctx, v, PDF_NAME(SubFilter));
            if ((vType && pdf_name_eq(ctx, vType, PDF_NAME(Sig))) || subFilter != nullptr)
            {
                return true;
            }
        }

        pdf_obj* kids = pdf_dict_get(ctx, resolved, PDF_NAME(Kids));
        if (kids && WalkAcroFormFieldsForSig(ctx, kids, isSig, depth + 1, visitedNums, visitedCount, visitedCap))
        {
            return true;
        }
    }

    return false;
}

std::string FormatRgbFillOp(const InkColor& c)
{
    char buf[96]{};
    std::snprintf(
        buf, sizeof(buf),
        "%.4f %.4f %.4f rg\n",
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f));
    return std::string(buf);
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

bool MuPdfEngine::DetectDigitalSignatures(pdf_document* pdfDoc) const
{
    if (!m_ctx || !pdfDoc)
    {
        return false;
    }

    bool hasSig = false;
    fz_try(m_ctx)
    {
        pdf_obj* trailer = pdf_trailer(m_ctx, pdfDoc);
        pdf_obj* root = trailer ? pdf_dict_get(m_ctx, trailer, PDF_NAME(Root)) : nullptr;
        if (root && pdf_is_dict(m_ctx, root))
        {
            // Check /Perms (/DocMDP or /UR3 certification/usage-rights signatures).
            pdf_obj* perms = pdf_dict_get(m_ctx, root, PDF_NAME(Perms));
            if (perms && pdf_is_dict(m_ctx, perms))
            {
                if (pdf_dict_get(m_ctx, perms, PDF_NAME(DocMDP)) ||
                    pdf_dict_gets(m_ctx, perms, "UR3"))
                {
                    hasSig = true;
                }
            }

            // Check /AcroForm (/SigFlags bit 1 + recursive /Fields walk for /FT /Sig).
            if (!hasSig)
            {
                pdf_obj* acroForm = pdf_dict_get(m_ctx, root, PDF_NAME(AcroForm));
                if (acroForm && pdf_is_dict(m_ctx, acroForm))
                {
                    const int sigFlags = pdf_dict_get_int(m_ctx, acroForm, PDF_NAME(SigFlags));
                    if ((sigFlags & 1) != 0)
                    {
                        hasSig = true;
                    }
                    else
                    {
                        pdf_obj* fields = pdf_dict_get(m_ctx, acroForm, PDF_NAME(Fields));
                        int visitedNums[256]{};
                        int visitedCount = 0;
                        if (WalkAcroFormFieldsForSig(m_ctx, fields, false, 0, visitedNums, visitedCount, 256))
                        {
                            hasSig = true;
                        }
                    }
                }
            }
        }
    }
    fz_catch(m_ctx)
    {
        // Don't fail document open on malformed AcroForm dictionaries.
    }

    return hasSig;
}

bool MuPdfEngine::Open(const std::wstring& filePath, std::string& outError)
{
    return OpenInternal(filePath, false, outError);
}

bool MuPdfEngine::OpenInternal(const std::wstring& filePath, bool preserveSessionState, std::string& outError)
{
    auto savedPagesBackup = preserveSessionState ? std::move(m_savedAnnotPages) : std::unordered_map<std::string, uint32_t>{};
    auto hiddenNamesBackup = preserveSessionState ? std::move(m_hiddenAnnotNames) : std::unordered_set<std::string>{};

    Close();

    if (preserveSessionState)
    {
        m_savedAnnotPages = std::move(savedPagesBackup);
        m_hiddenAnnotNames = std::move(hiddenNamesBackup);
    }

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

        pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
        m_hasDigitalSignatures = DetectDigitalSignatures(pdfDoc);
        m_filePath = filePath;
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
    m_savedAnnotPages.clear();
    m_hiddenAnnotNames.clear();
    m_filePath.clear();
    m_hasDigitalSignatures = false;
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

bool MuPdfEngine::HasDigitalSignatures() const
{
    return m_hasDigitalSignatures;
}

void MuPdfEngine::SetHiddenAnnotNames(std::unordered_set<std::string> names)
{
    m_hiddenAnnotNames = std::move(names);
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

        // Hide in-session live-edited annotations so they aren't double-rendered
        // underneath TileRenderer's vector dry-ink overlay.
        if (!m_hiddenAnnotNames.empty())
        {
            if (pdf_page* pdfPage = pdf_page_from_fz_page(m_ctx, page))
            {
                for (pdf_annot* annot = pdf_first_annot(m_ctx, pdfPage);
                     annot != nullptr;
                     annot = pdf_next_annot(m_ctx, annot))
                {
                    const char* nm = pdf_annot_name(m_ctx, annot);
                    if (nm && m_hiddenAnnotNames.find(nm) != m_hiddenAnnotNames.end())
                    {
                        pdf_set_annot_hidden_for_editing(m_ctx, annot, 1);
                    }
                }
            }
        }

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

bool MuPdfEngine::SaveWithAnnotations(const SaveRequest& request, SaveResult& outResult)
{
    outResult = SaveResult{};
    outResult.savedAsCopy = request.saveAsCopy;

    if (!m_ctx || !m_doc)
    {
        outResult.error = "No document is open.";
        return false;
    }

    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc)
    {
        outResult.error = "Document is not a writable PDF.";
        return false;
    }

    const std::wstring originalPath = m_filePath;
    const std::wstring targetPath = request.targetPath.empty() ? m_filePath : request.targetPath;
    if (targetPath.empty())
    {
        outResult.error = "Invalid target save path.";
        return false;
    }

    const bool inPlace = !request.saveAsCopy && (_wcsicmp(targetPath.c_str(), originalPath.c_str()) == 0);
    const std::wstring tmpPath = targetPath + L".tmp";
    const std::string tmpUtf8 = WideToUtf8(tmpPath);
    if (tmpUtf8.empty())
    {
        outResult.error = "Failed to encode temporary save path.";
        return false;
    }

    // Group strokes to add by pageIndex, and collect pages touched by deletions.
    std::unordered_map<uint32_t, std::vector<const InkStroke*>> addsByPage;
    std::set<uint32_t> touchedPages;

    for (const auto& stroke : request.payload.strokesToAdd)
    {
        if (stroke.pageIndex < m_pageSizes.size() && !stroke.points.empty())
        {
            addsByPage[stroke.pageIndex].push_back(&stroke);
            touchedPages.insert(stroke.pageIndex);
        }
    }

    for (const auto& delName : request.payload.annotNamesToDelete)
    {
        auto it = m_savedAnnotPages.find(delName);
        if (it != m_savedAnnotPages.end() && it->second < m_pageSizes.size())
        {
            touchedPages.insert(it->second);
        }
    }

    bool wroteTemp = false;
    bool incrementalUsed = false;
    std::unordered_map<std::string, uint32_t> newlyAddedMap;

    fz_try(m_ctx)
    {
        for (uint32_t pageIndex : touchedPages)
        {
            pdf_page* pdfPage = nullptr;
            fz_try(m_ctx)
            {
                pdfPage = pdf_load_page(m_ctx, pdfDoc, static_cast<int>(pageIndex));

                // 1. Delete any previously committed brink annotations that were erased/undone.
                if (!request.payload.annotNamesToDelete.empty())
                {
                    std::vector<pdf_annot*> toDelete;
                    for (pdf_annot* annot = pdf_first_annot(m_ctx, pdfPage);
                         annot != nullptr;
                         annot = pdf_next_annot(m_ctx, annot))
                    {
                        const char* nm = pdf_annot_name(m_ctx, annot);
                        if (nm && request.payload.annotNamesToDelete.find(nm) != request.payload.annotNamesToDelete.end())
                        {
                            toDelete.push_back(annot);
                        }
                    }
                    for (pdf_annot* annot : toDelete)
                    {
                        pdf_delete_annot(m_ctx, pdfPage, annot);
                    }
                }

                // 2. Add new /Ink annotations with /InkList centerline + filled variable-width /AP stream.
                auto addIt = addsByPage.find(pageIndex);
                if (addIt != addsByPage.end())
                {
                    fz_rect fitzBounds = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX);
                    fz_rect pageBox{};
                    fz_matrix pageCtm = fz_identity;
                    pdf_page_transform(m_ctx, pdfPage, &pageBox, &pageCtm);
                    // pdf_page_transform maps PDF user space -> fitz doc space; its inverse maps fitz -> PDF.
                    const fz_matrix fitzToPdf = fz_invert_matrix(pageCtm);

                    for (const InkStroke* strokePtr : addIt->second)
                    {
                        const InkStroke& stroke = *strokePtr;
                        InkStroke boundsCopy = stroke;
                        boundsCopy.RecomputeBounds();
                        if (boundsCopy.bounds.Empty())
                        {
                            continue;
                        }

                        // Pad annotation rect slightly so antialiased/round caps never clip.
                        constexpr float kPadPt = 1.5f;
                        const fz_rect fitzRect{
                            boundsCopy.bounds.minX + fitzBounds.x0 - kPadPt,
                            boundsCopy.bounds.minY + fitzBounds.y0 - kPadPt,
                            boundsCopy.bounds.maxX + fitzBounds.x0 + kPadPt,
                            boundsCopy.bounds.maxY + fitzBounds.y0 + kPadPt
                        };

                        fz_rect rawPdfRect = fz_transform_rect(fitzRect, fitzToPdf);
                        if (rawPdfRect.x1 < rawPdfRect.x0)
                        {
                            std::swap(rawPdfRect.x0, rawPdfRect.x1);
                        }
                        if (rawPdfRect.y1 < rawPdfRect.y0)
                        {
                            std::swap(rawPdfRect.y0, rawPdfRect.y1);
                        }

                        // Precompute C++ buffers outside MuPDF's inner fz_try to keep longjmp unwind clean.
                        const std::string annotName = stroke.PdfAnnotName();
                        std::vector<fz_point> fitzCenterline;
                        fitzCenterline.reserve(std::max<size_t>(2, stroke.points.size()));
                        for (const auto& pt : stroke.points)
                        {
                            fitzCenterline.push_back(fz_point{
                                pt.xPt + fitzBounds.x0,
                                pt.yPt + fitzBounds.y0
                            });
                        }
                        if (fitzCenterline.size() == 1)
                        {
                            fitzCenterline.push_back(fz_point{
                                fitzCenterline[0].x + 0.01f,
                                fitzCenterline[0].y
                            });
                        }

                        auto toLocalPdf = [&](float xNorm, float yNorm) -> Vec2
                        {
                            const fz_point fitzPt{ xNorm + fitzBounds.x0, yNorm + fitzBounds.y0 };
                            const fz_point pdfPt = fz_transform_point(fitzPt, fitzToPdf);
                            return Vec2{ pdfPt.x - rawPdfRect.x0, pdfPt.y - rawPdfRect.y0 };
                        };

                        const std::string pathOps = BuildPdfVariableWidthPathOps(stroke, toLocalPdf, 1.0f);
                        std::string apStream;
                        if (!pathOps.empty())
                        {
                            apStream.reserve(pathOps.size() + 64);
                            apStream.append("q\n/GS0 gs\n");
                            apStream.append(FormatRgbFillOp(stroke.color));
                            apStream.append(pathOps);
                            apStream.append("f\nQ\n");
                        }

                        pdf_annot* annot = pdf_create_annot(m_ctx, pdfPage, PDF_ANNOT_INK);
                        fz_try(m_ctx)
                        {
                            pdf_set_annot_flags(m_ctx, annot, PDF_ANNOT_IS_PRINT);
                            pdf_set_annot_name(m_ctx, annot, annotName.c_str());

                            const float rgb[3] = {
                                std::clamp(stroke.color.r, 0.0f, 1.0f),
                                std::clamp(stroke.color.g, 0.0f, 1.0f),
                                std::clamp(stroke.color.b, 0.0f, 1.0f)
                            };
                            pdf_set_annot_color(m_ctx, annot, 3, rgb);
                            pdf_set_annot_opacity(m_ctx, annot, std::clamp(stroke.color.a, 0.01f, 1.0f));
                            pdf_set_annot_border_width(m_ctx, annot, std::max(0.5f, stroke.baseWidthPt));

                            // Write centerline to /InkList for PDF spec fallback.
                            pdf_add_annot_ink_list(
                                m_ctx,
                                annot,
                                static_cast<int>(fitzCenterline.size()),
                                fitzCenterline.data());

                            // Set exact padded /Rect in PDF user space (note: pdf_set_annot_rect rejects
                            // PDF_ANNOT_INK in MuPDF, so write /Rect directly onto the annotation dict).
                            pdf_obj* annotObj = pdf_annot_obj(m_ctx, annot);
                            pdf_dict_put_rect(m_ctx, annotObj, PDF_NAME(Rect), rawPdfRect);

                            if (!apStream.empty())
                            {
                                pdf_obj* apDict = pdf_new_dict(m_ctx, pdfDoc, 8);
                                pdf_obj* apRef = nullptr;
                                fz_buffer* stmBuf = nullptr;
                                fz_try(m_ctx)
                                {
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Type), "XObject");
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Subtype), "Form");
                                    pdf_dict_put_int(m_ctx, apDict, PDF_NAME(FormType), 1);

                                    const fz_rect localBBox{
                                        0.0f,
                                        0.0f,
                                        std::max(0.5f, rawPdfRect.x1 - rawPdfRect.x0),
                                        std::max(0.5f, rawPdfRect.y1 - rawPdfRect.y0)
                                    };
                                    pdf_dict_put_rect(m_ctx, apDict, PDF_NAME(BBox), localBBox);
                                    pdf_dict_put_matrix(m_ctx, apDict, PDF_NAME(Matrix), fz_identity);

                                    pdf_obj* resDict = pdf_dict_put_dict(m_ctx, apDict, PDF_NAME(Resources), 1);
                                    pdf_obj* extGState = pdf_dict_put_dict(m_ctx, resDict, PDF_NAME(ExtGState), 1);
                                    pdf_obj* gs0 = pdf_dict_puts_dict(m_ctx, extGState, "GS0", 4);
                                    pdf_dict_put_name(m_ctx, gs0, PDF_NAME(Type), "ExtGState");
                                    pdf_dict_put_real(m_ctx, gs0, PDF_NAME(ca), std::clamp(stroke.color.a, 0.01f, 1.0f));
                                    pdf_dict_put_real(m_ctx, gs0, PDF_NAME(CA), std::clamp(stroke.color.a, 0.01f, 1.0f));
                                    pdf_dict_put_name(
                                        m_ctx,
                                        gs0,
                                        PDF_NAME(BM),
                                        stroke.kind == InkStrokeKind::Highlighter ? "Multiply" : "Normal");

                                    stmBuf = fz_new_buffer_from_copied_data(
                                        m_ctx,
                                        reinterpret_cast<const unsigned char*>(apStream.data()),
                                        apStream.size());
                                    apRef = pdf_add_stream(m_ctx, pdfDoc, stmBuf, apDict, 0);

                                    pdf_obj* apEntry = pdf_new_dict(m_ctx, pdfDoc, 1);
                                    pdf_dict_put_drop(m_ctx, apEntry, PDF_NAME(N), apRef);
                                    apRef = nullptr; // Ownership transferred to apEntry
                                    pdf_dict_put_drop(m_ctx, annotObj, PDF_NAME(AP), apEntry);

                                    // Prevent MuPDF from overwriting our custom variable-width /AP stream.
                                    pdf_set_annot_resynthesised(m_ctx, annot);
                                    pdf_dirty_obj(m_ctx, annotObj);
                                }
                                fz_always(m_ctx)
                                {
                                    if (stmBuf)
                                    {
                                        fz_drop_buffer(m_ctx, stmBuf);
                                    }
                                    if (apRef)
                                    {
                                        pdf_drop_obj(m_ctx, apRef);
                                    }
                                    pdf_drop_obj(m_ctx, apDict);
                                }
                                fz_catch(m_ctx)
                                {
                                    fz_rethrow(m_ctx);
                                }
                            }

                            newlyAddedMap[annotName] = pageIndex;
                        }
                        fz_always(m_ctx)
                        {
                            pdf_drop_annot(m_ctx, annot);
                        }
                        fz_catch(m_ctx)
                        {
                            fz_rethrow(m_ctx);
                        }
                    }
                }
            }
            fz_always(m_ctx)
            {
                if (pdfPage)
                {
                    pdf_drop_page(m_ctx, pdfPage);
                }
            }
            fz_catch(m_ctx)
            {
                fz_rethrow(m_ctx);
            }
        }

        // Write atomically to sibling temporary file (incremental whenever supported).
        pdf_write_options writeOpts = pdf_default_write_options;
        writeOpts.do_appearance = 0; // Preserve custom variable-width /AP streams!
        writeOpts.do_compress = 1;
        incrementalUsed = (pdf_can_be_saved_incrementally(m_ctx, pdfDoc) != 0);
        writeOpts.do_incremental = incrementalUsed ? 1 : 0;

        pdf_save_document(m_ctx, pdfDoc, tmpUtf8.c_str(), &writeOpts);
        wroteTemp = true;
    }
    fz_catch(m_ctx)
    {
        outResult.error = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "MuPDF save failed.";
        wroteTemp = false;
    }

    if (!wroteTemp)
    {
        DeleteFileW(tmpPath.c_str());
        // Re-open original file cleanly so any partial in-memory mutations are discarded.
        std::string reopenErr;
        OpenInternal(originalPath, true, reopenErr);
        return false;
    }

    // Flush the temporary file to physical storage before atomic swap.
    FlushFileToDisk(tmpPath);

    if (inPlace)
    {
        // Release Windows file handle on the open PDF before ReplaceFileW.
        ClearCache();
        if (m_doc)
        {
            fz_drop_document(m_ctx, m_doc);
            m_doc = nullptr;
        }

        const bool targetExists = (GetFileAttributesW(targetPath.c_str()) != INVALID_FILE_ATTRIBUTES);
        BOOL swapped = FALSE;
        DWORD swapErr = 0;

        if (targetExists)
        {
            swapped = ReplaceFileW(
                targetPath.c_str(),
                tmpPath.c_str(),
                nullptr,
                REPLACEFILE_IGNORE_MERGE_ERRORS,
                nullptr,
                nullptr);
            if (!swapped)
            {
                swapErr = GetLastError();
            }
        }
        else
        {
            swapped = MoveFileExW(
                tmpPath.c_str(),
                targetPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (!swapped)
            {
                swapErr = GetLastError();
            }
        }

        if (!swapped)
        {
            outResult.error = "Atomic file swap failed: " + FormatWin32Error(swapErr);
            DeleteFileW(tmpPath.c_str());
            std::string reopenErr;
            OpenInternal(originalPath, true, reopenErr);
            return false;
        }

        // Update session tracking maps and re-open the saved file cleanly.
        for (const auto& delName : request.payload.annotNamesToDelete)
        {
            m_savedAnnotPages.erase(delName);
        }
        for (const auto& [name, pageIdx] : newlyAddedMap)
        {
            m_savedAnnotPages[name] = pageIdx;
        }
        m_hiddenAnnotNames = request.payload.allLiveAnnotNames;

        std::string reopenErr;
        if (!OpenInternal(targetPath, true, reopenErr))
        {
            outResult.error = "Saved file, but failed to reopen: " + reopenErr;
            return false;
        }
    }
    else
    {
        // Save a Copy: atomically place copy at targetPath, then restore pristine open original.
        const bool targetExists = (GetFileAttributesW(targetPath.c_str()) != INVALID_FILE_ATTRIBUTES);
        BOOL swapped = FALSE;
        DWORD swapErr = 0;
        if (targetExists)
        {
            swapped = ReplaceFileW(
                targetPath.c_str(),
                tmpPath.c_str(),
                nullptr,
                REPLACEFILE_IGNORE_MERGE_ERRORS,
                nullptr,
                nullptr);
            if (!swapped)
            {
                swapErr = GetLastError();
            }
        }
        else
        {
            swapped = MoveFileExW(
                tmpPath.c_str(),
                targetPath.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (!swapped)
            {
                swapErr = GetLastError();
            }
        }

        // Re-open original unmodified file cleanly so in-memory pdf_document stays pristine.
        std::string reopenErr;
        OpenInternal(originalPath, true, reopenErr);

        if (!swapped)
        {
            outResult.error = "Failed to save copy: " + FormatWin32Error(swapErr);
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    outResult.success = true;
    outResult.incremental = incrementalUsed;
    outResult.savedPath = targetPath;
    return true;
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
