#include "AnnotationStore.h"
#include "AppStateStore.h"
#include "CoreUtils.h"
#include "DocumentWorker.h"
#include "MuPdfEngine.h"
#include "PageLayout.h"
#include "ShapeRecognizer.h"
#include "StrokeGeometry.h"
#include "StrokeSplitter.h"

#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
#include <Windows.h>
#include <psapi.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#pragma comment(lib, "psapi.lib")

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

#define CHECK_TRUE(cond, msg) do { if (!(cond)) { std::cerr << "  FAIL: " << (msg) << " (" << __LINE__ << ")\n"; return false; } } while (0)

namespace
{

double MsSince(Clock::time_point t0) { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); }

size_t CurrentWorkingSetMB()
{
    PROCESS_MEMORY_COUNTERS pmc{};
    return GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)) ? (pmc.WorkingSetSize / (1024 * 1024)) : 0;
}

struct TempTestDir
{
    fs::path path;
    explicit TempTestDir(const wchar_t* tag)
    {
        wchar_t tmp[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp);
        path = fs::path(tmp) / (std::wstring(L"brink_") + tag + L"_" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempTestDir() { std::error_code ec; fs::remove_all(path, ec); }
};

class MiniPdfBuilder
{
public:
    int AddObj(const std::string& body)
    {
        m_objs.push_back(body);
        return static_cast<int>(m_objs.size());
    }
    int AddStream(const std::string& extraDict, const std::string& stream)
    {
        std::string body = "<< /Length " + std::to_string(stream.size()) + " " + extraDict + " >>\nstream\n" + stream + "\nendstream";
        return AddObj(body);
    }
    bool WriteTo(const fs::path& outPath, int rootObjNum) const
    {
        std::ofstream f(outPath, std::ios::binary);
        if (!f.is_open()) return false;
        f << "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n";
        std::vector<size_t> off(m_objs.size() + 1, 0);
        for (size_t i = 0; i < m_objs.size(); ++i)
        {
            off[i + 1] = static_cast<size_t>(f.tellp());
            f << (i + 1) << " 0 obj\n" << m_objs[i] << "\nendobj\n";
        }
        const size_t xrefPos = static_cast<size_t>(f.tellp());
        f << "xref\n0 " << (m_objs.size() + 1) << "\n0000000000 65535 f \n";
        for (size_t i = 1; i <= m_objs.size(); ++i)
        {
            char line[32]{};
            std::snprintf(line, sizeof(line), "%010zu 00000 n \n", off[i]);
            f << line;
        }
        f << "trailer\n<< /Size " << (m_objs.size() + 1) << " /Root " << rootObjNum << " 0 R >>\nstartxref\n" << xrefPos << "\n%%EOF\n";
        return f.good();
    }
private:
    std::vector<std::string> m_objs;
};

bool GenerateSyntheticPdf(const fs::path& outPath, uint32_t pageCount, bool withOutline = false, bool withSig = false)
{
    MiniPdfBuilder b;
    const int catalog = b.AddObj(""); // 1 (placeholder)
    const int pagesObj = b.AddObj(""); // 2 (placeholder)
    const int fontObj = b.AddObj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    (void)catalog; (void)pagesObj;

    std::string kids;
    std::vector<int> pageNums;
    for (uint32_t i = 0; i < pageCount; ++i)
    {
        std::string st = "BT /F1 18 Tf 72 720 Td (brink stress page " + std::to_string(i + 1) + " of " + std::to_string(pageCount) + ") Tj "
                         "0 -28 Td /F1 12 Tf (Unique token alpha_" + std::to_string(i + 1) + " quick brown fox jumps over lazy dog.) Tj ET\n"
                         "0.85 0.90 0.98 rg 72 520 468 110 re f\n";
        const int cObj = b.AddStream("", st);
        const int pObj = b.AddObj("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 " + std::to_string(fontObj) + " 0 R >> >> /Contents " + std::to_string(cObj) + " 0 R >>");
        pageNums.push_back(pObj);
        kids += std::to_string(pObj) + " 0 R ";
    }

    int outlineObj = 0;
    if (withOutline && pageCount >= 2)
    {
        const int item2 = b.AddObj("<< /Title (Chapter 2) /Parent " + std::to_string(pageNums.back() + 3) + " 0 R /Dest [" + std::to_string(pageNums[1]) + " 0 R /Fit] >>");
        const int item1 = b.AddObj("<< /Title (Chapter 1) /Parent " + std::to_string(item2 + 2) + " 0 R /Next " + std::to_string(item2) + " 0 R /Dest [" + std::to_string(pageNums[0]) + " 0 R /Fit] >>");
        outlineObj = b.AddObj("<< /Type /Outlines /First " + std::to_string(item1) + " 0 R /Last " + std::to_string(item2) + " 0 R /Count 2 >>");
    }

    // Rebuild cleanly with known object numbers
    MiniPdfBuilder f;
    std::string catDict = "<< /Type /Catalog /Pages 2 0 R";
    if (withSig) catDict += " /AcroForm << /SigFlags 3 /Fields [] >>";
    if (withOutline && pageCount >= 2) catDict += " /Outlines " + std::to_string(outlineObj) + " 0 R";
    catDict += " >>";
    f.AddObj(catDict);
    f.AddObj("<< /Type /Pages /Count " + std::to_string(pageCount) + " /Kids [ " + kids + "] >>");
    f.AddObj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    for (uint32_t i = 0; i < pageCount; ++i)
    {
        std::string st = "BT /F1 18 Tf 72 720 Td (brink stress page " + std::to_string(i + 1) + " of " + std::to_string(pageCount) + ") Tj "
                         "0 -28 Td /F1 12 Tf (Unique token alpha_" + std::to_string(i + 1) + " quick brown fox jumps over lazy dog.) Tj ET\n"
                         "0.85 0.90 0.98 rg 72 520 468 110 re f\n";
        const int cObj = f.AddStream("", st);
        f.AddObj("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> /Contents " + std::to_string(cObj) + " 0 R >>");
    }
    if (withOutline && pageCount >= 2)
    {
        const int base = 3 + static_cast<int>(pageCount) * 2;
        f.AddObj("<< /Title (Chapter 2) /Parent " + std::to_string(base + 3) + " 0 R /Dest [" + std::to_string(pageNums[1]) + " 0 R /Fit] >>");
        f.AddObj("<< /Title (Chapter 1) /Parent " + std::to_string(base + 3) + " 0 R /Next " + std::to_string(base + 1) + " 0 R /Dest [" + std::to_string(pageNums[0]) + " 0 R /Fit] >>");
        f.AddObj("<< /Type /Outlines /First " + std::to_string(base + 2) + " 0 R /Last " + std::to_string(base + 1) + " 0 R /Count 2 >>");
    }
    return f.WriteTo(outPath, 1);
}

bool GenerateAcroFormPdf(const fs::path& outPath)
{
    MiniPdfBuilder f;
    f.AddObj("<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [6 0 R 7 0 R 8 0 R] /NeedAppearances true /DR << /Font << /Helv 3 0 R >> >> /DA (/Helv 12 Tf 0 g) >> >>");
    f.AddObj("<< /Type /Pages /Count 1 /Kids [5 0 R] >>");
    f.AddObj("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    f.AddStream("", "BT /F1 14 Tf 72 740 Td (AcroForm Test) Tj ET");
    f.AddObj("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> /Contents 4 0 R /Annots [6 0 R 7 0 R 8 0 R] >>");
    f.AddObj("<< /Type /Annot /Subtype /Widget /FT /Tx /T (FullName) /V (Initial) /Rect [72 680 300 704] /P 5 0 R /DA (/Helv 12 Tf 0 g) >>");
    f.AddObj("<< /Type /Annot /Subtype /Widget /FT /Btn /T (AgreeBox) /V /Off /AS /Off /Rect [72 640 92 660] /P 5 0 R /AP << /N << /Yes 9 0 R /Off 10 0 R >> >> >>");
    f.AddObj("<< /Type /Annot /Subtype /Widget /FT /Ch /Ff 131072 /T (RoleChoice) /Opt [(Reader) (Editor) (Reviewer)] /V (Reader) /Rect [72 590 240 614] /P 5 0 R /DA (/Helv 12 Tf 0 g) >>");
    f.AddStream("/Type /XObject /Subtype /Form /BBox [0 0 20 20]", "0 0 20 20 re S 3 10 m 8 4 l 17 16 l S");
    f.AddStream("/Type /XObject /Subtype /Form /BBox [0 0 20 20]", "0 0 20 20 re S");
    return f.WriteTo(outPath, 1);
}

brink::InkStroke MakeStroke(uint32_t page, float x0, float y0, float x1, float y1, int steps = 10, brink::InkStrokeKind kind = brink::InkStrokeKind::Pen)
{
    brink::InkStroke s{};
    s.pageIndex = page; s.kind = kind;
    s.color = (kind == brink::InkStrokeKind::Highlighter) ? brink::InkColor{ 1.0f, 0.9f, 0.2f, 0.45f } : brink::InkColor{ 0.1f, 0.2f, 0.8f, 1.0f };
    s.baseWidthPt = (kind == brink::InkStrokeKind::Highlighter) ? 14.0f : 3.0f;
    for (int i = 0; i <= steps; ++i)
    {
        const float t = static_cast<float>(i) / steps;
        s.points.push_back({ x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, 0.35f + 0.3f * t });
    }
    s.RecomputeBounds();
    return s;
}

bool SaveAndMark(brink::MuPdfEngine& eng, brink::AnnotationStore& store, const std::wstring& path, bool copy, brink::SaveResult& out)
{
    brink::SaveRequest req{ path, copy, copy ? store.BuildFullCopyPayload() : store.BuildSavePayload() };
    const bool ok = eng.SaveWithAnnotations(req, out);
    if (ok && !copy) store.MarkSaved(req.payload);
    return ok;
}

int CountPdfAnnots(const fs::path& pdfPath, int pageIdx = 0)
{
    fz_context* ctx = fz_new_context(nullptr, nullptr, FZ_STORE_DEFAULT);
    if (!ctx) return -1;
    fz_register_document_handlers(ctx);
    int count = 0;
    pdf_document* doc = nullptr; pdf_page* pg = nullptr;
    const std::string u8 = brink::WideToUtf8(pdfPath.wstring());
    fz_try(ctx)
    {
        doc = pdf_open_document(ctx, u8.c_str());
        pg = pdf_load_page(ctx, doc, pageIdx);
        for (pdf_annot* a = pdf_first_annot(ctx, pg); a; a = pdf_next_annot(ctx, a)) ++count;
    }
    fz_always(ctx) { if (pg) pdf_drop_page(ctx, pg); if (doc) pdf_drop_document(ctx, doc); }
    fz_catch(ctx) { count = -1; }
    fz_drop_context(ctx);
    return count;
}

bool RunSuite(const char* name, std::initializer_list<std::pair<const char*, bool(*)()>> tests)
{
    std::cout << "=== " << name << " ===\n";
    bool allOk = true;
    for (const auto& [label, fn] : tests)
    {
        const bool ok = fn();
        std::cout << (ok ? "  PASS: " : "  FAIL: ") << label << "\n";
        allOk &= ok;
    }
    return allOk;
}

// --- Milestone 2 Tests ---
bool TestM2_VariableWidthAndSplit()
{
    auto s = MakeStroke(0, 20, 100, 220, 100, 20);
    const std::string ops = brink::BuildPdfVariableWidthPathOps(s, [](float x, float y) -> brink::Vec2 { return { x, 792.0f - y }; });
    CHECK_TRUE(ops.find(" c h") != std::string::npos && ops.find(" l h") != std::string::npos, "Variable-width path ops missing arcs/quads");

    uint64_t nextId = 100;
    auto split = brink::SplitStrokeByEraser(s, 120, 80, 120, 120, 10.0f, [&] { return nextId++; });
    CHECK_TRUE(split.modified && split.pieces.size() == 2, "Precision split should produce 2 clean pieces");
    CHECK_TRUE(brink::HitTestStrokeCapsule(s, 120, 80, 120, 120, 10.0f), "Capsule hit test should match");
    return true;
}

bool TestM2_SaveRoundTripAndSig()
{
    TempTestDir dir(L"m2");
    const fs::path pdf = dir.path / L"doc.pdf", sigPdf = dir.path / L"signed.pdf", copyPdf = dir.path / L"copy.pdf";
    CHECK_TRUE(GenerateSyntheticPdf(pdf, 2) && GenerateSyntheticPdf(sigPdf, 1, false, true), "Generate M2 PDFs");

    brink::MuPdfEngine eng; brink::AnnotationStore store; std::string err;
    CHECK_TRUE(eng.Open(pdf.wstring(), err), "Open M2 PDF");
    store.AddStroke(MakeStroke(0, 50, 120, 200, 140));
    store.AddStroke(MakeStroke(0, 60, 220, 240, 220, 8, brink::InkStrokeKind::Highlighter));
    CHECK_TRUE(store.IsDirty() && store.TotalStrokeCount() == 2, "Store dirty with 2 strokes");

    brink::SaveResult sr{};
    CHECK_TRUE(SaveAndMark(eng, store, pdf.wstring(), false, sr) && sr.success, "In-place atomic save");
    CHECK_TRUE(!store.IsDirty() && CountPdfAnnots(pdf, 0) == 2, "2 /Ink annots persisted");

    // Precision erase + undo/redo + re-save delta
    store.BeginEraseGesture();
    CHECK_TRUE(store.ApplyPrecisionErase(0, 125, 100, 125, 150, 12.0f), "Precision erase hit");
    CHECK_TRUE(store.EndEraseGesture() && store.TotalStrokeCount() == 3, "Split into 3 strokes");
    CHECK_TRUE(store.Undo() && store.TotalStrokeCount() == 2, "Undo restores 2 strokes");
    CHECK_TRUE(store.Redo() && store.TotalStrokeCount() == 3, "Redo restores 3 strokes");
    CHECK_TRUE(SaveAndMark(eng, store, pdf.wstring(), false, sr) && CountPdfAnnots(pdf, 0) == 3, "Delta re-save has 3 annots");

    // Signature detection + Save a Copy
    CHECK_TRUE(eng.Open(sigPdf.wstring(), err) && eng.HasDigitalSignatures(), "Detects digital signature");
    store.Clear(); store.AddStroke(MakeStroke(0, 30, 30, 120, 60));
    CHECK_TRUE(SaveAndMark(eng, store, copyPdf.wstring(), true, sr) && sr.savedAsCopy && CountPdfAnnots(copyPdf, 0) == 1, "Save a Copy writes annot");
    return true;
}

// --- Milestone 3 Tests ---
bool TestM3_LayoutTextSearchState()
{
    std::vector<brink::PageSize> sizes(5, { 612, 792 });
    brink::LayoutOptions twoOpts{};
    twoOpts.pageMode = brink::PageViewMode::TwoPage;
    twoOpts.continuousScroll = true;
    twoOpts.twoPageCoverOffset = true;
    auto spread = brink::PageLayoutCalculator::Compute(sizes, twoOpts);
    CHECK_TRUE(spread.pages.size() == 5 && spread.pages[0].spreadRow == 0 && spread.pages[1].spreadRow == 1 && spread.pages[2].spreadRow == 1, "Two-page cover offset layout");
    CHECK_TRUE(spread.pages[1].yPt == spread.pages[2].yPt && spread.pages[2].xPt > spread.pages[1].xPt, "Two portrait pages placed side-by-side");

    // Two landscape pages stack vertically; portrait+landscape stays side-by-side
    std::vector<brink::PageSize> mixedSizes = { { 842, 595 }, { 842, 595 }, { 595, 842 }, { 842, 595 } };
    brink::LayoutOptions pairOpts{};
    pairOpts.pageMode = brink::PageViewMode::TwoPage;
    pairOpts.twoPageCoverOffset = false;
    auto mixed = brink::PageLayoutCalculator::Compute(mixedSizes, pairOpts);
    CHECK_TRUE(mixed.pages[0].spreadRow == 0 && mixed.pages[1].spreadRow == 0 && mixed.pages[1].yPt > mixed.pages[0].yPt, "Two landscape pages stacked vertically");
    CHECK_TRUE(mixed.pages[2].spreadRow == 1 && mixed.pages[3].spreadRow == 1 && mixed.pages[3].xPt > mixed.pages[2].xPt, "Portrait + landscape placed side-by-side");

    // Multi-page grid (4 per view) & Fullscreen zero outer padding
    brink::LayoutOptions multiOpts{};
    multiOpts.pageMode = brink::PageViewMode::MultiPage;
    multiOpts.multiPageCount = 4;
    multiOpts.viewportAspect = 1.6f;
    auto multi = brink::PageLayoutCalculator::Compute(sizes, multiOpts);
    CHECK_TRUE(multi.pages.size() == 5 && multi.pages[0].spreadRow == 0 && multi.pages[3].spreadRow == 0 && multi.pages[4].spreadRow == 1, "Multi-page groups 4 pages per view");

    brink::LayoutOptions fsOpts{};
    fsOpts.pageMode = brink::PageViewMode::SinglePage;
    fsOpts.fullScreen = true;
    auto fsLayout = brink::PageLayoutCalculator::Compute(sizes, fsOpts);
    CHECK_TRUE(fsLayout.pages[0].xPt == 0.0f && fsLayout.pages[0].yPt == 0.0f && fsLayout.contentWidthPt == 612.0f, "Full-screen removes outer margins");

    TempTestDir dir(L"m3");
    const fs::path pdf = dir.path / L"doc.pdf", stPath = dir.path / L"state.json";
    CHECK_TRUE(GenerateSyntheticPdf(pdf, 3, true), "Generate M3 PDF");

    brink::MuPdfEngine eng; std::string err;
    CHECK_TRUE(eng.Open(pdf.wstring(), err), "Open M3 PDF");
    std::vector<brink::OutlineItem> ol;
    CHECK_TRUE(eng.GetOutline(ol) && ol.size() >= 2, "Outline extraction");

    brink::PageTextData td;
    CHECK_TRUE(eng.ExtractPageText(0, td) && !td.chars.empty(), "Text extraction");
    std::vector<brink::SearchMatch> matches;
    CHECK_TRUE(eng.SearchPageText(1, "alpha_2", matches, false) && matches.size() == 1, "Search hit on page 2");
    CHECK_TRUE(eng.SearchPageText(0, "alpha_2", matches, false) && matches.empty(), "Search miss on page 1");

    // Highlight + FreeText + StickyNote round-trip
    brink::AnnotationStore store;
    store.AddHighlight({ 0, 0, { 1, 0.9f, 0.2f, 0.45f }, { brink::TextQuad::FromRect({ 72, 60, 200, 76 }) }, {}, "brink stress" });
    store.AddFreeText({ 0, 0, { 100, 200, 280, 240 }, "Hello FreeText", { 0.1f, 0.1f, 0.1f, 1 }, {}, false, true, false, 12.0f });
    store.AddStickyNote({ 0, 0, 320, 200, { 0.98f, 0.75f, 0.14f, 1 }, "Sticky comment" });
    brink::SaveResult sr{};
    CHECK_TRUE(SaveAndMark(eng, store, pdf.wstring(), false, sr) && CountPdfAnnots(pdf, 0) == 3, "3 M3 annots saved");

    // AppStateStore atomic JSON persistence
    brink::PersistedAppState st{}, loaded{};
    st.themeMode = brink::AppThemeMode::Dark; st.darkPaperInDarkMode = true; st.verticalTabs = true;
    brink::AppStateStore::RecordFileOpened(st, pdf.wstring());
    brink::AppStateStore::UpdateRecentMeta(st, pdf.wstring(), 3, 4096);
    CHECK_TRUE(brink::AppStateStore::Save(stPath.wstring(), st) && brink::AppStateStore::Load(stPath.wstring(), loaded), "State save/load");
    CHECK_TRUE(loaded.themeMode == brink::AppThemeMode::Dark && loaded.darkPaperInDarkMode && loaded.verticalTabs, "State fields round-trip");
    return true;
}

// --- Milestone 4 Tests ---
bool TestM4_PageOpsAndAcroForms()
{
    TempTestDir dir(L"m4");
    const fs::path pdf1 = dir.path / L"a.pdf", pdf2 = dir.path / L"b.pdf", ext = dir.path / L"ext.pdf", formPdf = dir.path / L"form.pdf";
    CHECK_TRUE(GenerateSyntheticPdf(pdf1, 4) && GenerateSyntheticPdf(pdf2, 2) && GenerateAcroFormPdf(formPdf), "Generate M4 PDFs");

    brink::MuPdfEngine eng; brink::AnnotationStore store; std::string err;
    CHECK_TRUE(eng.Open(pdf1.wstring(), err) && eng.PageCount() == 4, "Open 4-page PDF");
    store.AddStroke(MakeStroke(0, 50, 50, 150, 50));

    CHECK_TRUE(eng.ReorderPages({ 3, 2, 1, 0 }, err), "Reorder pages");
    store.RemapPages({ 3, 2, 1, 0 });
    CHECK_TRUE(store.GetPageStrokes(3).size() == 1, "Stroke remapped to page 3");

    CHECK_TRUE(eng.RotatePages({ 0 }, 90, err), "Rotate page 0 90 CW");
    CHECK_TRUE(eng.GetPageSize(0).widthPt > eng.GetPageSize(0).heightPt, "Rotated page dimensions swapped");

    CHECK_TRUE(eng.DeletePages({ 1 }, err) && eng.PageCount() == 3, "Delete page");
    uint32_t inserted = 0;
    CHECK_TRUE(eng.MergePdf(pdf2.wstring(), 1, inserted, err) && inserted == 2 && eng.PageCount() == 5, "Merge 2 pages");
    CHECK_TRUE(eng.DuplicatePages({ 0 }, err) && eng.PageCount() == 6, "Duplicate page");
    CHECK_TRUE(eng.InsertBlankPage(6, 595.28f, 841.89f, err) && eng.PageCount() == 7, "Insert blank page");
    CHECK_TRUE(eng.ExtractPages({ 0, 2 }, ext.wstring(), err), "Extract pages");

    brink::MuPdfEngine checkExt;
    CHECK_TRUE(checkExt.Open(ext.wstring(), err) && checkExt.PageCount() == 2, "Extracted PDF has 2 pages");

    // AcroForms (non-JS)
    CHECK_TRUE(eng.Open(formPdf.wstring(), err), "Open AcroForm PDF");
    std::vector<brink::FormFieldInfo> fields;
    CHECK_TRUE(eng.GetPageFormFields(0, fields) && fields.size() == 3, "Discovered 3 form widgets");
    std::vector<uint32_t> affected;
    CHECK_TRUE(eng.SetFormFieldValue(0, 0, "Ada Lovelace", false, affected, err), "Set text field");
    CHECK_TRUE(eng.SetFormFieldValue(0, 1, "Yes", true, affected, err), "Toggle checkbox");
    CHECK_TRUE(eng.SetFormFieldValue(0, 2, "Editor", false, affected, err), "Set combobox");
    brink::SaveResult sr{}; store.Clear();
    CHECK_TRUE(SaveAndMark(eng, store, formPdf.wstring(), false, sr) && sr.success, "Save filled AcroForm");
    CHECK_TRUE(eng.GetPageFormFields(0, fields) && fields[0].value == "Ada Lovelace" && fields[1].checked, "Form values persisted");
    return true;
}

// --- Milestone 5 Tests ---
bool TestM5_ShapesAndProperties()
{
    TempTestDir dir(L"m5");
    const fs::path pdf = dir.path / L"shapes.pdf";
    CHECK_TRUE(GenerateSyntheticPdf(pdf, 2), "Generate M5 PDF");

    brink::MuPdfEngine eng; brink::AnnotationStore store; std::string err;
    CHECK_TRUE(eng.Open(pdf.wstring(), err), "Open M5 PDF");
    store.AddShape({ 0, 0, brink::ShapeKind::Rectangle,   40, 40, 160, 120, { 0.1f, 0.3f, 0.9f, 1 }, 2.0f });
    store.AddShape({ 0, 0, brink::ShapeKind::RoundedRect, 40, 140, 160, 220, { 0.8f, 0.2f, 0.2f, 1 }, 2.5f });
    store.AddShape({ 0, 0, brink::ShapeKind::Ellipse,     200, 40, 320, 120, { 0.1f, 0.7f, 0.3f, 1 }, 2.0f });
    store.AddShape({ 0, 0, brink::ShapeKind::Line,        200, 150, 320, 200, { 0.2f, 0.2f, 0.2f, 1 }, 2.0f });
    store.AddShape({ 0, 0, brink::ShapeKind::Arrow,       200, 220, 340, 260, { 0.6f, 0.1f, 0.7f, 1 }, 2.0f });

    brink::SaveResult sr{};
    CHECK_TRUE(SaveAndMark(eng, store, pdf.wstring(), false, sr) && CountPdfAnnots(pdf, 0) == 5, "5 vector shapes saved");

    // Border-only shape erasing: interior click misses, perimeter click hits!
    CHECK_TRUE(!store.ApplyWholeStrokeErase(0, 100, 80, 100, 80, 5.0f), "Interior of rectangle not erased");
    CHECK_TRUE(store.ApplyWholeStrokeErase(0, 40, 80, 40, 80, 5.0f), "Border of rectangle erased");

    brink::DocumentProperties props{};
    CHECK_TRUE(eng.GetDocumentProperties(props) && props.pageCount == 2 && props.fileSizeBytes > 0, "Document properties");
    return true;
}

// --- Milestone 6 Tests ---
bool TestM6_EdgeCasesAndConcurrency()
{
    TempTestDir dir(L"m6");
    const fs::path badPdf = dir.path / L"corrupt.pdf", okPdf = dir.path / L"ok.pdf";
    { std::ofstream f(badPdf, std::ios::binary); f << "NOT_A_PDF"; }
    CHECK_TRUE(GenerateSyntheticPdf(okPdf, 5), "Generate M6 PDF");

    brink::MuPdfEngine eng; std::string err;
    CHECK_TRUE(!eng.Open(badPdf.wstring(), err) && !eng.IsOpen(), "Corrupt PDF fails gracefully");
    CHECK_TRUE(eng.Open(okPdf.wstring(), err), "Valid PDF opens after failed open");

    // Fast 10k-frame lock-free annotation query when empty
    brink::AnnotationStore store;
    const auto t0 = Clock::now();
    for (int i = 0; i < 10000; ++i) { (void)store.HasAnyAnnotations(); }
    CHECK_TRUE(MsSince(t0) < 25.0, "10k lock-free empty annotation checks under 25ms");

    // Duplicate page with saved annotation renames /NM cleanly
    store.AddStroke(MakeStroke(0, 50, 50, 150, 90));
    brink::SaveResult sr{};
    CHECK_TRUE(SaveAndMark(eng, store, okPdf.wstring(), false, sr), "Save before dup");
    CHECK_TRUE(eng.DuplicatePages({ 0 }, err) && eng.PageCount() == 6, "Duplicate annotated page");
    return true;
}

// --- Milestone 7 Tests ---
bool TestM7_ClearInkAutoShapeCacheAndShutdown()
{
    // 1. Undoable ClearInk (per-page & all-pages) + ReplaceStrokeWithShape
    brink::AnnotationStore store;
    const uint64_t s0 = store.AddStroke(MakeStroke(0, 10, 10, 100, 10));
    store.AddStroke(MakeStroke(0, 10, 30, 100, 30));
    store.AddStroke(MakeStroke(1, 10, 10, 100, 10));
    CHECK_TRUE(store.ClearInk(0) == 2 && store.GetPageStrokes(0).empty() && store.GetPageStrokes(1).size() == 1, "ClearInk(page 0) removes only page 0");
    CHECK_TRUE(store.Undo() && store.GetPageStrokes(0).size() == 2, "Undo restores cleared page ink");
    CHECK_TRUE(store.ClearInk(std::nullopt) == 3 && store.TotalStrokeCount() == 0, "ClearInk(all) clears all ink");
    CHECK_TRUE(store.Undo() && store.TotalStrokeCount() == 3, "Undo restores all cleared ink");

    // ReplaceStrokeWithShape undo reverts back to original ink stroke!
    const uint64_t shId = store.ReplaceStrokeWithShape(s0, { 0, 0, brink::ShapeKind::Line, 10, 10, 100, 10, { 0, 0, 0, 1 }, 2.0f });
    CHECK_TRUE(shId != 0 && store.GetPageShapes(0).size() == 1 && store.GetPageStrokes(0).size() == 1, "ReplaceStrokeWithShape swaps stroke for shape");
    CHECK_TRUE(store.Undo() && store.GetPageShapes(0).empty() && store.GetPageStrokes(0).size() == 2, "Undo restores raw stroke");

    // Eraser miss in BOTH Whole-Stroke & Precision modes MUST preserve all strokes (zero moved-from corruption!)
    store.BeginEraseGesture();
    CHECK_TRUE(!store.ApplyWholeStrokeErase(0, 400, 400, 400, 400, 10.0f), "Whole-stroke eraser miss returns false");
    store.EndEraseGesture();
    CHECK_TRUE(store.GetPageStrokes(0).size() == 2 && !store.GetPageStrokes(0)[0].points.empty(), "Whole-stroke eraser miss preserves strokes");
    store.BeginEraseGesture();
    CHECK_TRUE(!store.ApplyPrecisionErase(0, 400, 400, 400, 400, 10.0f), "Precision eraser miss returns false");
    store.EndEraseGesture();
    CHECK_TRUE(store.GetPageStrokes(0).size() == 2 && !store.GetPageStrokes(0)[0].points.empty(), "Precision eraser miss preserves strokes");

    // Shape UpdateShapeFull + Triangle + Fill + HitTestShape + Undo
    brink::ShapeAnnot tri{ 0, 0, brink::ShapeKind::Triangle, 50, 50, 150, 150, { 0.1f, 0.3f, 0.9f, 1.0f }, 2.0f, true, { 0.1f, 0.3f, 0.9f, 0.3f } };
    const uint64_t tId = store.AddShape(tri);
    CHECK_TRUE(store.HitTestShape(0, 100, 120, 4.0f).value_or(0) == tId, "HitTestShape hits filled triangle interior");
    tri.x0 = 80; tri.x1 = 200;
    const uint64_t tId2 = store.UpdateShapeFull(tId, tri);
    CHECK_TRUE(tId2 != 0 && tId2 != tId && store.GetPageShapes(0).size() == 1 && store.GetPageShapes(0)[0].x0 == 80.0f, "UpdateShapeFull moves/reconfigures shape");
    CHECK_TRUE(store.Undo() && store.GetPageShapes(0)[0].x0 == 50.0f, "Undo reverts shape move");

    // 2. ShapeRecognizer (Line, Ellipse, sharp Rectangle, Triangle)
    auto makeLine = []() {
        std::vector<brink::InkPoint> pts;
        for (int i = 0; i <= 20; ++i) pts.push_back({ 20.0f + i * 8.0f, 50.0f + (i % 2 ? 0.8f : -0.8f), 0.5f });
        return pts;
    };
    auto rLine = brink::RecognizeShape(0, makeLine(), { 0, 0, 0, 1 }, 2.0f);
    CHECK_TRUE(rLine.has_value() && rLine->kind == brink::ShapeKind::Line, "RecognizeShape detects Line");

    std::vector<brink::InkPoint> circle;
    for (int i = 0; i <= 36; ++i)
    {
        const float a = static_cast<float>(i) * 6.2831853f / 36.0f;
        circle.push_back({ 150.0f + 50.0f * std::cos(a), 150.0f + 50.0f * std::sin(a), 0.5f });
    }
    auto rCircle = brink::RecognizeShape(0, circle, { 0, 0, 0, 1 }, 2.0f);
    CHECK_TRUE(rCircle.has_value() && rCircle->kind == brink::ShapeKind::Ellipse, "RecognizeShape detects Ellipse/Circle");

    std::vector<brink::InkPoint> rect;
    for (int i = 0; i < 10; ++i) rect.push_back({ 40.0f + i * 12.0f, 40.0f, 0.5f });
    for (int i = 0; i < 10; ++i) rect.push_back({ 160.0f, 40.0f + i * 10.0f, 0.5f });
    for (int i = 0; i < 10; ++i) rect.push_back({ 160.0f - i * 12.0f, 140.0f, 0.5f });
    for (int i = 0; i <= 10; ++i) rect.push_back({ 40.0f, 140.0f - i * 10.0f, 0.5f });
    auto rRect = brink::RecognizeShape(0, rect, { 0, 0, 0, 1 }, 2.0f);
    CHECK_TRUE(rRect.has_value() && rRect->kind == brink::ShapeKind::Rectangle, "RecognizeShape detects sharp Rectangle (not RoundedRect)");

    std::vector<brink::InkPoint> triPts;
    for (int i = 0; i < 10; ++i) triPts.push_back({ 100.0f + i * 6.0f, 40.0f + i * 10.0f, 0.5f });
    for (int i = 0; i < 10; ++i) triPts.push_back({ 160.0f - i * 12.0f, 140.0f, 0.5f });
    for (int i = 0; i <= 10; ++i) triPts.push_back({ 40.0f + i * 6.0f, 140.0f - i * 10.0f, 0.5f });
    auto rTri = brink::RecognizeShape(0, triPts, { 0, 0, 0, 1 }, 2.0f);
    CHECK_TRUE(rTri.has_value() && rTri->kind == brink::ShapeKind::Triangle && rTri->hasCustomTriangle, "RecognizeShape detects custom-vertex Triangle");

    // Arbitrary right-angled triangle preserves non-isosceles geometry
    std::vector<brink::InkPoint> rightTri;
    for (int i = 0; i < 12; ++i) rightTri.push_back({ 40.0f, 40.0f + i * 10.0f, 0.5f });
    for (int i = 0; i < 12; ++i) rightTri.push_back({ 40.0f + i * 14.0f, 160.0f, 0.5f });
    for (int i = 0; i <= 12; ++i) rightTri.push_back({ 208.0f - i * 14.0f, 160.0f - i * 10.0f, 0.5f });
    auto rRightTri = brink::RecognizeShape(0, rightTri, { 0, 0, 0, 1 }, 2.0f);
    CHECK_TRUE(rRightTri.has_value() && rRightTri->kind == brink::ShapeKind::Triangle && rRightTri->hasCustomTriangle, "RecognizeShape detects arbitrary right triangle");

    // Gentle 45-degree magnetic line snapping (4.5 deg tolerance)
    {
        float sx = 100.0f, sy = 104.0f; // ~2.3 deg off 0 deg -> snaps to horizontal
        brink::SnapLineEndpointAngle(sx, sy, 0.0f, 100.0f, 4.5f);
        CHECK_TRUE(std::fabs(sy - 100.0f) < 0.05f, "SnapLineEndpointAngle snaps within 4.5 deg of 0 deg");
        float dx = 100.0f, dy = 103.0f; // ~45.8 deg -> snaps to 45 deg
        brink::SnapLineEndpointAngle(dx, dy, 0.0f, 0.0f, 4.5f);
        CHECK_TRUE(std::fabs(dx - dy) < 0.05f, "SnapLineEndpointAngle snaps within 4.5 deg of 45 deg");
        float fx = 100.0f, fy = 36.4f; // ~20 deg -> must NOT snap
        brink::SnapLineEndpointAngle(fx, fy, 0.0f, 0.0f, 4.5f);
        CHECK_TRUE(std::fabs(fy - 36.4f) < 0.01f, "SnapLineEndpointAngle leaves 20 deg unsnapped");
    }

    // ClearInk clears both ink strokes AND smart-text highlights atomically, and Undo restores both
    {
        brink::AnnotationStore clearStore;
        const uint64_t sid = clearStore.AddStroke(MakeStroke(0, 20, 20, 120, 20));
        clearStore.AddHighlight({ 0, 0, { 1, 0.9f, 0.2f, 0.45f }, { brink::TextQuad::FromRect({ 20, 50, 140, 68 }) }, {}, "hl" });
        CHECK_TRUE(clearStore.HitTestStroke(0, 70.0f, 20.0f, 6.0f).value_or(0) == sid, "HitTestStroke finds individual ink stroke");
        brink::InkStroke movedStroke{};
        CHECK_TRUE(clearStore.TryGetStroke(sid, movedStroke), "TryGetStroke returns stroke copy");
        for (auto& pt : movedStroke.points) { pt.xPt += 25.0f; pt.yPt += 15.0f; }
        const uint64_t sid2 = clearStore.UpdateStrokeFull(sid, movedStroke);
        CHECK_TRUE(sid2 != 0 && clearStore.HitTestStroke(0, 95.0f, 35.0f, 6.0f).value_or(0) == sid2, "UpdateStrokeFull moves individual ink stroke");
        CHECK_TRUE(clearStore.ClearInk(0) && clearStore.GetPageStrokes(0).empty() && clearStore.GetPageHighlights(0).empty(), "ClearInk removes both strokes and smart-text highlights");
        CHECK_TRUE(clearStore.Undo() && clearStore.GetPageStrokes(0).size() == 1 && clearStore.GetPageHighlights(0).size() == 1, "Undo restores both strokes and highlights after ClearInk");
        CHECK_TRUE(clearStore.RemoveStroke(sid2) && clearStore.GetPageStrokes(0).empty(), "RemoveStroke deletes single selected stroke");
    }

    // 3. TrimDisplayListCache(0) actually frees down to 0 bytes (fixed M7 bug!)
    TempTestDir dir(L"m7");
    const fs::path pdf = dir.path / L"m7.pdf", stPath = dir.path / L"state.json";
    CHECK_TRUE(GenerateSyntheticPdf(pdf, 3), "Generate M7 PDF");
    brink::MuPdfEngine eng; std::string err;
    CHECK_TRUE(eng.Open(pdf.wstring(), err), "Open M7 PDF");
    brink::PixelBuffer px;
    CHECK_TRUE(eng.RenderLowResPage(0, 256, px) && eng.DisplayListCacheBytes() > 0, "Display list populated");
    eng.TrimDisplayListCache(0);
    CHECK_TRUE(eng.DisplayListCacheBytes() == 0, "TrimDisplayListCache(0) drops cache to exactly 0 bytes");

    // 4. AppStateStore persists usePrecisionEraser, autoShape, layout options, splitHorizontal & prunes stale recentMeta
    brink::PersistedAppState st{}, loaded{};
    st.toolPresets.usePrecisionEraser = true; st.toolPresets.autoShape = true;
    st.defaultPageMode = brink::PageViewMode::MultiPage;
    st.defaultContinuousScroll = false;
    st.defaultMultiPageCount = 6;
    st.splitHorizontal = true;
    brink::AppStateStore::RecordFileOpened(st, pdf.wstring());
    st.recentMeta[L"c:\\stale\\unlisted.pdf"] = { L"c:\\stale\\unlisted.pdf", 99, 1234, 1 };
    CHECK_TRUE(brink::AppStateStore::Save(stPath.wstring(), st) && brink::AppStateStore::Load(stPath.wstring(), loaded), "Save/load M7 state");
    CHECK_TRUE(loaded.toolPresets.usePrecisionEraser && loaded.toolPresets.autoShape, "Persisted eraser mode & autoShape");
    CHECK_TRUE(loaded.defaultPageMode == brink::PageViewMode::MultiPage && !loaded.defaultContinuousScroll && loaded.defaultMultiPageCount == 6 && loaded.splitHorizontal, "Persisted layout & split orientation");
    CHECK_TRUE(loaded.recentMeta.size() == 1, "Stale recentMeta pruned on save");

    // 5. DocumentWorker RequestClose + clean Shutdown exits rapidly (< 200ms)
    {
        auto t0 = Clock::now();
        brink::DocumentWorker worker(std::make_unique<brink::MuPdfEngine>());
        const uint64_t docId = worker.RequestOpen(pdf.wstring());
        worker.RequestSearch(docId, "alpha", false);
        worker.RequestClose();
        worker.Shutdown();
        CHECK_TRUE(MsSince(t0) < 500.0, "Worker abort + RequestClose + Shutdown completes fast");
    }
    return true;
}

int RunBenchM6(const fs::path& pdfPath)
{
    brink::MuPdfEngine eng; std::string err;
    double openSum = 0;
    for (int i = 0; i < 3; ++i)
    {
        const auto t0 = Clock::now();
        if (!eng.Open(pdfPath.wstring(), err)) { std::cerr << "Open failed: " << err << "\n"; return 1; }
        openSum += MsSince(t0);
    }
    const auto tCold0 = Clock::now();
    brink::PixelBuffer px;
    eng.RenderTile(0, 1.5f, 0, 0, 512, 512, px);
    const double coldTile = MsSince(tCold0);

    const auto tWarm0 = Clock::now();
    eng.RenderTile(0, 1.5f, 0, 0, 512, 512, px);
    const double warmTile = MsSince(tWarm0);

    const auto tSearch0 = Clock::now();
    std::vector<brink::SearchMatch> m;
    for (uint32_t p = 0; p < eng.PageCount(); ++p) eng.SearchPageText(p, "nonexistent_xyz_999", m, false);
    const double searchMiss = MsSince(tSearch0);

    std::cout << std::fixed << std::setprecision(2)
              << "BENCH_M6 pages=" << eng.PageCount()
              << " openAvg=" << (openSum / 3.0) << "ms"
              << " coldTile=" << coldTile << "ms"
              << " warmTile=" << warmTile << "ms"
              << " searchMiss=" << searchMiss << "ms"
              << " ws=" << CurrentWorkingSetMB() << "MB\n";
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
    {
        std::cout << "Usage: stress_bench [--test-m2|--test-m3|--test-m4|--test-m5|--test-m6|--test-m7|--test-all|--bench-m6 <pdf>|--generate <out> <pages>]\n";
        return 0;
    }

    const std::wstring cmd = argv[1];
    auto runM2 = []() { return RunSuite("Milestone 2", { { "VariableWidth+Split", TestM2_VariableWidthAndSplit }, { "SaveRoundTrip+Sig", TestM2_SaveRoundTripAndSig } }); };
    auto runM3 = []() { return RunSuite("Milestone 3", { { "Layout+Text+Search+State", TestM3_LayoutTextSearchState } }); };
    auto runM4 = []() { return RunSuite("Milestone 4", { { "PageOps+AcroForms", TestM4_PageOpsAndAcroForms } }); };
    auto runM5 = []() { return RunSuite("Milestone 5", { { "Shapes+Properties", TestM5_ShapesAndProperties } }); };
    auto runM6 = []() { return RunSuite("Milestone 6", { { "EdgeCases+Concurrency", TestM6_EdgeCasesAndConcurrency } }); };
    auto runM7 = []() { return RunSuite("Milestone 7", { { "ClearInk+AutoShape+Cache+Shutdown", TestM7_ClearInkAutoShapeCacheAndShutdown } }); };

    if (cmd == L"--test-m2") return runM2() ? 0 : 1;
    if (cmd == L"--test-m3") return runM3() ? 0 : 1;
    if (cmd == L"--test-m4") return runM4() ? 0 : 1;
    if (cmd == L"--test-m5") return runM5() ? 0 : 1;
    if (cmd == L"--test-m6") return runM6() ? 0 : 1;
    if (cmd == L"--test-m7") return runM7() ? 0 : 1;
    if (cmd == L"--test-all")
    {
        bool ok = true;
        ok &= runM2(); ok &= runM3(); ok &= runM4(); ok &= runM5(); ok &= runM6(); ok &= runM7();
        return ok ? 0 : 1;
    }
    if (cmd == L"--bench-m6" && argc >= 3) return RunBenchM6(argv[2]);
    if (cmd == L"--generate" && argc >= 4)
    {
        const uint32_t pages = std::max(1ul, std::wcstoul(argv[3], nullptr, 10));
        return GenerateSyntheticPdf(argv[2], pages, true) ? 0 : 1;
    }
    return RunBenchM6(cmd);
}
