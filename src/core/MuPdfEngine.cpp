#include "MuPdfEngine.h"
#include "CoreUtils.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace brink
{

namespace
{

uint32_t AsciiLower(uint32_t cp) noexcept { return (cp >= 'A' && cp <= 'Z') ? (cp + 32) : cp; }

void AppendUtf8(std::string& out, uint32_t cp)
{
    if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FF) { out.push_back(static_cast<char>(0xC0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
    else if (cp <= 0xFFFF) { out.push_back(static_cast<char>(0xE0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
    else if (cp <= 0x10FFFF) { out.push_back(static_cast<char>(0xF0 | (cp >> 18))); out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
}

std::vector<uint32_t> DecodeUtf8(const std::string& s, bool toLower)
{
    std::vector<uint32_t> out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); )
    {
        const unsigned char b0 = static_cast<unsigned char>(s[i]);
        uint32_t cp = b0;
        size_t adv = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < s.size()) { cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F); adv = 2; }
        else if ((b0 & 0xF0) == 0xE0 && i + 2 < s.size()) { cp = ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 2]) & 0x3F); adv = 3; }
        else if ((b0 & 0xF8) == 0xF0 && i + 3 < s.size()) { cp = ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) | ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 3]) & 0x3F); adv = 4; }
        out.push_back(toLower ? AsciiLower(cp) : cp);
        i += adv;
    }
    return out;
}

bool WalkAcroFormFieldsForSig(fz_context* ctx, pdf_obj* arr, bool inheritedSig, int depth, int* visited, int& count, int cap)
{
    if (!arr || !pdf_is_array(ctx, arr) || depth > 12) return false;
    const int n = pdf_array_len(ctx, arr);
    for (int i = 0; i < n; ++i)
    {
        pdf_obj* item = pdf_array_get(ctx, arr, i);
        if (!item) continue;
        if (pdf_is_indirect(ctx, item))
        {
            const int num = pdf_to_num(ctx, item);
            bool seen = false;
            for (int k = 0; k < count; ++k) if (visited[k] == num) { seen = true; break; }
            if (seen) continue;
            if (count < cap) visited[count++] = num;
        }
        pdf_obj* res = pdf_resolve_indirect(ctx, item);
        if (!pdf_is_dict(ctx, res)) continue;

        pdf_obj* ft = pdf_dict_get(ctx, res, PDF_NAME(FT));
        const bool isSig = ft ? pdf_name_eq(ctx, ft, PDF_NAME(Sig)) : inheritedSig;
        if (isSig) return true;
        if (pdf_obj* v = pdf_dict_get(ctx, res, PDF_NAME(V)); v && pdf_is_dict(ctx, v))
        {
            pdf_obj* vt = pdf_dict_get(ctx, v, PDF_NAME(Type));
            if ((vt && pdf_name_eq(ctx, vt, PDF_NAME(Sig))) || pdf_dict_get(ctx, v, PDF_NAME(SubFilter))) return true;
        }
        if (pdf_obj* kids = pdf_dict_get(ctx, res, PDF_NAME(Kids)))
            if (WalkAcroFormFieldsForSig(ctx, kids, isSig, depth + 1, visited, count, cap)) return true;
    }
    return false;
}

struct FastTextPrefilterDevice
{
    fz_device base;
    const uint32_t* token;
    size_t tokenLen;
    bool matchCase;
    fz_cookie* cookie;
    bool matched;
    std::vector<uint32_t>* ring;
};

