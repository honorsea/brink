#include "MuPdfEngine.h"
#include "CoreUtils.h"
#include "StrokeGeometry.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>

namespace brink
{

namespace
{

std::string FormatRgb(const InkColor& c, const char* op)
{
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.4f %.4f %.4f %s\n",
        std::clamp(c.r, 0.0f, 1.0f), std::clamp(c.g, 0.0f, 1.0f), std::clamp(c.b, 0.0f, 1.0f), op);
    return buf;
}

std::string EscapePdfWinAnsi(const std::string& utf8)
{
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(utf8[i]);
        if (ch == '(' || ch == ')' || ch == '\\') { out.push_back('\\'); out.push_back(static_cast<char>(ch)); }
        else if (ch >= 32 && ch < 127) out.push_back(static_cast<char>(ch));
        else if (ch >= 0xC0)
        {
            uint32_t cp = '?';
            if ((ch & 0xE0) == 0xC0 && i + 1 < utf8.size()) { cp = ((ch & 0x1F) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3F); i += 1; }
            else if ((ch & 0xF0) == 0xE0 && i + 2 < utf8.size()) { cp = ((ch & 0x0F) << 12) | ((static_cast<unsigned char>(utf8[i + 1]) & 0x3F) << 6) | (static_cast<unsigned char>(utf8[i + 2]) & 0x3F); i += 2; }
            else if ((ch & 0xF8) == 0xF0 && i + 3 < utf8.size()) { i += 3; }
            out.push_back((cp >= 0xA0 && cp <= 0xFF) ? static_cast<char>(cp) : '?');
        }
    }
    return out;
}

