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

void AppendUtf8(std::string& out, uint32_t cp)
{
    if (cp <= 0x7F)
    {
        out.push_back(static_cast<char>(cp));
    }
    else if (cp <= 0x7FF)
    {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp <= 0xFFFF)
    {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp <= 0x10FFFF)
    {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

uint32_t AsciiLower(uint32_t cp) noexcept
{
    return (cp >= 'A' && cp <= 'Z') ? (cp + 32) : cp;
}

// Ultra-fast text prefilter device: streams Unicode codepoints directly from MuPDF text spans
// without computing glyph quads, line clustering, or stext_page allocations. Aborts page parse
// immediately via fz_cookie on first match; returns 0% false negatives by flagging ligatures.
struct FastTextPrefilterDevice
{
    fz_device base;
    const uint32_t* token;
    size_t tokenLen;
    bool matchCase;
    fz_cookie* cookie;
    bool matched;
    std::vector<uint32_t>* ring; // sliding match state (small tail buffer)
};

void PrefilterFeedChar(FastTextPrefilterDevice* d, uint32_t cp)
{
    if (d->matched) return;
    // Ligatures U+FB00..U+FB06 expand in stext; conservatively fall back to full stext page.
    if (cp >= 0xFB00 && cp <= 0xFB06)
    {
        d->matched = true;
        if (d->cookie) d->cookie->abort = 1;
        return;
    }
    const uint32_t c = d->matchCase ? cp : AsciiLower(cp);
    if (d->tokenLen == 1)
    {
        if (c == d->token[0])
        {
            d->matched = true;
            if (d->cookie) d->cookie->abort = 1;
        }
        return;
    }
    auto& buf = *d->ring;
    buf.push_back(c);
    if (buf.size() >= d->tokenLen)
    {
        const size_t start = buf.size() - d->tokenLen;
        if (std::memcmp(buf.data() + start, d->token, d->tokenLen * sizeof(uint32_t)) == 0)
        {
            d->matched = true;
            if (d->cookie) d->cookie->abort = 1;
            return;
        }
        // Compact periodically so memory stays O(tokenLen)
        if (buf.size() > d->tokenLen * 8 + 64)
        {
            const size_t keep = d->tokenLen - 1;
            std::memmove(buf.data(), buf.data() + (buf.size() - keep), keep * sizeof(uint32_t));
            buf.resize(keep);
        }
    }
}

void PrefilterScanText(fz_context*, fz_device* dev, const fz_text* text)
{
    auto* d = reinterpret_cast<FastTextPrefilterDevice*>(dev);
    if (d->matched || !text) return;
    for (const fz_text_span* span = text->head; span != nullptr && !d->matched; span = span->next)
    {
        for (int i = 0; i < span->len && !d->matched; ++i)
        {
            const int ucs = span->items[i].ucs;
            if (ucs > 0)
            {
                PrefilterFeedChar(d, static_cast<uint32_t>(ucs));
            }
        }
    }
}

void PrefilterFillText(fz_context* ctx, fz_device* dev, const fz_text* text, fz_matrix, fz_colorspace*, const float*, float, fz_color_params)
{
    PrefilterScanText(ctx, dev, text);
}

void PrefilterStrokeText(fz_context* ctx, fz_device* dev, const fz_text* text, const fz_stroke_state*, fz_matrix, fz_colorspace*, const float*, float, fz_color_params)
{
    PrefilterScanText(ctx, dev, text);
}

void PrefilterClipText(fz_context* ctx, fz_device* dev, const fz_text* text, fz_matrix, fz_rect)
{
    PrefilterScanText(ctx, dev, text);
}

void PrefilterClipStrokeText(fz_context* ctx, fz_device* dev, const fz_text* text, const fz_stroke_state*, fz_matrix, fz_rect)
{
    PrefilterScanText(ctx, dev, text);
}

void PrefilterIgnoreText(fz_context* ctx, fz_device* dev, const fz_text* text, fz_matrix)
{
    PrefilterScanText(ctx, dev, text);
}

PageSize SanitizePageSize(float w, float h) noexcept
{
    if (!std::isfinite(w) || !std::isfinite(h)) return PageSize{};
    return PageSize{
        std::clamp(w, 1.0f, 32768.0f),
        std::clamp(h, 1.0f, 32768.0f)
    };
}

bool WalkPagesTreeFast(
    fz_context* ctx,
    pdf_obj* node,
    bool hasMedia,
    fz_rect inhMedia,
    bool hasCrop,
    fz_rect inhCrop,
    int inhRotate,
    int depth,
    std::vector<PageSize>& outSizes,
    std::vector<std::pair<float, float>>& outOrigins)
{
    if (!node || depth > 32) return false;
    node = pdf_resolve_indirect(ctx, node);
    if (!pdf_is_dict(ctx, node)) return false;

    if (pdf_obj* mb = pdf_dict_get(ctx, node, PDF_NAME(MediaBox)))
    {
        inhMedia = pdf_to_rect(ctx, mb);
        hasMedia = true;
    }
    if (pdf_obj* cb = pdf_dict_get(ctx, node, PDF_NAME(CropBox)))
    {
        inhCrop = pdf_to_rect(ctx, cb);
        hasCrop = true;
    }
    if (pdf_obj* rot = pdf_dict_get(ctx, node, PDF_NAME(Rotate)))
    {
        inhRotate = pdf_to_int(ctx, rot);
    }

    pdf_obj* kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    if (kids && pdf_is_array(ctx, kids))
    {
        const int n = pdf_array_len(ctx, kids);
        for (int i = 0; i < n; ++i)
        {
            if (!WalkPagesTreeFast(ctx, pdf_array_get(ctx, kids, i),
                    hasMedia, inhMedia, hasCrop, inhCrop, inhRotate,
                    depth + 1, outSizes, outOrigins))
            {
                return false;
            }
        }
        return true;
    }

    // Leaf /Page node
    if (!hasMedia && !hasCrop) return false;
    fz_rect box = hasMedia ? inhMedia : inhCrop;
    if (hasCrop)
    {
        box = fz_intersect_rect(box, inhCrop);
    }
    if (fz_is_empty_rect(box) || fz_is_infinite_rect(box)) return false;

    // Account for /UserUnit if present (rare)
    float userUnit = 1.0f;
    if (pdf_obj* uu = pdf_dict_get(ctx, node, PDF_NAME(UserUnit)))
    {
        const float v = pdf_to_real(ctx, uu);
        if (v > 0.0f && std::isfinite(v)) userUnit = v;
    }
    const float wRaw = (box.x1 - box.x0) * userUnit;
    const float hRaw = (box.y1 - box.y0) * userUnit;
    const int normRot = ((inhRotate % 360) + 360) % 360;
    const bool swapped = (normRot == 90 || normRot == 270);
    const PageSize ps = SanitizePageSize(swapped ? hRaw : wRaw, swapped ? wRaw : hRaw);
    outSizes.push_back(ps);
    outOrigins.emplace_back(0.0f, 0.0f);
    return true;
}

std::vector<uint32_t> DecodeUtf8Lower(const std::string& s)
{
    std::vector<uint32_t> out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size())
    {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        uint32_t cp = b0;
        size_t adv = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size())
        {
            cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            adv = 2;
        }
        else if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size())
        {
            cp = ((b0 & 0x0F) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            adv = 3;
        }
        else if ((b0 & 0xF8) == 0xF0 && i + 3 < s.size())
        {
            cp = ((b0 & 0x07) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3F);
            adv = 4;
        }
        out.push_back(AsciiLower(cp));
        i += adv;
    }
    return out;
}

std::string EscapePdfWinAnsiString(const std::string& utf8)
{
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(utf8[i]);
        if (ch == '(' || ch == ')' || ch == '\\')
        {
            out.push_back('\\');
            out.push_back(static_cast<char>(ch));
        }
        else if (ch >= 32 && ch < 127)
        {
            out.push_back(static_cast<char>(ch));
        }
        else if (ch >= 0xC0)
        {
            // Decode UTF-8 to codepoint; pass Latin-1 bytes directly, replace others with '?'.
            uint32_t cp = '?';
            if ((ch & 0xE0) == 0xC0 && i + 1 < utf8.size())
            {
                cp = ((ch & 0x1F) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3F);
                i += 1;
            }
            else if ((ch & 0xF0) == 0xE0 && i + 2 < utf8.size())
            {
                cp = ((ch & 0x0F) << 12) |
                     ((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 6) |
                     (static_cast<unsigned char>(utf8[i + 2]) & 0x3F);
                i += 2;
            }
            else if ((ch & 0xF8) == 0xF0 && i + 3 < utf8.size())
            {
                i += 3;
            }
            out.push_back((cp >= 0xA0 && cp <= 0xFF) ? static_cast<char>(cp) : '?');
        }
    }
    return out;
}