void PrefilterFeedChar(FastTextPrefilterDevice* d, uint32_t cp)
{
    if (d->matched) return;
    if (cp >= 0xFB00 && cp <= 0xFB06) { d->matched = true; if (d->cookie) d->cookie->abort = 1; return; }
    const uint32_t c = d->matchCase ? cp : AsciiLower(cp);
    if (d->tokenLen == 1)
    {
        if (c == d->token[0]) { d->matched = true; if (d->cookie) d->cookie->abort = 1; }
        return;
    }
    auto& buf = *d->ring;
    buf.push_back(c);
    if (buf.size() >= d->tokenLen)
    {
        if (std::memcmp(buf.data() + (buf.size() - d->tokenLen), d->token, d->tokenLen * sizeof(uint32_t)) == 0)
        { d->matched = true; if (d->cookie) d->cookie->abort = 1; return; }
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
    for (const fz_text_span* s = text->head; s && !d->matched; s = s->next)
        for (int i = 0; i < s->len && !d->matched; ++i)
            if (s->items[i].ucs > 0) PrefilterFeedChar(d, static_cast<uint32_t>(s->items[i].ucs));
}

void PrefilterFillText(fz_context* c, fz_device* d, const fz_text* t, fz_matrix, fz_colorspace*, const float*, float, fz_color_params) { PrefilterScanText(c, d, t); }
void PrefilterStrokeText(fz_context* c, fz_device* d, const fz_text* t, const fz_stroke_state*, fz_matrix, fz_colorspace*, const float*, float, fz_color_params) { PrefilterScanText(c, d, t); }
void PrefilterClipText(fz_context* c, fz_device* d, const fz_text* t, fz_matrix, fz_rect) { PrefilterScanText(c, d, t); }
void PrefilterClipStrokeText(fz_context* c, fz_device* d, const fz_text* t, const fz_stroke_state*, fz_matrix, fz_rect) { PrefilterScanText(c, d, t); }
void PrefilterIgnoreText(fz_context* c, fz_device* d, const fz_text* t, fz_matrix) { PrefilterScanText(c, d, t); }

PageSize SanitizePageSize(float w, float h) noexcept
{
    return (!std::isfinite(w) || !std::isfinite(h))
        ? PageSize{}
        : PageSize{ std::clamp(w, 1.0f, 32768.0f), std::clamp(h, 1.0f, 32768.0f) };
}

bool WalkPagesTreeFast(fz_context* ctx, pdf_obj* node, bool hasMedia, fz_rect inhMedia,
                       bool hasCrop, fz_rect inhCrop, int inhRotate, int depth, std::vector<PageSize>& outSizes)
{
    if (!node || depth > 32) return false;
    node = pdf_resolve_indirect(ctx, node);
    if (!pdf_is_dict(ctx, node)) return false;

    if (pdf_obj* mb = pdf_dict_get(ctx, node, PDF_NAME(MediaBox))) { inhMedia = pdf_to_rect(ctx, mb); hasMedia = true; }
    if (pdf_obj* cb = pdf_dict_get(ctx, node, PDF_NAME(CropBox)))  { inhCrop  = pdf_to_rect(ctx, cb); hasCrop = true; }
    if (pdf_obj* r  = pdf_dict_get(ctx, node, PDF_NAME(Rotate)))   { inhRotate = pdf_to_int(ctx, r); }

    if (pdf_obj* kids = pdf_dict_get(ctx, node, PDF_NAME(Kids)); kids && pdf_is_array(ctx, kids))
    {
        const int n = pdf_array_len(ctx, kids);
        for (int i = 0; i < n; ++i)
            if (!WalkPagesTreeFast(ctx, pdf_array_get(ctx, kids, i), hasMedia, inhMedia, hasCrop, inhCrop, inhRotate, depth + 1, outSizes))
                return false;
        return true;
    }

    if (!hasMedia && !hasCrop) return false;
    fz_rect box = hasMedia ? inhMedia : inhCrop;
    if (hasCrop) box = fz_intersect_rect(box, inhCrop);
    if (fz_is_empty_rect(box) || fz_is_infinite_rect(box)) return false;

    float uu = 1.0f;
    if (pdf_obj* u = pdf_dict_get(ctx, node, PDF_NAME(UserUnit)))
        if (float v = pdf_to_real(ctx, u); v > 0.0f && std::isfinite(v)) uu = v;
    const float w = (box.x1 - box.x0) * uu, h = (box.y1 - box.y0) * uu;
    const int rot = ((inhRotate % 360) + 360) % 360;
    const bool swapped = (rot == 90 || rot == 270);
    outSizes.push_back(SanitizePageSize(swapped ? h : w, swapped ? w : h));
    return true;
}

void FlattenOutlineRecursive(fz_outline* node, uint32_t depth, uint32_t pageCount, std::vector<OutlineItem>& out)
{
    if (depth > 32) return;
    for (fz_outline* cur = node; cur; cur = cur->next)
    {
        OutlineItem item{};
        item.title = cur->title ? cur->title : "";
        item.depth = depth;
        if (cur->page.page >= 0 && static_cast<uint32_t>(cur->page.page) < pageCount)
        { item.pageIndex = cur->page.page; item.destYPt = std::max(0.0f, cur->y); }
        else item.pageIndex = -1;
        out.push_back(std::move(item));
        if (cur->down) FlattenOutlineRecursive(cur->down, depth + 1, pageCount, out);
    }
}

void AppendQuadAsLineMerged(std::vector<TextQuad>& out, const PdfRect& cb)
{
    if (cb.Empty()) return;
    if (!out.empty())
    {
        TextQuad& last = out.back();
        const float lMinY = std::min({ last.ulY, last.urY, last.llY, last.lrY });
        const float lMaxY = std::max({ last.ulY, last.urY, last.llY, last.lrY });
        const float lMaxX = std::max(last.urX, last.lrX);
        const float ovY = std::min(lMaxY, cb.y1) - std::max(lMinY, cb.y0);
        const float minH = std::max(1.0f, std::min(lMaxY - lMinY, cb.Height()));
        if (ovY >= minH * 0.45f && (cb.x0 - lMaxX) <= minH * 1.4f)
        {
            last = TextQuad::FromRect({ std::min(last.ulX, cb.x0), std::min(lMinY, cb.y0), std::max(lMaxX, cb.x1), std::max(lMaxY, cb.y1) });
            return;
        }
    }
    out.push_back(TextQuad::FromRect(cb));
}

} // namespace