std::vector<std::string> WrapFreeTextLines(const std::string& text, float boxW, float fontSize)
{
    std::vector<std::string> lines;
    const size_t maxChars = std::max<size_t>(4, static_cast<size_t>(std::max(10.0f, boxW - 8.0f) / std::max(3.0f, fontSize * 0.52f)));
    for (size_t pos = 0; pos <= text.size(); )
    {
        const size_t nl = text.find('\n', pos);
        std::string para = text.substr(pos, (nl == std::string::npos ? text.size() : nl) - pos);
        if (!para.empty() && para.back() == '\r') para.pop_back();
        if (para.empty()) lines.emplace_back();
        else
        {
            for (size_t lp = 0; lp < para.size(); )
            {
                if (para.size() - lp <= maxChars) { lines.push_back(para.substr(lp)); break; }
                size_t brk = para.rfind(' ', lp + maxChars);
                if (brk == std::string::npos || brk <= lp) { lines.push_back(para.substr(lp, maxChars)); lp += maxChars; }
                else { lines.push_back(para.substr(lp, brk - lp)); lp = brk + 1; }
            }
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return lines;
}

fz_rect NormRectToPdf(const fz_rect& fitzBounds, const fz_matrix& fitzToPdf, float x0, float y0, float x1, float y1, float pad) noexcept
{
    fz_rect r = fz_transform_rect({ x0 + fitzBounds.x0 - pad, y0 + fitzBounds.y0 - pad, x1 + fitzBounds.x0 + pad, y1 + fitzBounds.y0 + pad }, fitzToPdf);
    if (r.x1 < r.x0) std::swap(r.x0, r.x1);
    if (r.y1 < r.y0) std::swap(r.y0, r.y1);
    return r;
}

// Safe C-style Form XObject /AP /N attachment (zero leaks, zero double-free, zero C++ objects in fz_try).
void AttachFormAppearance(
    fz_context* ctx, pdf_document* pdfDoc, pdf_annot* annot,
    const fz_rect& rawPdfRect, const char* streamData, size_t streamLen,
    const char* blendMode, float alpha, const char* baseFontName)
{
    pdf_obj* annotObj = pdf_annot_obj(ctx, annot);
    pdf_obj* apDict = pdf_new_dict(ctx, pdfDoc, 8);
    pdf_obj* apRef = nullptr;
    fz_buffer* stmBuf = nullptr;

    fz_try(ctx)
    {
        pdf_dict_put_name(ctx, apDict, PDF_NAME(Type), "XObject");
        pdf_dict_put_name(ctx, apDict, PDF_NAME(Subtype), "Form");
        pdf_dict_put_int(ctx, apDict, PDF_NAME(FormType), 1);
        pdf_dict_put_rect(ctx, apDict, PDF_NAME(BBox), { 0.0f, 0.0f, std::max(0.5f, rawPdfRect.x1 - rawPdfRect.x0), std::max(0.5f, rawPdfRect.y1 - rawPdfRect.y0) });
        pdf_dict_put_matrix(ctx, apDict, PDF_NAME(Matrix), fz_identity);

        if (blendMode || baseFontName)
        {
            pdf_obj* res = pdf_dict_put_dict(ctx, apDict, PDF_NAME(Resources), 2);
            if (blendMode)
            {
                pdf_obj* gs0 = pdf_dict_puts_dict(ctx, pdf_dict_put_dict(ctx, res, PDF_NAME(ExtGState), 1), "GS0", 4);
                pdf_dict_put_name(ctx, gs0, PDF_NAME(Type), "ExtGState");
                pdf_dict_put_real(ctx, gs0, PDF_NAME(ca), alpha);
                pdf_dict_put_real(ctx, gs0, PDF_NAME(CA), alpha);
                pdf_dict_put_name(ctx, gs0, PDF_NAME(BM), blendMode);
            }
            if (baseFontName)
            {
                pdf_obj* helv = pdf_dict_puts_dict(ctx, pdf_dict_put_dict(ctx, res, PDF_NAME(Font), 1), "Helv", 4);
                pdf_dict_put_name(ctx, helv, PDF_NAME(Type), "Font");
                pdf_dict_put_name(ctx, helv, PDF_NAME(Subtype), "Type1");
                pdf_dict_put_name(ctx, helv, PDF_NAME(BaseFont), baseFontName);
                pdf_dict_put_name(ctx, helv, PDF_NAME(Encoding), "WinAnsiEncoding");
            }
        }

        stmBuf = fz_new_buffer_from_copied_data(ctx, reinterpret_cast<const unsigned char*>(streamData), streamLen);
        apRef = pdf_add_stream(ctx, pdfDoc, stmBuf, apDict, 0);
        pdf_obj* apEntry = pdf_dict_put_dict(ctx, annotObj, PDF_NAME(AP), 1);
        pdf_dict_put(ctx, apEntry, PDF_NAME(N), apRef);
        pdf_set_annot_resynthesised(ctx, annot);
        pdf_dirty_obj(ctx, annotObj);
    }
    fz_always(ctx)
    {
        if (stmBuf) fz_drop_buffer(ctx, stmBuf);
        if (apRef) pdf_drop_obj(ctx, apRef);
        pdf_drop_obj(ctx, apDict);
    }
    fz_catch(ctx) { fz_rethrow(ctx); }
}

void DeleteAnnotsByNames(fz_context* ctx, pdf_page* pdfPage, const std::unordered_set<std::string>& names)
{
    if (names.empty()) return;
    pdf_annot* stackBuf[64]{};
    int count = 0;
    for (pdf_annot* a = pdf_first_annot(ctx, pdfPage); a; a = pdf_next_annot(ctx, a))
    {
        const char* nm = pdf_annot_name(ctx, a);
        if (nm && names.contains(nm) && count < 64) stackBuf[count++] = a;
    }
    for (int i = 0; i < count; ++i) pdf_delete_annot(ctx, pdfPage, stackBuf[i]);
    // If >64 matched, repeat once more
    if (count == 64) DeleteAnnotsByNames(ctx, pdfPage, names);
}

// Per-annotation-type C++ precomputation + safe MuPDF writing (zero C++ destructors inside fz_try).
bool WriteInkAnnot(fz_context* ctx, pdf_document* doc, pdf_page* page, const fz_rect& fb, const fz_matrix& f2p, const InkStroke& s)
{
    InkStroke copy = s; copy.RecomputeBounds();
    if (copy.bounds.Empty()) return false;
    const fz_rect raw = NormRectToPdf(fb, f2p, copy.bounds.minX, copy.bounds.minY, copy.bounds.maxX, copy.bounds.maxY, 1.5f);
    const std::string name = s.PdfAnnotName();
    std::vector<fz_point> cl;
    cl.reserve(std::max<size_t>(2, s.points.size()));
    for (const auto& pt : s.points) cl.push_back({ pt.xPt + fb.x0, pt.yPt + fb.y0 });
    if (cl.size() == 1) cl.push_back({ cl[0].x + 0.01f, cl[0].y });

    const std::string pathOps = BuildPdfVariableWidthPathOps(s, [&](float x, float y) -> Vec2 {
        const fz_point p = fz_transform_point({ x + fb.x0, y + fb.y0 }, f2p);
        return { p.x - raw.x0, p.y - raw.y0 };
    }, 1.0f);
    std::string ap;
    if (!pathOps.empty()) ap = "q\n/GS0 gs\n" + FormatRgb(s.color, "rg") + pathOps + "f\nQ\n";

    const float rgb[3] = { std::clamp(s.color.r, 0.f, 1.f), std::clamp(s.color.g, 0.f, 1.f), std::clamp(s.color.b, 0.f, 1.f) };
    const float alpha = std::clamp(s.color.a, 0.01f, 1.0f);
    const char* bm = (s.kind == InkStrokeKind::Highlighter) ? "Multiply" : "Normal";
    pdf_annot* a = nullptr;
    bool ok = false;
    fz_try(ctx)
    {
        a = pdf_create_annot(ctx, page, PDF_ANNOT_INK);
        pdf_set_annot_flags(ctx, a, PDF_ANNOT_IS_PRINT);
        pdf_set_annot_name(ctx, a, name.c_str());
        pdf_set_annot_color(ctx, a, 3, rgb);
        pdf_set_annot_opacity(ctx, a, alpha);
        pdf_set_annot_border_width(ctx, a, std::max(0.5f, s.baseWidthPt));
        pdf_add_annot_ink_list(ctx, a, static_cast<int>(cl.size()), cl.data());
        pdf_dict_put_rect(ctx, pdf_annot_obj(ctx, a), PDF_NAME(Rect), raw);
        if (!ap.empty()) AttachFormAppearance(ctx, doc, a, raw, ap.data(), ap.size(), bm, alpha, nullptr);
        ok = true;
    }
    fz_always(ctx) { if (a) pdf_drop_annot(ctx, a); }
    fz_catch(ctx) { ok = false; }
    return ok;
}

bool WriteHighlightAnnot(fz_context* ctx, pdf_document* doc, pdf_page* page, const fz_rect& fb, const fz_matrix& f2p, const HighlightAnnot& hl)
{
    HighlightAnnot copy = hl; copy.RecomputeBounds();
    if (copy.bounds.Empty()) return false;
    const fz_rect raw = NormRectToPdf(fb, f2p, copy.bounds.x0, copy.bounds.y0, copy.bounds.x1, copy.bounds.y1, 0.5f);
    const std::string name = hl.PdfAnnotName();
    std::vector<fz_quad> fq; fq.reserve(hl.quads.size());
    std::string ap = "q\n/GS0 gs\n" + FormatRgb(hl.color, "rg");
    char qbuf[192]{};
    for (const auto& q : hl.quads)
    {
        const fz_quad f{ { q.ulX + fb.x0, q.ulY + fb.y0 }, { q.urX + fb.x0, q.urY + fb.y0 },
                         { q.llX + fb.x0, q.llY + fb.y0 }, { q.lrX + fb.x0, q.lrY + fb.y0 } };
        fq.push_back(f);
        const fz_quad p = fz_transform_quad(f, f2p);
        std::snprintf(qbuf, sizeof(qbuf), "%.3f %.3f m %.3f %.3f l %.3f %.3f l %.3f %.3f l h\n",
            p.ul.x - raw.x0, p.ul.y - raw.y0, p.ur.x - raw.x0, p.ur.y - raw.y0,
            p.lr.x - raw.x0, p.lr.y - raw.y0, p.ll.x - raw.x0, p.ll.y - raw.y0);
        ap.append(qbuf);
    }
    ap.append("f\nQ\n");

    const float rgb[3] = { std::clamp(hl.color.r, 0.f, 1.f), std::clamp(hl.color.g, 0.f, 1.f), std::clamp(hl.color.b, 0.f, 1.f) };
    const float alpha = std::clamp(hl.color.a, 0.05f, 1.0f);
    pdf_annot* a = nullptr;
    bool ok = false;
    fz_try(ctx)
    {
        a = pdf_create_annot(ctx, page, PDF_ANNOT_HIGHLIGHT);
        pdf_set_annot_flags(ctx, a, PDF_ANNOT_IS_PRINT);
        pdf_set_annot_name(ctx, a, name.c_str());
        pdf_set_annot_color(ctx, a, 3, rgb);
        pdf_set_annot_opacity(ctx, a, alpha);
        if (!hl.selectedText.empty()) pdf_set_annot_contents(ctx, a, hl.selectedText.c_str());
        pdf_set_annot_quad_points(ctx, a, static_cast<int>(fq.size()), fq.data());
        pdf_dict_put_rect(ctx, pdf_annot_obj(ctx, a), PDF_NAME(Rect), raw);
        AttachFormAppearance(ctx, doc, a, raw, ap.data(), ap.size(), "Multiply", alpha, nullptr);
        ok = true;
    }
    fz_always(ctx) { if (a) pdf_drop_annot(ctx, a); }
    fz_catch(ctx) { ok = false; }
    return ok;
}

bool WriteFreeTextAnnot(fz_context* ctx, pdf_document* doc, pdf_page* page, const fz_rect& fb, const fz_matrix& f2p, const FreeTextAnnot& ft)
{
    const fz_rect raw = NormRectToPdf(fb, f2p, ft.rect.x0, ft.rect.y0, ft.rect.x1, ft.rect.y1, 0.0f);
    const float boxW = std::max(10.0f, raw.x1 - raw.x0), boxH = std::max(10.0f, raw.y1 - raw.y0);
    const float fs = std::clamp(ft.fontSizePt, 6.0f, 72.0f);
    const std::string name = ft.PdfAnnotName();
    const auto lines = WrapFreeTextLines(ft.text, boxW, fs);
    const char* fontName = (ft.bold && ft.italic) ? "Helvetica-BoldOblique" : ft.bold ? "Helvetica-Bold" : ft.italic ? "Helvetica-Oblique" : "Helvetica";

    char buf[128]{};
    std::string ap = "q\n";
    if (ft.hasBackground)
    {
        ap += FormatRgb(ft.bgColor, "rg");
        std::snprintf(buf, sizeof(buf), "0 0 %.3f %.3f re f\n0.75 0.75 0.78 RG 0.5 w 0.25 0.25 %.3f %.3f re S\n",
            boxW, boxH, std::max(1.0f, boxW - 0.5f), std::max(1.0f, boxH - 0.5f));
        ap += buf;
    }
    std::snprintf(buf, sizeof(buf), "BT\n/Helv %.2f Tf\n", fs);
    ap += buf + FormatRgb(ft.textColor, "rg");
    float curY = boxH - fs - 3.0f;
    for (const auto& ln : lines)
    {
        std::snprintf(buf, sizeof(buf), "1 0 0 1 4.00 %.2f Tm\n(", curY);
        ap += buf + EscapePdfWinAnsi(ln) + ") Tj\n";
        curY -= fs * 1.25f;
        if (curY < 1.0f) break;
    }
    ap += "ET\nQ\n";

    const float trgb[3] = { std::clamp(ft.textColor.r, 0.f, 1.f), std::clamp(ft.textColor.g, 0.f, 1.f), std::clamp(ft.textColor.b, 0.f, 1.f) };
    const float brgb[3] = { std::clamp(ft.bgColor.r, 0.f, 1.f), std::clamp(ft.bgColor.g, 0.f, 1.f), std::clamp(ft.bgColor.b, 0.f, 1.f) };
    pdf_annot* a = nullptr;
    bool ok = false;
    fz_try(ctx)
    {
        a = pdf_create_annot(ctx, page, PDF_ANNOT_FREE_TEXT);
        pdf_set_annot_flags(ctx, a, PDF_ANNOT_IS_PRINT);
        pdf_set_annot_name(ctx, a, name.c_str());
        pdf_set_annot_contents(ctx, a, ft.text.c_str());
        pdf_set_annot_default_appearance(ctx, a, "Helv", fs, 3, trgb);
        if (ft.hasBackground) pdf_set_annot_color(ctx, a, 3, brgb);
        pdf_dict_put_rect(ctx, pdf_annot_obj(ctx, a), PDF_NAME(Rect), raw);
        AttachFormAppearance(ctx, doc, a, raw, ap.data(), ap.size(), nullptr, 1.0f, fontName);
        ok = true;
    }
    fz_always(ctx) { if (a) pdf_drop_annot(ctx, a); }
    fz_catch(ctx) { ok = false; }
    return ok;
}

bool WriteStickyNoteAnnot(fz_context* ctx, pdf_page* page, const fz_rect& fb, const fz_matrix& f2p, const StickyNoteAnnot& n)
{
    const PdfRect pr = n.PinRect();
    const fz_rect raw = NormRectToPdf(fb, f2p, pr.x0, pr.y0, pr.x1, pr.y1, 0.0f);
    const std::string name = n.PdfAnnotName();
    const float rgb[3] = { std::clamp(n.color.r, 0.f, 1.f), std::clamp(n.color.g, 0.f, 1.f), std::clamp(n.color.b, 0.f, 1.f) };
    pdf_annot* a = nullptr;
    bool ok = false;
    fz_try(ctx)
    {
        a = pdf_create_annot(ctx, page, PDF_ANNOT_TEXT);
        pdf_set_annot_flags(ctx, a, PDF_ANNOT_IS_PRINT | PDF_ANNOT_IS_NO_ZOOM | PDF_ANNOT_IS_NO_ROTATE);
        pdf_set_annot_name(ctx, a, name.c_str());
        pdf_set_annot_icon_name(ctx, a, "Comment");
        pdf_set_annot_is_open(ctx, a, 0);
        pdf_set_annot_contents(ctx, a, n.text.c_str());
        pdf_set_annot_color(ctx, a, 3, rgb);
        pdf_obj* ao = pdf_annot_obj(ctx, a);
        pdf_dict_put_rect(ctx, ao, PDF_NAME(Rect), raw);
        pdf_dirty_obj(ctx, ao);
        ok = true;
    }
    fz_always(ctx) { if (a) pdf_drop_annot(ctx, a); }
    fz_catch(ctx) { ok = false; }
    return ok;
}

bool WriteShapeAnnot(fz_context* ctx, pdf_document* doc, pdf_page* page, const fz_rect& fb, const fz_matrix& f2p, const ShapeAnnot& sh)
{
    const float sw = std::max(0.5f, sh.strokeWidthPt);
    const PdfRect sb = sh.Bounds();
    const fz_rect raw = NormRectToPdf(fb, f2p, sb.x0, sb.y0, sb.x1, sb.y1, sw + 6.0f);
    const fz_point p0 = fz_transform_point({ sh.x0 + fb.x0, sh.y0 + fb.y0 }, f2p);
    const fz_point p1 = fz_transform_point({ sh.x1 + fb.x0, sh.y1 + fb.y0 }, f2p);
    const float lx0 = p0.x - raw.x0, ly0 = p0.y - raw.y0, lx1 = p1.x - raw.x0, ly1 = p1.y - raw.y0;
    const float rx0 = std::min(lx0, lx1), ry0 = std::min(ly0, ly1);
    const float rw = std::max(0.5f, std::abs(lx1 - lx0)), rh = std::max(0.5f, std::abs(ly1 - ly0));

    const bool isClosed = (sh.kind != ShapeKind::Line && sh.kind != ShapeKind::Arrow);
    const bool doFill = isClosed && sh.hasFill && sh.fillColor.a > 0.01f;
    const bool doStroke = !isClosed || sh.hasStroke || !doFill;
    const char* paintOp = (doFill && doStroke) ? "B" : (doFill ? "f" : "S");

    char buf[384]{};
    std::string ap = "q\n";
    if (doFill && sh.fillColor.a < 0.99f) ap += "/GS0 gs\n";
    if (doFill) ap += FormatRgb(sh.fillColor, "rg");
    std::snprintf(buf, sizeof(buf), "%.4f %.4f %.4f RG %.2f w 1 J 1 j\n",
        std::clamp(sh.strokeColor.r, 0.f, 1.f), std::clamp(sh.strokeColor.g, 0.f, 1.f), std::clamp(sh.strokeColor.b, 0.f, 1.f), sw);
    ap += buf;

    if (sh.kind == ShapeKind::Rectangle)
    {
        std::snprintf(buf, sizeof(buf), "%.3f %.3f %.3f %.3f re %s\n", rx0, ry0, rw, rh, paintOp);
        ap += buf;
    }
    else if (sh.kind == ShapeKind::RoundedRect)
    {
        const float rr = std::min({ 10.0f, rw * 0.25f, rh * 0.25f }), k = rr * 0.5522847f;
        std::snprintf(buf, sizeof(buf),
            "%.3f %.3f m %.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c "
            "%.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c "
            "%.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c "
            "%.3f %.3f l %.3f %.3f %.3f %.3f %.3f %.3f c h %s\n",
            rx0 + rr, ry0, rx0 + rw - rr, ry0,
            rx0 + rw - rr + k, ry0, rx0 + rw, ry0 + rr - k, rx0 + rw, ry0 + rr,
            rx0 + rw, ry0 + rh - rr,
            rx0 + rw, ry0 + rh - rr + k, rx0 + rw - rr + k, ry0 + rh, rx0 + rw - rr, ry0 + rh,
            rx0 + rr, ry0 + rh,
            rx0 + rr - k, ry0 + rh, rx0, ry0 + rh - rr + k, rx0, ry0 + rh - rr,
            rx0, ry0 + rr,
            rx0, ry0 + rr - k, rx0 + rr - k, ry0, rx0 + rr, ry0, paintOp);
        ap += buf;
    }
    else if (sh.kind == ShapeKind::Ellipse)
    {
        const float cx = rx0 + rw * 0.5f, cy = ry0 + rh * 0.5f, ex = rw * 0.5f, ey = rh * 0.5f;
        const float kx = ex * 0.5522847f, ky = ey * 0.5522847f;
        std::snprintf(buf, sizeof(buf),
            "%.3f %.3f m %.3f %.3f %.3f %.3f %.3f %.3f c %.3f %.3f %.3f %.3f %.3f %.3f c "
            "%.3f %.3f %.3f %.3f %.3f %.3f c %.3f %.3f %.3f %.3f %.3f %.3f c h %s\n",
            cx + ex, cy, cx + ex, cy + ky, cx + kx, cy + ey, cx, cy + ey,
            cx - kx, cy + ey, cx - ex, cy + ky, cx - ex, cy,
            cx - ex, cy - ky, cx - kx, cy - ey, cx, cy - ey,
            cx + kx, cy - ey, cx + ex, cy - ky, cx + ex, cy, paintOp);
        ap += buf;
    }
    else if (sh.kind == ShapeKind::Triangle)
    {
        float ax = 0, ay = 0, bx = 0, by = 0, cx = 0, cy = 0;
        sh.TriangleVertices(ax, ay, bx, by, cx, cy);
        const fz_point v0 = fz_transform_point({ ax + fb.x0, ay + fb.y0 }, f2p);
        const fz_point v1 = fz_transform_point({ bx + fb.x0, by + fb.y0 }, f2p);
        const fz_point v2 = fz_transform_point({ cx + fb.x0, cy + fb.y0 }, f2p);
        std::snprintf(buf, sizeof(buf), "%.3f %.3f m %.3f %.3f l %.3f %.3f l h %s\n",
            v0.x - raw.x0, v0.y - raw.y0, v1.x - raw.x0, v1.y - raw.y0, v2.x - raw.x0, v2.y - raw.y0, paintOp);
        ap += buf;
    }
    else
    {
        std::snprintf(buf, sizeof(buf), "%.3f %.3f m %.3f %.3f l S\n", lx0, ly0, lx1, ly1);
        ap += buf;
        if (sh.kind == ShapeKind::Arrow)
        {
            const float dx = lx1 - lx0, dy = ly1 - ly0, len = std::hypot(dx, dy);
            if (len > 1.0f)
            {
                const float ux = dx / len, uy = dy / len, hl = std::max(8.0f, sw * 4.0f), hw = hl * 0.45f;
                const float bx = lx1 - ux * hl, by = ly1 - uy * hl;
                std::snprintf(buf, sizeof(buf), "%.3f %.3f m %.3f %.3f l %.3f %.3f l S\n",
                    bx - uy * hw, by + ux * hw, lx1, ly1, bx + uy * hw, by - ux * hw);
                ap += buf;
            }
        }
    }
    ap += "Q\n";

    const std::string name = sh.PdfAnnotName();
    const enum pdf_annot_type aType = (sh.kind == ShapeKind::Ellipse) ? PDF_ANNOT_CIRCLE
        : (sh.kind == ShapeKind::Triangle) ? PDF_ANNOT_POLYGON
        : ((sh.kind == ShapeKind::Line || sh.kind == ShapeKind::Arrow) ? PDF_ANNOT_LINE : PDF_ANNOT_SQUARE);
    const float rgb[3] = { std::clamp(sh.strokeColor.r, 0.f, 1.f), std::clamp(sh.strokeColor.g, 0.f, 1.f), std::clamp(sh.strokeColor.b, 0.f, 1.f) };
    const char* fillBm = (doFill && sh.fillColor.a < 0.99f) ? "Normal" : nullptr;
    const float fillAlpha = std::clamp(sh.fillColor.a, 0.05f, 1.0f);
    pdf_annot* a = nullptr;
    bool ok = false;
    fz_try(ctx)
    {
        a = pdf_create_annot(ctx, page, aType);
        pdf_set_annot_flags(ctx, a, PDF_ANNOT_IS_PRINT);
        pdf_set_annot_name(ctx, a, name.c_str());
        pdf_set_annot_color(ctx, a, 3, rgb);
        pdf_obj* ao = pdf_annot_obj(ctx, a);
        pdf_dict_put_rect(ctx, ao, PDF_NAME(Rect), raw);
        if (aType == PDF_ANNOT_LINE)
        {
            pdf_obj* larr = pdf_dict_put_array(ctx, ao, PDF_NAME(L), 4);
            pdf_array_push_real(ctx, larr, p0.x); pdf_array_push_real(ctx, larr, p0.y);
            pdf_array_push_real(ctx, larr, p1.x); pdf_array_push_real(ctx, larr, p1.y);
            if (sh.kind == ShapeKind::Arrow)
            {
                pdf_obj* le = pdf_dict_put_array(ctx, ao, PDF_NAME(LE), 2);
                pdf_array_push_name(ctx, le, "None"); pdf_array_push_name(ctx, le, "OpenArrow");
            }
        }
        else if (aType == PDF_ANNOT_POLYGON)
        {
            float ax = 0, ay = 0, bx = 0, by = 0, cx = 0, cy = 0;
            sh.TriangleVertices(ax, ay, bx, by, cx, cy);
            const fz_point v0 = fz_transform_point({ ax + fb.x0, ay + fb.y0 }, f2p);
            const fz_point v1 = fz_transform_point({ bx + fb.x0, by + fb.y0 }, f2p);
            const fz_point v2 = fz_transform_point({ cx + fb.x0, cy + fb.y0 }, f2p);
            pdf_obj* varr = pdf_dict_put_array(ctx, ao, PDF_NAME(Vertices), 6);
            pdf_array_push_real(ctx, varr, v0.x); pdf_array_push_real(ctx, varr, v0.y);
            pdf_array_push_real(ctx, varr, v1.x); pdf_array_push_real(ctx, varr, v1.y);
            pdf_array_push_real(ctx, varr, v2.x); pdf_array_push_real(ctx, varr, v2.y);
        }
        AttachFormAppearance(ctx, doc, a, raw, ap.data(), ap.size(), fillBm, fillAlpha, nullptr);
        ok = true;
    }
    fz_always(ctx) { if (a) pdf_drop_annot(ctx, a); }
    fz_catch(ctx) { ok = false; }
    return ok;
}

} // namespace

bool MuPdfEngine::SaveWithAnnotations(const SaveRequest& request, SaveResult& outResult)
{
    outResult = {};
    outResult.savedAsCopy = request.saveAsCopy;
    pdf_document* pdfDoc = RequirePdfDoc(outResult.error);
    if (!pdfDoc) return false;

    const std::wstring originalPath = m_filePath;
    const std::wstring targetPath = request.targetPath.empty() ? originalPath : request.targetPath;
    if (targetPath.empty()) { outResult.error = "No target path specified."; return false; }

    const bool keepLiveSession = !request.saveAsCopy;
    const std::wstring tmpPath = targetPath + L".tmp";
    const std::string tmpUtf8 = WideToUtf8(tmpPath);
    if (tmpUtf8.empty()) { outResult.error = "Failed to encode target path."; return false; }

    const uint32_t pageCount = static_cast<uint32_t>(m_pageSizes.size());
    std::set<uint32_t> touchedPages;
    auto groupByPage = [&]<typename T>(const std::vector<T>& vec, auto&& valid) {
        std::unordered_map<uint32_t, std::vector<const T*>> m;
        for (const auto& x : vec)
            if (x.pageIndex < pageCount && valid(x)) { m[x.pageIndex].push_back(&x); touchedPages.insert(x.pageIndex); }
        return m;
    };
    auto inkByPage = groupByPage(request.payload.strokesToAdd, [](const InkStroke& s) { return !s.points.empty(); });
    auto hlByPage  = groupByPage(request.payload.highlightsToAdd, [](const HighlightAnnot& h) { return !h.quads.empty(); });
    auto ftByPage  = groupByPage(request.payload.freeTextsToAdd, [](const FreeTextAnnot& f) { return !f.rect.Empty(); });
    auto ntByPage  = groupByPage(request.payload.stickyNotesToAdd, [](const StickyNoteAnnot&) { return true; });
    auto shByPage  = groupByPage(request.payload.shapesToAdd, [](const ShapeAnnot&) { return true; });
    for (const auto& del : request.payload.annotNamesToDelete)
        if (auto it = m_savedAnnotPages.find(del); it != m_savedAnnotPages.end() && it->second < pageCount)
            touchedPages.insert(it->second);

    std::unordered_map<std::string, uint32_t> newlyAddedMap;
    bool ok = true;
    for (uint32_t pi : touchedPages)
    {
        pdf_page* pdfPage = nullptr;
        fz_rect fb{};
        fz_matrix f2p = fz_identity;
        fz_try(m_ctx)
        {
            pdfPage = pdf_load_page(m_ctx, pdfDoc, static_cast<int>(pi));
            DeleteAnnotsByNames(m_ctx, pdfPage, request.payload.annotNamesToDelete);
            fb = pdf_bound_page(m_ctx, pdfPage, FZ_CROP_BOX);
            fz_rect box{}; fz_matrix ctm = fz_identity;
            pdf_page_transform(m_ctx, pdfPage, &box, &ctm);
            f2p = fz_invert_matrix(ctm);
        }
        fz_catch(m_ctx)
        {
            outResult.error = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "Failed loading page for save.";
            ok = false;
        }
        if (ok && pdfPage)
        {
            auto writeGroup = [&](auto& map, auto&& writer) {
                if (auto it = map.find(pi); it != map.end())
                    for (const auto* item : it->second)
                        if (writer(*item)) newlyAddedMap[item->PdfAnnotName()] = pi;
            };
            writeGroup(inkByPage, [&](const InkStroke& x)      { return WriteInkAnnot(m_ctx, pdfDoc, pdfPage, fb, f2p, x); });
            writeGroup(hlByPage,  [&](const HighlightAnnot& x) { return WriteHighlightAnnot(m_ctx, pdfDoc, pdfPage, fb, f2p, x); });
            writeGroup(ftByPage,  [&](const FreeTextAnnot& x)  { return WriteFreeTextAnnot(m_ctx, pdfDoc, pdfPage, fb, f2p, x); });
            writeGroup(ntByPage,  [&](const StickyNoteAnnot& x){ return WriteStickyNoteAnnot(m_ctx, pdfPage, fb, f2p, x); });
            writeGroup(shByPage,  [&](const ShapeAnnot& x)     { return WriteShapeAnnot(m_ctx, pdfDoc, pdfPage, fb, f2p, x); });
        }
        if (pdfPage) pdf_drop_page(m_ctx, pdfPage);
        if (!ok) break;
    }

    bool incrementalUsed = false;
    if (ok)
    {
        fz_try(m_ctx)
        {
            pdf_write_options wo = pdf_default_write_options;
            wo.do_appearance = 0; // Preserve custom variable-width /AP streams!
            wo.do_compress = 1;
            if (m_structureDirty) { incrementalUsed = false; wo.do_incremental = 0; wo.do_garbage = 1; }
            else { incrementalUsed = (pdf_can_be_saved_incrementally(m_ctx, pdfDoc) != 0); wo.do_incremental = incrementalUsed ? 1 : 0; }
            pdf_save_document(m_ctx, pdfDoc, tmpUtf8.c_str(), &wo);
        }
        fz_catch(m_ctx)
        {
            outResult.error = fz_caught_message(m_ctx) ? fz_caught_message(m_ctx) : "MuPDF save failed.";
            ok = false;
        }
    }

    if (!ok)
    {
        DeleteFileW(tmpPath.c_str());
        std::string ignore; OpenInternal(originalPath, true, ignore);
        return false;
    }

    if (keepLiveSession)
    {
        // Release Windows handle on original file before ReplaceFileW when saving over it.
        const bool sameFile = (_wcsicmp(targetPath.c_str(), originalPath.c_str()) == 0);
        if (sameFile) { ClearCache(); if (m_doc) { fz_drop_document(m_ctx, m_doc); m_doc = nullptr; } }
        if (!AtomicReplaceFile(tmpPath, targetPath, &outResult.error))
        {
            std::string ignore; OpenInternal(originalPath, true, ignore);
            return false;
        }
        for (const auto& d : request.payload.annotNamesToDelete) m_savedAnnotPages.erase(d);
        for (const auto& [nm, pi] : newlyAddedMap) m_savedAnnotPages[nm] = pi;
        m_hiddenAnnotNames = request.payload.allLiveAnnotNames;
        m_structureDirty = false; m_formsDirty = false;

        std::string reopenErr;
        if (!OpenInternal(targetPath, true, reopenErr))
        {
            outResult.error = "Saved file, but failed to reopen: " + reopenErr;
            return false;
        }
    }
    else
    {
        const bool swapped = AtomicReplaceFile(tmpPath, targetPath, &outResult.error);
        if (m_structureDirty || m_formsDirty)
        {
            // Keep live in-memory structural/form edits intact; remove temporary copy-only annots.
            if (pdf_document* curPdf = pdf_specifics(m_ctx, m_doc); curPdf && !newlyAddedMap.empty())
            {
                std::unordered_map<uint32_t, std::unordered_set<std::string>> rem;
                for (const auto& [nm, p] : newlyAddedMap) rem[p].insert(nm);
                for (const auto& [p, names] : rem)
                {
                    pdf_page* pg = nullptr;
                    fz_try(m_ctx) { pg = pdf_load_page(m_ctx, curPdf, static_cast<int>(p)); DeleteAnnotsByNames(m_ctx, pg, names); }
                    fz_always(m_ctx) { if (pg) pdf_drop_page(m_ctx, pg); }
                    fz_catch(m_ctx) {}
                }
            }
        }
        else { std::string ignore; OpenInternal(originalPath, true, ignore); }
        if (!swapped) return false;
    }

    outResult.success = true;
    outResult.incremental = incrementalUsed;
    outResult.savedPath = targetPath;
    return true;
}

} // namespace brink