std::vector<std::string> WrapFreeTextLines(const std::string& text, float boxWidthPt, float fontSizePt)
{
    std::vector<std::string> lines;
    const float avgCharPt = std::max(3.0f, fontSizePt * 0.52f);
    const size_t maxChars = std::max<size_t>(4, static_cast<size_t>(std::max(10.0f, boxWidthPt - 8.0f) / avgCharPt));

    size_t pos = 0;
    while (pos <= text.size())
    {
        const size_t nl = text.find('\n', pos);
        const size_t end = (nl == std::string::npos) ? text.size() : nl;
        std::string para = text.substr(pos, end - pos);
        if (!para.empty() && para.back() == '\r') para.pop_back();

        if (para.empty())
        {
            lines.emplace_back();
        }
        else
        {
            size_t lp = 0;
            while (lp < para.size())
            {
                if (para.size() - lp <= maxChars)
                {
                    lines.push_back(para.substr(lp));
                    break;
                }
                size_t brk = para.rfind(' ', lp + maxChars);
                if (brk == std::string::npos || brk <= lp)
                {
                    brk = lp + maxChars;
                    lines.push_back(para.substr(lp, brk - lp));
                    lp = brk;
                }
                else
                {
                    lines.push_back(para.substr(lp, brk - lp));
                    lp = brk + 1;
                }
            }
        }

        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return lines;
}

void FlattenOutlineRecursive(
    fz_outline* node,
    uint32_t depth,
    uint32_t pageCount,
    std::vector<OutlineItem>& out)
{
    if (depth > 32) return;
    for (fz_outline* cur = node; cur != nullptr; cur = cur->next)
    {
        OutlineItem item{};
        item.title = cur->title ? cur->title : "";
        item.depth = depth;
        if (cur->page.page >= 0 && static_cast<uint32_t>(cur->page.page) < pageCount)
        {
            item.pageIndex = cur->page.page;
            item.destYPt = std::max(0.0f, cur->y);
        }
        else
        {
            item.pageIndex = -1;
        }
        out.push_back(std::move(item));
        if (cur->down)
        {
            FlattenOutlineRecursive(cur->down, depth + 1, pageCount, out);
        }
    }
}

void AppendQuadAsLineMerged(std::vector<TextQuad>& out, const PdfRect& charBox)
{
    if (charBox.Empty()) return;
    if (!out.empty())
    {
        TextQuad& last = out.back();
        const float lastMinY = std::min({ last.ulY, last.urY, last.llY, last.lrY });
        const float lastMaxY = std::max({ last.ulY, last.urY, last.llY, last.lrY });
        const float lastMaxX = std::max(last.urX, last.lrX);
        const float overlapY = std::min(lastMaxY, charBox.y1) - std::max(lastMinY, charBox.y0);
        const float minH = std::max(1.0f, std::min(lastMaxY - lastMinY, charBox.Height()));
        if (overlapY >= minH * 0.45f && (charBox.x0 - lastMaxX) <= minH * 1.4f)
        {
            const float top = std::min(lastMinY, charBox.y0);
            const float bot = std::max(lastMaxY, charBox.y1);
            const float left = std::min(last.ulX, charBox.x0);
            const float right = std::max(lastMaxX, charBox.x1);
            last = TextQuad::FromRect(PdfRect{ left, top, right, bot });
            return;
        }
    }
    out.push_back(TextQuad::FromRect(charBox));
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

        // Fast page bounds scan: single recursive /Pages tree DFS with inherited boxes/rotate
        // (zero fz_load_page, zero per-page tree lookup or setjmp!). Falls back if tree is irregular.
        pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
        bool fastWalkOk = false;
        if (pdfDoc && count > 0)
        {
            pdf_obj* trailer = pdf_trailer(m_ctx, pdfDoc);
            pdf_obj* root = trailer ? pdf_dict_get(m_ctx, trailer, PDF_NAME(Root)) : nullptr;
            pdf_obj* pages = root ? pdf_dict_get(m_ctx, root, PDF_NAME(Pages)) : nullptr;
            if (pages && WalkPagesTreeFast(m_ctx, pages, false, fz_empty_rect, false, fz_empty_rect, 0, 0, m_pageSizes, m_pageOrigins) &&
                static_cast<int>(m_pageSizes.size()) == count)
            {
                fastWalkOk = true;
            }
            else
            {
                m_pageSizes.clear();
                m_pageOrigins.clear();
            }
        }

        if (!fastWalkOk)
        {
            for (int i = 0; i < count; ++i)
            {
                PageSize ps{};
                float ox = 0.0f;
                float oy = 0.0f;
                fz_page* page = nullptr;
                fz_try(m_ctx)
                {
                    fz_rect bounds{};
                    if (pdfDoc)
                    {
                        pdf_obj* pageObj = pdf_lookup_page_obj(m_ctx, pdfDoc, i);
                        if (pageObj)
                        {
                            fz_matrix pageCtm{};
                            pdf_page_obj_transform(m_ctx, pageObj, &bounds, &pageCtm);
                            bounds = fz_transform_rect(bounds, pageCtm);
                        }
                        else
                        {
                            page = fz_load_page(m_ctx, m_doc, i);
                            bounds = fz_bound_page(m_ctx, page);
                        }
                    }
                    else
                    {
                        page = fz_load_page(m_ctx, m_doc, i);
                        bounds = fz_bound_page(m_ctx, page);
                    }
                    ox = std::isfinite(bounds.x0) ? bounds.x0 : 0.0f;
                    oy = std::isfinite(bounds.y0) ? bounds.y0 : 0.0f;
                    ps = SanitizePageSize(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0);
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
        }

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
    m_textLruList.clear();
    m_textLruMap.clear();
    m_pageSizes.clear();
    m_pageOrigins.clear();
    m_savedAnnotPages.clear();
    m_hiddenAnnotNames.clear();
    m_filePath.clear();
    m_hasDigitalSignatures = false;
    m_structureDirty = false;
    m_formsDirty = false;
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

    // Zero-copy rasterization: allocate outPixels.bgra once and have MuPDF render directly into it.
    outPixels.width = widthPx;
    outPixels.height = heightPx;
    outPixels.stride = widthPx * 4u;
    const size_t totalBytes = static_cast<size_t>(outPixels.stride) * heightPx;
    outPixels.bgra.resize(totalBytes);
    std::memset(outPixels.bgra.data(), 0xFF, totalBytes);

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

        // Render directly into BGR + Alpha (BGRA8) buffer owned by outPixels (zero extra alloc/memcpy).
        pix = fz_new_pixmap_with_bbox_and_data(m_ctx, fz_device_bgr(m_ctx), bbox, nullptr, 1, outPixels.bgra.data());

        fz_matrix ctm = fz_scale(scale, scale);
        dev = fz_new_draw_device(m_ctx, fz_identity, pix);
        fz_rect scissor = fz_rect_from_irect(bbox);
        fz_run_display_list(m_ctx, list, dev, ctm, scissor, nullptr);
        fz_close_device(m_ctx, dev);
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

const PageTextData* MuPdfEngine::GetOrCreateTextPage(uint32_t pageIndex)
{
    auto it = m_textLruMap.find(pageIndex);
    if (it != m_textLruMap.end())
    {
        m_textLruList.splice(m_textLruList.begin(), m_textLruList, it->second);
        return &it->second->data;
    }

    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size())
    {
        return nullptr;
    }

    PageTextData extracted{};
    extracted.pageIndex = pageIndex;

    // Reuse cached display list when already parsed to avoid re-reading page content streams.
    fz_display_list* cachedList = nullptr;
    if (auto dlIt = m_lruMap.find(pageIndex); dlIt != m_lruMap.end())
    {
        cachedList = dlIt->second->list;
    }

    fz_page* page = nullptr;
    fz_stext_page* stext = nullptr;
    fz_device* dev = nullptr;
    bool ok = false;

    fz_try(m_ctx)
    {
        fz_stext_options opts{};
        opts.flags = FZ_STEXT_PRESERVE_WHITESPACE;
        if (cachedList)
        {
            const PageSize& ps = m_pageSizes[pageIndex];
            fz_rect normBounds{ 0.0f, 0.0f, std::max(1.0f, ps.widthPt), std::max(1.0f, ps.heightPt) };
            stext = fz_new_stext_page(m_ctx, normBounds);
            dev = fz_new_stext_device(m_ctx, stext, &opts);
            fz_run_display_list(m_ctx, cachedList, dev, fz_identity, normBounds, nullptr);
            fz_close_device(m_ctx, dev);
        }
        else
        {
            page = fz_load_page(m_ctx, m_doc, static_cast<int>(pageIndex));
            fz_rect bounds = fz_bound_page(m_ctx, page);
            const float ox = bounds.x0;
            const float oy = bounds.y0;
            fz_rect normBounds{ 0.0f, 0.0f, std::max(1.0f, bounds.x1 - ox), std::max(1.0f, bounds.y1 - oy) };
            stext = fz_new_stext_page(m_ctx, normBounds);
            dev = fz_new_stext_device(m_ctx, stext, &opts);
            fz_run_page(m_ctx, page, dev, fz_translate(-ox, -oy), nullptr);
            fz_close_device(m_ctx, dev);
        }
        ok = true;
    }
    fz_always(m_ctx)
    {
        if (dev)
        {
            fz_drop_device(m_ctx, dev);
            dev = nullptr;
        }
        if (page)
        {
            fz_drop_page(m_ctx, page);
            page = nullptr;
        }
    }
    fz_catch(m_ctx)
    {
        if (stext)
        {
            fz_drop_stext_page(m_ctx, stext);
            stext = nullptr;
        }
        ok = false;
    }

    if (ok && stext)
    {
        for (fz_stext_block* blk = stext->first_block; blk != nullptr; blk = blk->next)
        {
            if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
            for (fz_stext_line* line = blk->u.t.first_line; line != nullptr; line = line->next)
            {
                const uint32_t lineIdx = static_cast<uint32_t>(extracted.lines.size());
                const uint32_t firstChar = static_cast<uint32_t>(extracted.chars.size());
                float lminX = 1e9f, lminY = 1e9f, lmaxX = -1e9f, lmaxY = -1e9f;

                for (fz_stext_char* ch = line->first_char; ch != nullptr; ch = ch->next)
                {
                    if (ch->c <= 0) continue;
                    const fz_rect r = fz_rect_from_quad(ch->quad);
                    PdfRect box{ r.x0, r.y0, r.x1, r.y1 };
                    lminX = std::min(lminX, box.x0);
                    lminY = std::min(lminY, box.y0);
                    lmaxX = std::max(lmaxX, box.x1);
                    lmaxY = std::max(lmaxY, box.y1);

                    TextCharInfo ci{};
                    ci.codepoint = static_cast<uint32_t>(ch->c);
                    ci.bbox = box;
                    ci.lineIndex = lineIdx;
                    extracted.chars.push_back(ci);
                }

                const uint32_t charCount = static_cast<uint32_t>(extracted.chars.size()) - firstChar;
                if (charCount > 0)
                {
                    TextLineInfo li{};
                    li.firstChar = firstChar;
                    li.charCount = charCount;
                    li.bbox = PdfRect{ lminX, lminY, lmaxX, lmaxY };
                    extracted.lines.push_back(li);
                }
            }
        }
        fz_drop_stext_page(m_ctx, stext);
    }

    if (m_textLruList.size() >= kMaxCachedTextPages)
    {
        auto& victim = m_textLruList.back();
        m_textLruMap.erase(victim.pageIndex);
        m_textLruList.pop_back();
    }

    m_textLruList.push_front(CachedTextPage{ pageIndex, std::move(extracted) });
    m_textLruMap[pageIndex] = m_textLruList.begin();
    return &m_textLruList.front().data;
}

bool MuPdfEngine::ExtractPageText(uint32_t pageIndex, PageTextData& outText)
{
    const PageTextData* data = GetOrCreateTextPage(pageIndex);
    if (!data)
    {
        outText = PageTextData{};
        return false;
    }
    outText = *data;
    return true;
}

bool MuPdfEngine::SearchPageText(
    uint32_t pageIndex,
    const std::string& queryUtf8,
    std::vector<SearchMatch>& outMatches,
    bool matchCase)
{
    outMatches.clear();
    if (queryUtf8.empty() || pageIndex >= m_pageSizes.size())
    {
        return false;
    }

    auto decodeRaw = [](const std::string& s) -> std::vector<uint32_t>
    {
        std::vector<uint32_t> out;
        out.reserve(s.size());
        size_t i = 0;
        while (i < s.size())
        {
            const unsigned char b0 = static_cast<unsigned char>(s[i]);
            uint32_t cp = b0;
            size_t adv = 1;
            if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F); adv = 2; }
            else if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) { cp = ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 2]) & 0x3F); adv = 3; }
            else if ((b0 & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) | ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 3]) & 0x3F); adv = 4; }
            out.push_back(cp);
            i += adv;
        }
        return out;
    };

    const std::vector<uint32_t> needle = matchCase ? decodeRaw(queryUtf8) : DecodeUtf8Lower(queryUtf8);
    if (needle.empty())
    {
        return false;
    }

    // Fast path: if page text is not already cached in LRU, run a zero-quad streaming prefilter
    // over the page's text spans to skip non-matching pages without allocating fz_stext_page.
    if (m_textLruMap.find(pageIndex) == m_textLruMap.end() && m_ctx && m_doc)
    {
        // Pick the longest contiguous non-whitespace token in needle as a 0%-false-negative filter.
        size_t bestOff = 0, bestLen = 0;
        size_t curOff = 0, curLen = 0;
        for (size_t idx = 0; idx < needle.size(); ++idx)
        {
            const uint32_t cp = needle[idx];
            if (cp > 32 && cp != 0xA0)
            {
                if (curLen == 0) curOff = idx;
                ++curLen;
                if (curLen > bestLen) { bestOff = curOff; bestLen = curLen; }
            }
            else
            {
                curLen = 0;
            }
        }

        if (bestLen > 0)
        {
            std::vector<uint32_t> ring;
            ring.reserve(bestLen * 8 + 64);
            fz_cookie cookie{};
            bool matched = false;
            fz_display_list* cachedDl = nullptr;
            if (auto dlIt = m_lruMap.find(pageIndex); dlIt != m_lruMap.end())
            {
                cachedDl = dlIt->second->list;
            }

            fz_page* page = nullptr;
            fz_device* dev = nullptr;
            fz_try(m_ctx)
            {
                auto* pre = reinterpret_cast<FastTextPrefilterDevice*>(
                    fz_new_device_of_size(m_ctx, static_cast<int>(sizeof(FastTextPrefilterDevice))));
                dev = &pre->base;
                dev->hints = FZ_DONT_DECODE_IMAGES | FZ_NO_CACHE | FZ_NO_TILING;
                dev->fill_text = PrefilterFillText;
                dev->stroke_text = PrefilterStrokeText;
                dev->clip_text = PrefilterClipText;
                dev->clip_stroke_text = PrefilterClipStrokeText;
                dev->ignore_text = PrefilterIgnoreText;
                pre->token = needle.data() + bestOff;
                pre->tokenLen = bestLen;
                pre->matchCase = matchCase;
                pre->cookie = &cookie;
                pre->matched = false;
                pre->ring = &ring;

                if (cachedDl)
                {
                    fz_run_display_list(m_ctx, cachedDl, dev, fz_identity, fz_infinite_rect, &cookie);
                }
                else
                {
                    page = fz_load_page(m_ctx, m_doc, static_cast<int>(pageIndex));
                    fz_run_page_contents(m_ctx, page, dev, fz_identity, &cookie);
                }
                fz_close_device(m_ctx, dev);
                matched = pre->matched;
            }
            fz_always(m_ctx)
            {
                if (dev) fz_drop_device(m_ctx, dev);
                if (page) fz_drop_page(m_ctx, page);
            }
            fz_catch(m_ctx)
            {
                // On any parse exception (or abort), fall through to standard stext path if matched.
                matched = true;
            }

            if (!matched)
            {
                return true;
            }
        }
    }

    const PageTextData* data = GetOrCreateTextPage(pageIndex);
    if (!data || data->chars.size() < needle.size())
    {
        return true;
    }

    const size_t nChars = data->chars.size();
    const size_t nLen = needle.size();
    const uint32_t firstNeedle = needle[0];
    const auto* chars = data->chars.data();
    for (size_t i = 0; i + nLen <= nChars; )
    {
        const uint32_t c0 = matchCase ? chars[i].codepoint : AsciiLower(chars[i].codepoint);
        if (c0 != firstNeedle)
        {
            ++i;
            continue;
        }
        bool match = true;
        for (size_t k = 1; k < nLen; ++k)
        {
            const uint32_t ck = matchCase ? chars[i + k].codepoint : AsciiLower(chars[i + k].codepoint);
            if (ck != needle[k])
            {
                match = false;
                break;
            }
        }
        if (!match)
        {
            ++i;
            continue;
        }

        SearchMatch m{};
        m.pageIndex = pageIndex;
        for (size_t k = 0; k < nLen; ++k)
        {
            AppendQuadAsLineMerged(m.quads, data->chars[i + k].bbox);
        }
        if (!m.quads.empty())
        {
            m.focusRect = m.quads[0].Bounds();
        }

        // Build compact context snippet around the match.
        const size_t snipStart = (i > 24) ? (i - 24) : 0;
        const size_t snipEnd = std::min(nChars, i + nLen + 36);
        if (snipStart > 0) m.snippet.append("...");
        for (size_t s = snipStart; s < snipEnd; ++s)
        {
            if (s > snipStart && data->chars[s].lineIndex != data->chars[s - 1].lineIndex)
            {
                if (!m.snippet.empty() && m.snippet.back() != ' ') m.snippet.push_back(' ');
            }
            const uint32_t cp = data->chars[s].codepoint;
            if (cp == '\n' || cp == '\r' || cp == '\t')
            {
                if (m.snippet.empty() || m.snippet.back() != ' ') m.snippet.push_back(' ');
            }
            else
            {
                AppendUtf8(m.snippet, cp);
            }
        }
        if (snipEnd < nChars) m.snippet.append("...");

        outMatches.push_back(std::move(m));
        i += nLen;
    }

    return true;
}