MuPdfEngine::MuPdfEngine(size_t displayListBudgetBytes) : m_budgetBytes(displayListBudgetBytes)
{
    m_ctx = fz_new_context(nullptr, nullptr, 32ull * 1024ull * 1024ull);
    if (m_ctx) fz_register_document_handlers(m_ctx);
}

MuPdfEngine::~MuPdfEngine()
{
    Close();
    if (m_ctx) { fz_drop_context(m_ctx); m_ctx = nullptr; }
}

pdf_document* MuPdfEngine::RequirePdfDoc(std::string& outError) const
{
    if (!m_ctx || !m_doc) { outError = "No document is open."; return nullptr; }
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc) { outError = "Document is not a PDF."; return nullptr; }
    return pdfDoc;
}

bool MuPdfEngine::DetectDigitalSignatures(pdf_document* pdfDoc) const
{
    if (!m_ctx || !pdfDoc) return false;
    bool hasSig = false;
    fz_try(m_ctx)
    {
        pdf_obj* trailer = pdf_trailer(m_ctx, pdfDoc);
        pdf_obj* root = trailer ? pdf_dict_get(m_ctx, trailer, PDF_NAME(Root)) : nullptr;
        if (root && pdf_is_dict(m_ctx, root))
        {
            if (pdf_obj* perms = pdf_dict_get(m_ctx, root, PDF_NAME(Perms)); perms && pdf_is_dict(m_ctx, perms))
                if (pdf_dict_get(m_ctx, perms, PDF_NAME(DocMDP)) || pdf_dict_gets(m_ctx, perms, "UR3")) hasSig = true;
            if (!hasSig)
                if (pdf_obj* af = pdf_dict_get(m_ctx, root, PDF_NAME(AcroForm)); af && pdf_is_dict(m_ctx, af))
                {
                    if ((pdf_dict_get_int(m_ctx, af, PDF_NAME(SigFlags)) & 1) != 0) hasSig = true;
                    else
                    {
                        int visited[256]{}, count = 0;
                        if (WalkAcroFormFieldsForSig(m_ctx, pdf_dict_get(m_ctx, af, PDF_NAME(Fields)), false, 0, visited, count, 256))
                            hasSig = true;
                    }
                }
        }
    }
    fz_catch(m_ctx) {}
    return hasSig;
}

bool MuPdfEngine::Open(const std::wstring& filePath, std::string& outError)
{
    return OpenInternal(filePath, false, outError);
}

bool MuPdfEngine::OpenInternal(const std::wstring& filePath, bool preserveSessionState, std::string& outError)
{
    outError.clear();
    if (!m_ctx) { outError = "MuPDF context failed to initialize."; return false; }

    auto savedPages = preserveSessionState ? m_savedAnnotPages : std::unordered_map<std::string, uint32_t>{};
    auto hiddenNames = preserveSessionState ? m_hiddenAnnotNames : std::unordered_set<std::string>{};
    Close();
    if (preserveSessionState) { m_savedAnnotPages = std::move(savedPages); m_hiddenAnnotNames = std::move(hiddenNames); }

    const std::string utf8Path = WideToUtf8(filePath);
    if (utf8Path.empty()) { outError = "Invalid file path."; return false; }

    fz_document* openedDoc = nullptr;
    fz_try(m_ctx) { openedDoc = fz_open_document(m_ctx, utf8Path.c_str()); }
    fz_catch(m_ctx)
    {
        outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to open document.";
        return false;
    }

    m_doc = openedDoc;
    m_filePath = filePath;
    if (pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc)) m_hasDigitalSignatures = DetectDigitalSignatures(pdfDoc);
    RefreshPageMetrics();
    if (m_pageSizes.empty())
    {
        Close();
        outError = "Document contains 0 pages.";
        return false;
    }
    return true;
}

