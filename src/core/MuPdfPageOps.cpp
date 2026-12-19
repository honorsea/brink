#include "MuPdfEngine.h"
#include "CoreUtils.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>

namespace brink
{

bool MuPdfEngine::ReorderPages(const std::vector<uint32_t>& newToOld, std::string& outError)
{
    pdf_document* pdfDoc = RequirePdfDoc(outError);
    if (!pdfDoc) return false;

    const uint32_t count = static_cast<uint32_t>(m_pageSizes.size());
    if (newToOld.size() != count) { outError = "Reorder permutation length mismatch."; return false; }
    std::vector<uint8_t> seen(count, 0);
    bool noOp = true;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (newToOld[i] >= count || seen[newToOld[i]]) { outError = "Invalid reorder permutation."; return false; }
        seen[newToOld[i]] = 1;
        if (newToOld[i] != i) noOp = false;
    }
    if (noOp) return true;

    std::vector<pdf_obj*> kept(count, nullptr);
    bool ok = false;
    fz_try(m_ctx)
    {
        for (uint32_t i = 0; i < count; ++i) kept[i] = pdf_keep_obj(m_ctx, pdf_lookup_page_obj(m_ctx, pdfDoc, static_cast<int>(i)));
        for (int i = static_cast<int>(count) - 1; i >= 0; --i) pdf_delete_page(m_ctx, pdfDoc, i);
        for (uint32_t i = 0; i < count; ++i) pdf_insert_page(m_ctx, pdfDoc, -1, kept[newToOld[i]]);
        ok = true;
    }
    fz_always(m_ctx) { for (pdf_obj* o : kept) if (o) pdf_drop_obj(m_ctx, o); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to reorder pages."; }
    if (!ok) return false;

    std::unordered_map<uint32_t, uint32_t> o2n;
    for (uint32_t n = 0; n < count; ++n) o2n[newToOld[n]] = n;
    for (auto& [_, p] : m_savedAnnotPages) if (auto it = o2n.find(p); it != o2n.end()) p = it->second;
    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::RotatePages(const std::vector<uint32_t>& pageIndices, int deltaDegreesCW, std::string& outError)
{
    pdf_document* pdfDoc = RequirePdfDoc(outError);
    if (!pdfDoc) return false;
    const int delta = ((deltaDegreesCW % 360) + 360) % 360;
    if (delta == 0) return true;
    if (delta != 90 && delta != 180 && delta != 270) { outError = "Rotation must be a multiple of 90 degrees."; return false; }

    std::set<uint32_t> unique;
    for (uint32_t p : pageIndices) if (p < m_pageSizes.size()) unique.insert(p);
    if (unique.empty()) return true;

    bool ok = false;
    fz_try(m_ctx)
    {
        for (uint32_t p : unique)
        {
            pdf_obj* po = pdf_lookup_page_obj(m_ctx, pdfDoc, static_cast<int>(p));
            const int cur = pdf_dict_get_inheritable_int(m_ctx, po, PDF_NAME(Rotate));
            pdf_dict_put_int(m_ctx, po, PDF_NAME(Rotate), ((cur + delta) % 360 + 360) % 360);
            pdf_dirty_obj(m_ctx, po);
        }
        ok = true;
    }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to rotate pages."; }
    if (!ok) return false;

    m_structureDirty = true;
    for (uint32_t p : unique)
    {
        InvalidatePageCaches(p);
        fz_page* pg = nullptr;
        fz_try(m_ctx)
        {
            pg = fz_load_page(m_ctx, m_doc, static_cast<int>(p));
            const fz_rect b = fz_bound_page(m_ctx, pg);
            m_pageSizes[p] = { std::max(1.0f, b.x1 - b.x0), std::max(1.0f, b.y1 - b.y0) };
        }
        fz_always(m_ctx) { if (pg) fz_drop_page(m_ctx, pg); }
        fz_catch(m_ctx) {}
    }
    return true;
}

bool MuPdfEngine::DeletePages(const std::vector<uint32_t>& pageIndices, std::string& outError)
{
    pdf_document* pdfDoc = RequirePdfDoc(outError);
    if (!pdfDoc) return false;
    const uint32_t count = static_cast<uint32_t>(m_pageSizes.size());
    std::set<uint32_t> toDel;
    for (uint32_t p : pageIndices) if (p < count) toDel.insert(p);
    if (toDel.empty()) return true;
    if (toDel.size() >= count) { outError = "Cannot delete all pages from a document."; return false; }

    bool ok = false;
    fz_try(m_ctx)
    {
        for (auto it = toDel.rbegin(); it != toDel.rend(); ++it) pdf_delete_page(m_ctx, pdfDoc, static_cast<int>(*it));
        ok = true;
    }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to delete pages."; }
    if (!ok) return false;

    std::unordered_map<uint32_t, uint32_t> o2n;
    uint32_t np = 0;
    for (uint32_t i = 0; i < count; ++i) if (!toDel.contains(i)) o2n[i] = np++;
    for (auto it = m_savedAnnotPages.begin(); it != m_savedAnnotPages.end(); )
    {
        if (auto m = o2n.find(it->second); m == o2n.end()) { m_hiddenAnnotNames.erase(it->first); it = m_savedAnnotPages.erase(it); }
        else { it->second = m->second; ++it; }
    }
    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::MergePdf(const std::wstring& srcPath, uint32_t insertAtIndex, uint32_t& outInserted, std::string& outError)
{
    outInserted = 0;
    pdf_document* dstDoc = RequirePdfDoc(outError);
    if (!dstDoc) return false;
    const std::string srcUtf8 = WideToUtf8(srcPath);
    if (srcUtf8.empty()) { outError = "Invalid merge file path."; return false; }

    const uint32_t insertAt = std::min(insertAtIndex, static_cast<uint32_t>(m_pageSizes.size()));
    pdf_document* srcDoc = nullptr;
    pdf_graft_map* map = nullptr;
    int inserted = 0;
    bool ok = false;
    fz_try(m_ctx)
    {
        srcDoc = pdf_open_document(m_ctx, srcUtf8.c_str());
        const int n = pdf_count_pages(m_ctx, srcDoc);
        if (n > 0)
        {
            map = pdf_new_graft_map(m_ctx, dstDoc);
            for (int i = 0; i < n; ++i) { pdf_graft_mapped_page(m_ctx, map, static_cast<int>(insertAt) + i, srcDoc, i); ++inserted; }
        }
        ok = true;
    }
    fz_always(m_ctx) { if (map) pdf_drop_graft_map(m_ctx, map); if (srcDoc) pdf_drop_document(m_ctx, srcDoc); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to merge PDF."; }
    if (!ok) return false;

    outInserted = static_cast<uint32_t>(inserted);
    if (inserted > 0)
    {
        for (auto& [_, p] : m_savedAnnotPages) if (p >= insertAt) p += outInserted;
        m_structureDirty = true;
        RefreshPageMetrics();
    }
    return true;
}

bool MuPdfEngine::ExtractPages(const std::vector<uint32_t>& pageIndices, const std::wstring& targetPath, std::string& outError)
{
    pdf_document* srcDoc = RequirePdfDoc(outError);
    if (!srcDoc) return false;
    if (pageIndices.empty()) { outError = "No pages selected for extraction."; return false; }
    for (uint32_t p : pageIndices) if (p >= m_pageSizes.size()) { outError = "Page index out of range."; return false; }

    const std::wstring tmpPath = targetPath + L".tmp";
    const std::string tmpUtf8 = WideToUtf8(tmpPath);
    if (tmpUtf8.empty()) { outError = "Invalid output file path."; return false; }

    pdf_document* dstDoc = nullptr;
    pdf_graft_map* map = nullptr;
    bool ok = false;
    fz_try(m_ctx)
    {
        dstDoc = pdf_create_document(m_ctx);
        map = pdf_new_graft_map(m_ctx, dstDoc);
        for (uint32_t p : pageIndices) pdf_graft_mapped_page(m_ctx, map, -1, srcDoc, static_cast<int>(p));
        pdf_write_options wo = pdf_default_write_options;
        wo.do_compress = 1; wo.do_garbage = 1; wo.do_incremental = 0; wo.do_appearance = 0;
        pdf_save_document(m_ctx, dstDoc, tmpUtf8.c_str(), &wo);
        ok = true;
    }
    fz_always(m_ctx) { if (map) pdf_drop_graft_map(m_ctx, map); if (dstDoc) pdf_drop_document(m_ctx, dstDoc); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to extract pages."; }
    if (!ok) { DeleteFileW(tmpPath.c_str()); return false; }
    return AtomicReplaceFile(tmpPath, targetPath, &outError);
}

bool MuPdfEngine::DuplicatePages(const std::vector<uint32_t>& pageIndices, std::string& outError)
{
    pdf_document* pdfDoc = RequirePdfDoc(outError);
    if (!pdfDoc) return false;
    std::set<uint32_t> sorted;
    for (uint32_t p : pageIndices) if (p < m_pageSizes.size()) sorted.insert(p);
    if (sorted.empty()) return true;

    pdf_graft_map* map = nullptr;
    bool ok = false;
    fz_try(m_ctx)
    {
        map = pdf_new_graft_map(m_ctx, pdfDoc);
        for (auto it = sorted.rbegin(); it != sorted.rend(); ++it)
        {
            const int src = static_cast<int>(*it);
            pdf_graft_mapped_page(m_ctx, map, src + 1, pdfDoc, src);
            if (!m_hiddenAnnotNames.empty())
            {
                pdf_obj* dp = pdf_lookup_page_obj(m_ctx, pdfDoc, src + 1);
                pdf_obj* annots = dp ? pdf_dict_get(m_ctx, dp, PDF_NAME(Annots)) : nullptr;
                if (annots && pdf_is_array(m_ctx, annots))
                    for (int ai = 0, n = pdf_array_len(m_ctx, annots); ai < n; ++ai)
                    {
                        pdf_obj* ao = pdf_array_get(m_ctx, annots, ai);
                        pdf_obj* no = ao ? pdf_dict_get(m_ctx, ao, PDF_NAME(NM)) : nullptr;
                        if (no && pdf_is_string(m_ctx, no))
                            if (const char* nm = pdf_to_text_string(m_ctx, no); nm && std::strncmp(nm, "brink-", 6) == 0)
                            {
                                char ren[96]{};
                                std::snprintf(ren, sizeof(ren), "%s-dup%d-%d", nm, src + 1, ai);
                                pdf_dict_put_text_string(m_ctx, ao, PDF_NAME(NM), ren);
                            }
                    }
            }
        }
        ok = true;
    }
    fz_always(m_ctx) { if (map) pdf_drop_graft_map(m_ctx, map); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to duplicate pages."; }
    if (!ok) return false;

    for (auto it = sorted.rbegin(); it != sorted.rend(); ++it)
        for (auto& [_, p] : m_savedAnnotPages) if (p >= *it + 1) ++p;
    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::InsertBlankPage(uint32_t insertAtIndex, float widthPt, float heightPt, std::string& outError)
{
    pdf_document* pdfDoc = RequirePdfDoc(outError);
    if (!pdfDoc) return false;
    const uint32_t insertAt = std::min(insertAtIndex, static_cast<uint32_t>(m_pageSizes.size()));
    const float w = std::max(72.0f, widthPt > 0.0f ? widthPt : 595.28f);
    const float h = std::max(72.0f, heightPt > 0.0f ? heightPt : 841.89f);

    pdf_obj* po = nullptr; pdf_obj* rd = nullptr; fz_buffer* cb = nullptr;
    bool ok = false;
    fz_try(m_ctx)
    {
        rd = pdf_new_dict(m_ctx, pdfDoc, 1);
        cb = fz_new_buffer(m_ctx, 1);
        po = pdf_add_page(m_ctx, pdfDoc, { 0.0f, 0.0f, w, h }, 0, rd, cb);
        pdf_insert_page(m_ctx, pdfDoc, static_cast<int>(insertAt), po);
        ok = true;
    }
    fz_always(m_ctx) { if (po) pdf_drop_obj(m_ctx, po); if (rd) pdf_drop_obj(m_ctx, rd); if (cb) fz_drop_buffer(m_ctx, cb); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to insert blank page."; }
    if (!ok) return false;

    for (auto& [_, p] : m_savedAnnotPages) if (p >= insertAt) ++p;
    m_structureDirty = true;
    RefreshPageMetrics();
    return true;
}

bool MuPdfEngine::GetPageFormFields(uint32_t pageIndex, std::vector<FormFieldInfo>& outFields)
{
    outFields.clear();
    if (!m_ctx || !m_doc || pageIndex >= m_pageSizes.size()) return false;
    pdf_document* pdfDoc = pdf_specifics(m_ctx, m_doc);
    if (!pdfDoc) return true;

    pdf_page* pdfPage = nullptr;
    fz_rect pb{};
    bool loaded = false;
    fz_try(m_ctx) { pdfPage = pdf_load_page(m_ctx, pdfDoc, static_cast<int>(pageIndex)); pb = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX); loaded = true; }
    fz_catch(m_ctx) { loaded = false; }
    if (!loaded || !pdfPage) return false;

    uint32_t idx = 0;
    for (pdf_annot* w = pdf_first_widget(m_ctx, pdfPage); w; w = pdf_next_widget(m_ctx, w), ++idx)
    {
        FormFieldInfo info{};
        info.pageIndex = pageIndex; info.widgetIndex = idx;
        fz_rect wr{}; int flags = 0; enum pdf_widget_type wt = PDF_WIDGET_TYPE_UNKNOWN;
        bool ro = false; int maxLen = 0;
        const char* lbl = nullptr, * val = nullptr, * onNm = nullptr, * asNm = nullptr;
        char* namePtr = nullptr;

        fz_try(m_ctx)
        {
            wt = pdf_widget_type(m_ctx, w);
            wr = pdf_bound_widget(m_ctx, w);
            pdf_obj* wo = pdf_annot_obj(m_ctx, w);
            namePtr = pdf_load_field_name(m_ctx, wo);
            lbl = pdf_annot_field_label(m_ctx, w);
            flags = pdf_annot_field_flags(m_ctx, w);
            ro = (pdf_widget_is_readonly(m_ctx, w) != 0) || ((flags & PDF_FIELD_IS_READ_ONLY) != 0);
            if (wt == PDF_WIDGET_TYPE_TEXT) { maxLen = pdf_text_widget_max_len(m_ctx, w); val = pdf_annot_field_value(m_ctx, w); }
            else if (wt == PDF_WIDGET_TYPE_CHECKBOX || wt == PDF_WIDGET_TYPE_RADIOBUTTON)
            {
                if (pdf_obj* onO = pdf_button_field_on_state(m_ctx, wo)) onNm = pdf_to_name(m_ctx, onO);
                if (pdf_obj* asO = pdf_dict_get(m_ctx, wo, PDF_NAME(AS))) asNm = pdf_to_name(m_ctx, asO);
                val = pdf_annot_field_value(m_ctx, w);
            }
            else if (wt == PDF_WIDGET_TYPE_COMBOBOX || wt == PDF_WIDGET_TYPE_LISTBOX)
            {
                val = pdf_annot_field_value(m_ctx, w);
            }
        }
        fz_catch(m_ctx) {}

        if (namePtr) { info.fieldName = namePtr; fz_free(m_ctx, namePtr); }
        switch (wt)
        {
        case PDF_WIDGET_TYPE_TEXT:        info.kind = FormFieldKind::Text; break;
        case PDF_WIDGET_TYPE_CHECKBOX:    info.kind = FormFieldKind::Checkbox; break;
        case PDF_WIDGET_TYPE_RADIOBUTTON: info.kind = FormFieldKind::RadioButton; break;
        case PDF_WIDGET_TYPE_COMBOBOX:    info.kind = FormFieldKind::ComboBox; break;
        case PDF_WIDGET_TYPE_LISTBOX:     info.kind = FormFieldKind::ListBox; break;
        case PDF_WIDGET_TYPE_SIGNATURE:   info.kind = FormFieldKind::Signature; break;
        default:                          info.kind = FormFieldKind::Unknown; break;
        }
        info.rect = { wr.x0 - pb.x0, wr.y0 - pb.y0, wr.x1 - pb.x0, wr.y1 - pb.y0 };
        if (lbl) info.label = lbl;
        info.readOnly = ro;
        info.multiline = (flags & PDF_TX_FIELD_IS_MULTILINE) != 0;
        info.password = (flags & PDF_TX_FIELD_IS_PASSWORD) != 0;
        info.maxLength = maxLen;

        if (info.kind == FormFieldKind::Text && val) info.value = val;
        else if (info.kind == FormFieldKind::Checkbox || info.kind == FormFieldKind::RadioButton)
        {
            info.onStateName = (onNm && onNm[0]) ? onNm : "Yes";
            if (asNm && asNm[0]) { info.checked = (std::strcmp(asNm, "Off") != 0); info.value = asNm; }
            else if (val)
            {
                info.value = val;
                info.checked = (val[0] && std::strcmp(val, "Off") != 0 && (info.kind == FormFieldKind::Checkbox || info.onStateName == val));
            }
        }
        else if (info.kind == FormFieldKind::ComboBox || info.kind == FormFieldKind::ListBox)
        {
            const char* dispBuf[512]{}, * expBuf[512]{}, * valBuf[64]{};
            int optN = 0, valN = 0;
            fz_try(m_ctx)
            {
                optN = pdf_choice_widget_options(m_ctx, w, 0, nullptr);
                if (optN > 0 && optN <= 512) { pdf_choice_widget_options(m_ctx, w, 0, dispBuf); pdf_choice_widget_options(m_ctx, w, 1, expBuf); }
                else optN = 0;
                valN = pdf_choice_widget_value(m_ctx, w, nullptr);
                if (valN > 0 && valN <= 64) pdf_choice_widget_value(m_ctx, w, valBuf); else valN = 0;
            }
            fz_catch(m_ctx) { optN = 0; valN = 0; }
            for (int oi = 0; oi < optN; ++oi)
            {
                info.options.emplace_back(dispBuf[oi] ? dispBuf[oi] : "");
                info.exportOptions.emplace_back(expBuf[oi] ? expBuf[oi] : (dispBuf[oi] ? dispBuf[oi] : ""));
            }
            if (valN > 0 && valBuf[0]) info.value = valBuf[0];
            else if (val) info.value = val;
        }
        outFields.push_back(std::move(info));
    }
    pdf_drop_page(m_ctx, pdfPage);
    return true;
}

bool MuPdfEngine::SetFormFieldValue(
    uint32_t pageIndex, uint32_t widgetIndex, const std::string& valueUtf8,
    bool isToggle, std::vector<uint32_t>& outAffectedPages, std::string& outError)
{
    outAffectedPages.clear();
    pdf_document* pdfDoc = RequirePdfDoc(outError);
    if (!pdfDoc) return false;
    if (pageIndex >= m_pageSizes.size()) { outError = "Invalid page index."; return false; }

    bool isRadio = false, ok = false;
    char* namePtr = nullptr;
    pdf_page* pdfPage = nullptr;
    const char* valC = valueUtf8.c_str();
    fz_try(m_ctx)
    {
        pdfPage = pdf_load_page(m_ctx, pdfDoc, static_cast<int>(pageIndex));
        pdf_annot* target = nullptr;
        uint32_t idx = 0;
        for (pdf_annot* w = pdf_first_widget(m_ctx, pdfPage); w; w = pdf_next_widget(m_ctx, w), ++idx)
            if (idx == widgetIndex) { target = w; break; }
        if (!target) fz_throw(m_ctx, FZ_ERROR_GENERIC, "Form widget not found.");
        if (pdf_widget_is_readonly(m_ctx, target)) fz_throw(m_ctx, FZ_ERROR_GENERIC, "Form field is read-only.");

        const enum pdf_widget_type wt = pdf_widget_type(m_ctx, target);
        isRadio = (wt == PDF_WIDGET_TYPE_RADIOBUTTON);
        pdf_obj* wo = pdf_annot_obj(m_ctx, target);
        namePtr = pdf_load_field_name(m_ctx, wo);

        if (wt == PDF_WIDGET_TYPE_TEXT)
            pdf_set_annot_field_value(m_ctx, pdfDoc, target, valC, 1);
        else if (wt == PDF_WIDGET_TYPE_CHECKBOX || wt == PDF_WIDGET_TYPE_RADIOBUTTON)
        {
            if (isToggle) pdf_toggle_widget(m_ctx, target);
            else pdf_set_annot_field_value(m_ctx, pdfDoc, target, valC, 1);
        }
        else if (wt == PDF_WIDGET_TYPE_COMBOBOX || wt == PDF_WIDGET_TYPE_LISTBOX)
        {
            const char* opts[1] = { valC };
            pdf_choice_widget_set_value(m_ctx, target, 1, opts);
        }
        else fz_throw(m_ctx, FZ_ERROR_GENERIC, "Unsupported form widget type.");

        pdf_update_widget(m_ctx, target);
        pdf_dirty_obj(m_ctx, wo);
        ok = true;
    }
    fz_always(m_ctx) { if (pdfPage) pdf_drop_page(m_ctx, pdfPage); }
    fz_catch(m_ctx) { outError = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed to update form field."; }

    const bool hasName = (namePtr && namePtr[0]);
    if (namePtr) fz_free(m_ctx, namePtr);
    if (!ok) return false;

    m_formsDirty = true;
    outAffectedPages.push_back(pageIndex);
    if (isRadio && hasName)
        for (const auto& e : m_lruList) if (e.pageIndex != pageIndex) outAffectedPages.push_back(e.pageIndex);
    for (uint32_t p : outAffectedPages) InvalidatePageCaches(p);
    return true;
}

} // namespace brink