bool MuPdfEngine::GetOutline(std::vector<OutlineItem>& outOutline)
{
    outOutline.clear();
    if (!m_ctx || !m_doc)
    {
        return false;
    }

    fz_outline* outline = nullptr;
    fz_try(m_ctx)
    {
        outline = fz_load_outline(m_ctx, m_doc);
    }
    fz_catch(m_ctx)
    {
        outline = nullptr;
    }

    if (!outline)
    {
        return true; // Valid document with no bookmarks
    }

    FlattenOutlineRecursive(outline, 0, static_cast<uint32_t>(m_pageSizes.size()), outOutline);
    fz_drop_outline(m_ctx, outline);
    return true;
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

    // Group markups to add by pageIndex, and collect pages touched by deletions.
    std::unordered_map<uint32_t, std::vector<const InkStroke*>> addsByPage;
    std::unordered_map<uint32_t, std::vector<const HighlightAnnot*>> highlightsByPage;
    std::unordered_map<uint32_t, std::vector<const FreeTextAnnot*>> freeTextsByPage;
    std::unordered_map<uint32_t, std::vector<const StickyNoteAnnot*>> notesByPage;
    std::unordered_map<uint32_t, std::vector<const ShapeAnnot*>> shapesByPage;
    std::set<uint32_t> touchedPages;

    for (const auto& stroke : request.payload.strokesToAdd)
    {
        if (stroke.pageIndex < m_pageSizes.size() && !stroke.points.empty())
        {
            addsByPage[stroke.pageIndex].push_back(&stroke);
            touchedPages.insert(stroke.pageIndex);
        }
    }
    for (const auto& hl : request.payload.highlightsToAdd)
    {
        if (hl.pageIndex < m_pageSizes.size() && !hl.quads.empty())
        {
            highlightsByPage[hl.pageIndex].push_back(&hl);
            touchedPages.insert(hl.pageIndex);
        }
    }
    for (const auto& ft : request.payload.freeTextsToAdd)
    {
        if (ft.pageIndex < m_pageSizes.size())
        {
            freeTextsByPage[ft.pageIndex].push_back(&ft);
            touchedPages.insert(ft.pageIndex);
        }
    }
    for (const auto& note : request.payload.stickyNotesToAdd)
    {
        if (note.pageIndex < m_pageSizes.size())
        {
            notesByPage[note.pageIndex].push_back(&note);
            touchedPages.insert(note.pageIndex);
        }
    }
    for (const auto& sh : request.payload.shapesToAdd)
    {
        if (sh.pageIndex < m_pageSizes.size())
        {
            shapesByPage[sh.pageIndex].push_back(&sh);
            touchedPages.insert(sh.pageIndex);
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

                // Compute page coordinate transform once if we have Highlight, FreeText, StickyNote, or Shapes.
                const bool hasOtherAnnots =
                    highlightsByPage.find(pageIndex) != highlightsByPage.end() ||
                    freeTextsByPage.find(pageIndex) != freeTextsByPage.end() ||
                    notesByPage.find(pageIndex) != notesByPage.end() ||
                    shapesByPage.find(pageIndex) != shapesByPage.end();

                if (hasOtherAnnots)
                {
                    fz_rect fitzBounds = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX);
                    fz_rect pageBox{};
                    fz_matrix pageCtm = fz_identity;
                    pdf_page_transform(m_ctx, pdfPage, &pageBox, &pageCtm);
                    const fz_matrix fitzToPdf = fz_invert_matrix(pageCtm);

                    // 3. Smart text-snapping /Highlight annotations (/QuadPoints + Multiply /AP /N)
                    auto hlIt = highlightsByPage.find(pageIndex);
                    if (hlIt != highlightsByPage.end())
                    {
                        for (const HighlightAnnot* hlPtr : hlIt->second)
                        {
                            const HighlightAnnot& hl = *hlPtr;
                            HighlightAnnot boundsCopy = hl;
                            boundsCopy.RecomputeBounds();
                            if (boundsCopy.bounds.Empty()) continue;

                            constexpr float kPadPt = 0.5f;
                            const fz_rect fitzRect{
                                boundsCopy.bounds.x0 + fitzBounds.x0 - kPadPt,
                                boundsCopy.bounds.y0 + fitzBounds.y0 - kPadPt,
                                boundsCopy.bounds.x1 + fitzBounds.x0 + kPadPt,
                                boundsCopy.bounds.y1 + fitzBounds.y0 + kPadPt
                            };
                            fz_rect rawPdfRect = fz_transform_rect(fitzRect, fitzToPdf);
                            if (rawPdfRect.x1 < rawPdfRect.x0) std::swap(rawPdfRect.x0, rawPdfRect.x1);
                            if (rawPdfRect.y1 < rawPdfRect.y0) std::swap(rawPdfRect.y0, rawPdfRect.y1);

                            const std::string annotName = hl.PdfAnnotName();
                            const std::string contentsText = hl.selectedText;
                            std::vector<fz_quad> fitzQuads;
                            fitzQuads.reserve(hl.quads.size());

                            std::string apStream;
                            apStream.append("q\n/GS0 gs\n");
                            apStream.append(FormatRgbFillOp(hl.color));
                            for (const auto& q : hl.quads)
                            {
                                fz_quad fq{};
                                fq.ul = fz_point{ q.ulX + fitzBounds.x0, q.ulY + fitzBounds.y0 };
                                fq.ur = fz_point{ q.urX + fitzBounds.x0, q.urY + fitzBounds.y0 };
                                fq.ll = fz_point{ q.llX + fitzBounds.x0, q.llY + fitzBounds.y0 };
                                fq.lr = fz_point{ q.lrX + fitzBounds.x0, q.lrY + fitzBounds.y0 };
                                fitzQuads.push_back(fq);

                                fz_quad pq = fz_transform_quad(fq, fitzToPdf);
                                char qbuf[192]{};
                                std::snprintf(
                                    qbuf, sizeof(qbuf),
                                    "%.3f %.3f m %.3f %.3f l %.3f %.3f l %.3f %.3f l h\n",
                                    pq.ul.x - rawPdfRect.x0, pq.ul.y - rawPdfRect.y0,
                                    pq.ur.x - rawPdfRect.x0, pq.ur.y - rawPdfRect.y0,
                                    pq.lr.x - rawPdfRect.x0, pq.lr.y - rawPdfRect.y0,
                                    pq.ll.x - rawPdfRect.x0, pq.ll.y - rawPdfRect.y0);
                                apStream.append(qbuf);
                            }
                            apStream.append("f\nQ\n");

                            pdf_annot* annot = pdf_create_annot(m_ctx, pdfPage, PDF_ANNOT_HIGHLIGHT);
                            fz_try(m_ctx)
                            {
                                pdf_set_annot_flags(m_ctx, annot, PDF_ANNOT_IS_PRINT);
                                pdf_set_annot_name(m_ctx, annot, annotName.c_str());
                                const float rgb[3] = {
                                    std::clamp(hl.color.r, 0.0f, 1.0f),
                                    std::clamp(hl.color.g, 0.0f, 1.0f),
                                    std::clamp(hl.color.b, 0.0f, 1.0f)
                                };
                                pdf_set_annot_color(m_ctx, annot, 3, rgb);
                                pdf_set_annot_opacity(m_ctx, annot, std::clamp(hl.color.a, 0.05f, 1.0f));
                                if (!contentsText.empty())
                                {
                                    pdf_set_annot_contents(m_ctx, annot, contentsText.c_str());
                                }
                                pdf_set_annot_quad_points(m_ctx, annot, static_cast<int>(fitzQuads.size()), fitzQuads.data());

                                pdf_obj* annotObj = pdf_annot_obj(m_ctx, annot);
                                pdf_dict_put_rect(m_ctx, annotObj, PDF_NAME(Rect), rawPdfRect);

                                pdf_obj* apDict = pdf_new_dict(m_ctx, pdfDoc, 8);
                                pdf_obj* apRef = nullptr;
                                fz_buffer* stmBuf = nullptr;
                                fz_try(m_ctx)
                                {
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Type), "XObject");
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Subtype), "Form");
                                    pdf_dict_put_int(m_ctx, apDict, PDF_NAME(FormType), 1);
                                    pdf_dict_put_rect(m_ctx, apDict, PDF_NAME(BBox), fz_rect{
                                        0.0f, 0.0f,
                                        std::max(0.5f, rawPdfRect.x1 - rawPdfRect.x0),
                                        std::max(0.5f, rawPdfRect.y1 - rawPdfRect.y0)
                                    });
                                    pdf_dict_put_matrix(m_ctx, apDict, PDF_NAME(Matrix), fz_identity);

                                    pdf_obj* resDict = pdf_dict_put_dict(m_ctx, apDict, PDF_NAME(Resources), 1);
                                    pdf_obj* extGState = pdf_dict_put_dict(m_ctx, resDict, PDF_NAME(ExtGState), 1);
                                    pdf_obj* gs0 = pdf_dict_puts_dict(m_ctx, extGState, "GS0", 4);
                                    pdf_dict_put_name(m_ctx, gs0, PDF_NAME(Type), "ExtGState");
                                    pdf_dict_put_real(m_ctx, gs0, PDF_NAME(ca), std::clamp(hl.color.a, 0.05f, 1.0f));
                                    pdf_dict_put_real(m_ctx, gs0, PDF_NAME(CA), std::clamp(hl.color.a, 0.05f, 1.0f));
                                    pdf_dict_put_name(m_ctx, gs0, PDF_NAME(BM), "Multiply");

                                    stmBuf = fz_new_buffer_from_copied_data(
                                        m_ctx,
                                        reinterpret_cast<const unsigned char*>(apStream.data()),
                                        apStream.size());
                                    apRef = pdf_add_stream(m_ctx, pdfDoc, stmBuf, apDict, 0);

                                    pdf_obj* apEntry = pdf_new_dict(m_ctx, pdfDoc, 1);
                                    pdf_dict_put_drop(m_ctx, apEntry, PDF_NAME(N), apRef);
                                    apRef = nullptr;
                                    pdf_dict_put_drop(m_ctx, annotObj, PDF_NAME(AP), apEntry);
                                    pdf_set_annot_resynthesised(m_ctx, annot);
                                    pdf_dirty_obj(m_ctx, annotObj);
                                }
                                fz_always(m_ctx)
                                {
                                    if (stmBuf) fz_drop_buffer(m_ctx, stmBuf);
                                    if (apRef) pdf_drop_obj(m_ctx, apRef);
                                    pdf_drop_obj(m_ctx, apDict);
                                }
                                fz_catch(m_ctx)
                                {
                                    fz_rethrow(m_ctx);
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

                    // 4. /FreeText text box annotations (/DA + custom Helvetica /AP /N)
                    auto ftIt = freeTextsByPage.find(pageIndex);
                    if (ftIt != freeTextsByPage.end())
                    {
                        for (const FreeTextAnnot* ftPtr : ftIt->second)
                        {
                            const FreeTextAnnot& ft = *ftPtr;
                            const fz_rect fitzRect{
                                ft.rect.x0 + fitzBounds.x0,
                                ft.rect.y0 + fitzBounds.y0,
                                ft.rect.x1 + fitzBounds.x0,
                                ft.rect.y1 + fitzBounds.y0
                            };
                            fz_rect rawPdfRect = fz_transform_rect(fitzRect, fitzToPdf);
                            if (rawPdfRect.x1 < rawPdfRect.x0) std::swap(rawPdfRect.x0, rawPdfRect.x1);
                            if (rawPdfRect.y1 < rawPdfRect.y0) std::swap(rawPdfRect.y0, rawPdfRect.y1);

                            const float boxW = std::max(10.0f, rawPdfRect.x1 - rawPdfRect.x0);
                            const float boxH = std::max(10.0f, rawPdfRect.y1 - rawPdfRect.y0);
                            const float fontSize = std::clamp(ft.fontSizePt, 6.0f, 72.0f);
                            const std::string annotName = ft.PdfAnnotName();
                            const std::string contentsText = ft.text;
                            const std::vector<std::string> lines = WrapFreeTextLines(ft.text, boxW, fontSize);

                            std::string apStream;
                            apStream.append("q\n");
                            if (ft.hasBackground)
                            {
                                apStream.append(FormatRgbFillOp(ft.bgColor));
                                char rbuf[96]{};
                                std::snprintf(rbuf, sizeof(rbuf), "0 0 %.3f %.3f re f\n", boxW, boxH);
                                apStream.append(rbuf);
                                apStream.append("0.75 0.75 0.78 RG 0.5 w ");
                                char bbuf[96]{};
                                std::snprintf(bbuf, sizeof(bbuf), "0.25 0.25 %.3f %.3f re S\n", std::max(1.0f, boxW - 0.5f), std::max(1.0f, boxH - 0.5f));
                                apStream.append(bbuf);
                            }

                            const char* baseFontName = "Helvetica";
                            if (ft.bold && ft.italic) baseFontName = "Helvetica-BoldOblique";
                            else if (ft.bold) baseFontName = "Helvetica-Bold";
                            else if (ft.italic) baseFontName = "Helvetica-Oblique";

                            apStream.append("BT\n");
                            char fbuf[64]{};
                            std::snprintf(fbuf, sizeof(fbuf), "/Helv %.2f Tf\n", fontSize);
                            apStream.append(fbuf);
                            apStream.append(FormatRgbFillOp(ft.textColor));
                            const float lineStep = fontSize * 1.25f;
                            float curY = boxH - fontSize - 3.0f;
                            for (const auto& line : lines)
                            {
                                char tbuf[96]{};
                                std::snprintf(tbuf, sizeof(tbuf), "1 0 0 1 4.00 %.2f Tm\n", curY);
                                apStream.append(tbuf);
                                apStream.push_back('(');
                                apStream.append(EscapePdfWinAnsiString(line));
                                apStream.append(") Tj\n");
                                curY -= lineStep;
                                if (curY < 1.0f) break;
                            }
                            apStream.append("ET\nQ\n");

                            pdf_annot* annot = pdf_create_annot(m_ctx, pdfPage, PDF_ANNOT_FREE_TEXT);
                            fz_try(m_ctx)
                            {
                                pdf_set_annot_flags(m_ctx, annot, PDF_ANNOT_IS_PRINT);
                                pdf_set_annot_name(m_ctx, annot, annotName.c_str());
                                pdf_set_annot_contents(m_ctx, annot, contentsText.c_str());
                                const float textRgb[3] = {
                                    std::clamp(ft.textColor.r, 0.0f, 1.0f),
                                    std::clamp(ft.textColor.g, 0.0f, 1.0f),
                                    std::clamp(ft.textColor.b, 0.0f, 1.0f)
                                };
                                pdf_set_annot_default_appearance(m_ctx, annot, "Helv", fontSize, 3, textRgb);
                                if (ft.hasBackground)
                                {
                                    const float bgRgb[3] = {
                                        std::clamp(ft.bgColor.r, 0.0f, 1.0f),
                                        std::clamp(ft.bgColor.g, 0.0f, 1.0f),
                                        std::clamp(ft.bgColor.b, 0.0f, 1.0f)
                                    };
                                    pdf_set_annot_color(m_ctx, annot, 3, bgRgb);
                                }
                                pdf_obj* annotObj = pdf_annot_obj(m_ctx, annot);
                                pdf_dict_put_rect(m_ctx, annotObj, PDF_NAME(Rect), rawPdfRect);

                                pdf_obj* apDict = pdf_new_dict(m_ctx, pdfDoc, 8);
                                pdf_obj* apRef = nullptr;
                                fz_buffer* stmBuf = nullptr;
                                fz_try(m_ctx)
                                {
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Type), "XObject");
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Subtype), "Form");
                                    pdf_dict_put_int(m_ctx, apDict, PDF_NAME(FormType), 1);
                                    pdf_dict_put_rect(m_ctx, apDict, PDF_NAME(BBox), fz_rect{ 0.0f, 0.0f, boxW, boxH });
                                    pdf_dict_put_matrix(m_ctx, apDict, PDF_NAME(Matrix), fz_identity);

                                    pdf_obj* resDict = pdf_dict_put_dict(m_ctx, apDict, PDF_NAME(Resources), 1);
                                    pdf_obj* fontDict = pdf_dict_put_dict(m_ctx, resDict, PDF_NAME(Font), 1);
                                    pdf_obj* helv = pdf_dict_puts_dict(m_ctx, fontDict, "Helv", 4);
                                    pdf_dict_put_name(m_ctx, helv, PDF_NAME(Type), "Font");
                                    pdf_dict_put_name(m_ctx, helv, PDF_NAME(Subtype), "Type1");
                                    pdf_dict_put_name(m_ctx, helv, PDF_NAME(BaseFont), baseFontName);
                                    pdf_dict_put_name(m_ctx, helv, PDF_NAME(Encoding), "WinAnsiEncoding");

                                    stmBuf = fz_new_buffer_from_copied_data(
                                        m_ctx,
                                        reinterpret_cast<const unsigned char*>(apStream.data()),
                                        apStream.size());
                                    apRef = pdf_add_stream(m_ctx, pdfDoc, stmBuf, apDict, 0);

                                    pdf_obj* apEntry = pdf_new_dict(m_ctx, pdfDoc, 1);
                                    pdf_dict_put_drop(m_ctx, apEntry, PDF_NAME(N), apRef);
                                    apRef = nullptr;
                                    pdf_dict_put_drop(m_ctx, annotObj, PDF_NAME(AP), apEntry);
                                    pdf_set_annot_resynthesised(m_ctx, annot);
                                    pdf_dirty_obj(m_ctx, annotObj);
                                }
                                fz_always(m_ctx)
                                {
                                    if (stmBuf) fz_drop_buffer(m_ctx, stmBuf);
                                    if (apRef) pdf_drop_obj(m_ctx, apRef);
                                    pdf_drop_obj(m_ctx, apDict);
                                }
                                fz_catch(m_ctx)
                                {
                                    fz_rethrow(m_ctx);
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

                    // 5. /Text Sticky Note annotations
                    auto noteIt = notesByPage.find(pageIndex);
                    if (noteIt != notesByPage.end())
                    {
                        for (const StickyNoteAnnot* notePtr : noteIt->second)
                        {
                            const StickyNoteAnnot& note = *notePtr;
                            const PdfRect pr = note.PinRect();
                            const fz_rect fitzRect{
                                pr.x0 + fitzBounds.x0,
                                pr.y0 + fitzBounds.y0,
                                pr.x1 + fitzBounds.x0,
                                pr.y1 + fitzBounds.y0
                            };
                            fz_rect rawPdfRect = fz_transform_rect(fitzRect, fitzToPdf);
                            if (rawPdfRect.x1 < rawPdfRect.x0) std::swap(rawPdfRect.x0, rawPdfRect.x1);
                            if (rawPdfRect.y1 < rawPdfRect.y0) std::swap(rawPdfRect.y0, rawPdfRect.y1);

                            const std::string annotName = note.PdfAnnotName();
                            const std::string contentsText = note.text;

                            pdf_annot* annot = pdf_create_annot(m_ctx, pdfPage, PDF_ANNOT_TEXT);
                            fz_try(m_ctx)
                            {
                                pdf_set_annot_flags(m_ctx, annot, PDF_ANNOT_IS_PRINT | PDF_ANNOT_IS_NO_ZOOM | PDF_ANNOT_IS_NO_ROTATE);
                                pdf_set_annot_name(m_ctx, annot, annotName.c_str());
                                pdf_set_annot_icon_name(m_ctx, annot, "Comment");
                                pdf_set_annot_is_open(m_ctx, annot, 0);
                                pdf_set_annot_contents(m_ctx, annot, contentsText.c_str());
                                const float rgb[3] = {
                                    std::clamp(note.color.r, 0.0f, 1.0f),
                                    std::clamp(note.color.g, 0.0f, 1.0f),
                                    std::clamp(note.color.b, 0.0f, 1.0f)
                                };
                                pdf_set_annot_color(m_ctx, annot, 3, rgb);
                                pdf_obj* annotObj = pdf_annot_obj(m_ctx, annot);
                                pdf_dict_put_rect(m_ctx, annotObj, PDF_NAME(Rect), rawPdfRect);
                                pdf_dirty_obj(m_ctx, annotObj);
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

                    // 6. Vector Shape annotations (/Square, /Circle, /Line with custom /AP /N)
                    auto shIt = shapesByPage.find(pageIndex);
                    if (shIt != shapesByPage.end())
                    {
                        for (const ShapeAnnot* shPtr : shIt->second)
                        {
                            const ShapeAnnot& sh = *shPtr;
                            const float sw = std::max(0.5f, sh.strokeWidthPt);
                            const float pad = sw + 6.0f;
                            const PdfRect sb = sh.Bounds();
                            const fz_rect fitzRect{
                                sb.x0 + fitzBounds.x0 - pad,
                                sb.y0 + fitzBounds.y0 - pad,
                                sb.x1 + fitzBounds.x0 + pad,
                                sb.y1 + fitzBounds.y0 + pad
                            };
                            fz_rect rawPdfRect = fz_transform_rect(fitzRect, fitzToPdf);
                            if (rawPdfRect.x1 < rawPdfRect.x0) std::swap(rawPdfRect.x0, rawPdfRect.x1);
                            if (rawPdfRect.y1 < rawPdfRect.y0) std::swap(rawPdfRect.y0, rawPdfRect.y1);

                            const fz_point p0 = fz_transform_point(fz_point{ sh.x0 + fitzBounds.x0, sh.y0 + fitzBounds.y0 }, fitzToPdf);
                            const fz_point p1 = fz_transform_point(fz_point{ sh.x1 + fitzBounds.x0, sh.y1 + fitzBounds.y0 }, fitzToPdf);
                            const float lx0 = p0.x - rawPdfRect.x0, ly0 = p0.y - rawPdfRect.y0;
                            const float lx1 = p1.x - rawPdfRect.x0, ly1 = p1.y - rawPdfRect.y0;
                            const float boxW = std::max(2.0f, rawPdfRect.x1 - rawPdfRect.x0);
                            const float boxH = std::max(2.0f, rawPdfRect.y1 - rawPdfRect.y0);

                            char sbuf[256]{};
                            std::string apStream = "q\n";
                            std::snprintf(sbuf, sizeof(sbuf), "%.4f %.4f %.4f RG %.2f w 1 J 1 j\n",
                                std::clamp(sh.strokeColor.r, 0.0f, 1.0f),
                                std::clamp(sh.strokeColor.g, 0.0f, 1.0f),
                                std::clamp(sh.strokeColor.b, 0.0f, 1.0f),
                                sw);
                            apStream.append(sbuf);

                            const float rx0 = std::min(lx0, lx1), ry0 = std::min(ly0, ly1);
                            const float rw = std::max(0.5f, std::abs(lx1 - lx0));
                            const float rh = std::max(0.5f, std::abs(ly1 - ly0));

                            if (sh.kind == ShapeKind::Rectangle)
                            {
                                std::snprintf(sbuf, sizeof(sbuf), "%.3f %.3f %.3f %.3f re S\n", rx0, ry0, rw, rh);
                                apStream.append(sbuf);
                            }
                            else if (sh.kind == ShapeKind::RoundedRect)
                            {
                                const float rr = std::min({ 10.0f, rw * 0.25f, rh * 0.25f });
                                const float k = rr * 0.5522847f;
                                std::snprintf(sbuf, sizeof(sbuf),
                                    "%.3f %.3f m %.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c "
                                    "%.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c "
                                    "%.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c "
                                    "%.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c h S\n",
                                    rx0 + rr, ry0,
                                    rx0 + rw - rr, ry0,
                                    rx0 + rw - rr + k, ry0, rx0 + rw, ry0 + rr - k, rx0 + rw, ry0 + rr,
                                    rx0 + rw, ry0 + rh - rr,
                                    rx0 + rw, ry0 + rh - rr + k, rx0 + rw - rr + k, ry0 + rh, rx0 + rw - rr, ry0 + rh,
                                    rx0 + rr, ry0 + rh,
                                    rx0 + rr - k, ry0 + rh, rx0, ry0 + rh - rr + k, rx0, ry0 + rh - rr,
                                    rx0, ry0 + rr,
                                    rx0, ry0 + rr - k, rx0 + rr - k, ry0, rx0 + rr, ry0);
                                apStream.append(sbuf);
                            }
                            else if (sh.kind == ShapeKind::Ellipse)
                            {
                                const float cx = rx0 + rw * 0.5f, cy = ry0 + rh * 0.5f;
                                const float ex = rw * 0.5f, ey = rh * 0.5f;
                                const float kx = ex * 0.5522847f, ky = ey * 0.5522847f;
                                std::snprintf(sbuf, sizeof(sbuf),
                                    "%.3f %.3f m "
                                    "%.3f %.3f %.3f %.3f %.3f %.3f c "
                                    "%.3f %.3f %.3f %.3f %.3f %.3f c "
                                    "%.3f %.3f %.3f %.3f %.3f %.3f c "
                                    "%.3f %.3f %.3f %.3f %.3f %.3f c h S\n",
                                    cx + ex, cy,
                                    cx + ex, cy + ky, cx + kx, cy + ey, cx, cy + ey,
                                    cx - kx, cy + ey, cx - ex, cy + ky, cx - ex, cy,
                                    cx - ex, cy - ky, cx - kx, cy - ey, cx, cy - ey,
                                    cx + kx, cy - ey, cx + ex, cy - ky, cx + ex, cy);
                                apStream.append(sbuf);
                            }
                            else
                            {
                                std::snprintf(sbuf, sizeof(sbuf), "%.3f %.3f m %.3f %.3f l S\n", lx0, ly0, lx1, ly1);
                                apStream.append(sbuf);
                                if (sh.kind == ShapeKind::Arrow)
                                {
                                    const float dx = lx1 - lx0, dy = ly1 - ly0;
                                    const float len = std::hypot(dx, dy);
                                    if (len > 1.0f)
                                    {
                                        const float ux = dx / len, uy = dy / len;
                                        const float hl = std::max(8.0f, sw * 4.0f);
                                        const float hw = hl * 0.45f;
                                        const float bx = lx1 - ux * hl, by = ly1 - uy * hl;
                                        std::snprintf(sbuf, sizeof(sbuf),
                                            "%.3f %.3f m %.3f %.3f l %.3f %.3f l S\n",
                                            bx - uy * hw, by + ux * hw,
                                            lx1, ly1,
                                            bx + uy * hw, by - ux * hw);
                                        apStream.append(sbuf);
                                    }
                                }
                            }
                            apStream.append("Q\n");

                            const std::string annotName = sh.PdfAnnotName();
                            const enum pdf_annot_type aType =
                                (sh.kind == ShapeKind::Ellipse) ? PDF_ANNOT_CIRCLE :
                                ((sh.kind == ShapeKind::Line || sh.kind == ShapeKind::Arrow) ? PDF_ANNOT_LINE : PDF_ANNOT_SQUARE);

                            pdf_annot* annot = pdf_create_annot(m_ctx, pdfPage, aType);
                            fz_try(m_ctx)
                            {
                                pdf_set_annot_flags(m_ctx, annot, PDF_ANNOT_IS_PRINT);
                                pdf_set_annot_name(m_ctx, annot, annotName.c_str());
                                const float rgb[3] = {
                                    std::clamp(sh.strokeColor.r, 0.0f, 1.0f),
                                    std::clamp(sh.strokeColor.g, 0.0f, 1.0f),
                                    std::clamp(sh.strokeColor.b, 0.0f, 1.0f)
                                };
                                pdf_set_annot_color(m_ctx, annot, 3, rgb);
                                pdf_obj* annotObj = pdf_annot_obj(m_ctx, annot);
                                pdf_dict_put_rect(m_ctx, annotObj, PDF_NAME(Rect), rawPdfRect);
                                if (aType == PDF_ANNOT_LINE)
                                {
                                    pdf_obj* larr = pdf_new_array(m_ctx, pdfDoc, 4);
                                    pdf_array_push_real(m_ctx, larr, p0.x);
                                    pdf_array_push_real(m_ctx, larr, p0.y);
                                    pdf_array_push_real(m_ctx, larr, p1.x);
                                    pdf_array_push_real(m_ctx, larr, p1.y);
                                    pdf_dict_put_drop(m_ctx, annotObj, PDF_NAME(L), larr);
                                    if (sh.kind == ShapeKind::Arrow)
                                    {
                                        pdf_obj* le = pdf_new_array(m_ctx, pdfDoc, 2);
                                        pdf_array_push_name(m_ctx, le, "None");
                                        pdf_array_push_name(m_ctx, le, "OpenArrow");
                                        pdf_dict_put_drop(m_ctx, annotObj, PDF_NAME(LE), le);
                                    }
                                }

                                pdf_obj* apDict = pdf_new_dict(m_ctx, pdfDoc, 6);
                                pdf_obj* apRef = nullptr;
                                fz_buffer* stmBuf = nullptr;
                                fz_try(m_ctx)
                                {
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Type), "XObject");
                                    pdf_dict_put_name(m_ctx, apDict, PDF_NAME(Subtype), "Form");
                                    pdf_dict_put_int(m_ctx, apDict, PDF_NAME(FormType), 1);
                                    pdf_dict_put_rect(m_ctx, apDict, PDF_NAME(BBox), fz_rect{ 0.0f, 0.0f, boxW, boxH });
                                    pdf_dict_put_matrix(m_ctx, apDict, PDF_NAME(Matrix), fz_identity);
                                    stmBuf = fz_new_buffer_from_copied_data(
                                        m_ctx,
                                        reinterpret_cast<const unsigned char*>(apStream.data()),
                                        apStream.size());
                                    apRef = pdf_add_stream(m_ctx, pdfDoc, stmBuf, apDict, 0);
                                    pdf_obj* apEntry = pdf_new_dict(m_ctx, pdfDoc, 1);
                                    pdf_dict_put_drop(m_ctx, apEntry, PDF_NAME(N), apRef);
                                    apRef = nullptr;
                                    pdf_dict_put_drop(m_ctx, annotObj, PDF_NAME(AP), apEntry);
                                    pdf_set_annot_resynthesised(m_ctx, annot);
                                    pdf_dirty_obj(m_ctx, annotObj);
                                }
                                fz_always(m_ctx)
                                {
                                    if (stmBuf) fz_drop_buffer(m_ctx, stmBuf);
                                    if (apRef) pdf_drop_obj(m_ctx, apRef);
                                    pdf_drop_obj(m_ctx, apDict);
                                }
                                fz_catch(m_ctx) { fz_rethrow(m_ctx); }
                                newlyAddedMap[annotName] = pageIndex;
                            }
                            fz_always(m_ctx) { pdf_drop_annot(m_ctx, annot); }
                            fz_catch(m_ctx) { fz_rethrow(m_ctx); }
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

        // Write atomically to sibling temporary file (full clean rewrite after structural page edits,
        // otherwise incremental whenever supported).
        pdf_write_options writeOpts = pdf_default_write_options;
        writeOpts.do_appearance = 0; // Preserve custom variable-width /AP streams!
        writeOpts.do_compress = 1;
        if (m_structureDirty)
        {
            incrementalUsed = false;
            writeOpts.do_incremental = 0;
            writeOpts.do_garbage = 1;
        }
        else
        {
            incrementalUsed = (pdf_can_be_saved_incrementally(m_ctx, pdfDoc) != 0);
            writeOpts.do_incremental = incrementalUsed ? 1 : 0;
        }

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
        m_structureDirty = false;
        m_formsDirty = false;

        std::string reopenErr;
        if (!OpenInternal(targetPath, true, reopenErr))
        {
            outResult.error = "Saved file, but failed to reopen: " + reopenErr;
            return false;
        }
    }
    else
    {
        // Save a Copy: atomically place copy at targetPath.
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

        if (m_structureDirty || m_formsDirty)
        {
            // Keep the live in-memory structural/form edits intact; remove the temporary
            // copy-only annotations added above so the open doc isn't duplicated.
            fz_try(m_ctx)
            {
                pdf_document* curPdf = pdf_specifics(m_ctx, m_doc);
                if (curPdf && !newlyAddedMap.empty())
                {
                    std::unordered_map<uint32_t, std::unordered_set<std::string>> removeByPage;
                    for (const auto& [name, p] : newlyAddedMap)
                    {
                        removeByPage[p].insert(name);
                    }
                    for (const auto& [p, names] : removeByPage)
                    {
                        pdf_page* pg = nullptr;
                        fz_try(m_ctx)
                        {
                            pg = pdf_load_page(m_ctx, curPdf, static_cast<int>(p));
                            std::vector<pdf_annot*> toDel;
                            for (pdf_annot* a = pdf_first_annot(m_ctx, pg); a != nullptr; a = pdf_next_annot(m_ctx, a))
                            {
                                const char* nm = pdf_annot_name(m_ctx, a);
                                if (nm && names.find(nm) != names.end()) toDel.push_back(a);
                            }
                            for (pdf_annot* a : toDel) pdf_delete_annot(m_ctx, pg, a);
                        }
                        fz_always(m_ctx)
                        {
                            if (pg) pdf_drop_page(m_ctx, pg);
                        }
                        fz_catch(m_ctx) {}
                    }
                }
            }
            fz_catch(m_ctx) {}
        }
        else
        {
            // Re-open original unmodified file cleanly so in-memory pdf_document stays pristine.
            std::string reopenErr;
            OpenInternal(originalPath, true, reopenErr);
        }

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

void MuPdfEngine::InvalidatePageCaches(uint32_t pageIndex)
{
    auto dlIt = m_lruMap.find(pageIndex);
    if (dlIt != m_lruMap.end())
    {
        if (dlIt->second->list && m_ctx)
        {
            fz_drop_display_list(m_ctx, dlIt->second->list);
        }
        const size_t est = dlIt->second->estimatedBytes;
        m_cachedBytes = (m_cachedBytes >= est) ? (m_cachedBytes - est) : 0;
        m_lruList.erase(dlIt->second);
        m_lruMap.erase(dlIt);
    }

    auto txIt = m_textLruMap.find(pageIndex);
    if (txIt != m_textLruMap.end())
    {
        m_textLruList.erase(txIt->second);
        m_textLruMap.erase(txIt);
    }
}

void MuPdfEngine::RefreshPageMetrics()
{
    ClearCache();
    m_textLruList.clear();
    m_textLruMap.clear();

    if (!m_ctx || !m_doc)
    {
        m_pageSizes.clear();
        m_pageOrigins.clear();
        return;
    }

    int count = 0;
    fz_try(m_ctx)
    {
        count = fz_count_pages(m_ctx, m_doc);
    }
    fz_catch(m_ctx)
    {
        count = 0;
    }
    if (count < 0) count = 0;

    m_pageSizes.clear();
    m_pageSizes.reserve(static_cast<size_t>(count));
    m_pageOrigins.clear();
    m_pageOrigins.reserve(static_cast<size_t>(count));

    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    for (int i = 0; i < count; ++i)
    {
        PageSize ps{};
        float ox = 0.0f;
        float oy = 0.0f;
        fz_page* page = nullptr;
        fz_try(m_ctx)
        {
            fz_rect bounds{};
            if (pdfDoc)
            {
                pdf_obj* pageObj = pdf_lookup_page_obj(m_ctx, pdfDoc, i);
                if (pageObj)
                {
                    fz_matrix pageCtm{};
                    pdf_page_obj_transform(m_ctx, pageObj, &bounds, &pageCtm);
                    bounds = fz_transform_rect(bounds, pageCtm);
                }
                else
                {
                    page = fz_load_page(m_ctx, m_doc, i);
                    bounds = fz_bound_page(m_ctx, page);
                }
            }
            else
            {
                page = fz_load_page(m_ctx, m_doc, i);
                bounds = fz_bound_page(m_ctx, page);
            }
            ox = std::isfinite(bounds.x0) ? bounds.x0 : 0.0f;
            oy = std::isfinite(bounds.y0) ? bounds.y0 : 0.0f;
            ps = SanitizePageSize(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0);
        }
        fz_always(m_ctx)
        {
            if (page) fz_drop_page(m_ctx, page);
        }
        fz_catch(m_ctx)
        {
            ps = PageSize{};
            ox = 0.0f;
            oy = 0.0f;
        }
        m_pageSizes.push_back(ps);
        m_pageOrigins.emplace_back(ox, oy);
    }
}

bool MuPdfEngine::ReorderPages(const std::vector<uint32_t>& newToOld, std::string& outError)
{
    if (!m_ctx || !m_doc)
    {
        outError = "No document is open.";
        return false;
    }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc)
    {
        outError = "Document is not a PDF.";
        return false;
    }

    const uint32_t count = static_cast<uint32_t>(m_pageSizes.size());
    if (newToOld.size() != count)
    {
        outError = "Reorder permutation length mismatch.";
        return false;
    }
    std::vector<uint8_t> seen(count, 0);
    for (uint32_t idx : newToOld)
    {
        if (idx >= count || seen[idx])
        {
            outError = "Invalid reorder permutation.";
            return false;
        }
        seen[idx] = 1;
    }

    bool noOp = true;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (newToOld[i] != i)
        {
            noOp = false;
            break;
        }
    }
    if (noOp) return true;

    std::vector<pdf_obj*> keptPages;
    keptPages.resize(count, nullptr);
    bool ok = false;

    fz_try(m_ctx)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            keptPages[i] = pdf_keep_obj(m_ctx, pdf_lookup_page_obj(m_ctx, pdfDoc, static_cast<int>(i)));
        }
        for (int i = static_cast<int>(count) - 1; i >= 0; --i)
        {
            pdf_delete_page(m_ctx, pdfDoc, i);
        }
        for (uint32_t i = 0; i < count; ++i)
        {
            pdf_insert_page(m_ctx, pdfDoc, -1, keptPages[newToOld[i]]);
        }
        ok = true;
    }
    fz_always(m_ctx)
    {
        for (pdf_obj* obj : keptPages)
        {
            if (obj) pdf_drop_obj(m_ctx, obj);
        }
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to reorder pages.";
        ok = false;
    }

    if (!ok) return false;

    // Remap m_savedAnnotPages.
    std::unordered_map<uint32_t, uint32_t> oldToNew;
    for (uint32_t n = 0; n < count; ++n) oldToNew[newToOld[n]] = n;
    for (auto& [nm, p] : m_savedAnnotPages)
    {
        auto it = oldToNew.find(p);
        if (it != oldToNew.end()) p = it->second;
    }

    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::RotatePages(const std::vector<uint32_t>& pageIndices, int deltaDegreesCW, std::string& outError)
{
    if (!m_ctx || !m_doc)
    {
        outError = "No document is open.";
        return false;
    }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc)
    {
        outError = "Document is not a PDF.";
        return false;
    }

    const int normDelta = ((deltaDegreesCW % 360) + 360) % 360;
    if (normDelta == 0) return true;
    if (normDelta != 90 && normDelta != 180 && normDelta != 270)
    {
        outError = "Page rotation must be a multiple of 90 degrees.";
        return false;
    }

    std::set<uint32_t> uniquePages;
    for (uint32_t p : pageIndices)
    {
        if (p < m_pageSizes.size()) uniquePages.insert(p);
    }
    if (uniquePages.empty()) return true;

    bool ok = false;
    fz_try(m_ctx)
    {
        for (uint32_t p : uniquePages)
        {
            pdf_obj* pageObj = pdf_lookup_page_obj(m_ctx, pdfDoc, static_cast<int>(p));
            const int curRot = pdf_dict_get_inheritable_int(m_ctx, pageObj, PDF_NAME(Rotate));
            const int newRot = ((curRot + normDelta) % 360 + 360) % 360;
            pdf_dict_put_int(m_ctx, pageObj, PDF_NAME(Rotate), newRot);
            pdf_dirty_obj(m_ctx, pageObj);
        }
        ok = true;
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to rotate pages.";
        ok = false;
    }

    if (!ok) return false;

    m_structureDirty = true;
    // Update metrics for the rotated pages & drop their cached display lists / text.
    for (uint32_t p : uniquePages)
    {
        InvalidatePageCaches(p);
        fz_page* page = nullptr;
        fz_try(m_ctx)
        {
            page = fz_load_page(m_ctx, m_doc, static_cast<int>(p));
            fz_rect bounds = fz_bound_page(m_ctx, page);
            m_pageOrigins[p] = { bounds.x0, bounds.y0 };
            m_pageSizes[p] = {
                std::max(1.0f, bounds.x1 - bounds.x0),
                std::max(1.0f, bounds.y1 - bounds.y0)
            };
        }
        fz_always(m_ctx)
        {
            if (page) fz_drop_page(m_ctx, page);
        }
        fz_catch(m_ctx) {}
    }
    return true;
}

bool MuPdfEngine::DeletePages(const std::vector<uint32_t>& pageIndices, std::string& outError)
{
    if (!m_ctx || !m_doc)
    {
        outError = "No document is open.";
        return false;
    }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc)
    {
        outError = "Document is not a PDF.";
        return false;
    }

    const uint32_t count = static_cast<uint32_t>(m_pageSizes.size());
    std::set<uint32_t> toDelete;
    for (uint32_t p : pageIndices)
    {
        if (p < count) toDelete.insert(p);
    }
    if (toDelete.empty()) return true;
    if (toDelete.size() >= count)
    {
        outError = "Cannot delete all pages from a document.";
        return false;
    }

    std::vector<uint32_t> desc(toDelete.begin(), toDelete.end());
    std::sort(desc.begin(), desc.end(), std::greater<uint32_t>());

    bool ok = false;
    fz_try(m_ctx)
    {
        for (uint32_t p : desc)
        {
            pdf_delete_page(m_ctx, pdfDoc, static_cast<int>(p));
        }
        ok = true;
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to delete pages.";
        ok = false;
    }

    if (!ok) return false;

    // Build old -> new map and prune deleted pages from session tracking maps.
    std::unordered_map<uint32_t, uint32_t> oldToNew;
    uint32_t newIdx = 0;
    for (uint32_t oldIdx = 0; oldIdx < count; ++oldIdx)
    {
        if (toDelete.find(oldIdx) == toDelete.end())
        {
            oldToNew[oldIdx] = newIdx++;
        }
    }
    for (auto it = m_savedAnnotPages.begin(); it != m_savedAnnotPages.end(); )
    {
        auto mapIt = oldToNew.find(it->second);
        if (mapIt == oldToNew.end())
        {
            m_hiddenAnnotNames.erase(it->first);
            it = m_savedAnnotPages.erase(it);
        }
        else
        {
            it->second = mapIt->second;
            ++it;
        }
    }

    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::MergePdf(
    const std::wstring& srcPath,
    uint32_t insertAtIndex,
    uint32_t& outInsertedCount,
    std::string& outError)
{
    outInsertedCount = 0;
    if (!m_ctx || !m_doc)
    {
        outError = "No document is open.";
        return false;
    }
    pdf_document* dstDoc = pdf_specifics(m_ctx, m_doc);
    if (!dstDoc)
    {
        outError = "Current document is not a PDF.";
        return false;
    }

    const std::string srcUtf8 = WideToUtf8(srcPath);
    if (srcUtf8.empty())
    {
        outError = "Invalid merge file path.";
        return false;
    }

    const uint32_t curCount = static_cast<uint32_t>(m_pageSizes.size());
    const uint32_t insertAt = std::min(insertAtIndex, curCount);

    pdf_document* srcDoc = nullptr;
    pdf_graft_map* map = nullptr;
    int inserted = 0;
    bool ok = false;

    fz_try(m_ctx)
    {
        srcDoc = pdf_open_document(m_ctx, srcUtf8.c_str());
        const int srcCount = pdf_count_pages(m_ctx, srcDoc);
        if (srcCount > 0)
        {
            map = pdf_new_graft_map(m_ctx, dstDoc);
            for (int i = 0; i < srcCount; ++i)
            {
                pdf_graft_mapped_page(m_ctx, map, static_cast<int>(insertAt) + i, srcDoc, i);
                ++inserted;
            }
        }
        ok = true;
    }
    fz_always(m_ctx)
    {
        if (map) pdf_drop_graft_map(m_ctx, map);
        if (srcDoc) pdf_drop_document(m_ctx, srcDoc);
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to merge PDF.";
        ok = false;
    }

    if (!ok) return false;

    outInsertedCount = static_cast<uint32_t>(inserted);
    if (inserted > 0)
    {
        for (auto& [nm, p] : m_savedAnnotPages)
        {
            if (p >= insertAt)
            {
                p += static_cast<uint32_t>(inserted);
            }
        }
        m_structureDirty = true;
        RefreshPageMetrics();
    }
    return true;
}

bool MuPdfEngine::ExtractPages(
    const std::vector<uint32_t>& pageIndices,
    const std::wstring& targetPath,
    std::string& outError)
{
    if (!m_ctx || !m_doc)
    {
        outError = "No document is open.";
        return false;
    }
    pdf_document* srcDoc = pdf_specifics(m_ctx, m_doc);
    if (!srcDoc)
    {
        outError = "Document is not a PDF.";
        return false;
    }
    if (pageIndices.empty())
    {
        outError = "No pages selected for extraction.";
        return false;
    }
    for (uint32_t p : pageIndices)
    {
        if (p >= m_pageSizes.size())
        {
            outError = "Page index out of range.";
            return false;
        }
    }

    const std::wstring tmpPath = targetPath + L".tmp";
    const std::string tmpUtf8 = WideToUtf8(tmpPath);
    if (tmpUtf8.empty())
    {
        outError = "Invalid output file path.";
        return false;
    }

    pdf_document* dstDoc = nullptr;
    pdf_graft_map* map = nullptr;
    bool ok = false;

    fz_try(m_ctx)
    {
        dstDoc = pdf_create_document(m_ctx);
        map = pdf_new_graft_map(m_ctx, dstDoc);
        for (uint32_t p : pageIndices)
        {
            pdf_graft_mapped_page(m_ctx, map, -1, srcDoc, static_cast<int>(p));
        }

        pdf_write_options opts = pdf_default_write_options;
        opts.do_compress = 1;
        opts.do_garbage = 1;
        opts.do_incremental = 0;
        opts.do_appearance = 0;
        pdf_save_document(m_ctx, dstDoc, tmpUtf8.c_str(), &opts);
        ok = true;
    }
    fz_always(m_ctx)
    {
        if (map) pdf_drop_graft_map(m_ctx, map);
        if (dstDoc) pdf_drop_document(m_ctx, dstDoc);
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to extract pages.";
        ok = false;
    }

    if (!ok)
    {
        DeleteFileW(tmpPath.c_str());
        return false;
    }

    FlushFileToDisk(tmpPath);
    const bool targetExists = (GetFileAttributesW(targetPath.c_str()) != INVALID_FILE_ATTRIBUTES);
    BOOL swapped = FALSE;
    DWORD swapErr = 0;
    if (targetExists)
    {
        swapped = ReplaceFileW(targetPath.c_str(), tmpPath.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr);
        if (!swapped) swapErr = GetLastError();
    }
    else
    {
        swapped = MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!swapped) swapErr = GetLastError();
    }
    if (!swapped)
    {
        DeleteFileW(tmpPath.c_str());
        outError = "Failed to finalize extracted PDF: " + FormatWin32Error(swapErr);
        return false;
    }
    return true;
}

bool MuPdfEngine::DuplicatePages(const std::vector<uint32_t>& pageIndices, std::string& outError)
{
    if (!m_ctx || !m_doc) { outError = "No document is open."; return false; }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc) { outError = "Document is not a PDF."; return false; }

    std::vector<uint32_t> sorted;
    for (uint32_t p : pageIndices) if (p < m_pageSizes.size()) sorted.push_back(p);
    if (sorted.empty()) return true;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

    pdf_graft_map* map = nullptr;
    bool ok = false;
    fz_try(m_ctx)
    {
        map = pdf_new_graft_map(m_ctx, pdfDoc);
        for (auto it = sorted.rbegin(); it != sorted.rend(); ++it)
        {
            const int srcIdx = static_cast<int>(*it);
            pdf_graft_mapped_page(m_ctx, map, srcIdx + 1, pdfDoc, srcIdx);
            // Rename copied brink /NM annotations on the duplicate page so m_hiddenAnnotNames
            // does not suppress them while the original page's live annotations remain editable.
            if (!m_hiddenAnnotNames.empty())
            {
                pdf_obj* dupPageObj = pdf_lookup_page_obj(m_ctx, pdfDoc, srcIdx + 1);
                pdf_obj* annots = dupPageObj ? pdf_dict_get(m_ctx, dupPageObj, PDF_NAME(Annots)) : nullptr;
                if (annots && pdf_is_array(m_ctx, annots))
                {
                    const int nAnn = pdf_array_len(m_ctx, annots);
                    for (int ai = 0; ai < nAnn; ++ai)
                    {
                        pdf_obj* aObj = pdf_array_get(m_ctx, annots, ai);
                        pdf_obj* nmObj = aObj ? pdf_dict_get(m_ctx, aObj, PDF_NAME(NM)) : nullptr;
                        if (nmObj && pdf_is_string(m_ctx, nmObj))
                        {
                            const char* nm = pdf_to_text_string(m_ctx, nmObj);
                            if (nm && std::strncmp(nm, "brink-", 6) == 0)
                            {
                                char renamed[96]{};
                                std::snprintf(renamed, sizeof(renamed), "%s-dup%d-%d", nm, srcIdx + 1, ai);
                                pdf_dict_put_text_string(m_ctx, aObj, PDF_NAME(NM), renamed);
                            }
                        }
                    }
                }
            }
        }
        ok = true;
    }
    fz_always(m_ctx) { if (map) pdf_drop_graft_map(m_ctx, map); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to duplicate pages."; ok = false; }
    if (!ok) return false;

    for (auto it = sorted.rbegin(); it != sorted.rend(); ++it)
    {
        const uint32_t insertAt = *it + 1;
        for (auto& [nm, p] : m_savedAnnotPages) if (p >= insertAt) p += 1;
    }
    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::InsertBlankPage(uint32_t insertAtIndex, float widthPt, float heightPt, std::string& outError)
{
    if (!m_ctx || !m_doc) { outError = "No document is open."; return false; }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc) { outError = "Document is not a PDF."; return false; }

    const uint32_t count = static_cast<uint32_t>(m_pageSizes.size());
    const uint32_t insertAt = std::min(insertAtIndex, count);
    const float w = std::max(72.0f, widthPt > 0.0f ? widthPt : 595.28f);
    const float h = std::max(72.0f, heightPt > 0.0f ? heightPt : 841.89f);

    pdf_obj* pageObj = nullptr;
    pdf_obj* resDict = nullptr;
    fz_buffer* contentBuf = nullptr;
    bool ok = false;
    fz_try(m_ctx)
    {
        resDict = pdf_new_dict(m_ctx, pdfDoc, 1);
        contentBuf = fz_new_buffer(m_ctx, 1);
        pageObj = pdf_add_page(m_ctx, pdfDoc, fz_rect{ 0.0f, 0.0f, w, h }, 0, resDict, contentBuf);
        pdf_insert_page(m_ctx, pdfDoc, static_cast<int>(insertAt), pageObj);
        ok = true;
    }
    fz_always(m_ctx)
    {
        if (pageObj) pdf_drop_obj(m_ctx, pageObj);
        if (resDict) pdf_drop_obj(m_ctx, resDict);
        if (contentBuf) fz_drop_buffer(m_ctx, contentBuf);
    }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to insert blank page."; ok = false; }
    if (!ok) return false;

    for (auto& [nm, p] : m_savedAnnotPages) if (p >= insertAt) p += 1;
    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::GetDocumentProperties(DocumentProperties& outProps) const
{
    outProps = DocumentProperties{};
    outProps.pageCount = static_cast<uint32_t>(m_pageSizes.size());
    outProps.hasDigitalSignatures = m_hasDigitalSignatures;
    if (!m_pageSizes.empty())
    {
        outProps.firstPageWidthPt = m_pageSizes[0].widthPt;
        outProps.firstPageHeightPt = m_pageSizes[0].heightPt;
    }
    if (!m_filePath.empty())
    {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(m_filePath.c_str(), GetFileExInfoStandard, &fad))
        {
            outProps.fileSizeBytes = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        }
    }
    if (!m_ctx || !m_doc) return true;
    fz_try(m_ctx)
    {
        char buf[256]{};
        if (fz_lookup_metadata(m_ctx, m_doc, FZ_META_INFO_TITLE, buf, sizeof(buf)) > 0) outProps.title = buf;
        buf[0] = '\0';
        if (fz_lookup_metadata(m_ctx, m_doc, FZ_META_INFO_AUTHOR, buf, sizeof(buf)) > 0) outProps.author = buf;
        buf[0] = '\0';
        if (fz_lookup_metadata(m_ctx, m_doc, FZ_META_INFO_SUBJECT, buf, sizeof(buf)) > 0) outProps.subject = buf;
        buf[0] = '\0';
        if (fz_lookup_metadata(m_ctx, m_doc, FZ_META_INFO_CREATOR, buf, sizeof(buf)) > 0) outProps.creator = buf;
        buf[0] = '\0';
        if (fz_lookup_metadata(m_ctx, m_doc, FZ_META_INFO_PRODUCER, buf, sizeof(buf)) > 0) outProps.producer = buf;
        buf[0] = '\0';
        if (fz_lookup_metadata(m_ctx, m_doc, FZ_META_FORMAT, buf, sizeof(buf)) > 0) outProps.pdfVersion = buf;
    }
    fz_catch(m_ctx) {}
    return true;
}

bool MuPdfEngine::GetPageFormFields(uint32_t pageIndex, std::vector<FormFieldInfo>& outFields)
{
    outFields.clear();
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size())
    {
        return false;
    }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc)
    {
        return true; // Non-PDF document has no AcroForms
    }

    pdf_page* pdfPage = nullptr;
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, pdfDoc, static_cast<int>(pageIndex));
        const fz_rect pageBounds = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX);

        uint32_t idx = 0;
        for (pdf_annot* widget = pdf_first_widget(m_ctx, pdfPage);
             widget != nullptr;
             widget = pdf_next_widget(m_ctx, widget), ++idx)
        {
            FormFieldInfo info{};
            info.pageIndex = pageIndex;
            info.widgetIndex = idx;

            const enum pdf_widget_type wtype = pdf_widget_type(m_ctx, widget);
            switch (wtype)
            {
            case PDF_WIDGET_TYPE_TEXT: info.kind = FormFieldKind::Text; break;
            case PDF_WIDGET_TYPE_CHECKBOX: info.kind = FormFieldKind::Checkbox; break;
            case PDF_WIDGET_TYPE_RADIOBUTTON: info.kind = FormFieldKind::RadioButton; break;
            case PDF_WIDGET_TYPE_COMBOBOX: info.kind = FormFieldKind::ComboBox; break;
            case PDF_WIDGET_TYPE_LISTBOX: info.kind = FormFieldKind::ListBox; break;
            case PDF_WIDGET_TYPE_SIGNATURE: info.kind = FormFieldKind::Signature; break;
            default: info.kind = FormFieldKind::Unknown; break;
            }

            const fz_rect wr = pdf_bound_widget(m_ctx, widget);
            info.rect = PdfRect{
                wr.x0 - pageBounds.x0,
                wr.y0 - pageBounds.y0,
                wr.x1 - pageBounds.x0,
                wr.y1 - pageBounds.y0
            };

            pdf_obj* wobj = pdf_annot_obj(m_ctx, widget);
            char* namePtr = nullptr;
            fz_try(m_ctx)
            {
                namePtr = pdf_load_field_name(m_ctx, wobj);
                if (namePtr) info.fieldName = namePtr;
            }
            fz_always(m_ctx)
            {
                if (namePtr) fz_free(m_ctx, namePtr);
            }
            fz_catch(m_ctx) {}

            if (const char* lbl = pdf_annot_field_label(m_ctx, widget))
            {
                info.label = lbl;
            }

            const int flags = pdf_annot_field_flags(m_ctx, widget);
            info.readOnly = (pdf_widget_is_readonly(m_ctx, widget) != 0) || ((flags & PDF_FIELD_IS_READ_ONLY) != 0);
            info.multiline = (flags & PDF_TX_FIELD_IS_MULTILINE) != 0;
            info.password = (flags & PDF_TX_FIELD_IS_PASSWORD) != 0;

            if (info.kind == FormFieldKind::Text)
            {
                info.maxLength = pdf_text_widget_max_len(m_ctx, widget);
                if (const char* val = pdf_annot_field_value(m_ctx, widget))
                {
                    info.value = val;
                }
            }
            else if (info.kind == FormFieldKind::Checkbox || info.kind == FormFieldKind::RadioButton)
            {
                pdf_obj* onObj = pdf_button_field_on_state(m_ctx, wobj);
                if (onObj)
                {
                    const char* onName = pdf_to_name(m_ctx, onObj);
                    if (onName && onName[0]) info.onStateName = onName;
                }
                if (info.onStateName.empty()) info.onStateName = "Yes";

                pdf_obj* asObj = pdf_dict_get(m_ctx, wobj, PDF_NAME(AS));
                const char* asName = asObj ? pdf_to_name(m_ctx, asObj) : "";
                if (asName && asName[0])
                {
                    info.checked = (std::strcmp(asName, "Off") != 0);
                    info.value = asName;
                }
                else if (const char* val = pdf_annot_field_value(m_ctx, widget))
                {
                    info.value = val;
                    info.checked = (val[0] != '\0' && std::strcmp(val, "Off") != 0 &&
                                    (info.kind == FormFieldKind::Checkbox || info.onStateName == val));
                }
            }
            else if (info.kind == FormFieldKind::ComboBox || info.kind == FormFieldKind::ListBox)
            {
                const int optCount = pdf_choice_widget_options(m_ctx, widget, 0, nullptr);
                if (optCount > 0 && optCount <= 512)
                {
                    std::vector<const char*> disp(static_cast<size_t>(optCount), nullptr);
                    std::vector<const char*> exp(static_cast<size_t>(optCount), nullptr);
                    pdf_choice_widget_options(m_ctx, widget, 0, disp.data());
                    pdf_choice_widget_options(m_ctx, widget, 1, exp.data());
                    for (int oi = 0; oi < optCount; ++oi)
                    {
                        info.options.emplace_back(disp[oi] ? disp[oi] : "");
                        info.exportOptions.emplace_back(exp[oi] ? exp[oi] : (disp[oi] ? disp[oi] : ""));
                    }
                }
                const int valCount = pdf_choice_widget_value(m_ctx, widget, nullptr);
                if (valCount > 0 && valCount <= 64)
                {
                    std::vector<const char*> vals(static_cast<size_t>(valCount), nullptr);
                    pdf_choice_widget_value(m_ctx, widget, vals.data());
                    if (vals[0]) info.value = vals[0];
                }
                else if (const char* val = pdf_annot_field_value(m_ctx, widget))
                {
                    info.value = val;
                }
            }

            outFields.push_back(std::move(info));
        }
    }
    fz_always(m_ctx)
    {
        if (pdfPage) pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        return false;
    }

    return true;
}