void MuPdfEngine::Close()
{
    ClearCache();
    if (m_ctx && m_doc) { fz_drop_document(m_ctx, m_doc); m_doc = nullptr; }
    m_filePath.clear();
    m_pageSizes.clear();
    m_hasDigitalSignatures = false;
    m_structureDirty = false;
    m_formsDirty = false;
    m_savedAnnotPages.clear();
    m_hiddenAnnotNames.clear();
    if (m_ctx) fz_empty_store(m_ctx);
}

bool MuPdfEngine::IsOpen() const { return m_doc != nullptr; }
uint32_t MuPdfEngine::PageCount() const { return static_cast<uint32_t>(m_pageSizes.size()); }
PageSize MuPdfEngine::GetPageSize(uint32_t i) const { return (i < m_pageSizes.size()) ? m_pageSizes[i] : PageSize{}; }
const std::vector<PageSize>& MuPdfEngine::GetAllPageSizes() const { return m_pageSizes; }
bool MuPdfEngine::HasDigitalSignatures() const { return m_hasDigitalSignatures; }
void MuPdfEngine::SetHiddenAnnotNames(std::unordered_set<std::string> names) { m_hiddenAnnotNames = std::move(names); }

fz_display_list* MuPdfEngine::GetOrCreateDisplayList(uint32_t pageIndex)
{
    if (auto it = m_lruMap.find(pageIndex); it != m_lruMap.end())
    {
        m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
        return it->second->list;
    }
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size() || m_abortFlag.load(std::memory_order_acquire)) return nullptr;

    fz_page* page = nullptr;
    fz_display_list* list = nullptr;
    fz_device* dev = nullptr;
    fz_cookie cookie{};
    cookie.abort = m_abortFlag.load(std::memory_order_acquire);

    fz_try(m_ctx)
    {
        page = fz_load_page(m_ctx, m_doc, static_cast<int>(pageIndex));
        if (!m_hiddenAnnotNames.empty())
            if (pdf_page* pp = pdf_page_from_fz_page(m_ctx, page))
                for (pdf_annot* a = pdf_first_annot(m_ctx, pp); a; a = pdf_next_annot(m_ctx, a))
                    if (const char* nm = pdf_annot_name(m_ctx, a); nm && m_hiddenAnnotNames.contains(nm))
                        pdf_set_annot_hidden_for_editing(m_ctx, a, 1);

        const fz_rect b = fz_bound_page(m_ctx, page);
        const fz_rect nb{ 0.0f, 0.0f, std::max(1.0f, b.x1 - b.x0), std::max(1.0f, b.y1 - b.y0) };
        list = fz_new_display_list(m_ctx, nb);
        dev = fz_new_list_device(m_ctx, list);
        fz_run_page(m_ctx, page, dev, fz_translate(-b.x0, -b.y0), &cookie);
        fz_close_device(m_ctx, dev);
    }
    fz_always(m_ctx)
    {
        if (dev) fz_drop_device(m_ctx, dev);
        if (page) fz_drop_page(m_ctx, page);
    }
    fz_catch(m_ctx)
    {
        if (list) { fz_drop_display_list(m_ctx, list); list = nullptr; }
        return nullptr;
    }
    if (!list || cookie.abort || m_abortFlag.load(std::memory_order_acquire))
    {
        if (list) fz_drop_display_list(m_ctx, list);
        return nullptr;
    }

    const PageSize& ps = m_pageSizes[pageIndex];
    const double areaRatio = (double(ps.widthPt) * ps.heightPt) / (612.0 * 792.0);
    const size_t est = static_cast<size_t>(std::clamp(areaRatio, 0.25, 8.0) * 256.0 * 1024.0);
    m_lruList.push_front({ pageIndex, list, est });
    m_lruMap[pageIndex] = m_lruList.begin();
    m_cachedBytes += est;
    EvictToBudget(m_budgetBytes);
    return list;
}

bool MuPdfEngine::RenderTile(uint32_t pageIndex, float scale, int32_t ox, int32_t oy,
                             uint32_t w, uint32_t h, PixelBuffer& out)
{
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size() || !w || !h || scale <= 0.0f) return false;
    fz_display_list* list = GetOrCreateDisplayList(pageIndex);
    if (!list) return false;

    out.width = w; out.height = h; out.stride = w * 4u;
    const size_t total = static_cast<size_t>(out.stride) * h;
    out.bgra.resize(total);
    std::memset(out.bgra.data(), 0xFF, total);

    fz_pixmap* pix = nullptr;
    fz_device* dev = nullptr;
    fz_cookie cookie{};
    cookie.abort = m_abortFlag.load(std::memory_order_acquire);
    bool ok = false;

    fz_try(m_ctx)
    {
        const fz_irect bbox{ ox, oy, ox + static_cast<int>(w), oy + static_cast<int>(h) };
        pix = fz_new_pixmap_with_bbox_and_data(m_ctx, fz_device_bgr(m_ctx), bbox, nullptr, 1, out.bgra.data());
        dev = fz_new_draw_device(m_ctx, fz_identity, pix);
        fz_run_display_list(m_ctx, list, dev, fz_scale(scale, scale), fz_rect_from_irect(bbox), &cookie);
        fz_close_device(m_ctx, dev);
        ok = !cookie.abort;
    }
    fz_always(m_ctx) { if (dev) fz_drop_device(m_ctx, dev); if (pix) fz_drop_pixmap(m_ctx, pix); }
    fz_catch(m_ctx) { ok = false; }
    if (!ok) out = PixelBuffer{};
    return ok;
}

bool MuPdfEngine::RenderLowResPage(uint32_t pageIndex, uint32_t maxDimPx, PixelBuffer& out)
{
    if (pageIndex >= m_pageSizes.size() || maxDimPx == 0) return false;
    const PageSize ps = m_pageSizes[pageIndex];
    const float scale = static_cast<float>(maxDimPx) / std::max(1.0f, std::max(ps.widthPt, ps.heightPt));
    return RenderTile(pageIndex, scale, 0, 0,
        std::max(1u, static_cast<uint32_t>(std::ceil(ps.widthPt * scale))),
        std::max(1u, static_cast<uint32_t>(std::ceil(ps.heightPt * scale))), out);
}

const PageTextData* MuPdfEngine::GetOrCreateTextPage(uint32_t pageIndex)
{
    if (auto it = m_textLruMap.find(pageIndex); it != m_textLruMap.end())
    {
        m_textLruList.splice(m_textLruList.begin(), m_textLruList, it->second);
        return &it->second->data;
    }
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size()) return nullptr;

    fz_display_list* cachedDl = nullptr;
    if (auto dlIt = m_lruMap.find(pageIndex); dlIt != m_lruMap.end()) cachedDl = dlIt->second->list;

    fz_page* page = nullptr;
    fz_stext_page* stext = nullptr;
    fz_device* dev = nullptr;
    fz_link* rawLinks = nullptr;
    fz_rect pageBound{ 0.0f, 0.0f, 0.0f, 0.0f };
    fz_cookie cookie{};
    cookie.abort = m_abortFlag.load(std::memory_order_acquire);
    bool ok = false;

    fz_try(m_ctx)
    {
        fz_stext_options opts{}; opts.flags = FZ_STEXT_PRESERVE_WHITESPACE;
        page = fz_load_page(m_ctx, m_doc, static_cast<int>(pageIndex));
        pageBound = fz_bound_page(m_ctx, page);
        rawLinks = fz_load_links(m_ctx, page);
        if (cachedDl)
        {
            const PageSize& ps = m_pageSizes[pageIndex];
            const fz_rect nb{ 0.0f, 0.0f, std::max(1.0f, ps.widthPt), std::max(1.0f, ps.heightPt) };
            stext = fz_new_stext_page(m_ctx, nb);
            dev = fz_new_stext_device(m_ctx, stext, &opts);
            fz_run_display_list(m_ctx, cachedDl, dev, fz_identity, nb, &cookie);
            fz_close_device(m_ctx, dev);
        }
        else
        {
            const fz_rect nb{ 0.0f, 0.0f, std::max(1.0f, pageBound.x1 - pageBound.x0), std::max(1.0f, pageBound.y1 - pageBound.y0) };
            stext = fz_new_stext_page(m_ctx, nb);
            dev = fz_new_stext_device(m_ctx, stext, &opts);
            fz_run_page(m_ctx, page, dev, fz_translate(-pageBound.x0, -pageBound.y0), &cookie);
            fz_close_device(m_ctx, dev);
        }
        ok = !cookie.abort;
    }
    fz_always(m_ctx) { if (dev) fz_drop_device(m_ctx, dev); if (page) fz_drop_page(m_ctx, page); }
    fz_catch(m_ctx) { if (stext) { fz_drop_stext_page(m_ctx, stext); stext = nullptr; } ok = false; }

    PageTextData extracted{};
    extracted.pageIndex = pageIndex;
    if (rawLinks)
    {
        for (fz_link* lnk = rawLinks; lnk; lnk = lnk->next)
        {
            if (!lnk->uri || !lnk->uri[0]) continue;
            PageLink pl{};
            pl.rect = { lnk->rect.x0 - pageBound.x0, lnk->rect.y0 - pageBound.y0,
                        lnk->rect.x1 - pageBound.x0, lnk->rect.y1 - pageBound.y0 };
            if (fz_is_external_link(m_ctx, lnk->uri))
            {
                pl.uri = lnk->uri;
                extracted.links.push_back(std::move(pl));
            }
            else
            {
                int targetPage = -1;
                fz_try(m_ctx)
                {
                    const fz_location loc = fz_resolve_link(m_ctx, m_doc, lnk->uri, nullptr, nullptr);
                    if (loc.chapter >= 0 && loc.page >= 0)
                        targetPage = fz_page_number_from_location(m_ctx, m_doc, loc);
                }
                fz_catch(m_ctx) { targetPage = -1; }
                if (targetPage >= 0 && targetPage < static_cast<int>(m_pageSizes.size()))
                {
                    pl.destPage = targetPage;
                    extracted.links.push_back(std::move(pl));
                }
            }
        }
        fz_drop_link(m_ctx, rawLinks);
    }
    if (ok && stext)
    {
        for (fz_stext_block* blk = stext->first_block; blk; blk = blk->next)
        {
            if (blk->type != FZ_STEXT_BLOCK_TEXT) continue;
            for (fz_stext_line* ln = blk->u.t.first_line; ln; ln = ln->next)
            {
                const uint32_t lineIdx = static_cast<uint32_t>(extracted.lines.size());
                const uint32_t firstChar = static_cast<uint32_t>(extracted.chars.size());
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (fz_stext_char* ch = ln->first_char; ch; ch = ch->next)
                {
                    if (ch->c <= 0) continue;
                    const fz_rect r = fz_rect_from_quad(ch->quad);
                    x0 = std::min(x0, r.x0); y0 = std::min(y0, r.y0);
                    x1 = std::max(x1, r.x1); y1 = std::max(y1, r.y1);
                    extracted.chars.push_back({ static_cast<uint32_t>(ch->c), { r.x0, r.y0, r.x1, r.y1 }, lineIdx });
                }
                if (const uint32_t cnt = static_cast<uint32_t>(extracted.chars.size()) - firstChar; cnt > 0)
                    extracted.lines.push_back({ firstChar, cnt, { x0, y0, x1, y1 } });
            }
        }
    }
    if (stext) fz_drop_stext_page(m_ctx, stext);

    if (m_textLruList.size() >= kMaxCachedTextPages)
    {
        m_textLruMap.erase(m_textLruList.back().pageIndex);
        m_textLruList.pop_back();
    }
    m_textLruList.push_front({ pageIndex, std::move(extracted) });
    m_textLruMap[pageIndex] = m_textLruList.begin();
    return &m_textLruList.front().data;
}