bool MuPdfEngine::SetFormFieldValue(
    uint32_t pageIndex,
    uint32_t widgetIndex,
    const std::string& valueUtf8,
    bool isToggle,
    std::vector<uint32_t>& outAffectedPages,
    std::string& outError)
{
    outAffectedPages.clear();
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size())
    {
        outError = "Invalid page index.";
        return false;
    }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc)
    {
        outError = "Document is not a PDF.";
        return false;
    }

    std::string targetFieldName;
    bool isRadio = false;
    bool ok = false;

    pdf_page* pdfPage = nullptr;
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, pdfDoc, static_cast<int>(pageIndex));
        pdf_annot* target = nullptr;
        uint32_t idx = 0;
        for (pdf_annot* w = pdf_first_widget(m_ctx, pdfPage); w != nullptr; w = pdf_next_widget(m_ctx, w), ++idx)
        {
            if (idx == widgetIndex)
            {
                target = w;
                break;
            }
        }
        if (!target)
        {
            fz_throw(m_ctx, FZ_ERROR_GENERIC, "Form widget not found.");
        }
        if (pdf_widget_is_readonly(m_ctx, target))
        {
            fz_throw(m_ctx, FZ_ERROR_GENERIC, "Form field is read-only.");
        }

        const enum pdf_widget_type wtype = pdf_widget_type(m_ctx, target);
        isRadio = (wtype == PDF_WIDGET_TYPE_RADIOBUTTON);
        pdf_obj* wobj = pdf_annot_obj(m_ctx, target);
        char* namePtr = pdf_load_field_name(m_ctx, wobj);
        if (namePtr)
        {
            targetFieldName = namePtr;
            fz_free(m_ctx, namePtr);
        }

        if (wtype == PDF_WIDGET_TYPE_TEXT)
        {
            // ignore_trigger_events = 1 => strictly NO JavaScript execution.
            pdf_set_annot_field_value(m_ctx, pdfDoc, target, valueUtf8.c_str(), 1);
            pdf_update_widget(m_ctx, target);
            pdf_dirty_obj(m_ctx, wobj);
            ok = true;
        }
        else if (wtype == PDF_WIDGET_TYPE_CHECKBOX || wtype == PDF_WIDGET_TYPE_RADIOBUTTON)
        {
            if (isToggle)
            {
                pdf_toggle_widget(m_ctx, target);
            }
            else
            {
                pdf_set_annot_field_value(m_ctx, pdfDoc, target, valueUtf8.c_str(), 1);
            }
            pdf_update_widget(m_ctx, target);
            pdf_dirty_obj(m_ctx, wobj);
            ok = true;
        }
        else if (wtype == PDF_WIDGET_TYPE_COMBOBOX || wtype == PDF_WIDGET_TYPE_LISTBOX)
        {
            const char* opts[1] = { valueUtf8.c_str() };
            pdf_choice_widget_set_value(m_ctx, target, 1, opts);
            pdf_update_widget(m_ctx, target);
            pdf_dirty_obj(m_ctx, wobj);
            ok = true;
        }
        else
        {
            fz_throw(m_ctx, FZ_ERROR_GENERIC, "Unsupported form widget type.");
        }
    }
    fz_always(m_ctx)
    {
        if (pdfPage) pdf_drop_page(m_ctx, pdfPage);
    }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to update form field.";
        ok = false;
    }

    if (!ok) return false;

    m_formsDirty = true;
    outAffectedPages.push_back(pageIndex);

    // If a radio button changed, also update its sibling pages (bounded scan of cached display lists).
    if (isRadio && !targetFieldName.empty())
    {
        // Only invalidate cached display lists on other pages so we don't scan 500 untouched pages.
        std::vector<uint32_t> cachedPages;
        for (const auto& entry : m_lruList)
        {
            if (entry.pageIndex != pageIndex) cachedPages.push_back(entry.pageIndex);
        }
        for (uint32_t p : cachedPages)
        {
            outAffectedPages.push_back(p);
        }
    }

    for (uint32_t p : outAffectedPages)
    {
        InvalidatePageCaches(p);
    }
    return true;
}

} // namespace brink