bool MuPdfEngine::ExtractPageText(uint32_t pageIndex, PageTextData& outText)
{
    const PageTextData* d = GetOrCreateTextPage(pageIndex);
    if (!d) { outText = {}; return false; }
    outText = *d;
    return true;
}

bool MuPdfEngine::SearchPageText(uint32_t pageIndex, const std::string& queryUtf8,
                                 std::vector<SearchMatch>& outMatches, bool matchCase)
{
    outMatches.clear();
    if (queryUtf8.empty() || pageIndex >= m_pageSizes.size()) return false;
    const auto needle = DecodeUtf8(queryUtf8, !matchCase);
    if (needle.empty()) return false;

    // Zero-quad streaming prefilter when page text is not cached yet.
    if (!m_textLruMap.contains(pageIndex) && m_ctx && m_doc)
    {
        size_t bestOff = 0, bestLen = 0, curOff = 0, curLen = 0;
        for (size_t i = 0; i < needle.size(); ++i)
        {
            if (needle[i] > 32 && needle[i] != 0xA0)
            {
                if (curLen == 0) curOff = i;
                if (++curLen > bestLen) { bestOff = curOff; bestLen = curLen; }
            }
            else curLen = 0;
        }
        if (bestLen > 0)
        {
            std::vector<uint32_t> ring;
            ring.reserve(bestLen * 8 + 64);
            fz_cookie cookie{};
            bool matched = false;
            fz_display_list* cachedDl = m_lruMap.contains(pageIndex) ? m_lruMap[pageIndex]->list : nullptr;
            fz_page* page = nullptr;
            fz_device* dev = nullptr;
            fz_try(m_ctx)
            {
                auto* pre = reinterpret_cast<FastTextPrefilterDevice*>(
                    fz_new_device_of_size(m_ctx, static_cast<int>(sizeof(FastTextPrefilterDevice))));
                dev = &pre->base;
                dev->hints = FZ_DONT_DECODE_IMAGES | FZ_NO_CACHE | FZ_NO_TILING;
                dev->fill_text = PrefilterFillText; dev->stroke_text = PrefilterStrokeText;
                dev->clip_text = PrefilterClipText; dev->clip_stroke_text = PrefilterClipStrokeText;
                dev->ignore_text = PrefilterIgnoreText;
                pre->token = needle.data() + bestOff; pre->tokenLen = bestLen;
                pre->matchCase = matchCase; pre->cookie = &cookie; pre->matched = false; pre->ring = &ring;
                if (cachedDl) fz_run_display_list(m_ctx, cachedDl, dev, fz_identity, fz_infinite_rect, &cookie);
                else { page = fz_load_page(m_ctx, m_doc, static_cast<int>(pageIndex)); fz_run_page_contents(m_ctx, page, dev, fz_identity, &cookie); }
                fz_close_device(m_ctx, dev);
                matched = pre->matched;
            }
            fz_always(m_ctx) { if (dev) fz_drop_device(m_ctx, dev); if (page) fz_drop_page(m_ctx, page); }
            fz_catch(m_ctx) { matched = true; }
            if (!matched) return true;
        }
    }

    const PageTextData* data = GetOrCreateTextPage(pageIndex);
    if (!data || data->chars.size() < needle.size()) return true;

    const size_t nChars = data->chars.size(), nLen = needle.size();
    const auto* chars = data->chars.data();
    for (size_t i = 0; i + nLen <= nChars; )
    {
        bool match = true;
        for (size_t k = 0; k < nLen; ++k)
            if ((matchCase ? chars[i + k].codepoint : AsciiLower(chars[i + k].codepoint)) != needle[k]) { match = false; break; }
        if (!match) { ++i; continue; }

        SearchMatch m{};
        m.pageIndex = pageIndex;
        for (size_t k = 0; k < nLen; ++k) AppendQuadAsLineMerged(m.quads, chars[i + k].bbox);
        if (!m.quads.empty()) m.focusRect = m.quads[0].Bounds();

        const size_t s0 = (i > 24) ? (i - 24) : 0, s1 = std::min(nChars, i + nLen + 36);
        if (s0 > 0) m.snippet.append("...");
        for (size_t s = s0; s < s1; ++s)
        {
            if (s > s0 && chars[s].lineIndex != chars[s - 1].lineIndex && !m.snippet.empty() && m.snippet.back() != ' ')
                m.snippet.push_back(' ');
            const uint32_t cp = chars[s].codepoint;
            if (cp == '\n' || cp == '\r' || cp == '\t') { if (m.snippet.empty() || m.snippet.back() != ' ') m.snippet.push_back(' '); }
            else AppendUtf8(m.snippet, cp);
        }
        if (s1 < nChars) m.snippet.append("...");
        outMatches.push_back(std::move(m));
        i += nLen;
    }
    return true;
}

bool MuPdfEngine::GetOutline(std::vector<OutlineItem>& outOutline)
{
    outOutline.clear();
    if (!m_ctx || !m_doc) return false;
    fz_outline* outline = nullptr;
    fz_try(m_ctx) { outline = fz_load_outline(m_ctx, m_doc); }
    fz_catch(m_ctx) { outline = nullptr; }
    if (!outline) return true;
    FlattenOutlineRecursive(outline, 0, static_cast<uint32_t>(m_pageSizes.size()), outOutline);
    fz_drop_outline(m_ctx, outline);
    return true;
}

bool MuPdfEngine::GetDocumentProperties(DocumentProperties& outProps) const
{
    outProps = {};
    outProps.pageCount = static_cast<uint32_t>(m_pageSizes.size());
    outProps.hasDigitalSignatures = m_hasDigitalSignatures;
    if (!m_pageSizes.empty()) { outProps.firstPageWidthPt = m_pageSizes[0].widthPt; outProps.firstPageHeightPt = m_pageSizes[0].heightPt; }
    if (!m_filePath.empty())
    {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(m_filePath.c_str(), GetFileExInfoStandard, &fad))
            outProps.fileSizeBytes = (uint64_t(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    }
    if (!m_ctx || !m_doc) return true;
    const std::pair<const char*, std::string*> fields[] = {
        { FZ_META_INFO_TITLE, &outProps.title }, { FZ_META_INFO_AUTHOR, &outProps.author },
        { FZ_META_INFO_SUBJECT, &outProps.subject }, { FZ_META_INFO_CREATOR, &outProps.creator },
        { FZ_META_INFO_PRODUCER, &outProps.producer }, { FZ_META_FORMAT, &outProps.pdfVersion }
    };
    fz_try(m_ctx)
    {
        char buf[256]{};
        for (const auto& [key, dst] : fields)
            if (fz_lookup_metadata(m_ctx, m_doc, key, buf, sizeof(buf)) > 0) *dst = buf;
    }
    fz_catch(m_ctx) {}
    return true;
}

size_t MuPdfEngine::DisplayListCacheBytes() const { return m_cachedBytes; }

void MuPdfEngine::TrimDisplayListCache(size_t maxBytes)
{
    if (maxBytes == 0) ClearCache();
    else EvictToBudget(maxBytes);
    if (m_ctx) fz_empty_store(m_ctx);
}

void MuPdfEngine::EvictToBudget(size_t maxBytes)
{
    if (maxBytes == 0) { ClearCache(); return; }
    while (m_cachedBytes > maxBytes && m_lruList.size() > 1)
    {
        auto& back = m_lruList.back();
        if (m_ctx && back.list) fz_drop_display_list(m_ctx, back.list);
        m_cachedBytes = (m_cachedBytes >= back.estimatedBytes) ? (m_cachedBytes - back.estimatedBytes) : 0;
        m_lruMap.erase(back.pageIndex);
        m_lruList.pop_back();
    }
}

void MuPdfEngine::ClearCache()
{
    for (auto& e : m_lruList) if (m_ctx && e.list) fz_drop_display_list(m_ctx, e.list);
    m_lruList.clear(); m_lruMap.clear(); m_cachedBytes = 0;
    m_textLruList.clear(); m_textLruMap.clear();
}

void MuPdfEngine::InvalidatePageCaches(uint32_t pageIndex)
{
    if (auto it = m_lruMap.find(pageIndex); it != m_lruMap.end())
    {
        if (m_ctx && it->second->list) fz_drop_display_list(m_ctx, it->second->list);
        m_cachedBytes = (m_cachedBytes >= it->second->estimatedBytes) ? (m_cachedBytes - it->second->estimatedBytes) : 0;
        m_lruList.erase(it->second);
        m_lruMap.erase(it);
    }
    if (auto it = m_textLruMap.find(pageIndex); it != m_textLruMap.end())
    {
        m_textLruList.erase(it->second);
        m_textLruMap.erase(it);
    }
}

void MuPdfEngine::RefreshPageMetrics()
{
    ClearCache();
    m_pageSizes.clear();
    if (!m_ctx || !m_doc) return;

    int count = 0;
    fz_try(m_ctx) { count = fz_count_pages(m_ctx, m_doc); } fz_catch(m_ctx) { count = 0; }
    if (count <= 0) return;

    m_pageSizes.reserve(static_cast<size_t>(count));
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (pdfDoc)
    {
        bool fastOk = false;
        fz_try(m_ctx)
        {
            pdf_obj* root = pdf_dict_get(m_ctx, pdf_trailer(m_ctx, pdfDoc), PDF_NAME(Root));
            pdf_obj* pages = root ? pdf_dict_get(m_ctx, root, PDF_NAME(Pages)) : nullptr;
            if (pages && WalkPagesTreeFast(m_ctx, pages, false, fz_empty_rect, false, fz_empty_rect, 0, 0, m_pageSizes) &&
                static_cast<int>(m_pageSizes.size()) == count)
                fastOk = true;
        }
        fz_catch(m_ctx) { fastOk = false; }
        if (fastOk) return;
        m_pageSizes.clear();
    }

    for (int i = 0; i < count; ++i)
    {
        fz_rect b{ 0, 0, 612, 792 };
        if (pdfDoc)
        {
            fz_try(m_ctx)
            {
                if (pdf_obj* po = pdf_lookup_page_obj(m_ctx, pdfDoc, i))
                {
                    fz_matrix ctm{};
                    pdf_page_obj_transform(m_ctx, po, &b, &ctm);
                    b = fz_transform_rect(b, ctm);
                }
            }
            fz_catch(m_ctx) {}
        }
        else
        {
            fz_page* p = nullptr;
            fz_try(m_ctx) { p = fz_load_page(m_ctx, m_doc, i); b = fz_bound_page(m_ctx, p); }
            fz_always(m_ctx) { if (p) fz_drop_page(m_ctx, p); }
            fz_catch(m_ctx) {}
        }
        m_pageSizes.push_back(SanitizePageSize(b.x1 - b.x0, b.y1 - b.y0));
    }
}

} // namespace brink
